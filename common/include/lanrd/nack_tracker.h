#pragma once

// NackTracker (PLAN.md 6.2.6 rules 6-8): per-frame NACK bookkeeping and eligibility, shared by
// the C++ FrameAssembler (test_client) and mirrored in Kotlin. Time is monotonic microseconds
// passed in by the caller, so tests control the clock.

#include <cstdint>
#include <limits>
#include <vector>

#include "lanrd/constants.h"
#include "lanrd/wire.h"

namespace lanrd {

inline constexpr std::uint64_t kNever = std::numeric_limits<std::uint64_t>::max();

// The timing constants of PLAN.md 5.1 in microseconds. NACK_RETRY and FRAME_GIVEUP depend on
// the measured round trip; DECODER_INPUT_WAIT on the frame rate.
struct AssemblerTiming {
    std::uint64_t nackHoldoffUs = 1000;
    std::uint64_t tailTimeoutUs = 2000;
    std::uint64_t nackRetryUs = 3000;
    std::uint64_t frameGiveupUs = 10000;
    std::uint64_t keyframeGiveupUs = 250000;
    std::uint64_t decoderInputWaitUs = 33333;  // 2 frames at 60 fps
    int nackMaxTries = kNackMaxTries;

    // NACK_RETRY = max(3 ms, 1.5 x min RTT); FRAME_GIVEUP = max(10 ms, 3 x NACK_RETRY);
    // DECODER_INPUT_WAIT = 2 frame intervals.
    static AssemblerTiming forConditions(std::uint64_t minRttUs, int fps);
};

enum class SlotState : std::uint8_t {
    Free,
    Placeholder,  // A frame_id with no packet yet; packetCount unknown.
    Partial,      // Some packets received.
    Complete,     // Every packet received; waiting to be emitted.
    Abandoned,    // Given up; waiting for the head of the window to pass it.
};

// One assembler slot. Buffers grow on demand and never shrink.
struct FrameSlot {
    SlotState state = SlotState::Free;
    std::uint32_t frameId = 0;
    bool keyframe = false;
    std::uint16_t packetCount = 0;  // 0 for a placeholder.
    std::uint16_t receivedCount = 0;
    int maxIndexSeen = -1;
    std::uint16_t lastLength = 0;  // Payload length of the last packet.
    std::uint64_t createdUs = 0;
    std::uint64_t firstArrivalUs = kNever;
    std::uint64_t lastProgressUs = 0;
    std::uint64_t newerFrameSeenUs = kNever;  // First time a packet of a newer frame arrived.
    std::uint64_t completeUs = kNever;
    std::uint64_t emitWaitSinceUs = kNever;  // First NO_BUFFER from the decoder.
    int frameNackTries = 0;                  // WHOLE_FRAME NACKs (placeholders).
    std::uint64_t frameLastNackUs = kNever;

    std::vector<std::uint8_t> data;  // packet_index x 1200
    std::vector<std::uint8_t> received;
    std::vector<std::uint8_t> tries;
    std::vector<std::uint64_t> gapSeenUs;  // When a higher index first showed this one missing.
    std::vector<std::uint64_t> lastNackUs;

    bool active() const { return state == SlotState::Placeholder || state == SlotState::Partial; }
    std::size_t frameBytes() const {
        return packetCount == 0 ? 0 : std::size_t{packetCount - 1u} * kVideoChunk + lastLength;
    }
};

struct NackCounts {
    std::uint64_t nackPackets = 0;       // NACK datagrams built.
    std::uint64_t packetsRequested = 0;  // Indices requested (retries included).
    std::uint64_t wholeFrameRequests = 0;
};

class NackTracker {
public:
    // Builds the NACK for `slot` at `nowUs`, if any index (or, for a placeholder, the whole
    // frame) is eligible, and records the request in the slot. Returns false if there is
    // nothing to send. `out.epoch` is left for the caller to fill in.
    static bool collect(FrameSlot& slot, std::uint64_t nowUs, const AssemblerTiming& timing,
                        wire::Nack& out, NackCounts& counts);
};

}  // namespace lanrd
