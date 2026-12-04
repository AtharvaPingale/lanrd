package dev.lanrd.client.media

import dev.lanrd.client.protocol.Nack
import dev.lanrd.client.protocol.VIDEO_CHUNK
import dev.lanrd.client.protocol.VIDEO_FLAG_KEYFRAME
import dev.lanrd.client.protocol.VIDEO_FLAG_LAST
import dev.lanrd.client.protocol.VideoHeader
import dev.lanrd.client.protocol.WHOLE_FRAME_COUNT
import kotlin.test.BeforeTest
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** The same cases as host/tests/frame_assembler_test.cpp (PLAN.md 9.1), on a fake clock. */
private data class Range(val first: Int, val count: Int)

private val WHOLE = Range(0, WHOLE_FRAME_COUNT)

private class Out : AssemblerOutput {
    val results = ArrayDeque<EmitResult>()
    val emitted = mutableListOf<Triple<Long, Boolean, ByteArray>>()
    val nacks = mutableListOf<Pair<Long, List<Range>>>()
    val nackEpochs = mutableListOf<Int>()
    val lost = mutableListOf<Pair<Long, LossReason>>()
    val awaiting = mutableListOf<Int>()

    override fun tryQueueFrame(frameId: Long, keyframe: Boolean, data: ByteArray, len: Int, completeUs: Long): EmitResult {
        val r = results.removeFirstOrNull() ?: EmitResult.QUEUED
        if (r == EmitResult.QUEUED) emitted.add(Triple(frameId, keyframe, data.copyOf(len)))
        return r
    }
    override fun sendNack(nack: Nack) {
        nacks.add(nack.frameId to (0 until nack.rangeCount).map { Range(nack.firstIndex[it], nack.count[it]) })
        nackEpochs.add(nack.epoch)
    }
    override fun onFrameLost(frameId: Long, reason: LossReason) {
        lost.add(frameId to reason)
    }
    override fun onAwaitingEpoch(epoch: Int) {
        awaiting.add(epoch)
    }

    fun ids() = emitted.map { it.first }
    fun takeRanges(frameId: Long): List<Range> {
        val mine = nacks.filter { it.first == frameId }
        nacks.removeAll(mine)
        return mine.flatMap { it.second }
    }
}

private const val LAST = 500

class FrameAssemblerTest {
    private val out = Out()
    private val timing = AssemblerTiming()
    private val a = FrameAssembler(out, timing)
    private var now = 1_000_000L

    @BeforeTest
    fun setUp() = a.reset(1, 0)

    private fun payload(frameId: Long, index: Int, count: Int): ByteArray {
        val b = ByteArray(if (index + 1 == count) LAST else VIDEO_CHUNK)
        for (i in b.indices) b[i] = (frameId * 31 + index * 7 + i).toByte()
        return b
    }
    private fun frame(frameId: Long, count: Int): ByteArray =
        (0 until count).map { payload(frameId, it, count) }.reduce { x, y -> x + y }

    private fun pkt(frameId: Long, index: Int, count: Int = 3, key: Boolean = false, epoch: Int = 1) {
        val h = VideoHeader(
            flags = (if (key) VIDEO_FLAG_KEYFRAME else 0) or (if (index + 1 == count) VIDEO_FLAG_LAST else 0),
            epoch = epoch, frameId = frameId, packetIndex = index, packetCount = count,
        )
        val p = payload(frameId, index, count)
        a.onPacket(h, p, 0, p.size, now)
    }
    private fun whole(frameId: Long, count: Int = 3, key: Boolean = false) {
        for (i in 0 until count) pkt(frameId, i, count, key)
    }
    private fun at(us: Long) {
        now = us
        a.tick(now)
    }
    private fun after(us: Long) = at(now + us)

    @Test
    fun timingDerivedFromRttAndFps() {
        var t = AssemblerTiming.forConditions(1000, 60)
        assertEquals(3000, t.nackRetryUs)
        assertEquals(10000, t.frameGiveupUs)
        assertEquals(33333, t.decoderInputWaitUs)
        t = AssemblerTiming.forConditions(4000, 120)
        assertEquals(6000, t.nackRetryUs)
        assertEquals(18000, t.frameGiveupUs)
        assertEquals(16666, t.decoderInputWaitUs)
    }

