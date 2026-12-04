#include "session.h"

#include <algorithm>
#include <cstdio>

#include "lanrd/constants.h"

#include "host_clock.h"

namespace lanrd::testclient {
namespace {

constexpr std::uint64_t kSecondUs = 1'000'000;
constexpr int kVideoReceiveBuffer = 8 * 1024 * 1024;

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

std::uint64_t us(std::chrono::milliseconds ms) {
    return static_cast<std::uint64_t>(ms.count()) * 1000;
}

}  // namespace

Session::Session(std::string name, const Credentials& uri, const Options& options,
                 DropSimulator& drops)
    : name_(std::move(name)),
      uri_(uri),
      options_(options),
      drops_(drops),
      assembler_(*this, AssemblerTiming{}),
      datagram_(2048),
      plain_(2048) {}

void Session::close(std::string reason) {
    if (!closed_) {
        closed_ = true;
        closeReason_ = std::move(reason);
        std::printf("[%s] session closed: %s\n", name_.c_str(), closeReason_.c_str());
    }
}

bool Session::open(std::string& error) {
    // UDP first: HELLO carries its port. Loopback hosts get a loopback socket (no firewall
    // prompt); otherwise any interface.
    const std::uint32_t bindIp = net::isLoopbackIpv4(uri_.hostIp) ? net::kLoopback : 0;
    std::wstring werror;
    net::InputSocket video = net::openInputSocket(bindIp, 0, werror);  // Resets disabled.
    if (!video.socket) {
        error = "UDP socket failed";
        return false;
    }
    udp_ = std::move(video.socket);
    ::setsockopt(udp_.get(), SOL_SOCKET, SO_RCVBUF,
                 reinterpret_cast<const char*>(&kVideoReceiveBuffer), sizeof(kVideoReceiveBuffer));
    u_long nonBlocking = 1;
    ::ioctlsocket(udp_.get(), FIONBIO, &nonBlocking);

    tcp_.reset(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    const sockaddr_in host = net::makeAddress(uri_.hostIp, uri_.port);
    if (::connect(tcp_.get(), reinterpret_cast<const sockaddr*>(&host), sizeof(host)) != 0) {
        error = "TCP connect to " + pairing::formatIpv4(uri_.hostIp) + ":" +
                std::to_string(uri_.port) + " failed (" + std::to_string(::WSAGetLastError()) + ")";
        return false;
    }
    const BOOL noDelay = TRUE;
    ::setsockopt(tcp_.get(), IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay),
                 sizeof(noDelay));
    ::ioctlsocket(tcp_.get(), FIONBIO, &nonBlocking);
    if (!handshake(error)) {
        return false;
    }
    const std::uint64_t now = host::hostClockUs();
    lastControlUs_ = now;
    nextPingUs_ = now;
    nextStatsUs_ = now + kSecondUs;
    return true;
}

// --- Control channel ---

bool Session::pumpTcp() {
    std::uint8_t buf[4096];
    for (;;) {
        const int got = ::recv(tcp_.get(), reinterpret_cast<char*>(buf), sizeof(buf), 0);
        if (got > 0) {
            rx_.insert(rx_.end(), buf, buf + got);
            continue;
        }
        if (got == 0) {
            return false;  // Closed by the host.
        }
        return ::WSAGetLastError() == WSAEWOULDBLOCK;
    }
}

std::optional<std::vector<std::uint8_t>> Session::takeFrame(std::array<std::uint8_t, 4>& prefix,
                                                            bool& bad) {
    bad = false;
    if (rx_.size() < kControlLengthPrefix) {
        return std::nullopt;
    }
    std::copy_n(rx_.begin(), kControlLengthPrefix, prefix.begin());
    const std::uint32_t len = wire::readFrameLength(prefix);
    if (!wire::isValidFrameLength(len, ctrlOpener_.has_value())) {
        bad = true;
        return std::nullopt;
    }
    if (rx_.size() < kControlLengthPrefix + len) {
        return std::nullopt;
    }
    std::vector<std::uint8_t> body(rx_.begin() + kControlLengthPrefix,
                                   rx_.begin() + kControlLengthPrefix + len);
    rx_.erase(rx_.begin(), rx_.begin() + kControlLengthPrefix + len);
    return body;
}

std::optional<std::vector<std::uint8_t>> Session::waitFrame(std::uint64_t deadlineUs,
                                                            std::array<std::uint8_t, 4>& prefix) {
    for (;;) {
        bool bad = false;
        if (auto body = takeFrame(prefix, bad)) {
            return body;
        }
        if (bad) {
            return std::nullopt;
        }
        const std::uint64_t now = host::hostClockUs();
        if (now >= deadlineUs) {
            return std::nullopt;
        }
        WSAPOLLFD fd{tcp_.get(), POLLRDNORM, 0};
        ::WSAPoll(&fd, 1,
                  static_cast<INT>(std::min<std::uint64_t>((deadlineUs - now) / 1000 + 1, 100)));
        if (!pumpTcp()) {
            return std::nullopt;
        }
    }
}

bool Session::sendMessage(const wire::ControlMessage& m) {
    std::vector<std::uint8_t> body;
    if (!wire::encodeControl(m, body)) {
        return false;
    }
    const std::size_t payload = body.size() + (ctrlSealer_ ? kGcmTag : 0);
    std::vector<std::uint8_t> frame(kControlLengthPrefix + payload);
    const auto prefix = std::span(frame).first<kControlLengthPrefix>();
    wire::writeFrameLength(prefix, static_cast<std::uint32_t>(payload));
    if (ctrlSealer_) {
        ctrlSealer_->seal(ctrlSendCounter_++, prefix, body,
                          std::span(frame).subspan(kControlLengthPrefix));
    } else {
        std::copy(body.begin(), body.end(), frame.begin() + kControlLengthPrefix);
    }
    std::size_t done = 0;
    while (done < frame.size()) {
        const int sent = ::send(tcp_.get(), reinterpret_cast<const char*>(frame.data() + done),
                                static_cast<int>(frame.size() - done), 0);
        if (sent == SOCKET_ERROR) {
            if (::WSAGetLastError() != WSAEWOULDBLOCK) {
                close("send failed");
                return false;
            }
            WSAPOLLFD fd{tcp_.get(), POLLWRNORM, 0};
            ::WSAPoll(&fd, 1, 100);
            continue;
        }
        done += static_cast<std::size_t>(sent);
    }
    return true;
}

bool Session::handshake(std::string& error) {
    wire::Hello hello;
    hello.deviceId = uri_.deviceId;
    crypto::randomBytes(hello.nc);
    sockaddr_in local{};
    int len = sizeof(local);
    ::getsockname(udp_.get(), reinterpret_cast<sockaddr*>(&local), &len);
    hello.videoPort = ::ntohs(local.sin_port);
    hello.clientScreenW = 1920;
    hello.clientScreenH = 1080;
    hello.deviceName = "lanrd-test-client " + name_;
    std::vector<std::uint8_t> helloBody;
    wire::encodeControl(hello, helloBody);
    if (!sendMessage(hello)) {
        error = "could not send HELLO";
        return false;
    }
    const std::uint64_t deadline = host::hostClockUs() + us(kHandshakeTimeout);
    std::array<std::uint8_t, 4> prefix{};
    auto body = waitFrame(deadline, prefix);
    if (!body) {
        error = "no HELLO_ACK (closed or timed out)";
        return false;
    }
    const auto ack = wire::decodeControl(*body);
    if (ack.status == wire::DecodeStatus::Ok && std::holds_alternative<wire::Error>(ack.message)) {
        const auto& e = std::get<wire::Error>(ack.message);
        error = "host answered ERROR " + std::to_string(e.code) + ": " + e.message;
        return false;
    }
    if (ack.status != wire::DecodeStatus::Ok ||
        !std::holds_alternative<wire::HelloAck>(ack.message)) {
        error = "expected HELLO_ACK";
        return false;
    }
    const auto& a = std::get<wire::HelloAck>(ack.message);
    const auto core = crypto::helloAckCore(a.version, a.nh);
    const auto transcript = crypto::transcriptHash(helloBody, core);
    const auto expected = crypto::hostProof(uri_.secret, *transcript);
    if (!expected || !crypto::constantTimeEqual(*expected, a.hostProof)) {
        error = "host not recognized: re-pair (host_proof mismatch)";
        return false;
    }
    wire::Auth auth;
    auth.clientProof = *crypto::clientProof(uri_.secret, *transcript);
    if (!sendMessage(auth)) {
        error = "could not send AUTH";
        return false;
    }
    keys_ = crypto::deriveSessionKeys(uri_.secret, *transcript);
    ctrlSealer_ = crypto::AeadChannel::create(keys_->ctrlC2H, Channel::CtrlC2H);
    ctrlOpener_ = crypto::AeadChannel::create(keys_->ctrlH2C, Channel::CtrlH2C);
    videoOpener_ = crypto::AeadChannel::create(keys_->video, Channel::Video);
    nackSealer_ = crypto::AeadChannel::create(keys_->nack, Channel::Nack);
    inputSealer_ = crypto::AeadChannel::create(keys_->input, Channel::Input);
    std::printf("[%s] authenticated with host %s (id %s)\n", name_.c_str(),
                pairing::formatIpv4(uri_.hostIp).c_str(), pairing::hostIdHex(uri_.hostId).c_str());
    return true;
}

void Session::readControl(std::uint64_t nowUs) {
    if (!pumpTcp()) {
        close("the host closed the control connection");
    }
    for (;;) {
        std::array<std::uint8_t, 4> prefix{};
        bool bad = false;
        auto body = takeFrame(prefix, bad);
        if (bad) {
            close("bad control frame length");
            return;
        }
        if (!body) {
            return;
        }
        std::vector<std::uint8_t> plain(body->size() - kGcmTag);
        if (!ctrlOpener_->open(ctrlRecvCounter_, prefix, *body, plain)) {
            ++counters_.aeadFailures;
            close("a control frame failed to authenticate");
            return;
        }
        ++ctrlRecvCounter_;
        lastControlUs_ = nowUs;
        const auto r = wire::decodeControl(plain);
        if (r.status == wire::DecodeStatus::Ok) {
            handleControl(r.message, nowUs);
        } else if (r.status == wire::DecodeStatus::Malformed) {
            close("malformed control message");
            return;
        }
    }
}

void Session::handleControl(const wire::ControlMessage& m, std::uint64_t nowUs) {
    std::visit(
        Overloaded{
            [&](const wire::StreamConfig& sc) {
                std::printf("[%s] STREAM_CONFIG epoch %u, first frame %u, %ux%u@%u, %u kbps\n",
                            name_.c_str(), sc.epoch, sc.firstFrameId, sc.width, sc.height, sc.fps,
                            sc.bitrateKbps);
                if (!udpConnected_ && udp_) {
                    const sockaddr_in to = net::makeAddress(uri_.hostIp, sc.inputPort);
                    ::connect(udp_.get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to));
                    udpConnected_ = true;
                }
                assembler_.reset(sc.epoch, sc.firstFrameId);
                std::uint64_t minRtt = 0;
                if (!rtts_.empty()) {
                    minRtt = *std::min_element(rtts_.begin(), rtts_.end());
                }
                assembler_.setTiming(AssemblerTiming::forConditions(minRtt, sc.fps));
                configured_ = true;
                awaiting_ = false;
                epoch_ = sc.epoch;
                EpochRecord rec;
                rec.epoch = sc.epoch;
                rec.firstFrameId = sc.firstFrameId;
                rec.width = sc.width;
                rec.height = sc.height;
                rec.fps = sc.fps;
                epochs_.push_back(rec);
                sendMessage(wire::Start{sc.epoch});
            },
            [&](const wire::Pong& p) {
                if (nowUs >= p.clientTsUs) {
                    rtts_.push_back(nowUs - p.clientTsUs);
                    if (rtts_.size() > 10) {
                        rtts_.erase(rtts_.begin());
                    }
                    counters_.minRttUs = *std::min_element(rtts_.begin(), rtts_.end());
                }
            },
            [&](const wire::Error& e) {
                std::printf("[%s] host ERROR %u: %s\n", name_.c_str(), e.code, e.message.c_str());
                counters_.hostErrors.push_back(e.code);
            },
            [&](const auto&) {},
        },
        m);
}

