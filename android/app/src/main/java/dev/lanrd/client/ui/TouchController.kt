package dev.lanrd.client.ui

import android.annotation.SuppressLint
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.view.HapticFeedbackConstants
import android.view.MotionEvent
import android.view.View
import dev.lanrd.client.input.GestureClassifier
import dev.lanrd.client.input.GestureSink
import dev.lanrd.client.input.TouchAction
import kotlin.math.hypot

/**
 * TouchController (PLAN.md 6.2.9): adapts MotionEvents on the stream root into the
 * GestureClassifier, in the root's own pixels. [zoomState] knows where the video is (letterboxed
 * and possibly zoomed), so it turns a touch position into a position on the host monitor.
 * Moves and scrolls go to the InputSender (UDP); buttons carry their position and go over the
 * control channel (TCP), so no cross-channel ordering is needed.
 */
class TouchController(
    private val view: View,
    private val zoomState: ZoomState,
    private val session: () -> StreamSession?,
    private val toggleOverlay: () -> Unit,
    /** After every click: sticky modifiers are released (PLAN.md 6.2.10). */
    private val onClick: () -> Unit = {},
) : GestureSink {
    private val classifier = GestureClassifier(this, view.resources.displayMetrics.density)
    private val handler = Handler(Looper.getMainLooper())
    private val longPress = Runnable { classifier.onTimer(SystemClock.uptimeMillis()) }

    @SuppressLint("ClickableViewAccessibility")
    fun attach() {
        view.setOnTouchListener { v, e ->
            if (e.actionMasked == MotionEvent.ACTION_DOWN) v.requestUnbufferedDispatch(e)
            onTouch(e)
            true
        }
    }

    private fun onTouch(e: MotionEvent) {
        val action = when (e.actionMasked) {
            MotionEvent.ACTION_DOWN -> TouchAction.DOWN
            MotionEvent.ACTION_POINTER_DOWN -> TouchAction.POINTER_DOWN
            MotionEvent.ACTION_MOVE -> TouchAction.MOVE
            MotionEvent.ACTION_POINTER_UP -> TouchAction.POINTER_UP
            MotionEvent.ACTION_UP -> TouchAction.UP
            MotionEvent.ACTION_CANCEL -> TouchAction.CANCEL
            else -> return
        }
        // One finger: its position; several: the centroid.
        var x = 0f
        var y = 0f
        for (i in 0 until e.pointerCount) {
            x += e.getX(i)
            y += e.getY(i)
        }
        x /= e.pointerCount
        y /= e.pointerCount
        val spread = if (e.pointerCount >= 2) hypot(e.getX(0) - e.getX(1), e.getY(0) - e.getY(1)) else 0f
        classifier.onEvent(action, e.pointerCount, x, y, e.eventTime, spread)
        handler.removeCallbacks(longPress)
        classifier.longPressDeadline?.let { handler.postAtTime(longPress, it) }
    }

    override fun move(x: Float, y: Float) {
        val (nx, ny) = zoomState.toNormalized(x, y)
        session()?.input?.move(nx, ny)
    }

    override fun button(button: Int, down: Boolean, x: Float, y: Float) {
        val (nx, ny) = zoomState.toNormalized(x, y)
        session()?.sendButton(button, down, nx, ny)
        if (!down) onClick()
    }

    override val zoomed: Boolean get() = zoomState.zoomed
    override fun zoom(factor: Float, focusX: Float, focusY: Float) = zoomState.zoom(factor, focusX, focusY)
    override fun pan(dx: Float, dy: Float) = zoomState.pan(dx, dy)
    override fun resetZoom() = zoomState.reset()

    override fun scroll(dx: Int, dy: Int) {
        session()?.input?.scroll(dx, dy)
    }

    override fun haptic() {
        view.performHapticFeedback(HapticFeedbackConstants.LONG_PRESS)
    }

    override fun toggleOverlay() = toggleOverlay.invoke()
}
