package dev.lanrd.client.net

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.crypto.SessionKeys
import dev.lanrd.client.crypto.randomBytes
import dev.lanrd.client.pairing.PairingInfo
import dev.lanrd.client.protocol.CLIENT_VIDEO_PORT
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.ControlMessage
import dev.lanrd.client.protocol.ErrorCode
import dev.lanrd.client.protocol.ErrorMessage
import dev.lanrd.client.protocol.HANDSHAKE_TIMEOUT_MS
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.HelloAck
import dev.lanrd.client.protocol.NONCE_SIZE
import dev.lanrd.client.protocol.PING_INTERVAL_MS
import dev.lanrd.client.protocol.Ping
import dev.lanrd.client.protocol.Pong
import dev.lanrd.client.protocol.SESSION_TIMEOUT_MS
import dev.lanrd.client.protocol.Start
import dev.lanrd.client.protocol.Stop
import dev.lanrd.client.protocol.StreamConfig
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.cancelAndJoin
import kotlinx.coroutines.channels.Channel as CoroutineChannel
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import kotlinx.coroutines.withTimeoutOrNull
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.EOFException
import java.io.IOException
import java.net.BindException
import java.net.InetSocketAddress
import java.net.Socket
import java.net.SocketTimeoutException
import java.nio.channels.DatagramChannel

sealed interface ConnectionState {
    data object Idle : ConnectionState
    data object Connecting : ConnectionState
    data class Streaming(val config: StreamConfig) : ConnectionState
    /** ERROR CAPTURE_LOST: the session is up but the host screen is unavailable. */
    data class HostUnavailable(val config: StreamConfig?) : ConnectionState
    data class Error(val reason: String, val retry: Boolean = false) : ConnectionState
}

/** What the session drives: video-rx and the decoder (P3.4, P3.5), and clock sync (P3.6). */
interface StreamPipeline {
    /** After auth: the bound video channel (connected later) and the session keys. */
    fun onSessionStarted(video: DatagramChannel, keys: SessionKeys)

    /**
     * STREAM_CONFIG steps 1-2 (PLAN.md 6.2.5): reset the assembler for the epoch (video-rx
     * acknowledges), then Recreate or Flush the decoder (decoder-out acknowledges). False ends
     * the session.
     */
    suspend fun applyConfig(config: StreamConfig): Boolean

    fun onPong(pong: Pong, receivedUs: Long) {}

    /** The session is over; stop using the channel. */
    fun onSessionEnded() {}
}

data class DeviceInfo(val name: String, val screenWidth: Int, val screenHeight: Int)

/**
 * One control session (PLAN.md 6.2.5): video channel, TCP connect, handshake, then a writer
 * coroutine (sole owner of the K_ctrl_c2h counter), PING every second, and the reader loop that
 * ends the session after SESSION_TIMEOUT of silence.
 */