// --- Video ---

void Session::readVideo(std::uint64_t nowUs) {
    if (!udp_) {
        return;
    }
    for (;;) {
        const int got = ::recv(udp_.get(), reinterpret_cast<char*>(datagram_.data()),
                               static_cast<int>(datagram_.size()), 0);
        if (got == SOCKET_ERROR) {
            const int err = ::WSAGetLastError();
            if (err == WSAECONNRESET || err == WSAENETRESET) {
                ++counters_.portUnreachable;
                continue;
            }
            return;  // WSAEWOULDBLOCK, or an error: try again next step.
        }
        ++counters_.datagrams;
        const std::span<const std::uint8_t> d(datagram_.data(), static_cast<std::size_t>(got));
        const auto parsed = wire::parseVideoDatagram(d);
        std::optional<std::pair<std::uint8_t, std::uint32_t>> frame;
        if (parsed) {
            frame = std::pair{parsed->header.epoch, parsed->header.frameId};
        }
        if (drops_.shouldDrop(frame, parsed ? parsed->header.seq : 0, nowUs)) {
            continue;  // Simulated loss, before any processing.
        }
        if (!parsed) {
            ++counters_.malformed;
            continue;
        }
        if (!configured_ || parsed->header.epoch != epoch_) {
            ++counters_.otherEpoch;
            continue;
        }
        const std::span<std::uint8_t> plain(plain_.data(), parsed->sealed.size() - kGcmTag);
        const OpenResult r = openWithReplay(videoWindow_, *videoOpener_, parsed->header.seq,
                                            parsed->aad, parsed->sealed, plain);
        if (r == OpenResult::Replayed) {
            ++counters_.replayed;
            continue;
        }
        if (r == OpenResult::AuthFailed) {
            ++counters_.aeadFailures;
            continue;
        }
        EpochRecord& rec = epochs_.back();
        if (wire::isNewer(rec.firstFrameId, parsed->header.frameId)) {
            ++rec.frameIdViolations;  // Older than the epoch's first frame.
        }
        assembler_.onPacket(parsed->header, plain, nowUs);
    }
}