    @Test
    fun inOrderFramesAreEmittedWithTheirBytes() {
        whole(0, 3, key = true)
        whole(1, 1)
        whole(2, 5)
        assertEquals(listOf(0L, 1L, 2L), out.ids())
        assertContentEquals(frame(0, 3), out.emitted[0].third)
        assertTrue(out.emitted[0].second)
        assertContentEquals(frame(2, 5), out.emitted[2].third)
        assertFalse(out.emitted[2].second)
        after(100_000)
        assertTrue(out.nacks.isEmpty())
        assertEquals(9, a.stats.packets)
        assertEquals(2, a.lastFinalized)
    }

    @Test
    fun reorderingWithinAFrameNeedsNoNack() {
        whole(0, 1, key = true)
        pkt(1, 2)
        pkt(1, 0)
        after(500)
        pkt(1, 1)
        assertEquals(listOf(0L, 1L), out.ids())
        assertContentEquals(frame(1, 3), out.emitted[1].third)
        assertTrue(out.nacks.isEmpty())
    }

    @Test
    fun aMissingMiddlePacketIsNackedAfterTheHoldoff() {
        whole(0, 1, key = true)
        pkt(1, 0, 4)
        pkt(1, 2, 4)
        pkt(1, 3, 4)
        at(now + timing.nackHoldoffUs - 1)
        assertTrue(out.nacks.isEmpty())
        after(1)
        assertEquals(listOf(1), out.nackEpochs)
        assertEquals(listOf(Range(1, 1)), out.takeRanges(1))
        pkt(1, 1, 4)
        assertEquals(1, a.stats.recovered)
        assertEquals(listOf(0L, 1L), out.ids())
    }

    @Test
    fun tailLossIsNackedAfterTheTailTimeout() {
        whole(0, 1, key = true)
        pkt(1, 0)
        pkt(1, 1)
        at(now + timing.tailTimeoutUs - 1)
        assertTrue(out.nacks.isEmpty())
        after(1)
        assertEquals(listOf(Range(2, 1)), out.takeRanges(1))
    }

    @Test
    fun aPacketOfANewerFrameMakesTheTailEligible() {
        whole(0, 1, key = true)
        pkt(1, 0)
        pkt(2, 0)
        after(timing.nackHoldoffUs)
        assertEquals(listOf(Range(1, 2)), out.takeRanges(1))
    }

    @Test
    fun retriesAreSpacedAndCappedAtNackMaxTries() {
        whole(0, 1, key = true)
        pkt(1, 0)
        pkt(1, 2)
        after(timing.nackHoldoffUs)
        assertEquals(1, out.takeRanges(1).size)
        after(timing.nackRetryUs - 1)
        assertTrue(out.nacks.isEmpty())
        after(1)
        assertEquals(1, out.takeRanges(1).size)
        after(timing.nackRetryUs)
        assertEquals(1, out.takeRanges(1).size)
        after(timing.nackRetryUs)
        assertTrue(out.nacks.isEmpty())
        assertEquals(3, a.stats.nacks.packetsRequested)
    }

    @Test
    fun missingIndicesAreCoalescedIntoRanges() {
        whole(0, 1, key = true)
        for (i in listOf(0, 4, 6, 9)) pkt(1, i, 10)
        after(timing.tailTimeoutUs)
        assertEquals(1, out.nacks.size)
        assertEquals(listOf(Range(1, 3), Range(5, 1), Range(7, 2)), out.takeRanges(1))
    }

    @Test
    fun aCompleteFrameWaitsForAnOlderFrameUnderRepair() {
        whole(0, 1, key = true)
        pkt(1, 0)
        pkt(1, 2)
        whole(2)
        assertEquals(listOf(0L), out.ids())
        after(timing.nackHoldoffUs)
        assertEquals(listOf(Range(1, 1)), out.takeRanges(1))
        pkt(1, 1)
        assertEquals(listOf(0L, 1L, 2L), out.ids())
    }

    @Test
    fun aFrameIsAbandonedAfterFrameGiveupWithoutProgress() {
        whole(0, 1, key = true)
        pkt(1, 0)
        whole(2)
        at(now + timing.frameGiveupUs - 1)
        assertTrue(out.lost.isEmpty())
        after(1)
        assertEquals(listOf(1L to LossReason.GIVE_UP), out.lost)
        assertEquals(listOf(0L, 2L), out.ids())
        assertEquals(1, a.stats.framesUnrecovered)
        pkt(1, 1)
        assertEquals(1, a.stats.late)
        assertFalse(a.awaitingEpoch)
    }

