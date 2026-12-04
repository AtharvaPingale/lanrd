#include "input_rx.h"

#include <exception>
#include <stdexcept>

#include <spdlog/spdlog.h>

#include "net.h"
#include "utf.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

constexpr int kPollMs = 50;  // Also how quickly stop() takes effect.
constexpr std::size_t kMaxDatagram = 2048;

}  // namespace

// One writer (the input-rx thread), read from any thread.
struct InputRx::Counters {
    std::atomic<std::uint64_t> datagrams{0}, noSession{0}, wrongSource{0}, malformed{0},
        replayed{0}, authFailed{0}, inputs{0}, staleMouse{0}, nacks{0}, rtxPackets{0}, rtxBytes{0},
        rtxRingMiss{0}, rtxEmptySlot{0}, rtxCapped{0}, rtxOverBudget{0}, simDropped{0},
        sendErrors{0}, connResets{0}, receiveErrors{0};
};

namespace {

void bump(std::atomic<std::uint64_t>& c, std::uint64_t n = 1) {
    c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);
}

}  // namespace

InputRx::InputRx(SOCKET socket, const ActiveSessionSlot& sessions, RetransmitRing& ring,
                 InputSink& sink, Options options)
    : socket_(socket),
      sessions_(sessions),
      ring_(ring),
      sink_(sink),
      options_(options),
      counters_(std::make_unique<Counters>()),
      budget_(options.bitrateKbps),
      simLoss_(options.simLossPct, "input-rx retransmissions"),
      datagram_(kMaxDatagram),
      plain_(kMaxDatagram) {}

InputRx::~InputRx() {
    stop();
}

void InputRx::start() {
    stop_ = false;
    thread_ = std::thread([this] { run(); });
}

void InputRx::stop() {
    stop_ = true;
    if (thread_.joinable()) {
        thread_.join();
    }
}

InputRx::Stats InputRx::stats() const {
    constexpr auto r = std::memory_order_relaxed;
    const Counters& c = *counters_;
    Stats s;
    s.datagrams = c.datagrams.load(r);
    s.noSession = c.noSession.load(r);
    s.wrongSource = c.wrongSource.load(r);
    s.malformed = c.malformed.load(r);
    s.replayed = c.replayed.load(r);
    s.authFailed = c.authFailed.load(r);
    s.inputs = c.inputs.load(r);
    s.staleMouse = c.staleMouse.load(r);
    s.nacks = c.nacks.load(r);
    s.rtxPackets = c.rtxPackets.load(r);
    s.rtxBytes = c.rtxBytes.load(r);
    s.rtxRingMiss = c.rtxRingMiss.load(r);
    s.rtxEmptySlot = c.rtxEmptySlot.load(r);
    s.rtxCapped = c.rtxCapped.load(r);
    s.rtxOverBudget = c.rtxOverBudget.load(r);
    s.simDropped = c.simDropped.load(r);
    s.sendErrors = c.sendErrors.load(r);
    s.connResets = c.connResets.load(r);
    s.receiveErrors = c.receiveErrors.load(r);
    return s;
}

void InputRx::run() noexcept {
    win::setCurrentThreadName(L"input-rx");
    try {
        while (!stop_.load()) {
            WSAPOLLFD fd{socket_, POLLRDNORM, 0};
            const int ready = ::WSAPoll(&fd, 1, kPollMs);
            if (ready == SOCKET_ERROR) {
                throw std::runtime_error(toUtf8(net::lastSocketError(L"WSAPoll")));
            }
            if (ready > 0) {
                receiveOne();  // Poll again right away if more is waiting.
            }
        }
    } catch (const std::exception& e) {
        spdlog::critical("input-rx stopped: {}", e.what());
        failed_ = true;
    } catch (...) {
        spdlog::critical("input-rx stopped: unknown exception");
        failed_ = true;
    }
}

void InputRx::receiveOne() {
    sockaddr_in from{};
    int fromLen = sizeof(from);
    const int got = ::recvfrom(socket_, reinterpret_cast<char*>(datagram_.data()),
                               static_cast<int>(datagram_.size()), 0,
                               reinterpret_cast<sockaddr*>(&from), &fromLen);
    if (got == SOCKET_ERROR) {
        const int err = ::WSAGetLastError();
        if (err == WSAECONNRESET || err == WSAENETRESET) {
            bump(counters_->connResets);  // An ICMP from the phone; never a session error.
        } else if (err == WSAEMSGSIZE) {
            bump(counters_->malformed);
        } else if (err != WSAEWOULDBLOCK) {
            bump(counters_->receiveErrors);
        }
        return;
    }
    bump(counters_->datagrams);
    handle(std::span(datagram_.data(), static_cast<std::size_t>(got)),
           ::ntohl(from.sin_addr.s_addr));
}

