package dev.lanrd.client.crypto

import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.VIDEO_FLAG_LAST
import dev.lanrd.client.protocol.VIDEO_HEADER_SIZE
import dev.lanrd.client.protocol.VideoHeader
import dev.lanrd.client.protocol.parseVideoDatagram
import dev.lanrd.client.protocol.writeVideoHeader
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class ReplayWindowTest {
    private val w = ReplayWindow.SIZE.toLong()

    private fun ReplayWindow.accept(seq: Long): Boolean {
        if (!check(seq)) return false
        commit(seq)
        return true
    }

    @Test
    fun firstPacketMayHaveAnySeq() {
        val a = ReplayWindow()
        assertTrue(a.isEmpty)
        assertTrue(a.accept(0))
        val b = ReplayWindow()
        assertTrue(b.accept(1_000_000))
        assertEquals(1_000_000L, b.newest)
        assertTrue(ReplayWindow().accept(-1L)) // 2^64 - 1
    }

    @Test
    fun duplicateIsRejected() {
        val r = ReplayWindow()
        assertTrue(r.accept(5))
        assertFalse(r.check(5))
        assertTrue(r.accept(6))
        assertFalse(r.accept(6))
        assertFalse(r.accept(5))
    }

    @Test
    fun outOfOrderWithinTheWindowIsAcceptedOnce() {
        val r = ReplayWindow()
        assertTrue(r.accept(100))
        assertTrue(r.accept(98))
        assertTrue(r.accept(99))
        assertFalse(r.accept(98))
        assertTrue(r.accept(0)) // 100 behind: still inside the window.
    }

    @Test
    fun windowEdge() {
        val r = ReplayWindow()
        assertTrue(r.accept(w + 10))
        assertTrue(r.check(11)) // top - seq == W - 1: inside.
        assertFalse(r.check(10)) // top - seq == W: too old.
        assertTrue(r.accept(11))
        assertFalse(r.accept(11))
    }

    @Test
    fun largeJumpAheadForgetsTheOldWindow() {
        val r = ReplayWindow()
        for (s in 0L until 50) assertTrue(r.accept(s))
        assertTrue(r.accept(10 * w))
        assertFalse(r.check(49))
        assertTrue(r.accept(10 * w - 1))
        assertTrue(r.accept(10 * w + 1))
    }

    @Test
    fun slidingReusesBitsCorrectly() {
        // A seq exactly one window after a seen one maps to the same bit; it must be accepted, and
        // the old seq must then be too old.
        val r = ReplayWindow()
        assertTrue(r.accept(7))
        assertTrue(r.accept(7 + w))
        assertFalse(r.check(7))
        for (s in 8L until 7 + w) assertTrue(r.check(s), "seq $s")
    }

    @Test
    fun nearTheTopOfTheSeqRange() {
        // Unsigned: -1L is 2^64 - 1, the largest seq, and must count as newer than 2^63.
        val r = ReplayWindow()
        assertTrue(r.accept(Long.MAX_VALUE)) // 2^63 - 1
        assertTrue(r.accept(Long.MIN_VALUE)) // 2^63: newer, not older.
        assertTrue(r.accept(-3L))
        assertTrue(r.accept(-1L)) // Must not loop forever while sliding.
        assertTrue(r.accept(-2L))
        assertFalse(r.accept(-1L))
        assertFalse(r.check(Long.MIN_VALUE)) // Now far behind.
    }

    @Test
    fun commitOfARejectedSeqIsANoOp() {
        val r = ReplayWindow()
        assertTrue(r.accept(2 * w))
        r.commit(0) // Too old; must not corrupt the bit shared with 2W.
        assertFalse(r.check(2 * w))
        assertTrue(r.check(2 * w - 1))
        r.reset()
        assertTrue(r.isEmpty)
        assertTrue(r.accept(0))
    }

    // --- openWithReplay: the full check -> open -> commit path (PLAN.md 5.4, 7.2) ---

    private class VideoFixture {
        val key = ByteArray(16) { 0x5A }
        val sender = AeadChannel(key, Channel.VIDEO)
        val receiver = AeadChannel(key, Channel.VIDEO)
        val window = ReplayWindow()

        fun datagram(seq: Long, len: Int = 8): ByteArray {
            val d = ByteArray(VIDEO_HEADER_SIZE + len + GCM_TAG)
            assertTrue(writeVideoHeader(d, 0, VideoHeader(flags = VIDEO_FLAG_LAST, seq = seq, packetCount = 1)))
            val plaintext = ByteArray(len) { seq.toByte() }
            assertTrue(sender.seal(seq, d, 0, VIDEO_HEADER_SIZE, plaintext, 0, len, d, VIDEO_HEADER_SIZE))
            return d
        }

        fun receive(d: ByteArray): OpenResult {
            val h = VideoHeader()
            assertTrue(parseVideoDatagram(d, 0, d.size, h))
            val out = ByteArray(d.size - VIDEO_HEADER_SIZE - GCM_TAG)
            return openWithReplay(
                window, receiver, h.seq, d, 0, VIDEO_HEADER_SIZE,
                d, VIDEO_HEADER_SIZE, d.size - VIDEO_HEADER_SIZE, out, 0,
            )
        }
    }

    @Test
    fun identicalRetransmissionIsAcceptedOnce() {
        val f = VideoFixture()
        val original = f.datagram(41)
        val later = f.datagram(42)
        assertEquals(OpenResult.OK, f.receive(later))
        assertEquals(OpenResult.OK, f.receive(original)) // First copy arrives late: accepted.
        assertEquals(OpenResult.REPLAYED, f.receive(original)) // The retransmission: dropped.
    }

    @Test
    fun forgedPacketWithHugeSeqLeavesTheWindowUnchanged() {
        val f = VideoFixture()
        assertEquals(OpenResult.OK, f.receive(f.datagram(0)))
        assertEquals(OpenResult.OK, f.receive(f.datagram(1)))

        // An attacker spoofs a packet with seq = 2^63 and a garbage tag. (A copy of the genuine
        // packet: the JDK, unlike OpenSSL, refuses to seal twice under one key and nonce.)
        val genuine = f.datagram(2)
        val forged = genuine.copyOf()
        val h = VideoHeader().also { assertTrue(parseVideoDatagram(forged, 0, forged.size, it)) }
        h.seq = Long.MIN_VALUE
        assertTrue(writeVideoHeader(forged, 0, h))
        forged[forged.size - 1] = (forged[forged.size - 1].toInt() xor 0xFF).toByte()
        assertEquals(OpenResult.AUTH_FAILED, f.receive(forged))

        assertEquals(1L, f.window.newest)
        assertEquals(OpenResult.OK, f.receive(genuine)) // Real traffic still flows.
        assertEquals(OpenResult.OK, f.receive(f.datagram(3)))
    }
}
