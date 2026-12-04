package dev.lanrd.client.media

import dev.lanrd.client.protocol.ASSEMBLER_SLOTS
import dev.lanrd.client.protocol.Nack
import dev.lanrd.client.protocol.VIDEO_CHUNK
import dev.lanrd.client.protocol.VideoHeader
import dev.lanrd.client.protocol.isNewer

enum class EmitResult { QUEUED, NO_BUFFER, ABANDON }

enum class LossReason { NO_SLOT, GIVE_UP, OLDER_THAN_KEYFRAME, DECODER_BUSY, DECODER_REFUSED }

interface AssemblerOutput {
    /** A complete access unit in frame_id order: `data[0, len)`. */
    fun tryQueueFrame(frameId: Long, keyframe: Boolean, data: ByteArray, len: Int, completeUs: Long): EmitResult

    fun sendNack(nack: Nack)

    fun onFrameLost(frameId: Long, reason: LossReason) {}

    /** Rule 10: send RESTART_ENCODER(epoch) and repeat it until a new epoch arrives. */
    fun onAwaitingEpoch(epoch: Int) {}
}

class AssemblerStats {
    var packets = 0L
    var duplicates = 0L
    var late = 0L
    var otherEpoch = 0L
    var inconsistent = 0L
    var recovered = 0L
    var framesEmitted = 0L
    var framesUnrecovered = 0L
    var discardedAwaiting = 0L
    var decoderWaits = 0L
    val nacks = NackCounts()
}

/**
 * FrameAssembler (PLAN.md 6.2.6): the Kotlin port of common/src/frame_assembler.cpp, with the
 * same rules (DECISIONS.md D-042). The window (lastFinalized, newest] never spans more than
 * [SLOTS] frames, so a frame's slot is frame_id % SLOTS. frame_id is a u32 held in a Long
 * (D-031); every "+ 1" wraps with [U32_MASK]. Pure: time comes in as monotonic µs; video-rx only.
 */
class FrameAssembler(private val output: AssemblerOutput, var timing: AssemblerTiming) {
    companion object {
        const val SLOTS = ASSEMBLER_SLOTS
    }

    private val slots = Array(SLOTS) { FrameSlot() }
    private val nack = Nack()
    private var configured = false
    var awaitingEpoch = false
        private set
    var epoch = 0
        private set
    private var firstFrameId = 0L
    var lastFinalized = 0L
        private set
    private var newest = 0L
    val stats = AssemblerStats()

    private fun next(id: Long) = (id + 1) and U32_MASK
    private fun slotFor(id: Long) = slots[(id % SLOTS).toInt()]
    private fun inWindow(id: Long) = isNewer(id, lastFinalized) && !isNewer(id, newest)

    /** STREAM_CONFIG: clear every slot; lastFinalized = firstFrameId - 1; leave awaiting-epoch. */
    fun reset(epoch: Int, firstFrameId: Long) {
        for (s in slots) free(s)
        configured = true
        awaitingEpoch = false
        this.epoch = epoch
        this.firstFrameId = firstFrameId
        lastFinalized = (firstFrameId - 1) and U32_MASK
        newest = lastFinalized
    }

    private fun free(s: FrameSlot) {
        s.state = SlotState.FREE
        s.packetCount = 0
        s.receivedCount = 0
    }

    private fun makePlaceholder(s: FrameSlot, id: Long, nowUs: Long) {
        s.state = SlotState.PLACEHOLDER
        s.frameId = id
        s.keyframe = id == firstFrameId
        s.packetCount = 0
        s.receivedCount = 0
        s.maxIndexSeen = -1
        s.lastLength = 0
        s.createdUs = nowUs
        s.firstArrivalUs = NEVER
        s.lastProgressUs = nowUs
        s.newerFrameSeenUs = nowUs // It exists because a newer frame's packet arrived.
        s.completeUs = NEVER
        s.emitWaitSinceUs = NEVER
        s.frameNackTries = 0
        s.frameLastNackUs = NEVER
    }

