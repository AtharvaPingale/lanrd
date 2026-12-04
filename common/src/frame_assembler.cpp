#include "lanrd/frame_assembler.h"

#include <algorithm>
#include <cstring>

namespace lanrd {
namespace {

bool elapsed(std::uint64_t since, std::uint64_t nowUs, std::uint64_t durationUs) {
    return since != kNever && nowUs >= since && nowUs - since >= durationUs;
}

}  // namespace

FrameAssembler::FrameAssembler(AssemblerOutput& output, AssemblerTiming timing)
    : output_(output), timing_(timing) {}

void FrameAssembler::reset(std::uint8_t epoch, std::uint32_t firstFrameId) {
    for (FrameSlot& s : slots_) {
        freeSlot(s);
    }
    configured_ = true;
    awaiting_ = false;
    epoch_ = epoch;
    firstFrameId_ = firstFrameId;
    lastFinalized_ = firstFrameId - 1;  // Wraps for frame_id 0.
    newest_ = lastFinalized_;
}

bool FrameAssembler::inWindow(std::uint32_t frameId) const {
    return wire::isNewer(frameId, lastFinalized_) && !wire::isNewer(frameId, newest_);
}

void FrameAssembler::freeSlot(FrameSlot& s) {
    s.state = SlotState::Free;
    s.packetCount = 0;
    s.receivedCount = 0;
}

void FrameAssembler::makePlaceholder(FrameSlot& s, std::uint32_t frameId, std::uint64_t nowUs) {
    s.state = SlotState::Placeholder;
    s.frameId = frameId;
    s.keyframe = frameId == firstFrameId_;
    s.packetCount = 0;
    s.receivedCount = 0;
    s.maxIndexSeen = -1;
    s.lastLength = 0;
    s.createdUs = nowUs;
    s.firstArrivalUs = kNever;
    s.lastProgressUs = nowUs;
    s.newerFrameSeenUs = nowUs;  // A placeholder exists because a newer frame's packet arrived.
    s.completeUs = kNever;
    s.emitWaitSinceUs = kNever;
    s.frameNackTries = 0;
    s.frameLastNackUs = kNever;
}

void FrameAssembler::startFrame(FrameSlot& s, const wire::VideoHeader& h, std::uint64_t nowUs) {
    const bool wasPlaceholder = s.state == SlotState::Placeholder;
    if (!wasPlaceholder) {
        makePlaceholder(s, h.frameId, nowUs);
        s.newerFrameSeenUs = kNever;  // A brand-new frame: nothing newer seen yet.
    }
    s.state = SlotState::Partial;
    s.keyframe = h.keyframe();
    s.packetCount = h.packetCount;
    s.firstArrivalUs = nowUs;
    const std::size_t n = h.packetCount;
    if (s.data.size() < n * kVideoChunk) {
        s.data.resize(n * kVideoChunk);
    }
    if (s.received.size() < n) {
        s.received.resize(n);
        s.tries.resize(n);
        s.gapSeenUs.resize(n);
        s.lastNackUs.resize(n);
    }
    std::fill_n(s.received.begin(), n, std::uint8_t{0});
    std::fill_n(s.tries.begin(), n, std::uint8_t{0});
    std::fill_n(s.gapSeenUs.begin(), n, kNever);
    std::fill_n(s.lastNackUs.begin(), n, kNever);
}

void FrameAssembler::abandon(FrameSlot& s, LossReason reason) {
    s.state = SlotState::Abandoned;
    ++stats_.framesUnrecovered;
    output_.onFrameLost(s.frameId, reason);
    if (s.frameId == firstFrameId_) {
        enterAwaitingEpoch();  // Rule 9: nothing after the epoch's IDR can decode.
    }
}

void FrameAssembler::loseUntracked(std::uint32_t frameId) {
    ++stats_.framesUnrecovered;
    output_.onFrameLost(frameId, LossReason::NoSlot);
    if (frameId == firstFrameId_) {
        enterAwaitingEpoch();
    }
}

void FrameAssembler::enterAwaitingEpoch() {
    if (awaiting_ || !configured_) {
        return;
    }
    awaiting_ = true;
    for (FrameSlot& s : slots_) {
        if (s.state != SlotState::Free && s.state != SlotState::Abandoned) {
            ++stats_.discardedAwaiting;  // Complete frames too: they can't decode now.
        }
        freeSlot(s);
    }
    lastFinalized_ = newest_;
    output_.onAwaitingEpoch(epoch_);
}

void FrameAssembler::onPacket(const wire::VideoHeader& h, std::span<const std::uint8_t> payload,
                              std::uint64_t nowUs) {
    if (!configured_ || h.epoch != epoch_) {
        ++stats_.otherEpoch;
        return;
    }
    if (awaiting_) {
        ++stats_.discardedAwaiting;
        return;
    }
    // parseVideoDatagram already enforces these; checked again so a slot can never overflow.
    if (h.packetCount == 0 || h.packetIndex >= h.packetCount || payload.size() > kVideoChunk ||
        (h.packetIndex + 1 < h.packetCount && payload.size() != kVideoChunk) || payload.empty()) {
        ++stats_.inconsistent;
        return;
    }
    const std::uint32_t f = h.frameId;
    if (!wire::isNewer(f, lastFinalized_)) {
        ++stats_.late;  // Rule 1
        return;
    }

    // Keep the window within kSlots frames: frames that no longer fit are finalized now,
    // oldest first (rule 2: missing ones count as unrecovered). Sweeping in order means every
    // older frame is already finalized when a slot is examined, so a slot is "tracked" exactly
    // when it is in use for that frame_id.
    if (f - lastFinalized_ > kSlots) {
        const std::uint32_t cutoff = f - static_cast<std::uint32_t>(kSlots);
        while (lastFinalized_ != cutoff && !awaiting_) {
            const std::uint32_t id = lastFinalized_ + 1;
            FrameSlot& s = slotFor(id);
            const bool tracked = s.state != SlotState::Free && s.frameId == id;
            if (tracked && s.state == SlotState::Complete) {
                if (output_.tryQueueFrame(id, s.keyframe, std::span(s.data).first(s.frameBytes()),
                                          s.completeUs) == EmitResult::Queued) {
                    ++stats_.framesEmitted;
                } else {
                    abandon(s, LossReason::NoSlot);
                }
            } else if (tracked && s.state != SlotState::Abandoned) {
                abandon(s, LossReason::NoSlot);
            } else if (!tracked) {
                loseUntracked(id);
            }
            if (!awaiting_) {
                freeSlot(s);
                lastFinalized_ = id;
            }
        }
        if (awaiting_) {
            ++stats_.discardedAwaiting;  // This packet.
            return;
        }
        if (!wire::isNewer(newest_, lastFinalized_)) {
            newest_ = lastFinalized_;
        }
    }

    // Rule 2: placeholders for the gap; every older frame now has a newer packet.
    for (std::uint32_t id = lastFinalized_ + 1; id != f; ++id) {
        FrameSlot& s = slotFor(id);
        if (s.state == SlotState::Free || s.frameId != id) {
            makePlaceholder(s, id, nowUs);
        } else if (s.newerFrameSeenUs == kNever) {
            s.newerFrameSeenUs = nowUs;
        }
    }
    if (wire::isNewer(f, newest_)) {
        newest_ = f;
    }

    // Rule 3-4.
    FrameSlot& s = slotFor(f);
    if (s.frameId != f || s.state == SlotState::Free || s.state == SlotState::Placeholder) {
        startFrame(s, h, nowUs);
    } else if (s.state == SlotState::Abandoned) {
        ++stats_.late;
        return;
    } else if (s.state == SlotState::Complete) {
        ++stats_.duplicates;
        return;
    } else if (s.packetCount != h.packetCount || s.keyframe != h.keyframe()) {
        ++stats_.inconsistent;
        return;
    }
    const std::uint16_t i = h.packetIndex;
    if (s.received[i]) {
        ++stats_.duplicates;
        return;
    }
    std::memcpy(s.data.data() + std::size_t{i} * kVideoChunk, payload.data(), payload.size());
    s.received[i] = 1;
    ++s.receivedCount;
    ++stats_.packets;
    if (s.tries[i] > 0) {
        ++stats_.recovered;
    }
    if (i + 1 == s.packetCount) {
        s.lastLength = static_cast<std::uint16_t>(payload.size());
    }
    if (static_cast<int>(i) > s.maxIndexSeen) {
        for (int j = s.maxIndexSeen + 1; j < i; ++j) {
            if (!s.received[static_cast<std::size_t>(j)]) {
                s.gapSeenUs[static_cast<std::size_t>(j)] = nowUs;
            }
        }
        s.maxIndexSeen = i;
    }
    s.lastProgressUs = nowUs;

    if (s.receivedCount == s.packetCount) {
        s.state = SlotState::Complete;
        s.completeUs = nowUs;
        if (s.keyframe) {
            // Rule 9: a newer keyframe makes every older incomplete frame pointless.
            for (std::uint32_t id = lastFinalized_ + 1; id != f; ++id) {
                FrameSlot& older = slotFor(id);
                if (older.active()) {
                    abandon(older, LossReason::OlderThanKeyframe);
                    if (awaiting_) {
                        return;
                    }
                }
            }
        }
    }
    tryEmit(nowUs);
}

void FrameAssembler::tryEmit(std::uint64_t nowUs) {
    // Rule 5: strictly in frame_id order, starting at lastFinalized + 1.
    while (!awaiting_ && wire::isNewer(newest_, lastFinalized_)) {
        const std::uint32_t id = lastFinalized_ + 1;
        FrameSlot& s = slotFor(id);
        if (s.state == SlotState::Abandoned) {
            freeSlot(s);
            lastFinalized_ = id;
            continue;
        }
        if (s.state != SlotState::Complete) {
            return;  // Still being assembled or repaired.
        }
        const EmitResult r = output_.tryQueueFrame(
            id, s.keyframe, std::span(s.data).first(s.frameBytes()), s.completeUs);
        if (r == EmitResult::Queued) {
            ++stats_.framesEmitted;
            freeSlot(s);
            lastFinalized_ = id;
            continue;
        }
        if (r == EmitResult::NoBuffer) {
            ++stats_.decoderWaits;
            if (s.emitWaitSinceUs == kNever) {
                s.emitWaitSinceUs = nowUs;
            }
            if (!elapsed(s.emitWaitSinceUs, nowUs, timing_.decoderInputWaitUs)) {
                return;  // Retried on the next tick.
            }
            abandon(s, LossReason::DecoderBusy);
        } else {
            abandon(s, LossReason::DecoderRefused);
        }
    }
}

void FrameAssembler::giveUps(std::uint64_t nowUs) {
    for (std::uint32_t id = lastFinalized_ + 1; !awaiting_ && inWindow(id); ++id) {
        FrameSlot& s = slotFor(id);
        if (!s.active()) {
            continue;
        }
        const bool placeholder = s.state == SlotState::Placeholder;
        if (s.keyframe) {
            // Measured from the first packet (or creation), so a slowly progressing keyframe
            // isn't cut off at FRAME_GIVEUP.
            if (elapsed(placeholder ? s.createdUs : s.firstArrivalUs, nowUs,
                        timing_.keyframeGiveupUs)) {
                abandon(s, LossReason::GiveUp);
            }
        } else if (elapsed(placeholder ? s.createdUs : s.lastProgressUs, nowUs,
                           timing_.frameGiveupUs)) {
            abandon(s, LossReason::GiveUp);
        }
    }
}

void FrameAssembler::sendNacks(std::uint64_t nowUs) {
    wire::Nack nack;
    for (std::uint32_t id = lastFinalized_ + 1; inWindow(id); ++id) {
        FrameSlot& s = slotFor(id);
        if (s.active() && NackTracker::collect(s, nowUs, timing_, nack, stats_.nacks)) {
            nack.epoch = epoch_;
            output_.sendNack(nack);
        }
    }
}

void FrameAssembler::tick(std::uint64_t nowUs) {
    if (!configured_ || awaiting_) {
        return;
    }
    giveUps(nowUs);
    tryEmit(nowUs);
    if (!awaiting_) {
        sendNacks(nowUs);
    }
}

}  // namespace lanrd
