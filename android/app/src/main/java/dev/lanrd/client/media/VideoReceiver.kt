package dev.lanrd.client.media

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.crypto.OpenResult
import dev.lanrd.client.crypto.ReplayWindow
import dev.lanrd.client.crypto.SessionKeys
import dev.lanrd.client.crypto.openWithReplay
import dev.lanrd.client.protocol.CLIENT_UDP_HEADER_SIZE
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ClientKind
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.MAX_NACK_PLAINTEXT
import dev.lanrd.client.protocol.MAX_VIDEO_DATAGRAM
import dev.lanrd.client.protocol.Nack
import dev.lanrd.client.protocol.RESTART_RESEND_MS
import dev.lanrd.client.protocol.StreamConfig
import dev.lanrd.client.protocol.VIDEO_HEADER_SIZE
import dev.lanrd.client.protocol.VideoHeader
import dev.lanrd.client.protocol.encodeNack
import dev.lanrd.client.protocol.parseVideoDatagram
import dev.lanrd.client.protocol.writeClientUdpHeader
import kotlinx.coroutines.CompletableDeferred
import java.io.IOException
import java.net.PortUnreachableException
import java.nio.ByteBuffer
import java.nio.channels.DatagramChannel
import java.nio.channels.SelectionKey
import java.nio.channels.Selector
import java.util.concurrent.atomic.AtomicReference

private const val STALL_US = 1_000_000L
private const val STALL_PACKETS_US = 100_000L // "Packets are arriving": one within the last 100 ms.

/** The decoder side of emission (PLAN.md 6.2.7 tryQueueFrame); implemented by the Decoder. */
fun interface FrameSink {
    fun tryQueueFrame(data: ByteArray, len: Int, ptsUs: Long, keyframe: Boolean): EmitResult
}

/** Where sealed NACK datagrams go: the connected video channel on a device. */
fun interface DatagramOut {
    @Throws(IOException::class)
    fun write(buf: ByteArray, off: Int, len: Int)
}

class VideoCounters {
    @Volatile var datagrams = 0L
    @Volatile var bytes = 0L
    @Volatile var malformed = 0L
    @Volatile var aeadFailures = 0L
    @Volatile var replayed = 0L
    @Volatile var portUnreachable = 0L
    @Volatile var nacksSent = 0L
    @Volatile var restartsSent = 0L
}

/**
 * video-rx's logic (PLAN.md 6.2.6), without the thread or socket so JVM tests can drive it:
 * pending STREAM_CONFIG, codecResetCount, per-packet check -> open -> commit into the
 * FrameAssembler, NACKs sealed with K_nack, and RESTART_ENCODER while awaiting an epoch.
 * Everything runs on video-rx, except [publishConfig].
 */