    private fun startFrame(s: FrameSlot, h: VideoHeader, nowUs: Long) {
        if (s.state != SlotState.PLACEHOLDER) {
            makePlaceholder(s, h.frameId, nowUs)
            s.newerFrameSeenUs = NEVER // A brand-new frame: nothing newer seen yet.
        }
        s.state = SlotState.PARTIAL
        s.keyframe = h.keyframe
        s.packetCount = h.packetCount
        s.firstArrivalUs = nowUs
        val n = h.packetCount
        if (s.data.size < n * VIDEO_CHUNK) s.data = ByteArray(n * VIDEO_CHUNK)
        if (s.received.size < n) {
            s.received = BooleanArray(n)
            s.tries = IntArray(n)
            s.gapSeenUs = LongArray(n)
            s.lastNackUs = LongArray(n)
        }
        s.received.fill(false, 0, n)
        s.tries.fill(0, 0, n)
        s.gapSeenUs.fill(NEVER, 0, n)
        s.lastNackUs.fill(NEVER, 0, n)
    }

    private fun abandon(s: FrameSlot, reason: LossReason) {
        s.state = SlotState.ABANDONED
        stats.framesUnrecovered++
        output.onFrameLost(s.frameId, reason)
        if (s.frameId == firstFrameId) enterAwaitingEpoch() // Rule 9.
    }

    private fun loseUntracked(id: Long) {
        stats.framesUnrecovered++
        output.onFrameLost(id, LossReason.NO_SLOT)
        if (id == firstFrameId) enterAwaitingEpoch()
    }

    /** Rule 10, also from outside: the stall detector or a decoder reset. */
    fun enterAwaitingEpoch() {
        if (awaitingEpoch || !configured) return
        awaitingEpoch = true
        for (s in slots) {
            if (s.state != SlotState.FREE && s.state != SlotState.ABANDONED) stats.discardedAwaiting++
            free(s)
        }
        lastFinalized = newest
        output.onAwaitingEpoch(epoch)
    }

    /** A packet that passed parsing, the replay check and decryption: payload `buf[off, off+len)`. */
    fun onPacket(h: VideoHeader, buf: ByteArray, off: Int, len: Int, nowUs: Long) {
        if (!configured || h.epoch != epoch) {
            stats.otherEpoch++
            return
        }
        if (awaitingEpoch) {
            stats.discardedAwaiting++
            return
        }
        if (h.packetCount == 0 || h.packetIndex >= h.packetCount || len > VIDEO_CHUNK || len <= 0 ||
            (h.packetIndex + 1 < h.packetCount && len != VIDEO_CHUNK)
        ) {
            stats.inconsistent++
            return
        }
        val f = h.frameId
        if (!isNewer(f, lastFinalized)) {
            stats.late++ // Rule 1
            return
        }

        // Keep the window within SLOTS frames, finalizing what no longer fits (rule 2).
        if (((f - lastFinalized) and U32_MASK) > SLOTS) {
            val cutoff = (f - SLOTS) and U32_MASK
            while (lastFinalized != cutoff && !awaitingEpoch) {
                val id = next(lastFinalized)
                val s = slotFor(id)
                val tracked = s.state != SlotState.FREE && s.frameId == id
                if (tracked && s.state == SlotState.COMPLETE) {
                    if (output.tryQueueFrame(id, s.keyframe, s.data, s.frameBytes, s.completeUs) == EmitResult.QUEUED) {
                        stats.framesEmitted++
                    } else {
                        abandon(s, LossReason.NO_SLOT)
                    }
                } else if (tracked && s.state != SlotState.ABANDONED) {
                    abandon(s, LossReason.NO_SLOT)
                } else if (!tracked) {
                    loseUntracked(id)
                }
                if (!awaitingEpoch) {
                    free(s)
                    lastFinalized = id
                }
            }
            if (awaitingEpoch) {
                stats.discardedAwaiting++
                return
            }
            if (!isNewer(newest, lastFinalized)) newest = lastFinalized
        }

        // Rule 2: placeholders for the gap; every older frame now has a newer packet.
        var id = next(lastFinalized)
        while (id != f) {
            val s = slotFor(id)
            if (s.state == SlotState.FREE || s.frameId != id) {
                makePlaceholder(s, id, nowUs)
            } else if (s.newerFrameSeenUs == NEVER) {
                s.newerFrameSeenUs = nowUs
            }
            id = next(id)
        }
        if (isNewer(f, newest)) newest = f

        // Rules 3-4.
        val s = slotFor(f)
        when {
            s.frameId != f || s.state == SlotState.FREE || s.state == SlotState.PLACEHOLDER -> startFrame(s, h, nowUs)
            s.state == SlotState.ABANDONED -> {
                stats.late++
                return
            }
            s.state == SlotState.COMPLETE -> {
                stats.duplicates++
                return
            }
            s.packetCount != h.packetCount || s.keyframe != h.keyframe -> {
                stats.inconsistent++
                return
            }
        }
        val i = h.packetIndex
        if (s.received[i]) {
            stats.duplicates++
            return
        }
        System.arraycopy(buf, off, s.data, i * VIDEO_CHUNK, len)
        s.received[i] = true
        s.receivedCount++
        stats.packets++
        if (s.tries[i] > 0) stats.recovered++
        if (i + 1 == s.packetCount) s.lastLength = len
        if (i > s.maxIndexSeen) {
            for (j in s.maxIndexSeen + 1 until i) {
                if (!s.received[j]) s.gapSeenUs[j] = nowUs
            }
            s.maxIndexSeen = i
        }
        s.lastProgressUs = nowUs

        if (s.receivedCount == s.packetCount) {
            s.state = SlotState.COMPLETE
            s.completeUs = nowUs
            if (s.keyframe) {
                // Rule 9: a newer keyframe makes every older incomplete frame pointless.
                var o = next(lastFinalized)
                while (o != f) {
                    val older = slotFor(o)
                    if (older.active) {
                        abandon(older, LossReason.OLDER_THAN_KEYFRAME)
                        if (awaitingEpoch) return
                    }
                    o = next(o)
                }
            }
        }
        tryEmit(nowUs)
    }

