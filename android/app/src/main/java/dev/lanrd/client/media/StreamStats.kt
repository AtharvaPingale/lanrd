package dev.lanrd.client.media

import java.util.Locale

/** The median of the samples added within the last `spanUs` (at most `capacity` kept). Thread-safe. */
class RollingMedian(private val spanUs: Long = 1_000_000, private val capacity: Int = 512) {
    private val times = LongArray(capacity)
    private val values = LongArray(capacity)
    private var start = 0
    private var size = 0

    @Synchronized
    fun add(nowUs: Long, value: Long) {
        if (size == capacity) {
            start = (start + 1) % capacity
            size--
        }
        val i = (start + size) % capacity
        times[i] = nowUs
        values[i] = value
        size++
    }

    /** Null if nothing was added within the span. */
    @Synchronized
    fun median(nowUs: Long): Long? {
        while (size > 0 && nowUs - times[start] > spanUs) {
            start = (start + 1) % capacity
            size--
        }
        if (size == 0) return null
        val v = LongArray(size) { values[(start + it) % capacity] }
        v.sort()
        return v[size / 2]
    }
}

/** What the overlay shows (PLAN.md 6.2.11), sampled 4 times per second. */
data class OverlaySample(
    val width: Int,
    val height: Int,
    val epoch: Int,
    val renderedFps: Double,
    val mbps: Double,
    val lossPct: Double,
    val packetsRecovered: Long,
    val framesUnrecovered: Long,
    val noInputBufferWaits: Long,
    val netP50Ms: Double?,
    val decodeP50Ms: Double?,
    val rttMs: Double?,
)

fun formatOverlay(s: OverlaySample): String = buildString {
    fun f(pattern: String, vararg args: Any) = String.format(Locale.ROOT, pattern, *args)
    fun ms(v: Double?) = if (v == null) "-" else f("%.1f ms", v)
    appendLine("${s.width}x${s.height}  epoch ${s.epoch}")
    appendLine(f("%.0f fps  %.1f Mbps", s.renderedFps, s.mbps))
    appendLine(f("loss %.2f%%  recovered %d", s.lossPct, s.packetsRecovered))
    appendLine("unrecovered ${s.framesUnrecovered}  no-buffer waits ${s.noInputBufferWaits}")
    appendLine("net p50 ${ms(s.netP50Ms)}  decode p50 ${ms(s.decodeP50Ms)}")
    append("rtt ${ms(s.rttMs)}")
}

/** Packet loss as a percentage: packets that needed a NACK among those expected. */
fun lossPercent(received: Long, missing: Long): Double =
    if (received + missing <= 0) 0.0 else 100.0 * missing / (received + missing)