EmitResult Session::tryQueueFrame(std::uint32_t frameId, bool keyframe,
                                  std::span<const std::uint8_t> annexB, std::uint64_t) {
    EpochRecord& rec = epochs_.back();
    if (!rec.firstEmittedChecked) {
        rec.firstEmittedChecked = true;
        rec.firstEmittedOk = frameId == rec.firstFrameId && keyframe;
    }
    if (out_ != nullptr) {
        out_->write(reinterpret_cast<const char*>(annexB.data()),
                    static_cast<std::streamsize>(annexB.size()));
        ++framesWritten_;
    }
    return EmitResult::Queued;
}

void Session::sendNack(const wire::Nack& nack) {
    if (options_.noNack || !udpConnected_ || !udp_) {
        return;
    }
    if (nack.rangeCount == 1 && nack.ranges[0] == wire::kWholeFrame) {
        wholeFrameNacked_.insert({nack.epoch, nack.frameId});
    }
    std::uint8_t plain[wire::kMaxNackPlaintext];
    const std::size_t n = wire::encodeNack(nack, plain);
    if (n == 0) {
        return;
    }
    std::vector<std::uint8_t> d(kClientUdpHeaderSize + n + kGcmTag);
    const auto header = std::span(d).first<kClientUdpHeaderSize>();
    const std::uint64_t seq = nackCounter_++;
    wire::writeClientUdpHeader(header, wire::ClientUdpHeader{wire::ClientKind::Nack, seq});
    nackSealer_->seal(seq, header, std::span(plain, n), std::span(d).subspan(kClientUdpHeaderSize));
    ::send(udp_.get(), reinterpret_cast<const char*>(d.data()), static_cast<int>(d.size()), 0);
    ++counters_.nacksSent;
}

