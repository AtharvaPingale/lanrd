package dev.lanrd.client.net

import kotlinx.coroutines.Job
import kotlinx.coroutines.withTimeoutOrNull

/** The reconnect backoff (PLAN.md P5.2): 0.5, 1, 2, 4 s, then 4 s again; at most 5 tries. */
object ReconnectPolicy {
    val DELAYS_MS = listOf(500L, 1000L, 2000L, 4000L, 4000L)

    /** A session that streamed this long gets a fresh set of tries when it drops. */
    const val HEALTHY_MS = 10_000L
}

/** How one session ended, and for how long it had been streaming (0 if it never did). */
data class AttemptResult(val end: ConnectionState, val streamedMs: Long)

/**
 * Runs sessions until one ends for a reason that retrying can't fix (anything but an Error with
 * `retry`), the tries run out, or [stopped] completes (the user left). Returns the last state.
 * [onWaiting] is called before each backoff delay with the try number (from 1) and why.
 */
suspend fun runWithReconnect(
    stopped: Job,
    onWaiting: (attempt: Int, reason: String) -> Unit,
    wait: suspend (Long) -> Unit = { ms -> withTimeoutOrNull(ms) { stopped.join() } },
    runSession: suspend () -> AttemptResult,
): ConnectionState {
    var tries = 0
    while (true) {
        if (stopped.isCompleted) return ConnectionState.Idle
        val result = runSession()
        val end = result.end
        if (stopped.isCompleted) return ConnectionState.Idle
        if (end !is ConnectionState.Error || !end.retry) return end
        if (result.streamedMs >= ReconnectPolicy.HEALTHY_MS) tries = 0
        if (tries == ReconnectPolicy.DELAYS_MS.size) return end
        val delayMs = ReconnectPolicy.DELAYS_MS[tries++]
        onWaiting(tries, end.reason)
        wait(delayMs)
    }
}
