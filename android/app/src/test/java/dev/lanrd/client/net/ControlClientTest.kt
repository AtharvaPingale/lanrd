package dev.lanrd.client.net

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.crypto.SessionKeys
import dev.lanrd.client.crypto.clientProof
import dev.lanrd.client.crypto.constantTimeEqual
import dev.lanrd.client.crypto.deriveSessionKeys
import dev.lanrd.client.crypto.helloAckCore
import dev.lanrd.client.crypto.hostProof
import dev.lanrd.client.crypto.randomBytes
import dev.lanrd.client.crypto.transcriptHash
import dev.lanrd.client.pairing.PairingInfo
import dev.lanrd.client.protocol.Auth
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.ControlMessage
import dev.lanrd.client.protocol.ErrorCode
import dev.lanrd.client.protocol.ErrorMessage
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.HelloAck
import dev.lanrd.client.protocol.Ping
import dev.lanrd.client.protocol.Pong
import dev.lanrd.client.protocol.Start
import dev.lanrd.client.protocol.Stop
import dev.lanrd.client.protocol.StreamConfig
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.async
import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.ServerSocket
import java.net.Socket
import java.nio.channels.DatagramChannel
import java.util.concurrent.CopyOnWriteArrayList
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertIs
import kotlin.test.assertTrue

/** The host side of the protocol, enough to drive ControlClient over a real loopback socket. */
private class FakeHost(private val secret: ByteArray) : AutoCloseable {
    val server = ServerSocket(0, 4, InetAddress.getLoopbackAddress())
    lateinit var socket: Socket
    private lateinit var input: DataInputStream
    private lateinit var output: BufferedOutputStream
    private lateinit var sealer: AeadChannel
    private lateinit var opener: AeadChannel
    private var sendCounter = 0L
    private var receiveCounter = 0L
    lateinit var hello: Hello

    fun accept() {
        socket = server.accept()
        socket.soTimeout = 5000
        input = DataInputStream(socket.getInputStream())
        output = BufferedOutputStream(socket.getOutputStream())
    }

    fun readPlain(): Pair<ByteArray, ControlMessage> {
        val (_, body) = ControlFraming.read(input, sealed = false)
        return body to (decodeControl(body) as ControlDecodeResult.Ok).message
    }

    /** HELLO -> HELLO_ACK -> AUTH. Returns false if the client's proof is wrong. */
    fun handshake(proofSecret: ByteArray = secret): Boolean {
        val (helloBody, m) = readPlain()
        hello = m as Hello
        val nh = randomBytes(16)
        val t = transcriptHash(helloBody, helloAckCore(2, nh))
        ControlFraming.writePlain(output, encodeControl(HelloAck(2, nh, hostProof(proofSecret, t)))!!)
        val (_, auth) = readPlain()
        if (!constantTimeEqual((auth as Auth).clientProof, clientProof(secret, t))) return false
        val keys: SessionKeys = deriveSessionKeys(secret, t)
        sealer = AeadChannel(keys.forChannel(Channel.CTRL_H2C), Channel.CTRL_H2C)
        opener = AeadChannel(keys.forChannel(Channel.CTRL_C2H), Channel.CTRL_C2H)
        return true
    }

    fun sendPlain(m: ControlMessage) = ControlFraming.writePlain(output, encodeControl(m)!!)

    fun send(m: ControlMessage) = ControlFraming.writeSealed(output, encodeControl(m)!!, sealer, sendCounter++)

    fun receive(): ControlMessage {
        val (prefix, body) = ControlFraming.read(input, sealed = true)
        val plain = ControlFraming.open(prefix, body, opener, receiveCounter++)!!
        return (decodeControl(plain) as ControlDecodeResult.Ok).message
    }

    /** The next message that isn't a PING (answered with PONG). */
    fun receiveNonPing(): ControlMessage {
        while (true) {
            val m = receive()
            if (m is Ping) send(Pong(m.pingId, m.clientTsUs, 123)) else return m
        }
    }

    override fun close() {
        runCatching { socket.close() }
        server.close()
    }
}

private class FakePipeline(var accept: Boolean = true) : StreamPipeline {
    var channel: DatagramChannel? = null
    var boundPort = -1
    val configs = CopyOnWriteArrayList<StreamConfig>()
    val pongs = CopyOnWriteArrayList<Pong>()
    @Volatile var ended = false

    override fun onSessionStarted(video: DatagramChannel, keys: SessionKeys) {
        channel = video
        boundPort = video.socket().localPort
    }
    override suspend fun applyConfig(config: StreamConfig): Boolean {
        configs.add(config)
        return accept
    }
    override fun onPong(pong: Pong, receivedUs: Long) {
        pongs.add(pong)
    }
    override fun onSessionEnded() {
        ended = true
    }
}

private fun waitFor(timeoutMs: Long = 3000, condition: () -> Boolean): Boolean {
    val end = System.currentTimeMillis() + timeoutMs
    while (System.currentTimeMillis() < end) {
        if (condition()) return true
        Thread.sleep(5)
    }
    return condition()
}

