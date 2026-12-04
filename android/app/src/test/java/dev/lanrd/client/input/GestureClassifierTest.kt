package dev.lanrd.client.input

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

private class Recorder : GestureSink {
    val events = mutableListOf<String>()
    override fun move(x: Float, y: Float) { events.add("move ${x.toInt()},${y.toInt()}") }
    override fun button(button: Int, down: Boolean, x: Float, y: Float) {
        events.add("${if (button == 1) "left" else "right"} ${if (down) "down" else "up"} ${x.toInt()},${y.toInt()}")
    }
    override fun scroll(dx: Int, dy: Int) { events.add("scroll $dx,$dy") }
    override fun haptic() { events.add("haptic") }
    override fun toggleOverlay() { events.add("overlay") }
    var isZoomed = false
    override val zoomed: Boolean get() = isZoomed
    override fun zoom(factor: Float, focusX: Float, focusY: Float) {
        events.add("zoom ${"%.2f".format(java.util.Locale.US, factor)} ${focusX.toInt()},${focusY.toInt()}")
    }
    override fun pan(dx: Float, dy: Float) { events.add("pan ${dx.toInt()},${dy.toInt()}") }
    override fun resetZoom() { events.add("reset") }
}

/** PLAN.md 6.2.9, at density 1 (so dp = px): slop 12, tap 250 ms, long-press 450 ms, double tap 300 ms / 32. */
class GestureClassifierTest {
    private val r = Recorder()
    private val g = GestureClassifier(r, density = 1f)

    private fun ev(a: TouchAction, n: Int, x: Float, y: Float, t: Long) = g.onEvent(a, n, x, y, t)

    @Test
    fun aTapIsALeftClickAtTheTouchPosition() {
        ev(TouchAction.DOWN, 1, 100f, 200f, 0)
        ev(TouchAction.MOVE, 1, 105f, 203f, 50) // Within slop: still a tap.
        ev(TouchAction.UP, 1, 105f, 203f, 120)
        assertEquals(listOf("left down 100,200", "left up 100,200"), r.events)
    }

