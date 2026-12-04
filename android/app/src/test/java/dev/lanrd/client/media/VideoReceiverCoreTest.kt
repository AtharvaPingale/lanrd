package dev.lanrd.client.media

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.crypto.SessionKeys
import dev.lanrd.client.protocol.CLIENT_UDP_HEADER_SIZE
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ClientUdpHeader
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.Nack
import dev.lanrd.client.protocol.StreamConfig
import dev.lanrd.client.protocol.VIDEO_CHUNK
import dev.lanrd.client.protocol.VIDEO_FLAG_KEYFRAME
import dev.lanrd.client.protocol.VIDEO_FLAG_LAST
import dev.lanrd.client.protocol.VIDEO_HEADER_SIZE
import dev.lanrd.client.protocol.VideoHeader
import dev.lanrd.client.protocol.decodeNack
import dev.lanrd.client.protocol.parseClientUdpDatagram
import dev.lanrd.client.protocol.writeVideoHeader
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class VideoReceiverCoreTest {
    private fun key(b: Int) = ByteArray(16) { b.toByte() }
    private val keys = SessionKeys(key(1), key(2), key(3), key(4), key(5))
    private val videoSealer = AeadChannel(keys.forChannel(Channel.VIDEO), Channel.VIDEO)
    private val nackOpener = AeadChannel(keys.forChannel(Channel.NACK), Channel.NACK)

    private val frames = mutableListOf<Pair<ByteArray, Boolean>>()
    private val sent = mutableListOf<ByteArray>()
    private val restarts = mutableListOf<Int>()
    private var codecResets = 0L
    private var seq = 0L
    private var now = 1_000_000L
    private var lastRender = 0L
    private val nets = mutableListOf<Pair<Long, Long>>()

    private val core = VideoReceiverCore(
        keys,
        sink = { data, len, _, key -> frames.add(data.copyOf(len) to key); EmitResult.QUEUED },
        out = { buf, off, len -> sent.add(buf.copyOfRange(off, off + len)) },
        sendRestart = { restarts.add(it) },
        codecResetCount = { codecResets },
        lastRenderUs = { lastRender },
        onFrameNet = { complete, hostTs -> nets.add(complete to hostTs) },
    )

    private fun config(epoch: Int, first: Long) =
        StreamConfig(epoch, first, 1920, 1080, 60, 20000, inputPort = 9001)

    private fun payload(frameId: Long, index: Int, count: Int) =
        ByteArray(if (index + 1 == count) 100 else VIDEO_CHUNK) { (frameId + index + it).toByte() }

    /** A sealed video datagram, as the host builds it. */
    private fun datagram(epoch: Int, frameId: Long, index: Int, count: Int, key: Boolean = false, s: Long = seq++): ByteArray {
        val p = payload(frameId, index, count)
        val h = VideoHeader(
            (if (key) VIDEO_FLAG_KEYFRAME else 0) or (if (index + 1 == count) VIDEO_FLAG_LAST else 0),
            epoch, s, frameId, index, count, 0,
        )
        val d = ByteArray(VIDEO_HEADER_SIZE + p.size + GCM_TAG)
        writeVideoHeader(d, 0, h)
        assertTrue(videoSealer.seal(s, d, 0, VIDEO_HEADER_SIZE, p, 0, p.size, d, VIDEO_HEADER_SIZE))
        return d
    }

    private fun feed(d: ByteArray) = core.onDatagram(d, 0, d.size, now)

    private fun configure(epoch: Int, first: Long) {
        val ack = core.publishConfig(config(epoch, first))
        assertFalse(ack.isCompleted) // Only video-rx completes it, at the top of an iteration.
        core.beginIteration(now)
        assertTrue(ack.isCompleted)
    }

    @Test
    fun decryptsAndAssemblesFramesForTheCurrentEpoch() {
        feed(datagram(1, 0, 0, 1, key = true)) // Before any STREAM_CONFIG: dropped.
        assertTrue(frames.isEmpty())
        configure(1, 0)
        for (i in 0 until 3) feed(datagram(1, 0, i, 3, key = true))
        feed(datagram(2, 1, 0, 1)) // Another epoch.
        assertEquals(1, frames.size)
        assertTrue(frames[0].second)
        assertContentEquals((0 until 3).map { payload(0, it, 3) }.reduce { a, b -> a + b }, frames[0].first)
        assertEquals(2L, core.assembler.stats.otherEpoch)
    }

    @Test
    fun forgeriesNeverMoveTheWindowAndReplaysAreDropped() {
        configure(1, 0)
        val genuine = datagram(1, 0, 0, 1, key = true, s = 1L shl 40)
        val forged = genuine.copyOf().also { it[it.size - 1] = (it.last().toInt() xor 1).toByte() }
        feed(forged)
        assertEquals(1L, core.counters.aeadFailures)
        feed(genuine) // Same seq: still accepted, the forgery didn't commit it.
        assertEquals(1, frames.size)
        feed(genuine)
        assertEquals(1L, core.counters.replayed)
    }

    @Test
    fun missingPacketsAreNackedWithKNack() {
        configure(1, 0)
        feed(datagram(1, 0, 0, 1, key = true))
        feed(datagram(1, 1, 0, 3))
        feed(datagram(1, 1, 2, 3))
        now += 1000
        core.tick(now)
        assertEquals(1, sent.size)
        val d = sent[0]
        val h = ClientUdpHeader()
        assertTrue(parseClientUdpDatagram(d, 0, d.size, h))
        val plain = nackOpener.open(h.seq, d.copyOfRange(0, CLIENT_UDP_HEADER_SIZE), d.copyOfRange(CLIENT_UDP_HEADER_SIZE, d.size))!!
        val nack = Nack()
        assertTrue(decodeNack(plain, 0, plain.size, nack))
        assertEquals(1, nack.epoch)
        assertEquals(1L, nack.frameId)
        assertEquals(1, nack.rangeCount)
        assertEquals(1, nack.firstIndex[0])
        assertEquals(1, nack.count[0])
        assertEquals(1L, core.counters.nacksSent)
    }

    @Test
    fun aDecoderResetEntersAwaitingEpochAndRepeatsRestartUntilANewEpoch() {
        configure(3, 10)
        feed(datagram(3, 10, 0, 1, key = true))
        codecResets++
        core.beginIteration(now)
        assertEquals(listOf(3), restarts)
        assertTrue(core.assembler.awaitingEpoch)
        feed(datagram(3, 11, 0, 1))
        assertEquals(1, frames.size) // Discarded while awaiting.
        now += 1_999_000
        core.beginIteration(now)
        assertEquals(1, restarts.size)
        now += 1000
        core.beginIteration(now)
        assertEquals(listOf(3, 3), restarts) // Every RESTART_RESEND.
        configure(4, 12)
        assertFalse(core.assembler.awaitingEpoch)
        now += 5_000_000
        core.beginIteration(now)
        assertEquals(2, restarts.size)
        feed(datagram(4, 12, 0, 1, key = true))
        assertEquals(2, frames.size)
    }

    @Test
    fun losingTheFirstFrameAlsoSendsRestart() {
        configure(1, 0)
        feed(datagram(1, 0, 0, 3, key = true))
        now += 250_000
        core.tick(now)
        assertEquals(listOf(1), restarts)
    }

    @Test
    fun theStallDetectorFiresWhenPacketsArriveButNothingRenders() {
        configure(1, 0)
        // A healthy stream: every frame renders.
        for (f in 0L until 10L) {
            feed(datagram(1, f, 0, 1, key = f == 0L))
            lastRender = now
            now += 100_000
            core.beginIteration(now)
        }
        assertTrue(restarts.isEmpty())
        // Packets keep coming (one incomplete frame's worth at a time) but nothing renders.
        var f = 10L
        while (restarts.isEmpty() && now < lastRender + 3_000_000) {
            feed(datagram(1, f++, 0, 2))
            now += 50_000
            core.beginIteration(now)
        }
        assertEquals(listOf(1), restarts)
        assertEquals(1L, core.stalls)
        assertTrue(now - lastRender in 1_000_000..1_100_000)
        assertTrue(core.assembler.awaitingEpoch)
    }

    @Test
    fun emittedFramesReportTheirHostSendTime() {
        configure(1, 0)
        feed(datagram(1, 0, 0, 1, key = true))
        assertEquals(listOf(now to 0L), nets) // datagram() stamps host_send_ts_us 0.
    }
}
