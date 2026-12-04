#pragma once

// input-rx (PLAN.md 2, 6.1.5): the only receiver on the input socket. Accepts INPUT and NACK
// datagrams from the active session's client IP, opens them with check -> open -> commit
// (K_input or K_nack), passes INPUT events to an InputSink, and answers NACKs by resending the
// original datagrams from the RetransmitRing to the client's video port, within
// RTX_MAX_RESENDS and RTX_BUDGET. WSAECONNRESET and WSAENETRESET are counted and ignored.

#include <winsock2.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <thread>
#include <vector>

#include "lanrd/crypto.h"
#include "lanrd/replay_window.h"
#include "lanrd/wire.h"

#include "active_session.h"
#include "retransmit_ring.h"
#include "sim_loss.h"

namespace lanrd::host {

// Where INPUT events go (InputInjector in Phase 4). Called on the input-rx thread.
class InputSink {
public:
    virtual ~InputSink() = default;
    virtual void onInput(const wire::InputEvent& event) = 0;
};

class InputRx {
public:
    struct Options {
        std::uint32_t bitrateKbps = 20000;  // For RTX_BUDGET.
        double simLossPct = 0.0;            // Debug builds only; applies to retransmissions.
    };

    struct Stats {
        std::uint64_t datagrams = 0;
        std::uint64_t noSession = 0;
        std::uint64_t wrongSource = 0;
        std::uint64_t malformed = 0;  // Bad header, size or plaintext.
        std::uint64_t replayed = 0;
        std::uint64_t authFailed = 0;
        std::uint64_t inputs = 0;      // Events passed to the sink.
        std::uint64_t staleMouse = 0;  // MOUSE_ABS not newer than the last applied one.
        std::uint64_t nacks = 0;
        std::uint64_t rtxPackets = 0;
        std::uint64_t rtxBytes = 0;
        std::uint64_t rtxRingMiss = 0;    // NACKs for a frame not in the ring.
        std::uint64_t rtxEmptySlot = 0;   // NACKs for a frame the host discarded.
        std::uint64_t rtxCapped = 0;      // Packets refused: RTX_MAX_RESENDS.
        std::uint64_t rtxOverBudget = 0;  // Packets refused: RTX_BUDGET.
        std::uint64_t simDropped = 0;
        std::uint64_t sendErrors = 0;
        std::uint64_t connResets = 0;  // WSAECONNRESET / WSAENETRESET from recvfrom.
        std::uint64_t receiveErrors = 0;
    };

    // `socket` (the input socket), `sessions`, `ring` and `sink` must outlive this object.
    InputRx(SOCKET socket, const ActiveSessionSlot& sessions, RetransmitRing& ring, InputSink& sink,
            Options options);
    ~InputRx();
    InputRx(const InputRx&) = delete;
    InputRx& operator=(const InputRx&) = delete;

    void start();  // Starts the "input-rx" thread.
    void stop();

    Stats stats() const;
    bool failed() const { return failed_.load(); }

private:
    struct Counters;

    void run() noexcept;
    void receiveOne();
    void handle(std::span<const std::uint8_t> datagram, std::uint32_t fromIp);
    void onInput(const wire::ParsedClientUdp& p, std::span<const std::uint8_t> plain);
    void onNack(std::span<const std::uint8_t> plain);
    bool switchSession(const SessionPtr& session);

    SOCKET socket_;
    const ActiveSessionSlot& sessions_;
    RetransmitRing& ring_;
    InputSink& sink_;
    Options options_;
    std::unique_ptr<Counters> counters_;
    std::atomic<bool> stop_{false};
    std::atomic<bool> failed_{false};
    std::thread thread_;

    // input-rx thread only.
    SessionPtr session_;
    std::optional<std::uint64_t> sessionGen_;
    std::optional<crypto::AeadChannel> inputOpener_;
    std::optional<crypto::AeadChannel> nackOpener_;
    ReplayWindow inputWindow_;
    ReplayWindow nackWindow_;
    std::optional<std::uint64_t> lastMouseSeq_;
    RtxBudget budget_;
    RtxScratch scratch_;
    SimLoss simLoss_;
    std::vector<std::uint8_t> datagram_;
    std::vector<std::uint8_t> plain_;
};

}  // namespace lanrd::host
