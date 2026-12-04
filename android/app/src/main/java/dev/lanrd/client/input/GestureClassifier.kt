package dev.lanrd.client.input

import kotlin.math.abs
import kotlin.math.hypot
import kotlin.math.max

/** What gestures produce (PLAN.md 6.2.9). Coordinates are view pixels; buttons 1 = left, 2 = right. */
interface GestureSink {
    fun move(x: Float, y: Float)
    fun button(button: Int, down: Boolean, x: Float, y: Float)
    /** Wheel units (120 = one notch): +dy = wheel forward, +dx = scroll right. */
    fun scroll(dx: Int, dy: Int)
    fun haptic() {}
    fun toggleOverlay() {}

    /** True while the video is zoomed in: a two-finger drag then pans instead of scrolling. */
    val zoomed: Boolean get() = false
    /** A pinch step: multiply the zoom by [factor] around the point (focusX, focusY). */
    fun zoom(factor: Float, focusX: Float, focusY: Float) {}
    /** Move the zoomed video by (dx, dy) view pixels. */
    fun pan(dx: Float, dy: Float) {}
    /** Two quick two-finger taps: back to the whole video. */
    fun resetZoom() {}
}

enum class TouchAction { DOWN, POINTER_DOWN, MOVE, POINTER_UP, UP, CANCEL }

/**
 * GestureClassifier (PLAN.md 6.2.9): a pure state machine fed (action, pointerCount, x, y,
 * timeMs, spread), plus [onTimer] for the long-press deadline. For multi-finger events, x and y
 * are the centroid and `spread` is the distance between the first two fingers. Thresholds are in
 * dp and converted with `density`.
 *
 * Two fingers decide what they are once they have moved a little: moving together is a scroll
 * (or a pan while zoomed in), moving apart or together is a pinch zoom. Two quick two-finger
 * taps reset the zoom.
 */
class GestureClassifier(private val sink: GestureSink, density: Float) {
    private val slop = 12f * density
    private val doubleTapRadius = 32f * density
    private val scrollUnitsPerPx = 3f / density
    private val twoFingerSlop = 6f * density

    companion object {
        const val TAP_MAX_MS = 250L
        const val LONG_PRESS_MS = 450L
        const val DOUBLE_TAP_GAP_MS = 300L
    }

    private enum class TwoFinger { UNDECIDED, SCROLL, PINCH }

    private enum class State {
        IDLE,
        PENDING,    // One finger down, not moved past slop yet: tap or long-press candidate.
        MOVING,     // One finger moving: MOUSE_ABS.
        DRAGGING,   // Double-tap-drag: left button held.
        LONG_DONE,  // Long-press fired: ignore the rest of this touch.
        SCROLLING,  // Two fingers.
        THREE,      // Three fingers: tap candidate.
        IGNORED,    // A multi-finger touch that can't become anything until all fingers lift.
    }

    private var state = State.IDLE
    private var downX = 0f
    private var downY = 0f
    private var downMs = 0L
    private var lastTapUpMs = Long.MIN_VALUE / 2
    private var lastTapX = 0f
    private var lastTapY = 0f
    private var lastX = 0f
    private var lastY = 0f
    private var scrollRemX = 0f
    private var scrollRemY = 0f
    private var threeMoved = false
    private var twoFinger = TwoFinger.UNDECIDED
    private var twoStartX = 0f
    private var twoStartY = 0f
    private var twoStartSpread = 0f
    private var lastSpread = 0f
    private var twoDownMs = 0L
    private var lastTwoTapMs = Long.MIN_VALUE / 2

    /** When the long-press timer should fire, or null if none is pending. */
    val longPressDeadline: Long? get() = if (state == State.PENDING) downMs + LONG_PRESS_MS else null

    fun onEvent(action: TouchAction, pointerCount: Int, x: Float, y: Float, timeMs: Long, spread: Float = 0f) {
        when (action) {
            TouchAction.DOWN -> down(x, y, timeMs)
            TouchAction.POINTER_DOWN -> pointerDown(pointerCount, x, y, timeMs, spread)
            TouchAction.MOVE -> move(pointerCount, x, y, spread)
            TouchAction.POINTER_UP -> pointerUp(x, y, timeMs)
            TouchAction.UP -> up(x, y, timeMs)
            TouchAction.CANCEL -> cancel()
        }
    }

    /** The long-press deadline passed (the controller schedules it from [longPressDeadline]). */
    fun onTimer(timeMs: Long) {
        if (state == State.PENDING && timeMs - downMs >= LONG_PRESS_MS) {
            sink.button(2, true, downX, downY)
            sink.button(2, false, downX, downY)
            sink.haptic()
            state = State.LONG_DONE
        }
    }

    private fun down(x: Float, y: Float, t: Long) {
        downX = x
        downY = y
        downMs = t
        lastX = x
        lastY = y
        val doubleTap = t - lastTapUpMs <= DOUBLE_TAP_GAP_MS && hypot(x - lastTapX, y - lastTapY) <= doubleTapRadius
        if (doubleTap) {
            sink.button(1, true, x, y) // Left down at the second touch.
            state = State.DRAGGING
        } else {
            state = State.PENDING
        }
    }

