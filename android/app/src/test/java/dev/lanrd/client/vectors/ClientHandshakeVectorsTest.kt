package dev.lanrd.client.vectors

import dev.lanrd.client.net.ClientHandshake
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.HelloAck
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertIs

/** The client handshake against protocol/test-vectors/handshake.json, byte for byte. */
class ClientHandshakeVectorsTest {
    private val v = TestVectors.obj("handshake.json")
    private val h = v.obj("hello")
    private val hello = Hello(
        version = h.int("version"),
        nc = hex(h.string("nc")),
        deviceId = hex(h.string("device_id")),
        videoPort = h.int("video_port"),
        clientScreenW = h.int("client_screen_w"),
        clientScreenH = h.int("client_screen_h"),
        deviceName = h.string("device_name"),
    )
    private val ack = HelloAck(2, hex(v.string("nh")), hex(v.string("host_proof")))

    @Test
    fun helloAuthAndKeysMatchTheVectors() {
        val hs = ClientHandshake(hex(v.string("secret")), hello)
        assertContentEquals(hex(v.string("hello_msg")), hs.helloBytes)
        val r = assertIs<ClientHandshake.Result.Authenticated>(hs.onHelloAck(ack))
        assertContentEquals(hex(v.string("auth_msg")), r.authBytes)
        val keys = v.obj("keys")
        assertContentEquals(hex(keys.obj("ctrl_c2h").string("key")), r.keys.ctrlC2H)
        assertContentEquals(hex(keys.obj("ctrl_h2c").string("key")), r.keys.ctrlH2C)
        assertContentEquals(hex(keys.obj("video").string("key")), r.keys.video)
        assertContentEquals(hex(keys.obj("input").string("key")), r.keys.input)
        assertContentEquals(hex(keys.obj("nack").string("key")), r.keys.nack)
    }

    @Test
    fun aWrongHostProofOrVersionIsRefused() {
        val secret = hex(v.string("secret"))
        val badProof = hex(v.string("host_proof")).also { it[0] = (it[0].toInt() xor 1).toByte() }
        assertEquals(
            ClientHandshake.Result.HostNotRecognized,
            ClientHandshake(secret, hello).onHelloAck(HelloAck(2, hex(v.string("nh")), badProof)),
        )
        // Another secret (a re-paired host) fails the same way.
        assertEquals(
            ClientHandshake.Result.HostNotRecognized,
            ClientHandshake(ByteArray(32), hello).onHelloAck(ack),
        )
        assertEquals(
            ClientHandshake.Result.VersionMismatch,
            ClientHandshake(secret, hello).onHelloAck(HelloAck(3, hex(v.string("nh")), hex(v.string("host_proof")))),
        )
    }
}