void Session::onFrameLost(std::uint32_t, LossReason reason) {
    ++counters_.lostByReason[static_cast<int>(reason)];
}

void Session::onAwaitingEpoch(std::uint8_t epoch) {
    std::printf("[%s] awaiting a new epoch (lost the first frame of epoch %u)\n", name_.c_str(),
                epoch);
    awaiting_ = true;
    lastRestartUs_ = host::hostClockUs();
    sendMessage(wire::RestartEncoder{epoch});
    ++counters_.restartsSent;
}

// --- Loop ---

void Session::pollFds(std::vector<WSAPOLLFD>& fds) const {
    if (closed_) {
        return;
    }
    fds.push_back(WSAPOLLFD{tcp_.get(), POLLRDNORM, 0});
    if (udp_) {
        fds.push_back(WSAPOLLFD{udp_.get(), POLLRDNORM, 0});
    }
}

void Session::step(std::uint64_t nowUs) {
    if (closed_) {
        return;
    }
    readControl(nowUs);
    if (closed_) {
        return;
    }
    readVideo(nowUs);
    assembler_.tick(nowUs);

    if (nowUs - lastControlUs_ > us(kSessionTimeout)) {
        close("no control message for SESSION_TIMEOUT");
        return;
    }
    if (nowUs >= nextPingUs_) {
        nextPingUs_ = nowUs + us(kPingInterval);
        sendMessage(wire::Ping{pingId_++, nowUs});
    }
    if (nowUs >= nextStatsUs_) {
        nextStatsUs_ = nowUs + kSecondUs;
        const auto& s = assembler_.stats();
        wire::ClientStats cs;
        cs.framesRendered = static_cast<std::uint32_t>(s.framesEmitted);
        cs.framesUnrecovered = static_cast<std::uint32_t>(s.framesUnrecovered);
        cs.packetsLost = static_cast<std::uint32_t>(s.nacks.packetsRequested);
        cs.packetsRecovered = static_cast<std::uint32_t>(s.recovered);
        sendMessage(cs);
    }
    if (awaiting_ && nowUs - lastRestartUs_ >= us(kRestartResend)) {
        lastRestartUs_ = nowUs;
        sendMessage(wire::RestartEncoder{epoch_});
        ++counters_.restartsSent;
    }
}

