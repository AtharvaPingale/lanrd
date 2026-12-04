#include "lanrd/nack_tracker.h"

#include <algorithm>

namespace lanrd {
namespace {

bool elapsed(std::uint64_t since, std::uint64_t nowUs, std::uint64_t durationUs) {
    return since != kNever && nowUs >= since && nowUs - since >= durationUs;
}

}  // namespace

AssemblerTiming AssemblerTiming::forConditions(std::uint64_t minRttUs, int fps) {
    AssemblerTiming t;
    t.nackRetryUs = std::max<std::uint64_t>(3000, minRttUs * 3 / 2);
    t.frameGiveupUs = std::max<std::uint64_t>(10000, 3 * t.nackRetryUs);
    if (fps > 0) {
        t.decoderInputWaitUs = static_cast<std::uint64_t>(kDecoderInputWaitFrames) * 1'000'000 /
                               static_cast<unsigned>(fps);
    }
    return t;
}

bool NackTracker::collect(FrameSlot& slot, std::uint64_t nowUs, const AssemblerTiming& timing,
                          wire::Nack& out, NackCounts& counts) {
    out.frameId = slot.frameId;
    out.rangeCount = 0;

    if (slot.state == SlotState::Placeholder) {
        // Rule 7: WHOLE_FRAME once a newer frame's packet arrived NACK_HOLDOFF ago.
        if (!elapsed(slot.newerFrameSeenUs, nowUs, timing.nackHoldoffUs) ||
            slot.frameNackTries >= timing.nackMaxTries ||
            (slot.frameLastNackUs != kNever &&
             !elapsed(slot.frameLastNackUs, nowUs, timing.nackRetryUs))) {
            return false;
        }
        ++slot.frameNackTries;
        slot.frameLastNackUs = nowUs;
        out.ranges[0] = wire::kWholeFrame;
        out.rangeCount = 1;
        ++counts.nackPackets;
        ++counts.wholeFrameRequests;
        return true;
    }
    if (slot.state != SlotState::Partial) {
        return false;
    }

    // Rule 6: every missing index is eligible once a newer frame's packet arrived
    // NACK_HOLDOFF ago, or after TAIL_TIMEOUT without progress; otherwise an index is eligible
    // NACK_HOLDOFF after a higher index of this frame showed it missing.
    const bool allEligible = elapsed(slot.newerFrameSeenUs, nowUs, timing.nackHoldoffUs) ||
                             elapsed(slot.lastProgressUs, nowUs, timing.tailTimeoutUs);
    int openRange = -1;  // Index into out.ranges of the range being extended.
    for (std::uint16_t i = 0; i < slot.packetCount; ++i) {
        if (slot.received[i]) {
            openRange = -1;
            continue;
        }
        const bool eligible =
            allEligible || elapsed(slot.gapSeenUs[i], nowUs, timing.nackHoldoffUs);
        const bool retryOk =
            slot.lastNackUs[i] == kNever || elapsed(slot.lastNackUs[i], nowUs, timing.nackRetryUs);
        if (!eligible || !retryOk || slot.tries[i] >= timing.nackMaxTries) {
            openRange = -1;
            continue;
        }
        if (openRange >= 0) {
            ++out.ranges[static_cast<std::size_t>(openRange)].count;
        } else if (out.rangeCount < kMaxNackRanges) {
            openRange = out.rangeCount;
            out.ranges[out.rangeCount++] = wire::NackRange{i, 1};
        } else {
            break;  // Rule 8: one NACK per frame per tick; the rest waits for the next tick.
        }
        ++slot.tries[i];
        slot.lastNackUs[i] = nowUs;
        ++counts.packetsRequested;
    }
    if (out.rangeCount == 0) {
        return false;
    }
    ++counts.nackPackets;
    return true;
}

}  // namespace lanrd
