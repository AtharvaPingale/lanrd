// lanrd-test-client (PLAN.md 9.3): a command-line client for the loopback end-to-end tests.
// Pairs from a URI, streams video through the shared FrameAssembler and NackTracker, optionally
// simulates loss, runs the restart, replacement and abrupt-reconnect scenarios, and prints
// `result.<key>=<value>` lines for tools/run_e2e.ps1 (P2.10) to check.

#include <windows.h>
#include <winsock2.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <timeapi.h>

#include "lanrd/pair_client.h"
#include "lanrd/pairing_uri.h"

#include "coord_mapper.h"
#include "credentials.h"
#include "drop_sim.h"
#include "dxgi_outputs.h"
#include "host_clock.h"
#include "net.h"
#include "options.h"
#include "session.h"

namespace {

using namespace lanrd;
using namespace lanrd::testclient;

constexpr std::uint64_t kSecondUs = 1'000'000;
constexpr std::uint64_t kScenarioAtUs = 3 * kSecondUs;

void result(const char* key, std::uint64_t value) {
    std::printf("result.%s=%llu\n", key, static_cast<unsigned long long>(value));
}
void result(const char* key, bool value) {
    std::printf("result.%s=%s\n", key, value ? "true" : "false");
}

struct Totals {
    std::uint64_t emitted = 0, unrecovered = 0, discarded = 0, packets = 0, datagrams = 0, aead = 0,
                  replayed = 0, duplicates = 0, nacks = 0, recovered = 0, wholeFrame = 0,
                  restarts = 0, portUnreachable = 0, hostErrors = 0;
};

void add(Totals& t, const Session& s) {
    const auto& a = s.assemblerStats();
    const auto& c = s.counters();
    t.emitted += a.framesEmitted;
    t.unrecovered += a.framesUnrecovered;
    t.discarded += a.discardedAwaiting;
    t.packets += a.packets;
    t.duplicates += a.duplicates;
    t.recovered += a.recovered;
    t.wholeFrame += a.nacks.wholeFrameRequests;
    t.datagrams += c.datagrams;
    t.aead += c.aeadFailures;
    t.replayed += c.replayed;
    t.nacks += c.nacksSent;
    t.restarts += c.restartsSent;
    t.portUnreachable += c.portUnreachable;
    t.hostErrors += c.hostErrors.size();
}

// A connected socket as a ByteStream, for the pairing exchange.
class SocketStream final : public pairing::ByteStream {
public:
    explicit SocketStream(SOCKET s) : s_(s) {}
    bool writeAll(std::span<const std::uint8_t> bytes) override {
        std::size_t done = 0;
        while (done < bytes.size()) {
            const int n = ::send(s_, reinterpret_cast<const char*>(bytes.data() + done),
                                 static_cast<int>(bytes.size() - done), 0);
            if (n == SOCKET_ERROR) {
                return false;
            }
            done += static_cast<std::size_t>(n);
        }
        return true;
    }
    bool readExact(std::span<std::uint8_t> out, std::chrono::milliseconds timeout) override {
        const auto end = std::chrono::steady_clock::now() + timeout;
        std::size_t done = 0;
        while (done < out.size()) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                end - std::chrono::steady_clock::now());
            if (left.count() <= 0) {
                return false;
            }
            WSAPOLLFD fd{s_, POLLRDNORM, 0};
            if (::WSAPoll(&fd, 1, static_cast<int>(left.count())) <= 0) {
                return false;
            }
            const int n = ::recv(s_, reinterpret_cast<char*>(out.data() + done),
                                 static_cast<int>(out.size() - done), 0);
            if (n <= 0) {
                return false;
            }
            done += static_cast<std::size_t>(n);
        }
        return true;
    }

private:
    SOCKET s_;
};

