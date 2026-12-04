package dev.lanrd.client.vectors

import dev.lanrd.client.crypto.clientProof
import dev.lanrd.client.crypto.constantTimeEqual
import dev.lanrd.client.crypto.deriveSessionKeys
import dev.lanrd.client.crypto.helloAckCore
import dev.lanrd.client.crypto.hkdfSha256
import dev.lanrd.client.crypto.hostProof
import dev.lanrd.client.crypto.transcriptHash
import dev.lanrd.client.protocol.Auth
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.HelloAck
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/** hkdf.json and handshake.json (PLAN.md 9.2). */
class HandshakeVectorsTest {
    private val hs = TestVectors.obj("handshake.json")

    @Test
    fun hkdfCases() {
        val cases = TestVectors.array("hkdf.json").objects()
        assertTrue(cases.isNotEmpty())
        for (c in cases) {
            val okm = hkdfSha256(c.bytes("ikm"), c.bytes("salt"), c.bytes("info"), c.int("length"))
            assertEquals(c.string("okm"), okm.toHex(), c.string("name"))
        }
    }

    private fun hello(): Hello {
        val h = hs.obj("hello")
        return Hello(
            version = h.int("version"),
            nc = h.bytes("nc"),
            deviceId = h.bytes("device_id"),
            videoPort = h.int("video_port"),
            clientScreenW = h.int("client_screen_w"),
            clientScreenH = h.int("client_screen_h"),
            deviceName = h.string("device_name"),
        )
    }

    @Test
    fun helloEncodesAndDecodes() {
        val body = assertNotNull(encodeControl(hello()))
        assertEquals(hs.string("hello_msg"), body.toHex())
        assertEquals(ControlDecodeResult.Ok(hello()), decodeControl(body))
    }

    @Test
    fun transcriptAndProofs() {
        val s = hs.bytes("secret")
        val core = helloAckCore(hello().version, hs.bytes("nh"))
        assertEquals(hs.string("hello_ack_core"), core.toHex())

        val t = transcriptHash(hs.bytes("hello_msg"), core)
        assertEquals(hs.string("transcript"), t.toHex())

        val hostProof = hostProof(s, t)
        val clientProof = clientProof(s, t)
        assertEquals(hs.string("host_proof"), hostProof.toHex())
        assertEquals(hs.string("client_proof"), clientProof.toHex())
        assertTrue(constantTimeEqual(hostProof, hs.bytes("host_proof")))

        val ack = assertNotNull(encodeControl(HelloAck(hello().version, hs.bytes("nh"), hostProof)))
        assertEquals(hs.string("hello_ack_msg"), ack.toHex())
        val auth = assertNotNull(encodeControl(Auth(clientProof)))
        assertEquals(hs.string("auth_msg"), auth.toHex())
    }

    @Test
    fun sessionKeysLabelsAndChannelIds() {
        val keys = deriveSessionKeys(hs.bytes("secret"), hs.bytes("transcript"))
        val json = hs.obj("keys")
        assertEquals(Channel.entries.size, json.size)
        for (channel in Channel.entries) {
            val entry = json.obj(vectorKeyName(channel))
            assertEquals(entry.string("label"), channel.keyLabel)
            assertEquals(entry.int("channel_id"), channel.id)
            assertEquals(entry.string("key"), keys.forChannel(channel).toHex(), channel.name)
        }
    }
}

/** The key names used in handshake.json and sealed_packets.json. */
fun vectorKeyName(channel: Channel): String = channel.name.lowercase()

fun channelForVectorKey(name: String): Channel =
    requireNotNull(Channel.entries.firstOrNull { vectorKeyName(it) == name }) { "unknown key $name" }
