#include "run_command.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <future>
#include <thread>

#include <gtest/gtest.h>

#include "control_test_client.h"
#include "net.h"
#include "transport.h"
#include "win_util.h"

namespace {

using namespace std::chrono_literals;
using namespace lanrd;

// The whole host in-process on loopback ports: a real handshake over TCP gets the first
// sealed message (STREAM_CONFIG, or ERROR CAPTURE_LOST on a machine without a display), STOP
// ends the session, and the stop event shuts everything down. FFmpeg is never launched,
// because the client never sends START.
TEST(RunHost, AcceptsASessionAndShutsDownCleanly) {
    const net::WinsockInit winsock;
    ASSERT_TRUE(winsock.ok());
    const auto dataDir = std::filesystem::temp_directory_path() /
                         ("lanrd-run-test-" + std::to_string(::GetCurrentProcessId()));
    std::filesystem::create_directories(dataDir);

    host::RunOptions o;
    o.dataDir = dataDir;
    o.ffmpeg = L"ffmpeg-not-used.exe";
    host::SingleDeviceDirectory devices(host::test::testDeviceId(), host::test::secretOf(7));
    o.devices = &devices;
    o.hostId.fill(1);
    o.config.allowLoopback = true;
    o.watchSystem = false;
    // A block of four ports that can all be bound: some PCs reserve ranges (VPN or network
    // drivers) that no program may bind, so a fixed range is not safe.
    std::uint16_t base = 0;
    for (unsigned i = 0; i < 500 && base == 0; ++i) {
        const auto candidate =
            static_cast<std::uint16_t>(30000 + 8 * ((::GetCurrentProcessId() + i) % 1500));
        std::wstring probeError;
        bool free = true;
        for (std::uint16_t k = 0; k < 4 && free; ++k) {
            free = static_cast<bool>(net::bindUdp(
                net::kLoopback, static_cast<std::uint16_t>(candidate + k), probeError));
        }
        if (free) {
            base = candidate;
        }
    }
    ASSERT_NE(base, 0) << "no free block of ports";
    o.config.controlPort = base;
    o.config.inputPort = static_cast<std::uint16_t>(base + 1);
    o.config.rtpPort = static_cast<std::uint16_t>(base + 2);

    const auto stop = win::makeHandle(::CreateEventW(nullptr, TRUE, FALSE, nullptr));
    ASSERT_TRUE(stop);
    auto host = std::async(std::launch::async, [&] { return host::runHost(o, stop.get()); });
    // Whatever happens below, stop the host so the future's destructor doesn't wait forever.
    struct StopGuard {
        HANDLE h;
        ~StopGuard() { ::SetEvent(h); }
    } guard{stop.get()};

    // Connect once the host is listening.
    net::UniqueSocket s;
    const auto end = std::chrono::steady_clock::now() + 5s;
    while (std::chrono::steady_clock::now() < end) {
        net::UniqueSocket attempt(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        const sockaddr_in to = net::makeAddress(net::kLoopback, o.config.controlPort);
        if (::connect(attempt.get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == 0) {
            s = std::move(attempt);
            break;
        }
        if (host.wait_for(0ms) == std::future_status::ready) {
            break;  // runHost failed to start (a port is taken).
        }
        std::this_thread::sleep_for(20ms);
    }
    ASSERT_TRUE(s) << "the host never listened (is a port taken?)";

    host::test::TestClient c(std::make_unique<host::TcpTransport>(std::move(s), 2000ms),
                             host::test::secretOf(7));
    ASSERT_TRUE(c.handshake());
    const auto first = c.readSealed(3s);
    ASSERT_TRUE(first);
    if (const auto* sc = std::get_if<wire::StreamConfig>(&*first)) {
        EXPECT_EQ(sc->epoch, 1);
        EXPECT_EQ(sc->firstFrameId, 0u);
        EXPECT_EQ(sc->inputPort, o.config.inputPort);
        EXPECT_GT(sc->width, 0);
    } else {
        ASSERT_TRUE(std::holds_alternative<wire::Error>(*first));
        EXPECT_EQ(std::get<wire::Error>(*first).code,
                  static_cast<std::uint16_t>(wire::ErrorCode::CaptureLost));
    }
    c.sendSealed(wire::Stop{});
    EXPECT_TRUE(c.closedByHost());

    ::SetEvent(stop.get());
    ASSERT_EQ(host.wait_for(10s), std::future_status::ready);
    EXPECT_EQ(host.get(), 0);
    std::error_code ec;
    std::filesystem::remove_all(dataDir, ec);
}

}  // namespace