class ControlClientTest {
    private val secret = ByteArray(32) { (it + 1).toByte() }
    private val host = FakeHost(secret)
    private val pipeline = FakePipeline()

    @AfterTest
    fun tearDown() = host.close()

    private fun client(sessionTimeoutMs: Long = 3000) = ControlClient(
        pairing = PairingInfo("127.0.0.1", host.server.localPort, ByteArray(8), ByteArray(8), secret),
        pipeline = pipeline,
        device = DeviceInfo("test phone", 3120, 1440),
        clockUs = { System.nanoTime() / 1000 },
        describeError = { "described: ${it.javaClass.simpleName}" },
        preferredVideoPort = 0,
        sessionTimeoutMs = sessionTimeoutMs,
    )

    private fun config(epoch: Int, inputPort: Int) =
        StreamConfig(epoch, firstFrameId = 10L * epoch, width = 3440, height = 1440, fps = 60, bitrateKbps = 20000, inputPort = inputPort)

    private fun <T> session(c: ControlClient, hostSide: suspend CoroutineScope.() -> T): T = runBlocking {
        withTimeout(15000) {
            val run = async(Dispatchers.IO) { c.run(this) }
            val r = async(Dispatchers.IO) {
                host.accept()
                hostSide()
            }.await()
            run.await()
            r
        }
    }

    @Test
    fun streamConfigIsAppliedThenAcknowledgedWithStart() {
        val udp = DatagramChannel.open().bind(InetSocketAddress(InetAddress.getLoopbackAddress(), 0))
        val inputPort = udp.socket().localPort
        val c = client()
        session(c) {
            assertTrue(host.handshake())
            assertEquals("test phone", host.hello.deviceName)
            host.send(config(1, inputPort))
            assertEquals(Start(1), host.receiveNonPing())
            assertEquals(ConnectionState.Streaming(config(1, inputPort)), c.state.value)

            host.send(ErrorMessage(ErrorCode.CAPTURE_LOST, "locked"))
            host.send(config(2, inputPort))
            assertEquals(Start(2), host.receiveNonPing())
            host.send(ErrorMessage(ErrorCode.ENCODER_FAILED, "nvenc died"))
        }
        assertEquals(listOf(config(1, inputPort), config(2, inputPort)), pipeline.configs.toList())
        assertEquals(host.hello.videoPort, pipeline.boundPort) // HELLO reports the bound port.
        assertTrue(!pipeline.channel!!.isOpen) // Closed when the session ended.
        assertEquals(ConnectionState.Error("Host video encoder failed; check the host log"), c.state.value)
        assertTrue(pipeline.ended)
        udp.close()
    }

    @Test
    fun captureLostKeepsTheSessionAndPingsGetPongs() {
        val c = client()
        session(c) {
            assertTrue(host.handshake())
            host.send(config(1, 9))
            assertEquals(Start(1), host.receiveNonPing())
            host.send(ErrorMessage(ErrorCode.CAPTURE_LOST, "locked"))
            assertTrue(waitFor { c.state.value is ConnectionState.HostUnavailable }) // Still up.
            val ping = host.receive()
            assertIs<Ping>(ping)
            host.send(Pong(ping.pingId, ping.clientTsUs, 77))
            assertTrue(waitFor { pipeline.pongs.any { it.hostTsUs == 77L } })
            c.stop()
            assertEquals(Stop, host.receiveNonPing())
        }
        assertTrue(pipeline.pongs.any { it.hostTsUs == 77L })
        assertEquals(ConnectionState.Idle, c.state.value) // Stopped by the user.
    }

    @Test
    fun silenceEndsTheSession() {
        val c = client(sessionTimeoutMs = 300)
        session(c) {
            assertTrue(host.handshake())
            Thread.sleep(1000) // Say nothing.
        }
        assertEquals(ConnectionState.Error("described: SocketTimeoutException", retry = true), c.state.value)
    }

    @Test
    fun aHostWithAnotherSecretIsNotRecognized() {
        val c = client()
        session(c) {
            // The client closes without sending AUTH, so the host's read of it fails.
            runCatching { host.handshake(proofSecret = ByteArray(32)) }
        }
        assertEquals(ConnectionState.Error("Host not recognized, re-pair"), c.state.value)
    }

    @Test
    fun aPlaintextErrorDuringTheHandshakeEndsIt() {
        val c = client()
        session(c) {
            host.readPlain()
            host.sendPlain(ErrorMessage(ErrorCode.VERSION_MISMATCH, "v2"))
        }
        assertEquals(ConnectionState.Error("Host and app versions don't match"), c.state.value)
    }

    @Test
    fun aDecoderThatCanNotBePreparedEndsTheSession() {
        pipeline.accept = false
        val c = client()
        session(c) {
            assertTrue(host.handshake())
            host.send(config(1, 9))
            Thread.sleep(300)
        }
        assertEquals(ConnectionState.Error("The video decoder could not be prepared"), c.state.value)
    }
}
