#include "rtp_rx.h"

#include <chrono>
#include <exception>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "sdp_parse.h"
#include "utf.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

constexpr int kPollTimeoutMs = 5;
constexpr int kMaxDatagramsPerIteration = 64;  // Keeps command latency bounded under load.
constexpr std::size_t kMaxDatagram = 64 * 1024;
constexpr auto kWarnInterval = std::chrono::seconds(10);

bool fromLoopback(const sockaddr_in& from) {
    return from.sin_family == AF_INET && from.sin_addr.s_addr == ::htonl(net::kLoopback);
}

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

}  // namespace

RtpRx::RtpRx(VideoSink& sink, Options options)
    : sink_(sink),
      options_(std::move(options)),
      depacketizer_(sink,
                    [path = options_.sdpFile]() -> std::vector<std::vector<std::uint8_t>> {
                        // An IDR came without SPS/PPS: seed them from FFmpeg's SDP file.
                        if (path.empty()) {
                            return {};
                        }
                        auto sets = readSpropParameterSets(path);
                        if (!sets) {
                            spdlog::warn("rtp-rx: no sprop-parameter-sets in {}",
                                         lanrd::toUtf8(path.wstring()));
                            return {};
                        }
                        spdlog::info("rtp-rx: seeded {} parameter sets from the SDP file",
                                     sets->size());
                        return std::move(*sets);
                    }),
      datagram_(kMaxDatagram) {}

RtpRx::~RtpRx() {
    stop();
}

bool RtpRx::start(std::wstring& error) {
    if (thread_.joinable()) {
        error = L"rtp-rx is already running";
        return false;
    }
    if (options_.rtpPort == 0 || options_.rtpPort == 0xFFFF) {
        error = L"rtp_port must be 1-65534";
        return false;
    }
    rtp_ = net::bindUdp(net::kLoopback, options_.rtpPort, error);
    if (!rtp_) {
        error = L"RTP socket 127.0.0.1:" + std::to_wstring(options_.rtpPort) + L": " + error;
        return false;
    }
    rtcp_ = net::bindUdp(net::kLoopback, static_cast<std::uint16_t>(options_.rtpPort + 1), error);
    if (!rtcp_) {
        error = L"RTCP socket 127.0.0.1:" + std::to_wstring(options_.rtpPort + 1) + L": " + error;
        rtp_.reset();
        return false;
    }

    const int wanted = options_.receiveBufferBytes;
    ::setsockopt(rtp_.get(), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&wanted),
                 sizeof(wanted));
    int granted = 0;
    int len = sizeof(granted);
    ::getsockopt(rtp_.get(), SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&granted), &len);
    grantedReceiveBuffer_ = granted;
    spdlog::info("rtp-rx: RTP on 127.0.0.1:{}, receive buffer {} bytes (asked for {})",
                 options_.rtpPort, granted, wanted);

    stopRequested_ = false;
    failed_ = false;
    {
        std::lock_guard lock(mutex_);
        accepting_ = true;
    }
    thread_ = std::jthread([this] { run(); });
    return true;
}

void RtpRx::stop() {
    stopRequested_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
    std::deque<Command> abandoned;
    {
        std::lock_guard lock(mutex_);
        accepting_ = false;
        abandoned.swap(commands_);
    }
    // Destroying the promises makes every waiting future throw std::future_error.
    abandoned.clear();
    rtp_.reset();
    rtcp_.reset();
}

void RtpRx::post(Command command) {
    std::lock_guard lock(mutex_);
    if (accepting_) {
        commands_.push_back(std::move(command));
    }
    // Otherwise the command (and its promise) is dropped: the future reports broken_promise.
}

std::future<std::uint32_t> RtpRx::resetVideo(std::uint64_t sessionGen) {
    ResetCommand c{sessionGen, {}};
    auto f = c.reply.get_future();
    post(std::move(c));
    return f;
}

std::future<void> RtpRx::beginEpoch(std::uint8_t epoch) {
    BeginCommand c{epoch, {}};
    auto f = c.reply.get_future();
    post(std::move(c));
    return f;
}

std::future<RtpRx::Stats> RtpRx::stats() {
    StatsCommand c;
    auto f = c.reply.get_future();
    post(std::move(c));
    return f;
}

void RtpRx::run() noexcept {
    win::setCurrentThreadName(L"rtp-rx");
    try {
        loop();
    } catch (const std::exception& e) {
        spdlog::critical("rtp-rx stopped: {}", e.what());
        failed_ = true;
    } catch (...) {
        spdlog::critical("rtp-rx stopped: unknown exception");
        failed_ = true;
    }
    if (failed_) {
        std::deque<Command> abandoned;
        std::lock_guard lock(mutex_);
        accepting_ = false;
        abandoned.swap(commands_);
    }
}

