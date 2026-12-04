#include "connection.h"

#include <exception>

#include <spdlog/spdlog.h>

#include "host_clock.h"
#include "net.h"
#include "win_util.h"

namespace lanrd::host {
namespace {

template <class... Ts>
struct Overloaded : Ts... {
    using Ts::operator()...;
};

}  // namespace

std::string_view closeReasonName(CloseReason reason) {
    switch (reason) {
        case CloseReason::None:
            return "none";
        case CloseReason::PeerClosed:
            return "peer closed";
        case CloseReason::HandshakeTimeout:
            return "handshake timeout";
        case CloseReason::KeepaliveTimeout:
            return "keepalive timeout";
        case CloseReason::ProtocolError:
            return "protocol error";
        case CloseReason::DecryptFailed:
            return "decrypt failed";
        case CloseReason::VersionMismatch:
            return "version mismatch";
        case CloseReason::RateLimited:
            return "rate limited";
        case CloseReason::AuthFailed:
            return "auth failed";
        case CloseReason::Stop:
            return "stop";
        case CloseReason::QueueOverflow:
            return "queue overflow";
        case CloseReason::WriteFailed:
            return "write failed";
        case CloseReason::Replaced:
            return "replaced";
        case CloseReason::HostClosed:
            return "host closed";
    }
    return "?";
}

std::shared_ptr<Connection> Connection::create(std::unique_ptr<Transport> transport,
                                               DeviceDirectory& devices, std::uint32_t peerIp,
                                               std::uint32_t localIp, AuthRateLimiter& limiter,
                                               ConnectionOwner& owner, Options options) {
    return std::make_shared<Connection>(PassKey{}, std::move(transport), devices, peerIp, localIp,
                                        limiter, owner, options);
}

Connection::Connection(PassKey, std::unique_ptr<Transport> transport, DeviceDirectory& devices,
                       std::uint32_t peerIp, std::uint32_t localIp, AuthRateLimiter& limiter,
                       ConnectionOwner& owner, Options options)
    : transport_(std::move(transport)),
      devices_(devices),
      peerIp_(peerIp),
      localIp_(localIp),
      limiter_(limiter),
      owner_(owner),
      options_(options) {}

Connection::~Connection() {
    close(CloseReason::HostClosed);
    for (std::thread* t : {&reader_, &writer_}) {
        if (!t->joinable()) {
            continue;
        }
        if (t->get_id() == std::this_thread::get_id()) {
            t->detach();  // Never expected (see the header); joining itself would deadlock.
        } else {
            t->join();
        }
    }
}

void Connection::start() {
    writer_ = std::thread([this] { runWriter(); });
    reader_ = std::thread([this] { runReader(); });
}

bool Connection::enqueue(wire::ControlMessage message) {
    {
        std::lock_guard lock(mutex_);
        if (!accepting_) {
            return false;
        }
        if (queue_.size() < options_.queueLimit) {
            queue_.emplace_back(std::move(message));
            wake_.notify_one();
            return true;
        }
    }
    close(CloseReason::QueueOverflow);
    return false;
}

bool Connection::pushItem(QueueItem item) {
    std::lock_guard lock(mutex_);
    if (!accepting_) {
        return false;
    }
    queue_.push_back(std::move(item));
    wake_.notify_one();
    return true;
}

void Connection::close(CloseReason reason) {
    {
        std::lock_guard lock(mutex_);
        if (reason_ == CloseReason::None) {
            reason_ = reason;
        }
        accepting_ = false;
        writerStop_ = true;
    }
    wake_.notify_all();
    transport_->shutdown();
}

void Connection::markStreaming() {
    ConnectionState expected = ConnectionState::Authenticated;
    state_.compare_exchange_strong(expected, ConnectionState::Streaming);
}

CloseReason Connection::closeReason() const {
    std::lock_guard lock(mutex_);
    return reason_;
}

void Connection::stopWriter(bool flush) {
    {
        std::lock_guard lock(mutex_);
        accepting_ = false;
        if (flush) {
            writerDrain_ = true;
        } else {
            writerStop_ = true;
        }
    }
    wake_.notify_all();
}

// --- Reader ---

void Connection::runReader() noexcept {
    win::setCurrentThreadName(L"conn-reader");
    CloseReason result = CloseReason::HostClosed;
    try {
        result = readerLoop();
    } catch (const std::exception& e) {
        spdlog::error("connection reader stopped: {}", e.what());
    } catch (...) {
        spdlog::error("connection reader stopped: unknown exception");
    }
    CloseReason final;
    {
        std::lock_guard lock(mutex_);
        if (reason_ == CloseReason::None) {
            reason_ = result;
        }
        final = reason_;
    }
    // VERSION_MISMATCH must reach the client before the socket closes.
    stopWriter(final == CloseReason::VersionMismatch);
    if (writer_.joinable()) {
        writer_.join();
    }
    transport_->shutdown();
    state_ = ConnectionState::Closed;
    {
        // The owner may drop its reference here; AcceptServer still holds one until finished().
        const std::shared_ptr<Connection> self = shared_from_this();
        try {
            owner_.onClosed(self, final);
        } catch (...) {
            spdlog::error("connection: onClosed threw");
        }
    }
    finished_ = true;  // The last access to *this on this thread.
}

CloseReason Connection::readerLoop() {
    const std::shared_ptr<Connection> self = shared_from_this();
    const CloseReason r = handshake(self);
    if (r != CloseReason::None) {
        return r;
    }
    return sessionLoop(self);
}

Connection::Frame Connection::readFrame(bool sealed, Transport::Clock::time_point deadline) {
    Frame f;
    f.status = transport_->readExact(f.prefix, deadline);
    if (f.status != Transport::ReadStatus::Ok) {
        return f;
    }
    const std::uint32_t length = wire::readFrameLength(f.prefix);
    if (!wire::isValidFrameLength(length, sealed)) {
        f.status = Transport::ReadStatus::Closed;
        f.badLength = true;
        return f;
    }
    f.body.resize(length);
    f.status = transport_->readExact(f.body, deadline);
    return f;
}

CloseReason Connection::readFailure(const Frame& f, CloseReason onTimeout) {
    if (f.badLength) {
        return CloseReason::ProtocolError;
    }
    return f.status == Transport::ReadStatus::Timeout ? onTimeout : CloseReason::PeerClosed;
}

CloseReason Connection::handshake(const std::shared_ptr<Connection>& self) {
    const auto deadline = Transport::Clock::now() + options_.handshakeTimeout;

    // 1-2. HELLO (plaintext) -> version check, rate limiter, HELLO_ACK.
    const Frame helloFrame = readFrame(false, deadline);
    if (helloFrame.status != Transport::ReadStatus::Ok) {
        return readFailure(helloFrame, CloseReason::HandshakeTimeout);
    }
    const auto hello = wire::decodeControl(helloFrame.body);
    if (hello.status != wire::DecodeStatus::Ok ||
        !std::holds_alternative<wire::Hello>(hello.message)) {
        return CloseReason::ProtocolError;
    }
    const auto& h = std::get<wire::Hello>(hello.message);
    if (h.version != kProtocolVersion) {
        enqueue(wire::Error{static_cast<std::uint16_t>(wire::ErrorCode::VersionMismatch),
                            "this host speaks protocol version 2"});
        return CloseReason::VersionMismatch;
    }
    if (limiter_.isBanned(peerIp_, AuthRateLimiter::Clock::now())) {
        return CloseReason::RateLimited;
    }
    // Which phone is this? An unknown device id is an authentication failure like a wrong proof
    // (and counts against the limiter), so probing for ids gets nowhere.
    const auto known = devices_.secretFor(h.deviceId);
    if (!known) {
        limiter_.recordFailure(peerIp_, AuthRateLimiter::Clock::now());
        return CloseReason::AuthFailed;
    }
    crypto::Secret32 secret = *known;
    const struct Wipe {
        crypto::Secret32& s;
        ~Wipe() { ::SecureZeroMemory(s.data(), s.size()); }
    } wipe{secret};
    crypto::Nonce16 nh{};
    if (!crypto::randomBytes(nh)) {
        return CloseReason::HostClosed;
    }
    const auto core = crypto::helloAckCore(kProtocolVersion, nh);
    // T covers the HELLO bytes exactly as received.
    const auto transcript = crypto::transcriptHash(helloFrame.body, core);
    const auto proof = transcript ? crypto::hostProof(secret, *transcript) : std::nullopt;
    if (!proof) {
        return CloseReason::HostClosed;
    }
    wire::HelloAck ack;
    ack.version = kProtocolVersion;
    ack.nh = nh;
    ack.hostProof = *proof;
    enqueue(ack);
    state_ = ConnectionState::AwaitAuth;

    // 4. AUTH: verify client_proof in constant time.
    const Frame authFrame = readFrame(false, deadline);
    if (authFrame.status != Transport::ReadStatus::Ok) {
        return readFailure(authFrame, CloseReason::HandshakeTimeout);
    }
    const auto auth = wire::decodeControl(authFrame.body);
    if (auth.status != wire::DecodeStatus::Ok ||
        !std::holds_alternative<wire::Auth>(auth.message)) {
        return CloseReason::ProtocolError;
    }
    const auto expected = crypto::clientProof(secret, *transcript);
    if (!expected ||
        !crypto::constantTimeEqual(*expected, std::get<wire::Auth>(auth.message).clientProof)) {
        limiter_.recordFailure(peerIp_, AuthRateLimiter::Clock::now());
        return CloseReason::AuthFailed;
    }

    // 5. Keys; sealing is enabled before anything else is queued.
    const auto keys = crypto::deriveSessionKeys(secret, *transcript);
    if (!keys) {
        return CloseReason::HostClosed;
    }
    opener_ = crypto::AeadChannel::create(keys->ctrlC2H, Channel::CtrlC2H);
    if (!opener_ || !pushItem(EnableSealing{*keys})) {
        return CloseReason::HostClosed;
    }
    state_ = ConnectionState::Authenticated;
    AuthenticatedInfo info{h, *keys, peerIp_, localIp_};
    owner_.onAuthenticated(self, info);
    return CloseReason::None;
}

CloseReason Connection::sessionLoop(const std::shared_ptr<Connection>& self) {
    std::uint64_t counter = 0;  // K_ctrl_c2h: implicit, one per message (PLAN.md 5.3).
    std::vector<std::uint8_t> plain;
    for (;;) {
        // Keepalive: any control message within SESSION_TIMEOUT keeps the session alive.
        const Frame f = readFrame(true, Transport::Clock::now() + options_.sessionTimeout);
        if (f.status != Transport::ReadStatus::Ok) {
            return readFailure(f, CloseReason::KeepaliveTimeout);
        }
        plain.resize(f.body.size() - kGcmTag);
        if (!opener_->open(counter, f.prefix, f.body, plain)) {
            return CloseReason::DecryptFailed;
        }
        ++counter;
        const auto r = wire::decodeControl(plain);
        if (r.status == wire::DecodeStatus::UnknownType) {
            continue;  // Forward compatibility (PLAN.md 5.3).
        }
        if (r.status != wire::DecodeStatus::Ok) {
            return CloseReason::ProtocolError;
        }
        const CloseReason result =
            std::visit(Overloaded{
                           [&](const wire::Ping& ping) {
                               enqueue(wire::Pong{ping.pingId, ping.clientTsUs, hostClockUs()});
                               return CloseReason::None;
                           },
                           [&](const wire::Stop&) { return CloseReason::Stop; },
                           [&](const wire::Start&) { return CloseReason::None; },
                           [&](const wire::RestartEncoder&) { return CloseReason::None; },
                           [&](const wire::ClientStats&) { return CloseReason::None; },
                           [&](const wire::MouseButton&) { return CloseReason::None; },
                           [&](const wire::Key&) { return CloseReason::None; },
                           [&](const wire::Text&) { return CloseReason::None; },
                           [&](const wire::ReleaseAll&) { return CloseReason::None; },
                           // Host-to-client and handshake messages have no business here.
                           [&](const auto&) { return CloseReason::ProtocolError; },
                       },
                       r.message);
        if (result != CloseReason::None) {
            return result;
        }
        if (!std::holds_alternative<wire::Ping>(r.message)) {
            owner_.onControl(self, r.message);
        }
    }
}

// --- Writer ---

void Connection::runWriter() noexcept {
    win::setCurrentThreadName(L"conn-writer");
    try {
        std::optional<crypto::AeadChannel> sealer;
        std::uint64_t counter = 0;  // K_ctrl_h2c: owned by this thread (PLAN.md 5.2).
        std::vector<std::uint8_t> body;
        std::vector<std::uint8_t> frame;
        for (;;) {
            QueueItem item;
            {
                std::unique_lock lock(mutex_);
                wake_.wait(lock, [&] { return writerStop_ || writerDrain_ || !queue_.empty(); });
                if (writerStop_ || queue_.empty()) {
                    return;
                }
                item = std::move(queue_.front());
                queue_.pop_front();
            }
            if (auto* enable = std::get_if<EnableSealing>(&item)) {
                sealer = crypto::AeadChannel::create(enable->keys.ctrlH2C, Channel::CtrlH2C);
                ::SecureZeroMemory(&enable->keys, sizeof(enable->keys));
                if (!sealer) {
                    close(CloseReason::WriteFailed);
                    return;
                }
                continue;
            }
            if (!wire::encodeControl(std::get<wire::ControlMessage>(item), body)) {
                spdlog::warn("connection: a control message could not be encoded; dropped");
                continue;
            }
            const std::size_t payload = body.size() + (sealer ? kGcmTag : 0);
            frame.resize(kControlLengthPrefix + payload);
            const auto prefix = std::span(frame).first<kControlLengthPrefix>();
            wire::writeFrameLength(prefix, static_cast<std::uint32_t>(payload));
            if (sealer) {
                if (!sealer->seal(counter++, prefix, body,
                                  std::span(frame).subspan(kControlLengthPrefix))) {
                    close(CloseReason::WriteFailed);
                    return;
                }
            } else {
                std::copy(body.begin(), body.end(), frame.begin() + kControlLengthPrefix);
            }
            if (!transport_->writeAll(frame)) {
                close(CloseReason::WriteFailed);
                return;
            }
        }
    } catch (const std::exception& e) {
        spdlog::error("connection writer stopped: {}", e.what());
        close(CloseReason::WriteFailed);
    } catch (...) {
        spdlog::error("connection writer stopped: unknown exception");
        close(CloseReason::WriteFailed);
    }
}

}  // namespace lanrd::host