bool InputRx::switchSession(const SessionPtr& session) {
    // A new session_gen: fresh replay windows, MOUSE_ABS order and keys (PLAN.md 6.1.5).
    session_ = session;
    sessionGen_ = session->sessionGen;
    inputWindow_.reset();
    nackWindow_.reset();
    lastMouseSeq_.reset();
    inputOpener_ = crypto::AeadChannel::create(session->keys.input, Channel::Input);
    nackOpener_ = crypto::AeadChannel::create(session->keys.nack, Channel::Nack);
    return inputOpener_ && nackOpener_;
}

void InputRx::handle(std::span<const std::uint8_t> datagram, std::uint32_t fromIp) {
    const SessionPtr session = sessions_.load();
    if (!session) {
        bump(counters_->noSession);
        return;
    }
    if (fromIp != session->clientIp) {
        bump(counters_->wrongSource);
        return;
    }
    if ((!sessionGen_ || *sessionGen_ != session->sessionGen) && !switchSession(session)) {
        sessionGen_.reset();
        return;
    }
    const auto parsed = wire::parseClientUdpDatagram(datagram);
    if (!parsed) {
        bump(counters_->malformed);
        return;
    }
    const bool isInput = parsed->header.kind == wire::ClientKind::Input;
    const std::span<std::uint8_t> plain(plain_.data(), parsed->sealed.size() - kGcmTag);
    const OpenResult r =
        openWithReplay(isInput ? inputWindow_ : nackWindow_, isInput ? *inputOpener_ : *nackOpener_,
                       parsed->header.seq, parsed->aad, parsed->sealed, plain);
    if (r == OpenResult::Replayed) {
        bump(counters_->replayed);
        return;
    }
    if (r == OpenResult::AuthFailed) {
        bump(counters_->authFailed);
        return;
    }
    if (isInput) {
        onInput(*parsed, plain);
    } else {
        onNack(plain);
    }
}

void InputRx::onInput(const wire::ParsedClientUdp& p, std::span<const std::uint8_t> plain) {
    const auto decoded = wire::decodeInput(plain);
    if (decoded.status != wire::DecodeStatus::Ok) {
        bump(counters_->malformed);
        return;
    }
    if (std::holds_alternative<wire::MouseAbs>(decoded.event)) {
        // Apply MOUSE_ABS only if newer than the last applied one: reordered moves are stale.
        if (lastMouseSeq_ && p.header.seq <= *lastMouseSeq_) {
            bump(counters_->staleMouse);
            return;
        }
        lastMouseSeq_ = p.header.seq;
    }
    bump(counters_->inputs);
    sink_.onInput(decoded.event);
}

void InputRx::onNack(std::span<const std::uint8_t> plain) {
    const auto nack = wire::decodeNack(plain);
    if (!nack) {
        bump(counters_->malformed);
        return;
    }
    bump(counters_->nacks);
    const RtxResult r =
        ring_.collect(session_->sessionGen, nack->epoch, nack->frameId, nack->activeRanges(),
                      budget_, RtxBudget::Clock::now(), scratch_);
    if (r.status == RtxStatus::RingMiss) {
        bump(counters_->rtxRingMiss);
        return;
    }
    if (r.status == RtxStatus::EmptySlot) {
        bump(counters_->rtxEmptySlot);
        return;
    }
    bump(counters_->rtxCapped, r.capped);
    bump(counters_->rtxOverBudget, r.overBudget);
    // The slot lock is released: send the copies unchanged (same seq) to the video port.
    const sockaddr_in to = net::makeAddress(session_->clientIp, session_->videoPort);
    for (std::size_t i = 0; i < scratch_.size(); ++i) {
        const auto d = scratch_.datagram(i);
        if (simLoss_.drop()) {
            bump(counters_->simDropped);
        } else if (net::sendFrom(socket_, session_->localIp, to, d) != 0) {
            bump(counters_->sendErrors);
        } else {
            bump(counters_->rtxPackets);
            bump(counters_->rtxBytes, d.size());
        }
    }
}

}  // namespace lanrd::host
