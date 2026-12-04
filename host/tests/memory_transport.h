#pragma once

// An in-memory Transport pair for connection tests (PLAN.md 6.1.6: "unit-test every transition
// with an in-memory transport").

#include <algorithm>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <span>
#include <utility>

#include "transport.h"

namespace lanrd::host::test {

// One direction. Writes block while `capacity` bytes are buffered.
class Pipe {
public:
    explicit Pipe(std::size_t capacity) : capacity_(capacity) {}

    bool write(std::span<const std::uint8_t> bytes) {
        std::unique_lock lock(m_);
        for (const std::uint8_t b : bytes) {
            cv_.wait(lock, [&] { return closed_ || buffer_.size() < capacity_; });
            if (closed_) {
                return false;
            }
            buffer_.push_back(b);
            cv_.notify_all();
        }
        return true;
    }

    Transport::ReadStatus read(std::span<std::uint8_t> out, Transport::Clock::time_point deadline) {
        std::unique_lock lock(m_);
        for (std::uint8_t& b : out) {
            if (!cv_.wait_until(lock, deadline, [&] { return closed_ || !buffer_.empty(); })) {
                return Transport::ReadStatus::Timeout;
            }
            if (buffer_.empty()) {
                return Transport::ReadStatus::Closed;  // Closed and drained.
            }
            b = buffer_.front();
            buffer_.pop_front();
            cv_.notify_all();
        }
        return Transport::ReadStatus::Ok;
    }

    void close() {
        std::lock_guard lock(m_);
        closed_ = true;
        cv_.notify_all();
    }

private:
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<std::uint8_t> buffer_;
    std::size_t capacity_;
    bool closed_ = false;
};

class MemoryTransport final : public Transport {
public:
    MemoryTransport(std::shared_ptr<Pipe> in, std::shared_ptr<Pipe> out)
        : in_(std::move(in)), out_(std::move(out)) {}
    ~MemoryTransport() override { shutdown(); }  // Like closing a socket.

    ReadStatus readExact(std::span<std::uint8_t> out, Clock::time_point deadline) override {
        return in_->read(out, deadline);
    }
    bool writeAll(std::span<const std::uint8_t> bytes) override { return out_->write(bytes); }
    // Like closing a socket: both directions end. Buffered bytes can still be read.
    void shutdown() override {
        in_->close();
        out_->close();
    }

private:
    std::shared_ptr<Pipe> in_;
    std::shared_ptr<Pipe> out_;
};

// {host side, client side}.
inline std::pair<std::unique_ptr<MemoryTransport>, std::unique_ptr<MemoryTransport>> transportPair(
    std::size_t capacity = 1 << 20) {
    auto toHost = std::make_shared<Pipe>(capacity);
    auto toClient = std::make_shared<Pipe>(capacity);
    return {std::make_unique<MemoryTransport>(toHost, toClient),
            std::make_unique<MemoryTransport>(toClient, toHost)};
}

}  // namespace lanrd::host::test
