package dev.lanrd.client.ui

import dev.lanrd.client.crypto.SessionKeys
import dev.lanrd.client.input.InputSender
import dev.lanrd.client.input.InputSenderCore
import dev.lanrd.client.media.DatagramOut
import dev.lanrd.client.media.Decoder
import dev.lanrd.client.media.OverlaySample
import dev.lanrd.client.media.RollingMedian
import dev.lanrd.client.media.VideoReceiver
import dev.lanrd.client.media.VideoReceiverCore
import dev.lanrd.client.media.formatOverlay
import dev.lanrd.client.media.lossPercent
import dev.lanrd.client.net.ClockSync
import dev.lanrd.client.net.ControlClient
import dev.lanrd.client.net.StreamPipeline
import dev.lanrd.client.protocol.ClientStats
import dev.lanrd.client.protocol.KEY_FLAG_DOWN
import dev.lanrd.client.protocol.KEY_FLAG_EXTENDED
import dev.lanrd.client.protocol.Key
import dev.lanrd.client.protocol.MAX_TEXT_BYTES
import dev.lanrd.client.protocol.MouseButton
import dev.lanrd.client.protocol.Text
import dev.lanrd.client.protocol.Pong
import dev.lanrd.client.protocol.RestartEncoder
import dev.lanrd.client.protocol.StreamConfig
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Job
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withTimeoutOrNull
import java.net.InetSocketAddress
import java.nio.ByteBuffer
import java.nio.channels.DatagramChannel

/**
 * Wires one session's ControlClient, video-rx and the decoder together (PLAN.md 6.2.5-6.2.7),
 * plus clock sync, the stats overlay and CLIENT_STATS (6.2.11). [control] is set right after
 * construction, before the session starts.
 */
class StreamSession(private val decoder: Decoder, private val host: String, private val clockUs: () -> Long) : StreamPipeline {
    lateinit var control: ControlClient
    @Volatile var core: VideoReceiverCore? = null
        private set
    @Volatile private var config: StreamConfig? = null
    private var receiver: VideoReceiver? = null
    private var decoderSize: Pair<Int, Int>? = null

    val clock = ClockSync()
    private val netMedian = RollingMedian()
    private val decodeMedian = RollingMedian()
    @Volatile private var lastRenderUs = 0L
    private var inputKey: ByteArray? = null // A copy: the session keys are wiped when it ends.
    private var inputChannel: DatagramChannel? = null
    /** MOUSE_ABS and SCROLL (PLAN.md 6.2.9); null until the first STREAM_CONFIG. */
    @Volatile var input: InputSender? = null
        private set

    /** KEY over the control channel (scan 0: the host derives it). */
    fun sendKey(vk: Int, down: Boolean, extended: Boolean) {
        if (!::control.isInitialized || config == null) return
        val flags = (if (down) KEY_FLAG_DOWN else 0) or (if (extended) KEY_FLAG_EXTENDED else 0)
        control.send(Key(vk, 0, flags))
    }

    /** TEXT, split into messages of at most MAX_TEXT_BYTES of UTF-8 on code point boundaries. */
    fun sendText(text: String) {
        if (!::control.isInitialized || config == null) return
        val chunk = StringBuilder()
        var bytes = 0
        var i = 0
        while (i < text.length) {
            val cp = text.codePointAt(i)
            val n = String(Character.toChars(cp)).toByteArray(Charsets.UTF_8).size
            if (bytes + n > MAX_TEXT_BYTES) {
                control.send(Text(chunk.toString()))
                chunk.clear()
                bytes = 0
            }
            chunk.appendCodePoint(cp)
            bytes += n
            i += Character.charCount(cp)
        }
        if (chunk.isNotEmpty()) control.send(Text(chunk.toString()))
    }

    /** MOUSE_BUTTON over the control channel; it carries its own position. */
    fun sendButton(button: Int, down: Boolean, x: Int, y: Int) {
        if (::control.isInitialized && config != null) control.send(MouseButton(button, if (down) 1 else 0, x, y))
    }

    override fun onSessionStarted(video: DatagramChannel, keys: SessionKeys) {
        inputKey = keys.input.copyOf()
        val nackBuffer = ByteBuffer.allocateDirect(512)
        val out = DatagramOut { buf, off, len ->
            nackBuffer.clear()
            nackBuffer.put(buf, off, len)
            nackBuffer.flip()
            video.write(nackBuffer)
        }
        decoder.onRendered = { ptsUs ->
            // decode_ms = render time - queue time; the frame was queued at its completion time.
            val now = clockUs()
            lastRenderUs = now
            decodeMedian.add(now, now - ptsUs)
        }
        val c = VideoReceiverCore(
            keys = keys,
            sink = decoder,
            out = out,
            sendRestart = { epoch -> control.send(RestartEncoder(epoch)) },
            codecResetCount = { decoder.codecResetCount.get() },
            minRttUs = { clock.minRttUs },
            lastRenderUs = { lastRenderUs },
            onFrameNet = { completeUs, hostTs -> clock.netUs(completeUs, hostTs)?.let { netMedian.add(completeUs, it) } },
        )
        core = c
        receiver = VideoReceiver(video, c, clockUs).also { it.start() }
    }

