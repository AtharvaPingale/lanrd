#pragma once

// What StreamController needs from the active session's connection. Connection implements it;
// the StreamController tests use a fake.

#include <string_view>

#include "lanrd/wire.h"

namespace lanrd::host {

enum class CloseReason {
    None,
    PeerClosed,        // The client closed the socket (or a socket error).
    HandshakeTimeout,  // HANDSHAKE_TIMEOUT passed before AUTH.
    KeepaliveTimeout,  // SESSION_TIMEOUT without a control message after auth.
    ProtocolError,     // Bad frame length, malformed or unexpected message.
    DecryptFailed,     // A sealed frame didn't authenticate.
    VersionMismatch,   // ERROR VERSION_MISMATCH was sent.
    RateLimited,       // The IP is banned after repeated auth failures.
    AuthFailed,        // Wrong client_proof (recorded with the rate limiter).
    Stop,              // The client sent STOP.
    QueueOverflow,     // The writer queue reached its limit.
    WriteFailed,
    Replaced,    // A newer pending connection from the same IP, or session replacement.
    HostClosed,  // Session end decided by the host (START_TIMEOUT, shutdown, ...).
};

std::string_view closeReasonName(CloseReason reason);

class SessionLink {
public:
    virtual ~SessionLink() = default;
    // Queues a control message; false if the connection is closing.
    virtual bool send(wire::ControlMessage message) = 0;
    virtual void close(CloseReason reason) = 0;
    // An epoch is streaming (the connection's STREAMING state).
    virtual void markStreaming() = 0;
};

}  // namespace lanrd::host
