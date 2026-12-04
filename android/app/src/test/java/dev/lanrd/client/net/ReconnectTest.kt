package dev.lanrd.client.net

import kotlinx.coroutines.Job
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import kotlin.test.Test
import kotlin.test.assertEquals

class ReconnectTest {
    private val lost = ConnectionState.Error("lost", retry = true)
    private val fatal = ConnectionState.Error("Host not recognized, re-pair")
    private val delays = mutableListOf<Long>()
    private val waiting = mutableListOf<Int>()
    private var sessions = 0

    private fun run(stopped: Job = Job(), next: (Int) -> AttemptResult): ConnectionState = runBlocking {
        runWithReconnect(stopped, { n, _ -> waiting.add(n) }, { delays.add(it) }) { next(sessions++) }
    }

    @Test
    fun givesUpAfterFiveTries() {
        assertEquals(lost, run { AttemptResult(lost, 0) })
        assertEquals(listOf(500L, 1000L, 2000L, 4000L, 4000L), delays)
        assertEquals(listOf(1, 2, 3, 4, 5), waiting)
        assertEquals(6, sessions) // The first session and five retries.
    }

    @Test
    fun anErrorRetryingCannotFixEndsAtOnce() {
        assertEquals(fatal, run { AttemptResult(fatal, 0) })
        assertEquals(emptyList(), delays)
    }

    @Test
    fun aCleanEndIsNotRetried() {
        assertEquals(ConnectionState.Idle, run { AttemptResult(ConnectionState.Idle, 60_000) })
        assertEquals(1, sessions)
    }

    @Test
    fun aHealthySessionResetsTheTries() {
        run { i ->
            AttemptResult(lost, if (i == 3) ReconnectPolicy.HEALTHY_MS else 0)
        }
        assertEquals(listOf(500L, 1000L, 2000L, 500L, 1000L, 2000L, 4000L, 4000L), delays)
    }

    @Test
    fun aShortSessionDoesNotResetThem() {
        // Two clients replacing each other must not retry forever.
        run { AttemptResult(lost, ReconnectPolicy.HEALTHY_MS - 1) }
        assertEquals(6, sessions)
    }

    @Test
    fun stoppingEndsTheLoopWithoutAnotherSession() = runBlocking {
        val stopped = Job()
        val end = withTimeout(3000) {
            // The real wait: it returns as soon as `stopped` completes.
            runWithReconnect(stopped, { _, _ -> stopped.complete() }) {
                sessions++
                AttemptResult(lost, 0)
            }
        }
        assertEquals(ConnectionState.Idle, end)
        assertEquals(1, sessions)
    }
}