    override suspend fun applyConfig(config: StreamConfig): Boolean {
        val c = core ?: return false
        // 1. video-rx resets the assembler for the epoch and acknowledges.
        c.publishConfig(config).await()
        // 2. Recreate the decoder if the size changed, otherwise Flush it (2 s timeout).
        val size = config.width to config.height
        val ack = if (size != decoderSize) decoder.recreate(config.width, config.height) else decoder.flush()
        val ok = withTimeoutOrNull(2000) { ack.await() } ?: false
        decoderSize = if (ok) size else null
        if (ok) {
            this.config = config
            lastRenderUs = clockUs() // The stall detector starts counting from here.
            startInput(config.inputPort)
        }
        return ok
    }

    override fun onPong(pong: Pong, receivedUs: Long) = clock.onPong(pong.clientTsUs, receivedUs, pong.hostTsUs)

    /** input-tx: its own channel, connected to host:input_port (PLAN.md 6.2.9). */
    private fun startInput(inputPort: Int) {
        if (input != null) return
        val key = inputKey ?: return
        val ch = DatagramChannel.open()
        ch.connect(InetSocketAddress(host, inputPort))
        inputChannel = ch
        val buffer = ByteBuffer.allocateDirect(64)
        val core = InputSenderCore(key) { buf, off, len ->
            buffer.clear()
            buffer.put(buf, off, len)
            buffer.flip()
            ch.write(buffer)
        }
        input = InputSender(core).also { it.start() }
    }

    override fun onSessionEnded() {
        input?.stop()
        input = null
        runCatching { inputChannel?.close() }
        inputChannel = null
        inputKey?.fill(0)
        decoder.onRendered = null
        receiver?.stop()
        receiver = null
        core = null
    }

    /**
     * The overlay text 4 times per second, and CLIENT_STATS every second (PLAN.md 6.2.11),
     * until the returned job is cancelled.
     */
    fun startStats(scope: CoroutineScope, overlay: (String) -> Unit): Job = scope.launch {
        var lastUs = clockUs()
        var lastRendered = decoder.framesRendered.get()
        var lastBytes = 0L
        var tick = 0
        while (true) {
            delay(250)
            val c = core ?: continue
            val cfg = config ?: continue
            val now = clockUs()
            val seconds = (now - lastUs).coerceAtLeast(1) / 1e6
            val rendered = decoder.framesRendered.get()
            val bytes = c.counters.bytes
            val a = c.assembler.stats
            val sample = OverlaySample(
                width = cfg.width,
                height = cfg.height,
                epoch = c.assembler.epoch,
                renderedFps = (rendered - lastRendered) / seconds,
                mbps = (bytes - lastBytes) * 8 / seconds / 1e6,
                lossPct = lossPercent(a.packets, a.nacks.distinctRequested),
                packetsRecovered = a.recovered,
                framesUnrecovered = a.framesUnrecovered,
                noInputBufferWaits = a.decoderWaits,
                netP50Ms = netMedian.median(now)?.let { it / 1000.0 },
                decodeP50Ms = decodeMedian.median(now)?.let { it / 1000.0 },
                rttMs = clock.minRttUs.takeIf { it > 0 }?.let { it / 1000.0 },
            )
            overlay(formatOverlay(sample))
            lastUs = now
            lastRendered = rendered
            lastBytes = bytes
            if (++tick % 4 == 0) {
                control.send(
                    ClientStats(
                        framesRendered = rendered and 0xFFFF_FFFFL,
                        framesUnrecovered = a.framesUnrecovered and 0xFFFF_FFFFL,
                        packetsLost = a.nacks.distinctRequested and 0xFFFF_FFFFL,
                        packetsRecovered = a.recovered and 0xFFFF_FFFFL,
                        decodeP50 = tenths(decodeMedian.median(now)),
                        netP50 = tenths(netMedian.median(now)),
                    ),
                )
            }
        }
    }

    /** µs to the 0.1 ms units of CLIENT_STATS, clamped to u16. */
    private fun tenths(us: Long?): Int = ((us ?: 0L) / 100).coerceIn(0, 0xFFFF).toInt()
}
