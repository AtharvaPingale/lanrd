#pragma once

// One control connection (PLAN.md 5.2, 5.3, 6.1.6): a reader thread running the state machine
// AWAIT_HELLO -> AWAIT_AUTH -> AUTHENTICATED -> STREAMING -> CLOSED, and a writer thread that
// owns the K_ctrl_h2c counter. enqueue() is the only way to send to the client.
//
// The owner (SessionManager, or a test) is told about authentication, about control messages
// it handles, and, exactly once, about the close. All three callbacks run on the reader thread.
// A Connection must not be destroyed on its own reader or writer thread; AcceptServer keeps
// a reference until finished() and destroys it on the accept thread.

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <optional>
#include <string_view>
#include <thread>
#include <variant>
#include <vector>

#include "lanrd/constants.h"
#include "lanrd/crypto.h"
#include "lanrd/wire.h"

#include "device_directory.h"
#include "rate_limiter.h"
#include "session_link.h"
#include "transport.h"

namespace lanrd::host {

enum class ConnectionState {
    AwaitHello,
    AwaitAuth,
    Authenticated,
    Streaming,
    Closed,
};

class Connection;

struct AuthenticatedInfo {
    wire::Hello hello;
    crypto::SessionKeys keys;
    std::uint32_t peerIp = 0;
    std::uint32_t localIp = 0;
};

class ConnectionOwner {
public:
    virtual ~ConnectionOwner() = default;
    virtual void onAuthenticated(const std::shared_ptr<Connection>& connection,
                                 const AuthenticatedInfo& info) = 0;
    // START, RESTART_ENCODER, CLIENT_STATS, MOUSE_BUTTON, KEY, TEXT and RELEASE_ALL. PING is
    // answered by the connection itself, STOP closes it, unknown types are ignored.
    virtual void onControl(const std::shared_ptr<Connection>& connection,
                           const wire::ControlMessage& message) = 0;
    virtual void onClosed(const std::shared_ptr<Connection>& connection, CloseReason reason) = 0;
};

class Connection : public SessionLink, public std::enable_shared_from_this<Connection> {
    struct PassKey {
        explicit PassKey() = default;
    };

public:
    struct Options {
        std::chrono::milliseconds handshakeTimeout = kHandshakeTimeout;
        std::chrono::milliseconds sessionTimeout = kSessionTimeout;
        std::size_t queueLimit = 256;
    };

    // The connection keeps a reference to `devices`, `limiter` and `owner`; all must outlive it.
    static std::shared_ptr<Connection> create(std::unique_ptr<Transport> transport,
                                              DeviceDirectory& devices, std::uint32_t peerIp,
                                              std::uint32_t localIp, AuthRateLimiter& limiter,
                                              ConnectionOwner& owner, Options options);
    // Use create(). Public only so create() can use std::make_shared.
    Connection(PassKey, std::unique_ptr<Transport> transport, DeviceDirectory& devices,
               std::uint32_t peerIp, std::uint32_t localIp, AuthRateLimiter& limiter,
               ConnectionOwner& owner, Options options);
    ~Connection() override;
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    // Starts the reader and writer threads.
    void start();

    // Queues a message (sealed once authenticated). False if the connection is closing; on
    // queue overflow it closes the connection (QueueOverflow) and returns false.
    bool enqueue(wire::ControlMessage message);

    // Closes immediately (pending messages are dropped). The first reason wins.
    void close(CloseReason reason) override;

    // SessionLink
    bool send(wire::ControlMessage message) override { return enqueue(std::move(message)); }
    void markStreaming() override;

    ConnectionState state() const { return state_.load(); }
    CloseReason closeReason() const;
    std::uint32_t peerIp() const { return peerIp_; }
    std::uint32_t localIp() const { return localIp_; }
    // True once both threads have ended and onClosed has returned.
    bool finished() const { return finished_.load(); }

private:
    struct EnableSealing {
        crypto::SessionKeys keys;
    };
    using QueueItem = std::variant<wire::ControlMessage, EnableSealing>;

    struct Frame {
        Transport::ReadStatus status = Transport::ReadStatus::Closed;
        std::array<std::uint8_t, kControlLengthPrefix> prefix{};
        std::vector<std::uint8_t> body;
        bool badLength = false;
    };

    void runReader() noexcept;
    CloseReason readerLoop();
    CloseReason handshake(const std::shared_ptr<Connection>& self);
    CloseReason sessionLoop(const std::shared_ptr<Connection>& self);
    Frame readFrame(bool sealed, Transport::Clock::time_point deadline);
    static CloseReason readFailure(const Frame& f, CloseReason onTimeout);

    void runWriter() noexcept;
    bool pushItem(QueueItem item);
    // Stops the writer: after sending what is queued if `flush`, otherwise right away.
    void stopWriter(bool flush);

    std::unique_ptr<Transport> transport_;
    DeviceDirectory& devices_;
    const std::uint32_t peerIp_;
    const std::uint32_t localIp_;
    AuthRateLimiter& limiter_;
    ConnectionOwner& owner_;
    const Options options_;

    std::atomic<ConnectionState> state_{ConnectionState::AwaitHello};
    std::atomic<bool> finished_{false};

    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<QueueItem> queue_;             // Guarded by mutex_.
    bool writerStop_ = false;                 // Guarded by mutex_: exit now.
    bool writerDrain_ = false;                // Guarded by mutex_: exit once the queue is empty.
    bool accepting_ = true;                   // Guarded by mutex_: enqueue() allowed.
    CloseReason reason_ = CloseReason::None;  // Guarded by mutex_.

    // Reader thread only: K_ctrl_c2h, set when the handshake succeeds.
    std::optional<crypto::AeadChannel> opener_;

    std::thread reader_;
    std::thread writer_;
};

}  // namespace lanrd::host