    @Test
    fun aProgressingKeyframeIsNotCutOffAtFrameGiveup() {
        whole(0, 1, key = true)
        val count = 20
        for (i in 0 until count - 1) {
            pkt(1, i, count, key = true)
            after(8000)
        }
        assertTrue(out.lost.isEmpty())
        pkt(1, count - 1, count, key = true)
        assertEquals(listOf(0L, 1L), out.ids())
    }

    @Test
    fun keyframeGiveupCountsFromTheFirstPacket() {
        whole(0, 1, key = true)
        val count = 60
        val first = now
        var i = 0
        while (now + 8000 < first + timing.keyframeGiveupUs) {
            pkt(1, i++, count, key = true)
            after(8000)
        }
        assertTrue(out.lost.isEmpty())
        pkt(1, i++, count, key = true)
        at(first + timing.keyframeGiveupUs)
        assertEquals(listOf(1L to LossReason.GIVE_UP), out.lost)
    }

    @Test
    fun aStuckKeyframeIsAbandonedAtKeyframeGiveup() {
        whole(0, 1, key = true)
        pkt(1, 0, 3, key = true)
        val first = now
        at(first + timing.keyframeGiveupUs - 1)
        assertTrue(out.lost.isEmpty())
        at(first + timing.keyframeGiveupUs)
        assertEquals(1L, out.lost.single().first)
    }

    @Test
    fun olderSlotsAreAbandonedWhenANewerKeyframeCompletes() {
        whole(0, 1, key = true)
        pkt(1, 0)
        whole(2)
        pkt(3, 0)
        whole(4, 2, key = true)
        assertEquals(listOf(1L to LossReason.OLDER_THAN_KEYFRAME, 3L to LossReason.OLDER_THAN_KEYFRAME), out.lost)
        assertEquals(listOf(0L, 2L, 4L), out.ids())
    }

    @Test
    fun otherEpochPacketsAreDropped() {
        pkt(0, 0, 1, key = true, epoch = 2)
        assertTrue(out.emitted.isEmpty())
        assertEquals(1, a.stats.otherEpoch)
        a.reset(2, 50)
        pkt(50, 0, 1, key = true, epoch = 2)
        pkt(51, 0, 1, key = false, epoch = 1)
        assertEquals(listOf(50L), out.ids())
        assertEquals(2, a.stats.otherEpoch)
    }

    @Test
    fun frameIdWrapsAround() {
        a.reset(1, 0xFFFFFFFEL)
        whole(0xFFFFFFFEL, 2, key = true)
        whole(0xFFFFFFFFL, 2)
        pkt(1, 0)
        pkt(1, 1)
        pkt(1, 2)
        assertEquals(listOf(0xFFFFFFFEL, 0xFFFFFFFFL), out.ids())
        after(timing.nackHoldoffUs)
        assertEquals(1, out.nacks.size)
        assertEquals(listOf(WHOLE), out.takeRanges(0))
        whole(0, 1)
        assertEquals(listOf(0xFFFFFFFEL, 0xFFFFFFFFL, 0L, 1L), out.ids())
        pkt(0xFFFFFFFFL, 0, 2)
        assertEquals(1, a.stats.late)
    }

    @Test
    fun aPlaceholderGetsWholeFrameNacksThenGivesUp() {
        whole(0, 1, key = true)
        whole(2)
        after(timing.nackHoldoffUs)
        assertEquals(listOf(WHOLE), out.takeRanges(1))
        after(timing.nackRetryUs)
        assertEquals(listOf(WHOLE), out.takeRanges(1))
        after(timing.nackRetryUs)
        assertEquals(listOf(WHOLE), out.takeRanges(1))
        after(timing.nackRetryUs)
        assertTrue(out.nacks.isEmpty())
        assertEquals(3, a.stats.nacks.wholeFrameRequests)
        assertEquals(listOf(1L to LossReason.GIVE_UP), out.lost)
        assertEquals(listOf(0L, 2L), out.ids())
    }

    @Test
    fun aPlaceholderBecomesANormalFrameOnItsFirstPacket() {
        whole(0, 1, key = true)
        whole(2)
        after(timing.nackHoldoffUs)
        out.nacks.clear()
        pkt(1, 0, 2)
        after(timing.nackHoldoffUs)
        assertEquals(listOf(Range(1, 1)), out.takeRanges(1))
        pkt(1, 1, 2)
        assertEquals(listOf(0L, 1L, 2L), out.ids())
    }

