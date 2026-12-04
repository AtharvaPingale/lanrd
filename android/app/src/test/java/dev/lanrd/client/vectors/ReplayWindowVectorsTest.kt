package dev.lanrd.client.vectors

import dev.lanrd.client.crypto.ReplayWindow
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

/**
 * replay_window.json: after each step, commit() runs only if the seq was accepted and `commit` is
 * true (`commit: false` models a packet that failed authentication).
 */
class ReplayWindowVectorsTest {
    @Test
    fun scriptMatchesTheCppWindow() {
        val json = TestVectors.obj("replay_window.json")
        assertEquals(json.int("window"), ReplayWindow.SIZE)
        val steps = json.array("steps").objects()
        assertTrue(steps.isNotEmpty())

        val w = ReplayWindow()
        steps.forEachIndexed { i, step ->
            val seq = step.u64("seq")
            val accepted = w.check(seq)
            assertEquals(step.bool("expect_accept"), accepted, "step $i (seq ${step.string("seq")})")
            if (accepted && step.bool("commit")) w.commit(seq)
        }
    }
}