class VideoReceiverCore(
    keys: SessionKeys,
    private val sink: FrameSink,
    private val out: DatagramOut,
    private val sendRestart: (epoch: Int) -> Unit,
    private val codecResetCount: () -> Long,
    private val minRttUs: () -> Long = { 0L },
    /** When the decoder last rendered a frame (µs, same clock), for the stall detector. */
    private val lastRenderUs: () -> Long = { 0L },
    /** Per-frame network time in µs (PLAN.md 6.2.11), given the frame's host_send_ts_us. */
    private val onFrameNet: (completeUs: Long, hostSendTsUs: Long) -> Unit = { _, _ -> },
) : AssemblerOutput {
    private class Pending(val config: StreamConfig, val ack: CompletableDeferred<Unit>)

    private val pending = AtomicReference<Pending?>(null)
    private val opener = AeadChannel(keys.forChannel(Channel.VIDEO), Channel.VIDEO)
    private val nackSealer = AeadChannel(keys.forChannel(Channel.NACK), Channel.NACK)
    private val window = ReplayWindow()
    private val header = VideoHeader()
    private val plain = ByteArray(MAX_VIDEO_DATAGRAM)
    private val nackPlain = ByteArray(MAX_NACK_PLAINTEXT)
    private val nackOut = ByteArray(CLIENT_UDP_HEADER_SIZE + MAX_NACK_PLAINTEXT + GCM_TAG)
    private var nackSeq = 0L
    private var lastCodecResets = codecResetCount()
    private var lastRestartUs = 0L
    private var config: StreamConfig? = null
    private var lastNowUs = 0L // The time of the call in progress, for onAwaitingEpoch.
    private var appliedRttUs = -1L
    private var lastPacketUs = 0L
    private var epochStartUs = 0L
    // host_send_ts_us of the frames in the assembler's window, by frame_id % SLOTS.
    private val hostSendTs = LongArray(FrameAssembler.SLOTS)
    private val hostSendFrame = LongArray(FrameAssembler.SLOTS) { -1L }

    /** Times the stall detector put the assembler into awaiting-epoch. */
    @Volatile var stalls = 0L
        private set

    val assembler = FrameAssembler(this, AssemblerTiming())
    val counters = VideoCounters()

    /** ControlClient, on STREAM_CONFIG: completes once the assembler has been reset (step 1). */
    fun publishConfig(config: StreamConfig): CompletableDeferred<Unit> {
        val p = Pending(config, CompletableDeferred())
        pending.getAndSet(p)?.ack?.complete(Unit) // Superseded: nothing waits on the old one.
        return p.ack
    }

    /** Top of each loop iteration: a new STREAM_CONFIG, then decoder resets. */
    fun beginIteration(nowUs: Long) {
        lastNowUs = nowUs
        pending.getAndSet(null)?.let { p ->
            config = p.config
            appliedRttUs = minRttUs()
            assembler.timing = AssemblerTiming.forConditions(appliedRttUs, p.config.fps)
            assembler.reset(p.config.epoch, p.config.firstFrameId) // Also ends awaiting-epoch.
            epochStartUs = nowUs
            p.ack.complete(Unit)
        }
        // NACK_RETRY follows the lowest RTT (PLAN.md 6.2.11).
        val c = config
        val rtt = minRttUs()
        if (c != null && rtt != appliedRttUs) {
            appliedRttUs = rtt
            assembler.timing = AssemblerTiming.forConditions(rtt, c.fps)
        }
        val resets = codecResetCount()
        if (resets != lastCodecResets) {
            lastCodecResets = resets
            // A fresh decoder can't decode P-frames without their IDR (rule 10).
            assembler.enterAwaitingEpoch()
        }
        // Stall detector (PLAN.md 6.2.6): packets arriving but nothing rendered for 1 s.
        if (c != null && !assembler.awaitingEpoch && nowUs - lastPacketUs < STALL_PACKETS_US &&
            nowUs - maxOf(lastRenderUs(), epochStartUs) > STALL_US
        ) {
            stalls++
            assembler.enterAwaitingEpoch()
        }
        if (assembler.awaitingEpoch && nowUs - lastRestartUs >= RESTART_RESEND_MS * 1000) {
            restart(nowUs)
        }
    }

    fun onDatagram(buf: ByteArray, off: Int, len: Int, nowUs: Long) {
        lastNowUs = nowUs
        counters.datagrams++
        counters.bytes += len
        if (!parseVideoDatagram(buf, off, len, header)) {
            counters.malformed++
            return
        }
        if (config == null || header.epoch != assembler.epoch) {
            assembler.stats.otherEpoch++
            return
        }
        val sealedOff = off + VIDEO_HEADER_SIZE
        val sealedLen = len - VIDEO_HEADER_SIZE
        when (openWithReplay(window, opener, header.seq, buf, off, VIDEO_HEADER_SIZE, buf, sealedOff, sealedLen, plain, 0)) {
            OpenResult.REPLAYED -> counters.replayed++
            OpenResult.AUTH_FAILED -> counters.aeadFailures++
            OpenResult.OK -> {
                lastPacketUs = nowUs
                val slot = (header.frameId % FrameAssembler.SLOTS).toInt()
                if (header.packetIndex == 0 || hostSendFrame[slot] != header.frameId) {
                    hostSendFrame[slot] = header.frameId
                    hostSendTs[slot] = header.hostSendTsUs
                }
                assembler.onPacket(header, plain, 0, sealedLen - GCM_TAG, nowUs)
            }
        }
    }

    fun tick(nowUs: Long) {
        lastNowUs = nowUs
        assembler.tick(nowUs)
    }

    // --- AssemblerOutput ---

    override fun tryQueueFrame(frameId: Long, keyframe: Boolean, data: ByteArray, len: Int, completeUs: Long): EmitResult {
        val r = sink.tryQueueFrame(data, len, completeUs, keyframe)
        val slot = (frameId % FrameAssembler.SLOTS).toInt()
        if (r == EmitResult.QUEUED && hostSendFrame[slot] == frameId) onFrameNet(completeUs, hostSendTs[slot])
        return r
    }

    override fun sendNack(nack: Nack) {
        val n = encodeNack(nack, nackPlain, 0)
        if (n == 0) return
        val seq = nackSeq++
        writeClientUdpHeader(nackOut, 0, ClientKind.NACK, seq)
        if (!nackSealer.seal(seq, nackOut, 0, CLIENT_UDP_HEADER_SIZE, nackPlain, 0, n, nackOut, CLIENT_UDP_HEADER_SIZE)) return
        try {
            out.write(nackOut, 0, CLIENT_UDP_HEADER_SIZE + n + GCM_TAG)
            counters.nacksSent++
        } catch (e: PortUnreachableException) {
            counters.portUnreachable++ // The host isn't listening yet.
        } catch (e: IOException) {
            // Counted as unsent; video-rx keeps going.
        }
    }

    override fun onAwaitingEpoch(epoch: Int) = restart(lastNowUs)

    private fun restart(nowUs: Long) {
        lastRestartUs = nowUs
        counters.restartsSent++
        sendRestart(assembler.epoch)
    }
}

/**
 * The video-rx thread (PLAN.md 6.2.6): the connected, non-blocking channel with a Selector,
 * `select(1)`, every waiting datagram, then the assembler tick.
 */
class VideoReceiver(
    private val channel: DatagramChannel,
    private val core: VideoReceiverCore,
    private val clockUs: () -> Long,
) {
    @Volatile private var running = false
    private var thread: Thread? = null
    private var selector: Selector? = null

    fun start() {
        running = true
        thread = Thread(::loop, "video-rx").apply {
            priority = Thread.MAX_PRIORITY
            start()
        }
    }

    fun stop() {
        running = false
        selector?.wakeup()
        thread?.join(1000)
    }

    private fun loop() {
        val sel = Selector.open()
        selector = sel
        val buffer = ByteBuffer.allocateDirect(2048)
        val array = ByteArray(2048)
        try {
            channel.register(sel, SelectionKey.OP_READ)
            while (running) {
                core.beginIteration(clockUs())
                sel.select(1)
                sel.selectedKeys().clear()
                while (true) {
                    buffer.clear()
                    val n = try {
                        if (!channel.isConnected) break
                        channel.read(buffer)
                    } catch (e: PortUnreachableException) {
                        core.counters.portUnreachable++
                        continue
                    }
                    if (n <= 0) break
                    buffer.flip()
                    buffer.get(array, 0, n)
                    core.onDatagram(array, 0, n, clockUs())
                }
                core.tick(clockUs())
            }
        } catch (e: IOException) {
            // The channel was closed with the session.
        } finally {
            runCatching { sel.close() }
        }
    }
}
