package dev.lanrd.client.ui

import kotlin.test.Test
import kotlin.test.assertEquals

class LetterboxTest {
    @Test
    fun widerVideoIsLetterboxedAndNarrowerIsPillarboxed() {
        // 3440x1440 (21:9) on a 3120x1440 phone: bars above and below.
        assertEquals(Box(0, 67, 3120, 1306), letterbox(3120, 1440, 3440, 1440))
        // 16:9 on the same phone: bars left and right.
        assertEquals(Box(280, 0, 2560, 1440), letterbox(3120, 1440, 2560, 1440))
        // Same aspect ratio: fills the view.
        assertEquals(Box(0, 0, 1920, 1080), letterbox(1920, 1080, 3840, 2160))
    }

    @Test
    fun degenerateSizesFillTheView() {
        assertEquals(Box(0, 0, 100, 50), letterbox(100, 50, 0, 0))
        assertEquals(Box(0, 0, 0, 0), letterbox(0, 0, 1920, 1080))
    }
}