void Session::sendRestart() {
    if (!closed_ && configured_) {
        std::printf("[%s] sending RESTART_ENCODER(%u)\n", name_.c_str(), epoch_);
        sendMessage(wire::RestartEncoder{epoch_});
        ++counters_.restartsSent;
    }
}

void Session::sendStop() {
    if (!closed_) {
        sendMessage(wire::Stop{});
    }
}

void Session::sendMouseAbs(std::uint16_t x, std::uint16_t y) {
    if (!udpConnected_ || !udp_) {
        return;
    }
    std::uint8_t plain[wire::kInputPlaintextSize];
    const std::size_t n = wire::encodeInput(wire::MouseAbs{x, y}, plain);
    std::vector<std::uint8_t> d(kClientUdpHeaderSize + n + kGcmTag);
    const auto header = std::span(d).first<kClientUdpHeaderSize>();
    const std::uint64_t seq = inputCounter_++;
    wire::writeClientUdpHeader(header, wire::ClientUdpHeader{wire::ClientKind::Input, seq});
    inputSealer_->seal(seq, header, std::span(plain, n),
                       std::span(d).subspan(kClientUdpHeaderSize));
    ::send(udp_.get(), reinterpret_cast<const char*>(d.data()), static_cast<int>(d.size()), 0);
}

void Session::sendReleaseAll() {
    if (!closed_) {
        sendMessage(wire::ReleaseAll{});
    }
}

void Session::closeUdp() {
    std::printf("[%s] closing the UDP socket without STOP\n", name_.c_str());
    udp_.reset();
    udpConnected_ = false;
}

}  // namespace lanrd::testclient
