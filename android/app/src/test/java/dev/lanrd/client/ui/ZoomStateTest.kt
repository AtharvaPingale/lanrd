package dev.lanrd.client.ui

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** The zoom geometry: where touches land on the host screen, the pan limits, and resets. */
class ZoomStateTest {
    private val changes = mutableListOf<Triple<Float, Float, Float>>()
    private val z = ZoomState(maxScale = 4f) { s, x, y -> changes.add(Triple(s, x, y)) }

    // A 2000x1000 view with a 16:9-ish video box: left 0, top 100, 2000x800.
    private val box = Box(0, 100, 2000, 800)

    init {
        z.setBox(box)
    }

    private fun near(expected: Int, actual: Int, tolerance: Int = 2) =
        assertTrue(kotlin.math.abs(expected - actual) <= tolerance, "expected $expected, got $actual")

    @Test
    fun atFitTouchesMapToTheBoxLikeBefore() {
        assertEquals(0 to 0, z.toNormalized(0f, 100f))
        assertEquals(65535 to 65535, z.toNormalized(1999f, 899f))
        val (cx, cy) = z.toNormalized(999.5f, 499.5f)
        near(32768, cx)
        near(32768, cy)
        assertFalse(z.zoomed)
    }

    @Test
    fun zoomingKeepsThePointUnderTheFocusFixed() {
        val before = z.toNormalized(1500f, 300f)
        z.zoom(2f, 1500f, 300f)
        assertEquals(2f, z.scale)
        assertTrue(z.zoomed)
        val after = z.toNormalized(1500f, 300f)
        near(before.first, after.first)
        near(before.second, after.second)
    }

    @Test
    fun zoomedInTheScreenCenterShowsAQuarterOfTheWidthAroundTheMiddle() {
        z.zoom(2f, 1000f, 500f) // Focus at the box center.
        // At 2x the left screen edge shows the video point a quarter of the way in.
        near(16384, z.toNormalized(0f, 500f).first, 20)
        near(49151, z.toNormalized(1999f, 500f).first, 20)
    }

    @Test
    fun scaleIsLimitedAndPanStaysInsideTheVideo() {
        z.zoom(100f, 1000f, 500f)
        assertEquals(4f, z.scale)
        z.pan(100000f, 100000f)
        assertEquals((4f - 1f) * 2000 / 2, z.tx) // The video's left edge reaches the box's left edge.
        assertEquals((4f - 1f) * 800 / 2, z.ty)
        z.pan(-1000000f, -1000000f)
        assertEquals(-(4f - 1f) * 2000 / 2, z.tx)
    }

    @Test
    fun panDoesNothingAtFit() {
        z.pan(50f, 50f)
        assertEquals(0f, z.tx)
        assertTrue(changes.isEmpty())
    }

    @Test
    fun pinchingOutNearFitSnapsToExactlyFit() {
        z.zoom(2f, 700f, 400f)
        z.zoom(0.52f, 700f, 400f) // 1.04x: snaps back.
        assertEquals(1f, z.scale)
        assertEquals(0f, z.tx)
        assertEquals(0f, z.ty)
    }

    @Test
    fun zoomingInFromFitWorksInSmallSteps() {
        repeat(30) { z.zoom(1.02f, 1000f, 500f) }
        assertTrue(z.scale > 1.7f, "scale ${z.scale}")
    }

    @Test
    fun resetAndANewBoxGoBackToFit() {
        z.zoom(3f, 400f, 300f)
        z.reset()
        assertEquals(1f, z.scale)
        z.zoom(3f, 400f, 300f)
        z.setBox(Box(0, 0, 1000, 1000)) // A different stream size or a rotation.
        assertEquals(1f, z.scale)
        assertEquals(Triple(1f, 0f, 0f), changes.last())
        val n = changes.size
        z.setBox(Box(0, 0, 1000, 1000)) // The same box again changes nothing.
        assertEquals(n, changes.size)
    }

    @Test
    fun anEmptyBoxIgnoresZoom() {
        val empty = ZoomState()
        empty.zoom(2f, 10f, 10f)
        assertEquals(1f, empty.scale)
        assertEquals(0 to 0, empty.toNormalized(5f, 5f))
    }
}
