#pragma once

// VideoSender (PLAN.md 6.1.5): the rtp-rx thread's video sink. Splits each access unit into
// 1200-byte chunks, seals them with K_video (seq = the K_video counter), stores the datagrams in
// the RetransmitRing and sends them from the input socket to the client's video port with
// sendFrom. Owns the K_video counter, frame_id, epoch and streaming flag; every call happens on
// the rtp-rx thread. Statistics may be read from any thread.

#include <winsock2.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <optional>
#include <span>

#include "lanrd/crypto.h"

#include "active_session.h"
#include "retransmit_ring.h"
#include "rtp_rx.h"
#include "sim_loss.h"

namespace lanrd::host {

class VideoSender final : public VideoSink {
public:
    struct Options {
        int pacingBurst = 0;  // 0 disables pacing.
        int pacingGapUs = 0;
        double simLossPct = 0.0;  // Debug builds only.
    };

    struct Stats {
        std::uint64_t framesSent = 0;
        std::uint64_t framesLost = 0;   // Lost access units: frame_id consumed, slot empty.
        std::uint64_t packetsSent = 0;  // Datagrams handed to the socket successfully.
        std::uint64_t bytesSent = 0;
        std::uint64_t sendErrors = 0;
        std::uint64_t simDropped = 0;    // Dropped by sim_loss_pct.
        std::uint64_t notStreaming = 0;  // Access units dropped without consuming a frame_id.
        std::uint64_t noSession = 0;     // frame_id consumed, but no matching ActiveSession.
        std::uint64_t sealErrors = 0;
    };

    // `inputSocket` must outlive the sender. `ring` is shared with input-rx.
    VideoSender(SOCKET inputSocket, const ActiveSessionSlot& sessions, RetransmitRing& ring,
                Options options);

    // VideoSink
    void resetSession(std::uint64_t sessionGen) override;
    void stopStreaming() override;
    void beginEpoch(std::uint8_t epoch) override;
    std::uint32_t nextFrameId() const override { return frameId_; }
    void onAccessUnit(std::span<const std::uint8_t> annexB, bool keyframe) override;
    void onAccessUnitLost() override;

    Stats stats() const;

private:
    struct AtomicStats {
        std::atomic<std::uint64_t> framesSent{0};
        std::atomic<std::uint64_t> framesLost{0};
        std::atomic<std::uint64_t> packetsSent{0};
        std::atomic<std::uint64_t> bytesSent{0};
        std::atomic<std::uint64_t> sendErrors{0};
        std::atomic<std::uint64_t> simDropped{0};
        std::atomic<std::uint64_t> notStreaming{0};
        std::atomic<std::uint64_t> noSession{0};
        std::atomic<std::uint64_t> sealErrors{0};
    };

    static void bump(std::atomic<std::uint64_t>& c, std::uint64_t n = 1) {
        c.store(c.load(std::memory_order_relaxed) + n, std::memory_order_relaxed);  // One writer.
    }
    void send(std::uint32_t frameId, std::uint16_t packetCount);
    void reportSendError(int error);

    SOCKET socket_;
    const ActiveSessionSlot& sessions_;
    RetransmitRing& ring_;
    Options options_;
    SimLoss simLoss_;

    // rtp-rx thread only.
    SessionPtr session_;
    std::optional<crypto::AeadChannel> cipher_;
    std::uint64_t sessionGen_ = 0;
    std::uint64_t videoCounter_ = 0;
    std::uint32_t frameId_ = 0;
    std::uint8_t epoch_ = 0;
    bool streaming_ = false;
    sockaddr_in destination_{};
    std::chrono::steady_clock::time_point lastSendErrorLog_{};
    std::uint64_t sendErrorsLogged_ = 0;

    AtomicStats stats_;
};

}  // namespace lanrd::host