    private fun pointerDown(count: Int, x: Float, y: Float, t: Long, spread: Float) {
        when {
            // A second finger turns a fresh or moving touch into a scroll or a pinch.
            count == 2 && (state == State.PENDING || state == State.MOVING) -> {
                state = State.SCROLLING
                twoFinger = TwoFinger.UNDECIDED
                lastX = x
                lastY = y
                twoStartX = x
                twoStartY = y
                twoStartSpread = spread
                lastSpread = spread
                twoDownMs = t
                scrollRemX = 0f
                scrollRemY = 0f
            }
            // A third finger: a three-finger tap candidate (only from a two-finger touch that
            // has not turned into a scroll or a pinch yet).
            count >= 3 && state == State.SCROLLING && twoFinger == TwoFinger.UNDECIDED -> {
                state = State.THREE
                threeMoved = false
                downX = x
                downY = y
            }
            // Extra fingers during a drag or after a long-press are ignored.
            count >= 3 && state != State.THREE -> state = State.IGNORED
        }
    }

    private fun move(count: Int, x: Float, y: Float, spread: Float) {
        when (state) {
            State.PENDING -> if (hypot(x - downX, y - downY) > slop) {
                state = State.MOVING
                sink.move(x, y)
            }
            State.MOVING, State.DRAGGING -> {
                lastX = x
                lastY = y // Where a cancelled drag releases the button.
                sink.move(x, y)
            }
            State.SCROLLING -> if (count == 2) twoFingerMove(x, y, spread)
            State.THREE -> if (hypot(x - downX, y - downY) > slop) threeMoved = true
            else -> Unit
        }
    }

    private fun twoFingerMove(x: Float, y: Float, spread: Float) {
        if (twoFinger == TwoFinger.UNDECIDED) {
            val moved = hypot(x - twoStartX, y - twoStartY)
            val spreadChange = abs(spread - twoStartSpread)
            if (max(moved, spreadChange) <= twoFingerSlop) return
            twoFinger = if (spreadChange > moved) TwoFinger.PINCH else TwoFinger.SCROLL
            lastSpread = twoStartSpread // The first step covers everything since the touch began.
        }
        if (twoFinger == TwoFinger.PINCH) {
            // Zoom around where the fingers were, then follow them: the content under the
            // fingers stays under the fingers.
            if (lastSpread > 0f && spread > 0f) sink.zoom(spread / lastSpread, lastX, lastY)
            sink.pan(x - lastX, y - lastY)
            lastSpread = spread
        } else if (sink.zoomed) {
            sink.pan(x - lastX, y - lastY)
        } else {
            // Finger moving down -> +dy; 3 wheel units per dp.
            val fx = (x - lastX) * scrollUnitsPerPx + scrollRemX
            val fy = (y - lastY) * scrollUnitsPerPx + scrollRemY
            val dx = fx.toInt()
            val dy = fy.toInt()
            scrollRemX = fx - dx
            scrollRemY = fy - dy
            if (dx != 0 || dy != 0) sink.scroll(dx, dy)
        }
        lastX = x
        lastY = y
    }

    private fun pointerUp(x: Float, y: Float, t: Long) {
        if (state == State.SCROLLING) {
            // Two quick taps with two fingers put the whole video back.
            if (twoFinger == TwoFinger.UNDECIDED && t - twoDownMs <= TAP_MAX_MS) {
                if (t - lastTwoTapMs <= DOUBLE_TAP_GAP_MS) {
                    sink.resetZoom()
                    lastTwoTapMs = Long.MIN_VALUE / 2
                } else {
                    lastTwoTapMs = t
                }
            }
            // Lifting one of two fingers ends the scroll or pinch; the remaining finger does
            // nothing until it lifts too.
            state = State.IGNORED
        }
        lastX = x
        lastY = y
    }

    private fun up(x: Float, y: Float, t: Long) {
        when (state) {
            State.PENDING -> if (t - downMs <= TAP_MAX_MS) {
                sink.button(1, true, downX, downY) // A tap: left click at the touch position.
                sink.button(1, false, downX, downY)
                lastTapUpMs = t
                lastTapX = downX
                lastTapY = downY
            }
            State.DRAGGING -> {
                sink.button(1, false, x, y)
                lastTapUpMs = Long.MIN_VALUE / 2 // A drag doesn't start another double tap.
            }
            State.THREE -> if (!threeMoved && t - downMs <= TAP_MAX_MS * 2) sink.toggleOverlay()
            else -> Unit
        }
        state = State.IDLE
    }

    private fun cancel() {
        if (state == State.DRAGGING) sink.button(1, false, lastX, lastY)
        state = State.IDLE
    }
}

/** View pixels -> the protocol's 0..65535, clamped to the letterboxed video rectangle (PLAN.md 6.2.9). */
fun normalize(v: Float, start: Int, size: Int): Int {
    if (size <= 1) return 0
    val clamped = (v - start).coerceIn(0f, (size - 1).toFloat())
    return Math.round(clamped / (size - 1) * 65535f).coerceIn(0, 65535)
}