    private fun tryEmit(nowUs: Long) {
        // Rule 5: strictly in frame_id order, from lastFinalized + 1.
        while (!awaitingEpoch && isNewer(newest, lastFinalized)) {
            val id = next(lastFinalized)
            val s = slotFor(id)
            if (s.state == SlotState.ABANDONED) {
                free(s)
                lastFinalized = id
                continue
            }
            if (s.state != SlotState.COMPLETE) return
            when (output.tryQueueFrame(id, s.keyframe, s.data, s.frameBytes, s.completeUs)) {
                EmitResult.QUEUED -> {
                    stats.framesEmitted++
                    free(s)
                    lastFinalized = id
                }
                EmitResult.NO_BUFFER -> {
                    stats.decoderWaits++
                    if (s.emitWaitSinceUs == NEVER) s.emitWaitSinceUs = nowUs
                    if (!elapsed(s.emitWaitSinceUs, nowUs, timing.decoderInputWaitUs)) return
                    abandon(s, LossReason.DECODER_BUSY)
                }
                EmitResult.ABANDON -> abandon(s, LossReason.DECODER_REFUSED)
            }
        }
    }

    private fun giveUps(nowUs: Long) {
        var id = next(lastFinalized)
        while (!awaitingEpoch && inWindow(id)) {
            val s = slotFor(id)
            if (s.active) {
                val placeholder = s.state == SlotState.PLACEHOLDER
                if (s.keyframe) {
                    // From the first packet (or creation): a slowly progressing keyframe survives.
                    if (elapsed(if (placeholder) s.createdUs else s.firstArrivalUs, nowUs, timing.keyframeGiveupUs)) {
                        abandon(s, LossReason.GIVE_UP)
                    }
                } else if (elapsed(if (placeholder) s.createdUs else s.lastProgressUs, nowUs, timing.frameGiveupUs)) {
                    abandon(s, LossReason.GIVE_UP)
                }
            }
            id = next(id)
        }
    }

    private fun sendNacks(nowUs: Long) {
        var id = next(lastFinalized)
        while (inWindow(id)) {
            val s = slotFor(id)
            if (s.active && NackTracker.collect(s, nowUs, timing, nack, stats.nacks)) {
                nack.epoch = epoch
                output.sendNack(nack)
            }
            id = next(id)
        }
    }

    /** Give-ups, pending emission and NACKs. */
    fun tick(nowUs: Long) {
        if (!configured || awaitingEpoch) return
        giveUps(nowUs)
        tryEmit(nowUs)
        if (!awaitingEpoch) sendNacks(nowUs)
    }
}
