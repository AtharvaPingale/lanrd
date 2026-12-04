package dev.lanrd.client.ui

import dev.lanrd.client.input.normalize

/**
 * Zoom and pan of the video on the phone's screen. Pure geometry, no Android types.
 *
 * The video is drawn in [box] (the letterboxed rectangle, in the stream root's pixels). A point
 * at `p` in that unzoomed layout appears at `c + scale * (p - c) + t`, where `c` is the box's
 * center and `t` the pan. The pan is clamped so the zoomed video always covers the box, and zoom
 * goes from 1x (the whole video) up to [maxScale]. [onChange] receives every new transform, so
 * the view can apply it with scaleX, scaleY and translation (no relayout, no new Surface).
 *
 * Touch positions go through [toNormalized], so a click lands on the point of the host screen
 * that is under the finger whatever the zoom.
 */
class ZoomState(
    private val maxScale: Float = 4f,
    private val onChange: (scale: Float, tx: Float, ty: Float) -> Unit = { _, _, _ -> },
) {
    var box = Box(0, 0, 0, 0)
        private set
    var scale = 1f
        private set
    var tx = 0f
        private set
    var ty = 0f
        private set

    val zoomed: Boolean get() = scale > 1f

    /** A new video rectangle (another stream size, or a rotation) starts again at 1x. */
    fun setBox(newBox: Box) {
        if (newBox != box) {
            box = newBox
            reset()
        }
    }

    fun reset() {
        if (scale != 1f || tx != 0f || ty != 0f) {
            scale = 1f
            tx = 0f
            ty = 0f
            onChange(scale, tx, ty)
        }
    }

    /** Multiplies the zoom by [factor], keeping the video point under (focusX, focusY) in place. */
    fun zoom(factor: Float, focusX: Float, focusY: Float) {
        if (factor <= 0f || box.width <= 0 || box.height <= 0) return
        var next = (scale * factor).coerceIn(1f, maxScale)
        if (factor < 1f && next < SNAP_TO_FIT) next = 1f // Only when zooming out.
        if (next == scale) return
        val k = next / scale
        val dx = focusX - centerX()
        val dy = focusY - centerY()
        tx = dx - k * (dx - tx)
        ty = dy - k * (dy - ty)
        scale = next
        clampAndNotify()
    }

    /** Moves the video by (dx, dy) pixels on screen. */
    fun pan(dx: Float, dy: Float) {
        if (!zoomed) return
        tx += dx
        ty += dy
        clampAndNotify()
    }

    /** A screen position in the protocol's 0..65535 on each axis, clamped to the video. */
    fun toNormalized(x: Float, y: Float): Pair<Int, Int> {
        val px = centerX() + (x - centerX() - tx) / scale
        val py = centerY() + (y - centerY() - ty) / scale
        return normalize(px, box.left, box.width) to normalize(py, box.top, box.height)
    }

    private fun centerX() = box.left + box.width / 2f
    private fun centerY() = box.top + box.height / 2f

    private fun clampAndNotify() {
        val maxX = (scale - 1f) * box.width / 2f
        val maxY = (scale - 1f) * box.height / 2f
        tx = tx.coerceIn(-maxX, maxX)
        ty = ty.coerceIn(-maxY, maxY)
        onChange(scale, tx, ty)
    }

    private companion object {
        /** Pinching out to nearly 1x lands exactly on 1x, so the video never sits slightly off. */
        const val SNAP_TO_FIT = 1.05f
    }
}