// --uri X --pair-out F: pairs with the host in the URI and saves what it gets.
int pairMode(const Options& o) {
    const auto uri = pairing::parseUri(o.uri);
    if (!uri) {
        std::fprintf(stderr, "lanrd-test-client: not a valid pairing URI\n");
        return 2;
    }
    const net::WinsockInit winsock;
    net::UniqueSocket s(::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    const sockaddr_in to = net::makeAddress(uri->hostIp, uri->port);
    if (!s || ::connect(s.get(), reinterpret_cast<const sockaddr*>(&to), sizeof(to)) != 0) {
        std::fprintf(stderr, "lanrd-test-client: cannot connect to %s:%u\n",
                     pairing::formatIpv4(uri->hostIp).c_str(), static_cast<unsigned>(uri->port));
        return 1;
    }
    SocketStream stream(s.get());
    const auto r = pairing::runClientPairing(stream, uri->token, "lanrd-test-client",
                                             [](const std::string& code) {
                                                 std::printf("pairing code: %s\n", code.c_str());
                                                 std::fflush(stdout);
                                             });
    if (r.status != pairing::ClientPairStatus::Approved) {
        std::fprintf(stderr, "lanrd-test-client: pairing failed: %s\n", r.error.c_str());
        return 1;
    }
    Credentials c;
    c.hostIp = uri->hostIp;
    c.port = r.controlPort;
    c.hostId = uri->hostId;
    c.deviceId = r.deviceId;
    c.secret = r.secret;
    if (!saveCredentials(o.pairOut, c)) {
        std::fprintf(stderr, "lanrd-test-client: cannot write the credentials file\n");
        return 1;
    }
    std::printf("paired; credentials written\n");
    return 0;
}

int run(const Options& o) {
    if (!o.pairOut.empty()) {
        return pairMode(o);
    }
    const auto credentials = loadCredentials(o.device);
    if (!credentials) {
        std::fprintf(stderr, "lanrd-test-client: cannot read the credentials file\n");
        return 2;
    }
    const auto* uri = &*credentials;
    const net::WinsockInit winsock;
    // The loop ticks the assembler about every millisecond (NACK_HOLDOFF is 1 ms). Windows'
    // default timer resolution (~15.6 ms) would make WSAPoll's 1 ms timeout sleep until the next
    // frame, and FRAME_GIVEUP would fire before the first NACK.
    struct TimerResolution {
        TimerResolution() { ::timeBeginPeriod(1); }
        ~TimerResolution() { ::timeEndPeriod(1); }
    } timerResolution;
    DropSimulator drops(o.dropPct, o.dropBurst, o.dropFramePct, o.seed);
    std::ofstream out;
    if (!o.out.empty()) {
        out.open(o.out, std::ios::binary | std::ios::trunc);
        if (!out) {
            std::fprintf(stderr, "lanrd-test-client: cannot write the output file\n");
            return 2;
        }
    }

    std::vector<std::unique_ptr<Session>> sessions;
    sessions.push_back(std::make_unique<Session>("a", *uri, o, drops));
    std::string error;
    if (!sessions[0]->open(error)) {
        std::fprintf(stderr, "lanrd-test-client: %s\n", error.c_str());
        return 1;
    }
    sessions[0]->setWriter(out.is_open() ? &out : nullptr);

    const std::uint64_t start = host::hostClockUs();
    const std::uint64_t end = start + static_cast<std::uint64_t>(o.seconds) * kSecondUs;
    bool scenarioStarted = false;
    bool secondOpened = false;
    bool ok = true;

    // --input-test (PLAN.md 9.3): MOUSE_ABS to both corners and the center, each checked with
    // GetCursorPos (±1 px) 200 ms later, then RELEASE_ALL; the cursor is put back afterwards.
    struct Target {
        std::uint16_t x;
        std::uint16_t y;
    };
    const Target targets[] = {{0, 0}, {65535, 65535}, {32768, 32768}};
    std::size_t inputStep = 0;
    bool inputSent = false;
    std::uint64_t inputCheckAt = 0;
    bool inputOk = true;
    POINT originalCursor{};
    std::optional<host::OutputRect> monitor;
    if (o.scenario == Scenario::Input) {
        // GetCursorPos in physical pixels, like the host's DXGI rectangles.
        ::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        monitor = host::outputDesktopRect(0);
        ::GetCursorPos(&originalCursor);
        if (!monitor) {
            std::fprintf(stderr, "lanrd-test-client: cannot read output 0\n");
            inputOk = false;
        }
    }
    for (;;) {
        const std::uint64_t now = host::hostClockUs();
        if (now >= end) {
            break;
        }
        // Scenarios (PLAN.md 9.3), 3 s in.
        if (!scenarioStarted && now - start >= kScenarioAtUs) {
            scenarioStarted = true;
            if (o.scenario == Scenario::Restart) {
                sessions[0]->sendRestart();
            } else if (o.scenario == Scenario::AbruptReconnect) {
                sessions[0]->closeUdp();
            }
        }
        if (o.scenario == Scenario::Input && scenarioStarted && monitor &&
            inputStep < std::size(targets)) {
            const Target& t = targets[inputStep];
            if (!inputSent) {
                sessions[0]->sendMouseAbs(t.x, t.y);
                inputSent = true;
                inputCheckAt = now + 200'000;
            } else if (now >= inputCheckAt) {
                POINT p{};
                ::GetCursorPos(&p);
                const int ex = host::pixelFromNormalized(monitor->left, monitor->width(), t.x);
                const int ey = host::pixelFromNormalized(monitor->top, monitor->height(), t.y);
                const bool hit = std::abs(p.x - ex) <= 1 && std::abs(p.y - ey) <= 1;
                std::printf("[a] MOUSE_ABS (%u, %u): cursor at (%ld, %ld), expected (%d, %d): %s\n",
                            t.x, t.y, p.x, p.y, ex, ey, hit ? "ok" : "MISS");
                inputOk = inputOk && hit;
                inputSent = false;
                if (++inputStep == std::size(targets)) {
                    sessions[0]->sendReleaseAll();
                    ::SetCursorPos(originalCursor.x, originalCursor.y);
                }
            }
        }
        const bool openSecond =
            (o.scenario == Scenario::Replace && scenarioStarted) ||
            (o.scenario == Scenario::AbruptReconnect && now - start >= kScenarioAtUs + kSecondUs);
        if (openSecond && !secondOpened) {
            secondOpened = true;
            sessions[0]->setWriter(nullptr);  // The output continues with the new session.
            sessions.push_back(std::make_unique<Session>("b", *uri, o, drops));
            if (!sessions[1]->open(error)) {
                std::fprintf(stderr, "lanrd-test-client: second connection: %s\n", error.c_str());
                ok = false;
                break;
            }
            sessions[1]->setWriter(out.is_open() ? &out : nullptr);
        }

        std::vector<WSAPOLLFD> fds;
        for (const auto& s : sessions) {
            s->pollFds(fds);
        }
        if (!fds.empty()) {
            ::WSAPoll(fds.data(), static_cast<ULONG>(fds.size()), 1);
        }
        const std::uint64_t t = host::hostClockUs();
        for (const auto& s : sessions) {
            s->step(t);
        }
        if (sessions.back()->closed()) {
            ok = false;  // The active session ended before --seconds.
            break;
        }
    }
    Session& active = *sessions.back();
    active.sendStop();

    // --- Summary ---
    Totals t;
    for (const auto& s : sessions) {
        add(t, *s);
    }
    const auto& epochs = active.epochs();
    result("ok", ok);
    result("seconds", static_cast<std::uint64_t>(o.seconds));
    if (!epochs.empty()) {
        result("width", static_cast<std::uint64_t>(epochs.back().width));
        result("height", static_cast<std::uint64_t>(epochs.back().height));
        result("fps", static_cast<std::uint64_t>(epochs.back().fps));
    }
    result("epochs", static_cast<std::uint64_t>(epochs.size()));
    result("frames_emitted", t.emitted);
    std::uint64_t written = 0;
    for (const auto& s : sessions) {
        written += s->framesWritten();
    }
    result("frames_written", written);
    result("frames_unrecovered", t.unrecovered);
    result("discarded_awaiting", t.discarded);
    result("datagrams", t.datagrams);
    result("packets", t.packets);
    result("dropped_sim", drops.dropped());
    result("aead_failures", t.aead);
    result("replayed", t.replayed);
    result("duplicates", t.duplicates);
    result("nacks_sent", t.nacks);
    result("packets_recovered", t.recovered);
    result("whole_frame_requests", t.wholeFrame);
    result("restarts_sent", t.restarts);
    result("port_unreachable", t.portUnreachable);
    result("host_errors", t.hostErrors);
    result("min_rtt_us", active.counters().minRttUs);
    const char* reasons[] = {"lost_no_slot", "lost_give_up", "lost_older_than_keyframe",
                             "lost_decoder_busy", "lost_decoder_refused"};
    for (int r = 0; r < 5; ++r) {
        std::uint64_t n = 0;
        for (const auto& s : sessions) {
            n += s->counters().lostByReason[r];
        }
        result(reasons[r], n);
    }

    // --drop-frame-pct: every chosen frame must have been detected (a WHOLE_FRAME NACK for its
    // placeholder), except ones too close to the end for a newer frame to have arrived.
    if (o.dropFramePct > 0) {
        std::uint64_t chosen = 0;
        std::uint64_t detected = 0;
        for (const auto& f : drops.droppedFrames()) {
            bool nacked = false;
            for (const auto& s : sessions) {
                nacked = nacked || s->wholeFrameNacked().contains(f);
            }
            ++chosen;
            detected += nacked ? 1 : 0;
        }
        result("frames_dropped_sim", chosen);
        result("frames_dropped_detected", detected);
    }

    if (o.scenario == Scenario::Restart) {
        bool restartOk = epochs.size() >= 2;
        for (std::size_t i = 1; i < epochs.size(); ++i) {
            restartOk = restartOk && epochs[i].firstEmittedOk && epochs[i].frameIdViolations == 0 &&
                        epochs[i].epoch == static_cast<std::uint8_t>(epochs[i - 1].epoch + 1);
        }
        result("restart_ok", restartOk);
    }
    if (o.scenario == Scenario::Input) {
        result("input_ok", inputOk && inputStep == std::size(targets));
    }
    if (o.scenario == Scenario::Replace || o.scenario == Scenario::AbruptReconnect) {
        const bool firstClosed = sessions.size() > 1 && sessions[0]->closed();
        const bool fresh = !epochs.empty() && epochs.front().epoch == 1 &&
                           epochs.front().firstFrameId == 0 && epochs.front().firstEmittedOk;
        const bool streamed = sessions.size() > 1 && active.assemblerStats().framesEmitted > 0;
        result(o.scenario == Scenario::Replace ? "replace_ok" : "abrupt_ok",
               firstClosed && fresh && streamed);
    }
    return ok ? 0 : 1;
}

}  // namespace

int wmain(int argc, wchar_t* argv[]) {
    try {
        const std::vector<std::wstring_view> args(argv + 1, argv + argc);
        const ParseResult parsed = parseOptions(args);
        if (!parsed.options) {
            if (parsed.error == "help") {
                std::fputs(usage().c_str(), stdout);
                return 0;
            }
            std::fprintf(stderr, "lanrd-test-client: %s\n%s", parsed.error.c_str(),
                         usage().c_str());
            return 2;
        }
        return run(*parsed.options);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "lanrd-test-client: fatal error: %s\n", e.what());
        return 1;
    }
}