class ControlClient(
    private val pairing: PairingInfo,
    private val pipeline: StreamPipeline,
    private val device: DeviceInfo,
    private val clockUs: () -> Long,
    private val describeError: (Throwable) -> String,
    private val preferredVideoPort: Int = CLIENT_VIDEO_PORT,
    private val connectTimeoutMs: Int = 3000,
    private val sessionTimeoutMs: Long = SESSION_TIMEOUT_MS,
    private val configTimeoutMs: Long = 2500,
    private val nonce: () -> ByteArray = { randomBytes(NONCE_SIZE) },
) {
    private val _state = MutableStateFlow<ConnectionState>(ConnectionState.Idle)
    val state: StateFlow<ConnectionState> = _state

    private val outbox = CoroutineChannel<ControlMessage>(CoroutineChannel.UNLIMITED)
    @Volatile private var socket: Socket? = null
    @Volatile private var stopping = false
    private var video: DatagramChannel? = null
    private var connectedInputPort = -1
    private var lastConfig: StreamConfig? = null
    private var streamingSinceUs: Long? = null

    /** How long the session had been streaming; read after [run] returns. */
    @Volatile var streamedMs = 0L
        private set

    /** Queues a message for the writer (sealed). False once the session is over. */
    fun send(message: ControlMessage): Boolean = outbox.trySend(message).isSuccess

    /** Sends STOP and ends the session (PLAN.md 6.2.8: onPause). */
    fun stop() {
        stopping = true
        send(Stop)
        outbox.close()
    }

    /** Runs the whole session; returns when it has ended. The final state says why. */
    suspend fun run(scope: CoroutineScope) = withContext(Dispatchers.IO) {
        _state.value = ConnectionState.Connecting
        val end: ConnectionState = try {
            session(scope)
        } catch (e: SocketTimeoutException) {
            if (lastConfig != null) ConnectionState.Error("The host stopped responding", retry = true) else connectionFailed(e)
        } catch (e: EOFException) {
            ConnectionState.Error("The host closed the connection", retry = true)
        } catch (e: ProtocolException) {
            ConnectionState.Error("Protocol error: ${e.message}")
        } catch (e: IOException) {
            if (stopping) ConnectionState.Idle else connectionFailed(e)
        } finally {
            outbox.close()
            runCatching { socket?.close() }
            runCatching { video?.close() }
            streamingSinceUs?.let { streamedMs = (clockUs() - it) / 1000 }
            pipeline.onSessionEnded()
        }
        _state.value = if (stopping && end is ConnectionState.Error) ConnectionState.Idle else end
    }

    private suspend fun session(scope: CoroutineScope): ConnectionState {
        // Before HELLO: the video channel, on the default port or an ephemeral one if taken.
        val channel = DatagramChannel.open()
        video = channel
        try {
            channel.bind(InetSocketAddress(preferredVideoPort))
        } catch (e: BindException) {
            channel.bind(InetSocketAddress(0))
        }
        channel.configureBlocking(false)
        runCatching { channel.socket().receiveBufferSize = 8 * 1024 * 1024 }
        val videoPort = channel.socket().localPort

        val s = Socket()
        socket = s
        s.tcpNoDelay = true
        s.connect(InetSocketAddress(pairing.host, pairing.port), connectTimeoutMs)
        val input = DataInputStream(s.getInputStream().buffered())
        val output = BufferedOutputStream(s.getOutputStream())

        // Handshake (PLAN.md 5.2), bounded by HANDSHAKE_TIMEOUT.
        s.soTimeout = HANDSHAKE_TIMEOUT_MS.toInt()
        val hs = ClientHandshake(
            pairing.secret,
            Hello(nc = nonce(), videoPort = videoPort, clientScreenW = device.screenWidth,
                clientScreenH = device.screenHeight, deviceName = device.name.take(64),
                deviceId = pairing.deviceId),
        )
        ControlFraming.writePlain(output, hs.helloBytes)
        val (_, ackBody) = ControlFraming.read(input, sealed = false)
        val ack = when (val r = decodeControl(ackBody)) {
            is ControlDecodeResult.Ok -> r.message
            else -> return ConnectionState.Error("Protocol error: unreadable HELLO_ACK")
        }
        if (ack is ErrorMessage) return errorState(ack) ?: ConnectionState.Error("Host error ${ack.code}")
        if (ack !is HelloAck) return ConnectionState.Error("Protocol error: expected HELLO_ACK")
        val keys = when (val r = hs.onHelloAck(ack)) {
            is ClientHandshake.Result.Authenticated -> {
                ControlFraming.writePlain(output, r.authBytes)
                r.keys
            }
            ClientHandshake.Result.HostNotRecognized -> return ConnectionState.Error("Host not recognized, re-pair")
            ClientHandshake.Result.VersionMismatch -> return ConnectionState.Error("Host and app versions don't match")
        }
        pipeline.onSessionStarted(channel, keys)
        s.soTimeout = sessionTimeoutMs.toInt() // Keepalive: silence for this long ends the session.

        val writer = scope.launch(Dispatchers.IO) {
            val sealer = AeadChannel(keys.forChannel(Channel.CTRL_C2H), Channel.CTRL_C2H)
            var counter = 0L
            try {
                for (m in outbox) {
                    val body = encodeControl(m) ?: continue
                    ControlFraming.writeSealed(output, body, sealer, counter++)
                    if (m == Stop) break
                }
            } catch (e: IOException) {
                // The reader sees the closed socket too.
            }
            if (stopping) runCatching { s.close() }
        }
        val pinger = scope.launch {
            var id = 0L
            while (true) {
                send(Ping(id++ and 0xFFFFFFFFL, clockUs()))
                delay(PING_INTERVAL_MS)
            }
        }
        try {
            val opener = AeadChannel(keys.forChannel(Channel.CTRL_H2C), Channel.CTRL_H2C)
            var counter = 0L
            while (true) {
                val (prefix, body) = ControlFraming.read(input, sealed = true)
                val plain = ControlFraming.open(prefix, body, opener, counter++)
                    ?: return ConnectionState.Error("A control message failed to authenticate")
                when (val r = decodeControl(plain)) {
                    is ControlDecodeResult.Ok -> handle(r.message)?.let { return it }
                    ControlDecodeResult.Malformed -> return ConnectionState.Error("Protocol error: malformed message")
                    is ControlDecodeResult.UnknownType -> Unit // Forward compatibility.
                }
            }
        } finally {
            pinger.cancelAndJoin()
            outbox.close()
            writer.join()
            keys.wipe()
        }
    }

    /** A network failure is worth retrying, unless it is the missing local network permission. */
    private fun connectionFailed(e: Throwable): ConnectionState.Error {
        val reason = describeError(e)
        return ConnectionState.Error(reason, retry = reason != LocalNetworkAccess.MESSAGE_OFF)
    }

    /** Handles one host message; a non-null result ends the session. */
    private suspend fun handle(m: ControlMessage): ConnectionState? {
        when (m) {
            is StreamConfig -> {
                val channel = video ?: return ConnectionState.Error("No video channel")
                if (m.inputPort != connectedInputPort) {
                    if (channel.isConnected) channel.disconnect()
                    channel.connect(InetSocketAddress(pairing.host, m.inputPort))
                    connectedInputPort = m.inputPort
                }
                val ok = withTimeoutOrNull(configTimeoutMs) { pipeline.applyConfig(m) } ?: false
                if (!ok) return ConnectionState.Error("The video decoder could not be prepared")
                lastConfig = m
                if (streamingSinceUs == null) streamingSinceUs = clockUs()
                _state.value = ConnectionState.Streaming(m) // Also clears "host screen unavailable".
                send(Start(m.epoch))
            }
            is Pong -> pipeline.onPong(m, clockUs())
            is ErrorMessage -> errorState(m)?.let { return it }
            else -> Unit
        }
        return null
    }

    /** PLAN.md 6.2.5: null keeps the session. */
    private fun errorState(e: ErrorMessage): ConnectionState? = when (e.code) {
        ErrorCode.CAPTURE_LOST -> {
            _state.value = ConnectionState.HostUnavailable(lastConfig)
            null
        }
        ErrorCode.ENCODER_FAILED -> ConnectionState.Error("Host video encoder failed; check the host log")
        ErrorCode.INTERNAL -> ConnectionState.Error("Host error")
        ErrorCode.VERSION_MISMATCH -> ConnectionState.Error("Host and app versions don't match")
        ErrorCode.BUSY -> ConnectionState.Error("The host is busy", retry = true)
        else -> null // Unknown: logged by the caller and ignored.
    }
}