    @Test
    fun aSlowLiftIsNeitherTapNorLongPress() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.UP, 1, 100f, 100f, 300)
        g.onTimer(500)
        assertTrue(r.events.isEmpty())
    }

    @Test
    fun movingPastSlopStreamsMoves() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.MOVE, 1, 110f, 100f, 10) // 10 px: not yet.
        ev(TouchAction.MOVE, 1, 120f, 100f, 20)
        ev(TouchAction.MOVE, 1, 150f, 130f, 30)
        ev(TouchAction.UP, 1, 150f, 130f, 100)
        assertEquals(listOf("move 120,100", "move 150,130"), r.events) // No click after moving.
    }

    @Test
    fun aLongPressIsARightClickWithAHapticTickAndNothingElse() {
        ev(TouchAction.DOWN, 1, 300f, 400f, 0)
        assertEquals(450L, g.longPressDeadline)
        g.onTimer(449)
        assertTrue(r.events.isEmpty())
        g.onTimer(450)
        ev(TouchAction.MOVE, 1, 400f, 400f, 500)
        ev(TouchAction.UP, 1, 400f, 400f, 600)
        assertEquals(listOf("right down 300,400", "right up 300,400", "haptic"), r.events)
    }

    @Test
    fun doubleTapThenMoveDragsWithTheLeftButton() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.UP, 1, 100f, 100f, 80)
        ev(TouchAction.DOWN, 1, 110f, 105f, 300) // Within 300 ms and 32 px of the tap.
        ev(TouchAction.MOVE, 1, 200f, 150f, 350)
        ev(TouchAction.MOVE, 1, 260f, 180f, 400)
        g.onTimer(1000) // No long-press while dragging.
        ev(TouchAction.UP, 1, 260f, 180f, 1100)
        assertEquals(
            listOf("left down 100,100", "left up 100,100", "left down 110,105", "move 200,150", "move 260,180", "left up 260,180"),
            r.events,
        )
    }

    @Test
    fun aSecondTouchTooLateOrTooFarIsAFreshTouch() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.UP, 1, 100f, 100f, 80)
        ev(TouchAction.DOWN, 1, 100f, 100f, 400) // 320 ms after the tap.
        ev(TouchAction.UP, 1, 100f, 100f, 450)
        ev(TouchAction.DOWN, 1, 200f, 100f, 500) // 100 px away.
        ev(TouchAction.UP, 1, 200f, 100f, 550)
        assertEquals(6, r.events.size) // Three separate clicks.
        assertTrue(r.events.all { it.startsWith("left") })
    }

    @Test
    fun twoFingersScrollThreeUnitsPerDpWithDownBeingPositive() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.POINTER_DOWN, 2, 150f, 100f, 10) // Centroid from here on.
        ev(TouchAction.MOVE, 2, 150f, 110f, 20) // Down 10 dp -> +30
        ev(TouchAction.MOVE, 2, 140f, 110f, 30) // Left 10 dp -> -30
        ev(TouchAction.MOVE, 2, 140f, 110.2f, 40) // 0.6 units: kept as a remainder...
        ev(TouchAction.MOVE, 2, 140f, 110.4f, 50) // ...until it adds up to a unit.
        ev(TouchAction.POINTER_UP, 2, 140f, 110.4f, 60)
        ev(TouchAction.MOVE, 1, 300f, 300f, 70) // The last finger alone does nothing.
        ev(TouchAction.UP, 1, 300f, 300f, 80)
        assertEquals(listOf("scroll 0,30", "scroll -30,0", "scroll 0,1"), r.events)
    }

    // Two fingers 100 px apart, centered on (200, 200), ending the pinch after `steps` moves.
    private fun twoDown(spread: Float, t: Long = 0) {
        ev2(TouchAction.DOWN, 1, 150f, 200f, t, 0f)
        ev2(TouchAction.POINTER_DOWN, 2, 200f, 200f, t + 10, spread)
    }

    private fun ev2(a: TouchAction, n: Int, x: Float, y: Float, t: Long, spread: Float) =
        g.onEvent(a, n, x, y, t, spread)

    @Test
    fun spreadingTwoFingersZoomsAroundTheirCentroidAndNeverScrolls() {
        twoDown(100f)
        ev2(TouchAction.MOVE, 2, 200f, 200f, 30, 104f) // Within the slop: nothing yet.
        ev2(TouchAction.MOVE, 2, 200f, 200f, 40, 120f) // Past it: pinch from the original spread.
        ev2(TouchAction.MOVE, 2, 200f, 200f, 50, 150f)
        assertEquals(listOf("zoom 1.20 200,200", "pan 0,0", "zoom 1.25 200,200", "pan 0,0"), r.events)
    }

    @Test
    fun aPinchAlsoPansWithTheFingers() {
        twoDown(100f)
        ev2(TouchAction.MOVE, 2, 210f, 200f, 30, 130f)
        ev2(TouchAction.MOVE, 2, 230f, 210f, 40, 130f) // Same spread, fingers moved: pan only.
        assertEquals(listOf("zoom 1.30 200,200", "pan 10,0", "zoom 1.00 210,200", "pan 20,10"), r.events)
    }

    @Test
    fun movingTwoFingersTogetherScrollsWhenNotZoomed() {
        twoDown(100f)
        ev2(TouchAction.MOVE, 2, 200f, 220f, 30, 101f) // 20 dp down, spread barely changes.
        assertEquals(listOf("scroll 0,60"), r.events)
    }

    @Test
    fun movingTwoFingersTogetherPansWhenZoomedIn() {
        r.isZoomed = true
        twoDown(100f)
        ev2(TouchAction.MOVE, 2, 200f, 220f, 30, 101f)
        ev2(TouchAction.MOVE, 2, 190f, 230f, 40, 101f)
        assertEquals(listOf("pan 0,20", "pan -10,10"), r.events)
    }

    @Test
    fun twoFingerTwiceQuicklyResetsTheZoom() {
        twoDown(100f, 0)
        ev2(TouchAction.POINTER_UP, 2, 150f, 200f, 80, 0f)
        ev2(TouchAction.UP, 1, 150f, 200f, 90, 0f)
        twoDown(100f, 200)
        ev2(TouchAction.POINTER_UP, 2, 150f, 200f, 260, 0f)
        ev2(TouchAction.UP, 1, 150f, 200f, 270, 0f)
        assertEquals(listOf("reset"), r.events)
    }

    @Test
    fun aSingleTwoFingerTapOrASlowOneDoesNotReset() {
        twoDown(100f, 0)
        ev2(TouchAction.POINTER_UP, 2, 150f, 200f, 80, 0f)
        ev2(TouchAction.UP, 1, 150f, 200f, 90, 0f)
        twoDown(100f, 1000) // Far too late to be the second tap.
        ev2(TouchAction.POINTER_UP, 2, 150f, 200f, 1080, 0f)
        ev2(TouchAction.UP, 1, 150f, 200f, 1090, 0f)
        assertTrue(r.events.isEmpty())
    }

    @Test
    fun aScrollOrPinchIsNotATwoFingerTap() {
        twoDown(100f, 0)
        ev2(TouchAction.MOVE, 2, 200f, 230f, 30, 100f)
        ev2(TouchAction.POINTER_UP, 2, 150f, 230f, 80, 0f)
        ev2(TouchAction.UP, 1, 150f, 230f, 90, 0f)
        twoDown(100f, 150)
        ev2(TouchAction.POINTER_UP, 2, 150f, 200f, 220, 0f)
        ev2(TouchAction.UP, 1, 150f, 200f, 230, 0f)
        assertFalse(r.events.contains("reset"))
    }

    @Test
    fun aThreeFingerTapTogglesTheOverlay() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.POINTER_DOWN, 2, 120f, 100f, 10)
        ev(TouchAction.POINTER_DOWN, 3, 130f, 110f, 20)
        ev(TouchAction.POINTER_UP, 3, 130f, 110f, 120)
        ev(TouchAction.POINTER_UP, 2, 130f, 110f, 130)
        ev(TouchAction.UP, 1, 130f, 110f, 140)
        assertEquals(listOf("overlay"), r.events)
    }

    @Test
    fun cancelReleasesADrag() {
        ev(TouchAction.DOWN, 1, 100f, 100f, 0)
        ev(TouchAction.UP, 1, 100f, 100f, 50)
        ev(TouchAction.DOWN, 1, 100f, 100f, 200)
        ev(TouchAction.MOVE, 1, 150f, 100f, 250)
        ev(TouchAction.CANCEL, 1, 150f, 100f, 300)
        assertEquals("left up 150,100", r.events.last())
    }

    @Test
    fun thresholdsScaleWithDensity() {
        val rr = Recorder()
        val dense = GestureClassifier(rr, density = 3f) // Slop 36 px.
        dense.onEvent(TouchAction.DOWN, 1, 0f, 0f, 0)
        dense.onEvent(TouchAction.MOVE, 1, 30f, 0f, 10) // 10 dp: within slop.
        dense.onEvent(TouchAction.UP, 1, 30f, 0f, 100)
        assertEquals(listOf("left down 0,0", "left up 0,0"), rr.events)
    }

    @Test
    fun normalizeClampsToTheVideoRectangle() {
        assertEquals(0, normalize(50f, 100, 1000))     // Left of the video.
        assertEquals(0, normalize(100f, 100, 1000))
        assertEquals(65535, normalize(1099f, 100, 1000))
        assertEquals(65535, normalize(5000f, 100, 1000))
        assertEquals(32768, normalize(100f + 499.5f, 100, 1000))
        assertEquals(0, normalize(10f, 0, 1))
    }
}
