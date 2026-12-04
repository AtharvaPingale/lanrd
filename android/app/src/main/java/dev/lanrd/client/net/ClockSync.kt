package dev.lanrd.client.net

/**
 * Clock sync from PING/PONG (PLAN.md 6.2.11): for each PONG, rtt = t2 - t0 and
 * offset = host_ts - (t0 + t2) / 2. The offset of the lowest-RTT sample among the last 10 is
 * used; the lowest RTT also feeds NACK_RETRY. Thread-safe (written by the control reader).
 */
class ClockSync(private val window: Int = 10) {
    private val rtts = ArrayDeque<Long>()
    private val offsets = ArrayDeque<Long>()

    @Synchronized
    fun onPong(clientSendUs: Long, clientReceiveUs: Long, hostUs: Long) {
        val rtt = clientReceiveUs - clientSendUs
        if (rtt < 0) return
        rtts.addLast(rtt)
        offsets.addLast(hostUs - (clientSendUs + clientReceiveUs) / 2)
        if (rtts.size > window) {
            rtts.removeFirst()
            offsets.removeFirst()
        }
    }

    /** The lowest RTT of the window in µs, or 0 before the first PONG. */
    @get:Synchronized
    val minRttUs: Long get() = rtts.minOrNull() ?: 0L

    /** host clock = client clock + offset, from the lowest-RTT sample; null before any PONG. */
    @get:Synchronized
    val offsetUs: Long?
        get() {
            if (rtts.isEmpty()) return null
            return offsets[rtts.indexOf(rtts.min())]
        }

    /**
     * Network time of a frame (PLAN.md 6.2.11): (u32)(completeClientUs + offset) - host_send_ts_us
     * with 32-bit wrapping subtraction, or null without an offset. A small negative result (clock
     * estimate error) is reported as 0.
     */
    fun netUs(completeClientUs: Long, hostSendTsUs: Long): Long? {
        val offset = offsetUs ?: return null
        val d = ((completeClientUs + offset) - hostSendTsUs).toInt()
        return if (d < 0) 0L else d.toLong()
    }
}
