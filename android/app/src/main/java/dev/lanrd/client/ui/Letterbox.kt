package dev.lanrd.client.ui

/** A rectangle in view pixels. */
data class Box(val left: Int, val top: Int, val width: Int, val height: Int)

/**
 * The largest rectangle with the video's aspect ratio that fits the view, centered
 * (PLAN.md 6.2.8): the SurfaceView gets this size so the hardware scaler does the scaling, and
 * touch mapping uses the same rectangle.
 */
fun letterbox(viewWidth: Int, viewHeight: Int, videoWidth: Int, videoHeight: Int): Box {
    if (viewWidth <= 0 || viewHeight <= 0 || videoWidth <= 0 || videoHeight <= 0) {
        return Box(0, 0, viewWidth.coerceAtLeast(0), viewHeight.coerceAtLeast(0))
    }
    // Compare viewW / viewH with videoW / videoH without floating point.
    return if (viewWidth.toLong() * videoHeight > viewHeight.toLong() * videoWidth) {
        val w = (viewHeight.toLong() * videoWidth / videoHeight).toInt() // Pillarbox.
        Box((viewWidth - w) / 2, 0, w, viewHeight)
    } else {
        val h = (viewWidth.toLong() * videoHeight / videoWidth).toInt() // Letterbox.
        Box(0, (viewHeight - h) / 2, viewWidth, h)
    }
}
