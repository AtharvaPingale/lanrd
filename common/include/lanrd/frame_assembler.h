#pragma once

// FrameAssembler (PLAN.md 6.2.6): reassembles decrypted video packets into access units and
// emits them strictly in frame_id order, with placeholders for frames it has seen nothing of,
// NACKs through NackTracker, give-ups, and the awaiting-epoch state. Pure logic: time comes in
// as monotonic microseconds, frames and NACKs go out through AssemblerOutput. Used by
// tools/test_client and mirrored by the Android client. Not thread-safe (video-rx only).
//
// The tracked window (lastFinalized, newest] never spans more than kAssemblerSlots frames, so
// a frame's slot is frame_id % kAssemblerSlots and every frame_id in the window has one.

#include <array>
#include <cstdint>
#include <span>

#include "lanrd/constants.h"
#include "lanrd/nack_tracker.h"
#include "lanrd/wire.h"

namespace lanrd {

enum class EmitResult {
    Queued,    // The decoder took the frame.
    NoBuffer,  // No input buffer free: retry on the next tick, up to DECODER_INPUT_WAIT.
    Abandon,   // The decoder can't take it at all.
};

enum class LossReason {
    NoSlot,             // Pushed out of the window by a much newer frame.
    GiveUp,             // FRAME_GIVEUP or KEYFRAME_GIVEUP without completing.
    OlderThanKeyframe,  // Incomplete when a newer keyframe completed.
    DecoderBusy,        // NO_BUFFER for longer than DECODER_INPUT_WAIT.
    DecoderRefused,     // tryQueueFrame returned ABANDON.
};

class AssemblerOutput {
public:
    virtual ~AssemblerOutput() = default;
    // A complete access unit, in frame_id order. `completeUs` is when its last packet arrived.
    virtual EmitResult tryQueueFrame(std::uint32_t frameId, bool keyframe,
                                     std::span<const std::uint8_t> annexB,
                                     std::uint64_t completeUs) = 0;
    virtual void sendNack(const wire::Nack& nack) = 0;
    // Every abandonment (an unrecovered frame), for the loss log.
    virtual void onFrameLost(std::uint32_t frameId, LossReason reason) {
        (void)frameId;
        (void)reason;
    }
    // Rule 10: the client must send RESTART_ENCODER(epoch) and keep repeating it.
    virtual void onAwaitingEpoch(std::uint8_t epoch) { (void)epoch; }
};

struct AssemblerStats {
    std::uint64_t packets = 0;  // Accepted into a slot.
    std::uint64_t duplicates = 0;
    std::uint64_t late = 0;          // For a frame already emitted or abandoned.
    std::uint64_t otherEpoch = 0;    // Not the current epoch, or before the first reset.
    std::uint64_t inconsistent = 0;  // packet_count or keyframe flag disagrees with the slot's.
    std::uint64_t recovered = 0;     // Packets that arrived after being NACKed.
    std::uint64_t framesEmitted = 0;
    std::uint64_t framesUnrecovered = 0;
    std::uint64_t discardedAwaiting = 0;  // Packets and frames dropped while awaiting an epoch.
    std::uint64_t decoderWaits = 0;       // NO_BUFFER answers.
    NackCounts nacks;
};

class FrameAssembler {
public:
    static constexpr std::size_t kSlots = kAssemblerSlots;

    FrameAssembler(AssemblerOutput& output, AssemblerTiming timing);

    // STREAM_CONFIG: clear every slot, lastFinalized = firstFrameId - 1, and leave
    // awaiting-epoch. `firstFrameId` is treated as a keyframe.
    void reset(std::uint8_t epoch, std::uint32_t firstFrameId);

    // A packet that passed parsing, the replay check and decryption.
    void onPacket(const wire::VideoHeader& header, std::span<const std::uint8_t> payload,
                  std::uint64_t nowUs);

    // Give-ups, pending emission and NACKs. Call after each batch of packets and at least
    // every millisecond or so.
    void tick(std::uint64_t nowUs);

    // Rule 10 from outside the assembler: the stall detector, or a decoder reset.
    void enterAwaitingEpoch();

    void setTiming(const AssemblerTiming& timing) { timing_ = timing; }
    const AssemblerTiming& timing() const { return timing_; }
    bool awaitingEpoch() const { return awaiting_; }
    std::uint8_t epoch() const { return epoch_; }
    std::uint32_t lastFinalized() const { return lastFinalized_; }
    const AssemblerStats& stats() const { return stats_; }

private:
    FrameSlot& slotFor(std::uint32_t frameId) { return slots_[frameId % kSlots]; }
    bool inWindow(std::uint32_t frameId) const;
    void makePlaceholder(FrameSlot& s, std::uint32_t frameId, std::uint64_t nowUs);
    void startFrame(FrameSlot& s, const wire::VideoHeader& h, std::uint64_t nowUs);
    void abandon(FrameSlot& s, LossReason reason);
    void loseUntracked(std::uint32_t frameId);  // A frame that never had a slot.
    void freeSlot(FrameSlot& s);
    void tryEmit(std::uint64_t nowUs);
    void giveUps(std::uint64_t nowUs);
    void sendNacks(std::uint64_t nowUs);

    AssemblerOutput& output_;
    AssemblerTiming timing_;
    std::array<FrameSlot, kSlots> slots_;
    bool configured_ = false;
    bool awaiting_ = false;
    std::uint8_t epoch_ = 0;
    std::uint32_t firstFrameId_ = 0;
    std::uint32_t lastFinalized_ = 0;
    std::uint32_t newest_ = 0;  // Newest frame_id with a slot; == lastFinalized_ if none.
    AssemblerStats stats_;
};

}  // namespace lanrd
