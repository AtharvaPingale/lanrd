#pragma once

// A byte stream for one control connection (PLAN.md 6.1.6). TcpTransport wraps an accepted
// socket; the tests use an in-memory pair. Reads happen on the connection's reader thread and
// writes on its writer thread; shutdown() may come from any thread.

#include <winsock2.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <span>

#include "net.h"

namespace lanrd::host {

class Transport {
public:
    using Clock = std::chrono::steady_clock;

    enum class ReadStatus {
        Ok,
        Timeout,  // The deadline passed first. The connection must then be closed.
        Closed,   // The peer closed, an error occurred, or shutdown() was called.
    };

    virtual ~Transport() = default;

    // Reads exactly out.size() bytes before `deadline`.
    virtual ReadStatus readExact(std::span<std::uint8_t> out, Clock::time_point deadline) = 0;

    // Writes all of `bytes`. False on error, timeout or after shutdown().
    virtual bool writeAll(std::span<const std::uint8_t> bytes) = 0;

    // Unblocks any pending read or write; every later call fails. Thread-safe and idempotent.
    virtual void shutdown() = 0;
};

class TcpTransport final : public Transport {
public:
    // Takes a connected, blocking socket. A write blocked for longer than `sendTimeout` fails, so
    // a client that stops reading can't stall the writer forever.
    TcpTransport(net::UniqueSocket socket, std::chrono::milliseconds sendTimeout);

    ReadStatus readExact(std::span<std::uint8_t> out, Clock::time_point deadline) override;
    bool writeAll(std::span<const std::uint8_t> bytes) override;
    void shutdown() override;

private:
    net::UniqueSocket socket_;  // Closed only in the destructor, so no other thread races it.
    std::atomic<bool> shutdown_{false};
};

}  // namespace lanrd::host