    @Test
    fun losingTheFirstFrameEntersAwaitingEpoch() {
        pkt(0, 0, 3, key = true)
        whole(1)
        at(now + timing.keyframeGiveupUs)
        assertEquals(listOf(1), out.awaiting)
        assertTrue(a.awaitingEpoch)
        assertTrue(out.emitted.isEmpty())
        assertEquals(1, a.stats.framesUnrecovered)
        assertEquals(1, a.stats.discardedAwaiting)
        whole(2)
        assertEquals(4, a.stats.discardedAwaiting)
        assertEquals(1, a.stats.framesUnrecovered)
        a.reset(2, 3)
        assertFalse(a.awaitingEpoch)
        pkt(3, 0, 1, key = true, epoch = 2)
        assertEquals(listOf(3L), out.ids())
    }

    @Test
    fun externalAwaitingEpochDiscardsCompleteFrames() {
        whole(0, 1, key = true)
        pkt(1, 0)
        whole(2)
        a.enterAwaitingEpoch()
        assertEquals(1, out.awaiting.size)
        assertEquals(2, a.stats.discardedAwaiting)
        assertEquals(listOf(0L), out.ids())
        after(100_000)
        assertTrue(out.nacks.isEmpty())
    }

    @Test
    fun aFrameFarAheadPushesOlderFramesOutOfTheWindow() {
        whole(0, 1, key = true)
        pkt(1, 0)
        whole(2)
        pkt(20, 0, 1)
        assertEquals(listOf(0L, 2L), out.ids())
        assertEquals(11, a.stats.framesUnrecovered)
        assertEquals(12, a.lastFinalized)
        after(timing.nackHoldoffUs)
        assertEquals(7, out.nacks.size)
        for (id in 13L until 20L) whole(id, 1)
        assertEquals(20L, out.ids().last())
    }

    @Test
    fun latePacketsDuplicatesAndInconsistentCountsAreDropped() {
        whole(0, 1, key = true)
        pkt(0, 0, 1, key = true)
        assertEquals(1, a.stats.late)
        pkt(1, 0, 3)
        pkt(1, 0, 3)
        assertEquals(1, a.stats.duplicates)
        pkt(1, 1, 4)
        pkt(1, 1, 3, key = true)
        assertEquals(2, a.stats.inconsistent)
        val h = VideoHeader(epoch = 1, frameId = 1, packetIndex = 0, packetCount = 3)
        a.onPacket(h, ByteArray(1201), 0, 1201, now)
        a.onPacket(h, ByteArray(100), 0, 100, now)
        a.onPacket(h.copy(packetIndex = 3), ByteArray(10), 0, 10, now)
        assertEquals(5, a.stats.inconsistent)
    }

    @Test
    fun noBufferIsRetriedThenAbandonedAfterDecoderInputWait() {
        out.results.addAll(listOf(EmitResult.NO_BUFFER, EmitResult.NO_BUFFER))
        whole(0, 1, key = true)
        assertTrue(out.emitted.isEmpty())
        after(1000)
        assertTrue(out.emitted.isEmpty())
        after(1000)
        assertEquals(listOf(0L), out.ids())
        assertEquals(2, a.stats.decoderWaits)

        repeat(100) { out.results.add(EmitResult.NO_BUFFER) }
        whole(1)
        whole(2)
        after(timing.decoderInputWaitUs)
        assertEquals(1L to LossReason.DECODER_BUSY, out.lost.first())
        out.results.clear()
        after(1000)
        assertEquals(listOf(0L, 2L), out.ids())

        out.results.add(EmitResult.ABANDON)
        whole(3)
        assertEquals(3L to LossReason.DECODER_REFUSED, out.lost.last())
        whole(4)
        assertEquals(listOf(0L, 2L, 4L), out.ids())
    }

    @Test
    fun nothingHappensBeforeTheFirstReset() {
        val o = Out()
        val fresh = FrameAssembler(o, AssemblerTiming())
        fresh.onPacket(VideoHeader(packetCount = 1), ByteArray(10), 0, 10, 0)
        fresh.tick(1_000_000)
        assertTrue(o.emitted.isEmpty())
        assertEquals(1, fresh.stats.otherEpoch)
    }
}
