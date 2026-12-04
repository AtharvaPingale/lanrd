package dev.lanrd.client.media

import dev.lanrd.client.net.ClockSync
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull
import kotlin.test.assertTrue

class StatsTest {
    @Test
    fun clockSyncUsesTheLowestRttSampleOfTheLastTen() {
        val c = ClockSync()
        assertNull(c.offsetUs)
        assertEquals(0, c.minRttUs)
        c.onPong(1_000, 3_000, 50_000) // rtt 2000, offset 48000
        c.onPong(10_000, 10_400, 60_200) // rtt 400, offset 50000
        c.onPong(20_000, 21_000, 70_000) // rtt 1000, offset 49500
        assertEquals(400, c.minRttUs)
        assertEquals(50_000, c.offsetUs)
        repeat(10) { c.onPong(100_000L + it, 100_000L + it + 900, 0) } // Pushes the 400 out.
        assertEquals(900, c.minRttUs)
        c.onPong(5, 1, 0) // A negative RTT is ignored.
        assertEquals(900, c.minRttUs)
    }

    @Test
    fun netTimeWrapsAt32Bits() {
        val c = ClockSync()
        c.onPong(0, 0, 0x1_0000_0000L + 100) // offset = 2^32 + 100
        assertEquals(2_100L, c.netUs(5_000, 3_000)) // host_send_ts is the low 32 bits.
        assertEquals(0L, c.netUs(5_000, 5_200)) // A clock-estimate error below zero.
        assertNull(ClockSync().netUs(1, 1))
    }

    @Test
    fun rollingMedianForgetsOldSamples() {
        val m = RollingMedian(spanUs = 1_000_000, capacity = 8)
        assertNull(m.median(0))
        for ((t, v) in listOf(0L to 5L, 100L to 1L, 200L to 9L)) m.add(t, v)
        assertEquals(5, m.median(300))
        assertNull(m.median(2_000_000))
        repeat(20) { m.add(3_000_000L + it, it.toLong()) } // Only the last 8 are kept.
        assertEquals(16, m.median(3_000_100))
    }

    @Test
    fun overlayAndLoss() {
        assertEquals(0.0, lossPercent(0, 0))
        assertEquals(1.0, lossPercent(99, 1))
        val text = formatOverlay(OverlaySample(3440, 1440, 2, 59.6, 21.04, 0.5, 12, 1, 3, 4.25, null, 2.0))
        assertTrue(text.contains("3440x1440  epoch 2"))
        assertTrue(text.contains("60 fps  21.0 Mbps"))
        assertTrue(text.contains("net p50 4.3 ms  decode p50 -"))
        assertTrue(text.contains("rtt 2.0 ms"))
    }
}
