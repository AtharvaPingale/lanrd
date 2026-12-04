package dev.lanrd.client.media

import dev.lanrd.client.protocol.DECODER_INPUT_WAIT_FRAMES
import dev.lanrd.client.protocol.MAX_NACK_RANGES
import dev.lanrd.client.protocol.NACK_MAX_TRIES
import dev.lanrd.client.protocol.Nack
import dev.lanrd.client.protocol.VIDEO_CHUNK
import dev.lanrd.client.protocol.WHOLE_FRAME_COUNT
import dev.lanrd.client.protocol.WHOLE_FRAME_FIRST_INDEX

/**
 * NackTracker (PLAN.md 6.2.6 rules 6-8): the Kotlin port of common/src/nack_tracker.cpp, with
 * the same rules (DECISIONS.md D-042). Time is monotonic microseconds passed in by the caller.
 */
const val NEVER: Long = Long.MAX_VALUE
internal const val U32_MASK: Long = 0xFFFF_FFFFL

/** The timing constants of PLAN.md 5.1 in microseconds. */
data class AssemblerTiming(
    val nackHoldoffUs: Long = 1_000,
    val tailTimeoutUs: Long = 2_000,
    val nackRetryUs: Long = 3_000,
    val frameGiveupUs: Long = 10_000,
    val keyframeGiveupUs: Long = 250_000,
    val decoderInputWaitUs: Long = 33_333,
    val nackMaxTries: Int = NACK_MAX_TRIES,
) {
    companion object {
        /** NACK_RETRY = max(3 ms, 1.5 x min RTT); FRAME_GIVEUP = max(10 ms, 3 x NACK_RETRY). */
        fun forConditions(minRttUs: Long, fps: Int): AssemblerTiming {
            val retry = maxOf(3_000L, minRttUs * 3 / 2)
            return AssemblerTiming(
                nackRetryUs = retry,
                frameGiveupUs = maxOf(10_000L, 3 * retry),
                decoderInputWaitUs = if (fps > 0) DECODER_INPUT_WAIT_FRAMES * 1_000_000L / fps else 33_333,
            )
        }
    }
}

enum class SlotState { FREE, PLACEHOLDER, PARTIAL, COMPLETE, ABANDONED }

/** One assembler slot. Buffers grow on demand and never shrink. */
class FrameSlot {
    var state = SlotState.FREE
    var frameId = 0L
    var keyframe = false
    var packetCount = 0 // 0 for a placeholder.
    var receivedCount = 0
    var maxIndexSeen = -1
    var lastLength = 0
    var createdUs = 0L
    var firstArrivalUs = NEVER
    var lastProgressUs = 0L
    var newerFrameSeenUs = NEVER
    var completeUs = NEVER
    var emitWaitSinceUs = NEVER
    var frameNackTries = 0
    var frameLastNackUs = NEVER

    var data = ByteArray(0)
    var received = BooleanArray(0)
    var tries = IntArray(0)
    var gapSeenUs = LongArray(0)
    var lastNackUs = LongArray(0)

    val active: Boolean get() = state == SlotState.PLACEHOLDER || state == SlotState.PARTIAL
    val frameBytes: Int get() = if (packetCount == 0) 0 else (packetCount - 1) * VIDEO_CHUNK + lastLength
}

class NackCounts {
    var nackPackets = 0L
    var packetsRequested = 0L
    /** Packets NACKed at least once: the packets found missing. */
    var distinctRequested = 0L
    var wholeFrameRequests = 0L
}

internal fun elapsed(since: Long, nowUs: Long, durationUs: Long): Boolean =
    since != NEVER && nowUs >= since && nowUs - since >= durationUs

object NackTracker {
    /**
     * Builds the NACK for [slot] at [nowUs] into [out] (epoch left to the caller), if any index
     * (or, for a placeholder, the whole frame) is eligible, and records the request in the slot.
     */
    fun collect(slot: FrameSlot, nowUs: Long, timing: AssemblerTiming, out: Nack, counts: NackCounts): Boolean {
        out.clear()
        out.frameId = slot.frameId
        if (slot.state == SlotState.PLACEHOLDER) {
            // Rule 7: WHOLE_FRAME once a newer frame's packet arrived NACK_HOLDOFF ago.
            if (!elapsed(slot.newerFrameSeenUs, nowUs, timing.nackHoldoffUs) ||
                slot.frameNackTries >= timing.nackMaxTries ||
                (slot.frameLastNackUs != NEVER && !elapsed(slot.frameLastNackUs, nowUs, timing.nackRetryUs))
            ) {
                return false
            }
            slot.frameNackTries++
            slot.frameLastNackUs = nowUs
            out.addRange(WHOLE_FRAME_FIRST_INDEX, WHOLE_FRAME_COUNT)
            counts.nackPackets++
            counts.wholeFrameRequests++
            return true
        }
        if (slot.state != SlotState.PARTIAL) return false

        // Rule 6.
        val allEligible = elapsed(slot.newerFrameSeenUs, nowUs, timing.nackHoldoffUs) ||
            elapsed(slot.lastProgressUs, nowUs, timing.tailTimeoutUs)
        var open = -1
        for (i in 0 until slot.packetCount) {
            if (slot.received[i]) {
                open = -1
                continue
            }
            val eligible = allEligible || elapsed(slot.gapSeenUs[i], nowUs, timing.nackHoldoffUs)
            val retryOk = slot.lastNackUs[i] == NEVER || elapsed(slot.lastNackUs[i], nowUs, timing.nackRetryUs)
            if (!eligible || !retryOk || slot.tries[i] >= timing.nackMaxTries) {
                open = -1
                continue
            }
            if (open >= 0) {
                out.count[open]++
            } else if (out.rangeCount < MAX_NACK_RANGES) {
                open = out.rangeCount
                out.addRange(i, 1)
            } else {
                break // Rule 8: one NACK per frame per tick; the rest waits.
            }
            if (slot.tries[i]++ == 0) counts.distinctRequested++
            slot.lastNackUs[i] = nowUs
            counts.packetsRequested++
        }
        if (out.rangeCount == 0) return false
        counts.nackPackets++
        return true
    }
}