void RtpRx::loop() {
    while (!stopRequested_.load()) {
        runCommands();

        WSAPOLLFD fds[2] = {{rtp_.get(), POLLRDNORM, 0}, {rtcp_.get(), POLLRDNORM, 0}};
        const int ready = ::WSAPoll(fds, 2, kPollTimeoutMs);
        if (ready == SOCKET_ERROR) {
            throw std::runtime_error(lanrd::toUtf8(net::lastSocketError(L"WSAPoll")));
        }
        if (ready > 0) {
            if (fds[0].revents & (POLLRDNORM | POLLERR | POLLHUP)) {
                receiveRtp();
            }
            if (fds[1].revents & (POLLRDNORM | POLLERR | POLLHUP)) {
                drainRtcp();
            }
        }

        // Rate-limited warning (PLAN.md 6.1.4): at most one line every 10 s.
        const auto unsupported = depacketizer_.counters().unsupportedNal;
        const auto now = std::chrono::steady_clock::now();
        if (unsupported != unsupportedLogged_ && now - lastUnsupportedLog_ >= kWarnInterval) {
            spdlog::warn("rtp-rx: {} RTP payloads with unsupported NAL types so far", unsupported);
            unsupportedLogged_ = unsupported;
            lastUnsupportedLog_ = now;
        }
    }
}

void RtpRx::runCommands() {
    std::deque<Command> pending;
    {
        std::lock_guard lock(mutex_);
        pending.swap(commands_);
    }
    for (Command& c : pending) {
        execute(c);
    }
}

void RtpRx::execute(Command& command) {
    std::visit(Overloaded{
                   [this](ResetCommand& c) {
                       stats_.streaming = false;
                       sink_.stopStreaming();
                       stats_.drainedOnReset += drain(rtp_.get());
                       stats_.drainedOnReset += drain(rtcp_.get());
                       depacketizer_.reset();
                       stats_.lockedSsrc.reset();
                       if (lastSessionGen_ != c.sessionGen) {
                           sink_.resetSession(c.sessionGen);
                           lastSessionGen_ = c.sessionGen;
                       }
                       c.reply.set_value(sink_.nextFrameId());
                   },
                   [this](BeginCommand& c) {
                       stats_.epoch = c.epoch;
                       stats_.lockedSsrc.reset();
                       sink_.beginEpoch(c.epoch);
                       stats_.streaming = true;
                       c.reply.set_value();
                   },
                   [this](StatsCommand& c) {
                       Stats s = stats_;
                       s.depacketizer = depacketizer_.counters();
                       c.reply.set_value(s);
                   },
               },
               command);
}

std::uint64_t RtpRx::drain(SOCKET s) {
    std::uint64_t n = 0;
    for (;;) {
        const int got = ::recv(s, reinterpret_cast<char*>(datagram_.data()),
                               static_cast<int>(datagram_.size()), 0);
        if (got == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            if (err == WSAEWOULDBLOCK) {
                return n;
            }
            if (err != WSAEMSGSIZE && err != WSAECONNRESET) {
                ++stats_.receiveErrors;
                return n;
            }
        }
        ++n;
    }
}

void RtpRx::receiveRtp() {
    for (int i = 0; i < kMaxDatagramsPerIteration; ++i) {
        sockaddr_in from{};
        int fromLen = sizeof(from);
        const int got = ::recvfrom(rtp_.get(), reinterpret_cast<char*>(datagram_.data()),
                                   static_cast<int>(datagram_.size()), 0,
                                   reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (got == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            if (err != WSAEWOULDBLOCK) {
                ++stats_.receiveErrors;
            }
            return;
        }
        if (!fromLoopback(from)) {
            ++stats_.wrongSource;
            continue;
        }
        ++stats_.datagrams;
        if (!stats_.streaming) {
            ++stats_.notStreaming;  // Stale RTP from before BeginEpoch.
            continue;
        }
        const std::span<const std::uint8_t> d(datagram_.data(), static_cast<std::size_t>(got));
        if (d.size() >= kRtpHeaderSize) {
            const std::uint32_t ssrc = (std::uint32_t{d[8]} << 24) | (std::uint32_t{d[9]} << 16) |
                                       (std::uint32_t{d[10]} << 8) | std::uint32_t{d[11]};
            if (!stats_.lockedSsrc) {
                stats_.lockedSsrc = ssrc;
            } else if (*stats_.lockedSsrc != ssrc) {
                ++stats_.ssrcMismatch;
                continue;
            }
        }
        depacketizer_.feed(d);
    }
}

void RtpRx::drainRtcp() {
    for (int i = 0; i < kMaxDatagramsPerIteration; ++i) {
        sockaddr_in from{};
        int fromLen = sizeof(from);
        const int got = ::recvfrom(rtcp_.get(), reinterpret_cast<char*>(datagram_.data()),
                                   static_cast<int>(datagram_.size()), 0,
                                   reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (got == SOCKET_ERROR) {
            if (::WSAGetLastError() != WSAEWOULDBLOCK) {
                ++stats_.receiveErrors;
            }
            return;
        }
        if (fromLoopback(from)) {
            ++stats_.rtcpDatagrams;
        } else {
            ++stats_.wrongSource;
        }
    }
}

}  // namespace lanrd::host
