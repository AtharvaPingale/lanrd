#include "transport.h"

#include <algorithm>

namespace lanrd::host {

TcpTransport::TcpTransport(net::UniqueSocket socket, std::chrono::milliseconds sendTimeout)
    : socket_(std::move(socket)) {
    const DWORD ms = static_cast<DWORD>(sendTimeout.count());
    ::setsockopt(socket_.get(), SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&ms),
                 sizeof(ms));
}

Transport::ReadStatus TcpTransport::readExact(std::span<std::uint8_t> out,
                                              Clock::time_point deadline) {
    std::size_t done = 0;
    while (done < out.size()) {
        if (shutdown_.load()) {
            return ReadStatus::Closed;
        }
        const auto left =
            std::chrono::ceil<std::chrono::milliseconds>(deadline - Clock::now()).count();
        if (left <= 0) {
            return ReadStatus::Timeout;
        }
        // Poll first: a recv that times out through SO_RCVTIMEO leaves the socket in an
        // undefined state.
        WSAPOLLFD fd{socket_.get(), POLLRDNORM, 0};
        const int ready = ::WSAPoll(&fd, 1, static_cast<INT>(std::min<long long>(left, 1000)));
        if (ready == SOCKET_ERROR) {
            return ReadStatus::Closed;
        }
        if (ready == 0) {
            continue;  // Re-check shutdown and the deadline.
        }
        const int got = ::recv(socket_.get(), reinterpret_cast<char*>(out.data() + done),
                               static_cast<int>(out.size() - done), 0);
        if (got <= 0) {
            return ReadStatus::Closed;  // 0: orderly close by the peer.
        }
        done += static_cast<std::size_t>(got);
    }
    return ReadStatus::Ok;
}

bool TcpTransport::writeAll(std::span<const std::uint8_t> bytes) {
    std::size_t done = 0;
    while (done < bytes.size()) {
        if (shutdown_.load()) {
            return false;
        }
        const int sent = ::send(socket_.get(), reinterpret_cast<const char*>(bytes.data() + done),
                                static_cast<int>(bytes.size() - done), 0);
        if (sent == SOCKET_ERROR) {
            return false;
        }
        done += static_cast<std::size_t>(sent);
    }
    return true;
}

void TcpTransport::shutdown() {
    if (!shutdown_.exchange(true)) {
        ::shutdown(socket_.get(), SD_BOTH);  // Wakes a poll or a blocked send.
    }
}

}  // namespace lanrd::host
