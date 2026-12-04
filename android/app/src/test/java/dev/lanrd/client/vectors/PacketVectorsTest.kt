package dev.lanrd.client.vectors

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.crypto.OpenResult
import dev.lanrd.client.crypto.ReplayWindow
import dev.lanrd.client.crypto.openWithReplay
import dev.lanrd.client.protocol.CLIENT_UDP_HEADER_SIZE
import dev.lanrd.client.protocol.CONTROL_LENGTH_PREFIX
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ClientKind
import dev.lanrd.client.protocol.ClientUdpHeader
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.INPUT_PLAINTEXT_SIZE
import dev.lanrd.client.protocol.InputDecodeResult
import dev.lanrd.client.protocol.InputEvent
import dev.lanrd.client.protocol.MAX_NACK_PLAINTEXT
import dev.lanrd.client.protocol.Nack
import dev.lanrd.client.protocol.VIDEO_HEADER_SIZE
import dev.lanrd.client.protocol.VideoHeader
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.decodeInput
import dev.lanrd.client.protocol.decodeNack
import dev.lanrd.client.protocol.encodeInput
import dev.lanrd.client.protocol.encodeNack
import dev.lanrd.client.protocol.isValidFrameLength
import dev.lanrd.client.protocol.parseClientUdpDatagram
import dev.lanrd.client.protocol.parseVideoDatagram
import dev.lanrd.client.protocol.readFrameLength
import dev.lanrd.client.protocol.writeClientUdpHeader
import dev.lanrd.client.protocol.writeFrameLength
import dev.lanrd.client.protocol.writeVideoHeader
import kotlinx.serialization.json.JsonObject
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertIs
import kotlin.test.assertNotNull
import kotlin.test.assertTrue

/** udp_plaintexts.json and sealed_packets.json (PLAN.md 9.2). */
class PacketVectorsTest {
    private val keys = TestVectors.obj("handshake.json").obj("keys")

    private fun channel(keyName: String): AeadChannel {
        val entry = keys.obj(keyName)
        val channel = channelForVectorKey(keyName)
        assertEquals(entry.int("channel_id"), channel.id)
        return AeadChannel(entry.bytes("key"), channel)
    }

    private fun event(json: JsonObject): InputEvent = when (val t = json.string("type")) {
        "MOUSE_ABS" -> InputEvent.MouseAbs(json.int("x"), json.int("y"))
        "SCROLL" -> InputEvent.Scroll(json.int("dx"), json.int("dy"))
        else -> error("unknown input type $t")
    }

    private fun nack(json: JsonObject): Nack {
        val n = Nack()
        n.epoch = json.int("epoch")
        n.frameId = json.u32("frame_id")
        for (r in json.array("ranges").objects()) {
            assertTrue(n.addRange(r.int("first_index"), r.int("count")))
        }
        return n
    }

    private fun assertNackEquals(expected: Nack, actual: Nack, name: String) {
        assertEquals(expected.epoch, actual.epoch, name)
        assertEquals(expected.frameId, actual.frameId, name)
        assertEquals(expected.rangeCount, actual.rangeCount, name)
        for (i in 0 until expected.rangeCount) {
            assertEquals(expected.firstIndex[i], actual.firstIndex[i], "$name range $i")
            assertEquals(expected.count[i], actual.count[i], "$name range $i")
        }
    }

    @Test
    fun inputPlaintexts() {
        val cases = TestVectors.obj("udp_plaintexts.json").array("input").objects()
        assertTrue(cases.isNotEmpty())
        for (c in cases) {
            val e = event(c.obj("event"))
            val buf = ByteArray(INPUT_PLAINTEXT_SIZE)
            assertEquals(INPUT_PLAINTEXT_SIZE, encodeInput(e, buf, 0))
            assertEquals(c.string("plaintext"), buf.toHex())
            assertEquals(InputDecodeResult.Ok(e), decodeInput(c.bytes("plaintext")))
        }
    }

    @Test
    fun nackPlaintexts() {
        val cases = TestVectors.obj("udp_plaintexts.json").array("nack").objects()
        assertTrue(cases.isNotEmpty())
        for (c in cases) {
            val name = c.string("name")
            val n = nack(c.obj("nack"))
            val buf = ByteArray(MAX_NACK_PLAINTEXT)
            val len = encodeNack(n, buf, 0)
            assertEquals(c.string("plaintext"), buf.copyOf(len).toHex(), name)
            val decoded = Nack()
            val plaintext = c.bytes("plaintext")
            assertTrue(decodeNack(plaintext, 0, plaintext.size, decoded), name)
            assertNackEquals(n, decoded, name)
        }
    }

    @Test
    fun sealedPackets() {
        val cases = TestVectors.array("sealed_packets.json").objects()
        val kinds = mutableSetOf<String>()
        for (c in cases) {
            val name = c.string("name")
            when {
                c.containsKey("frame") -> { controlFrame(c, name); kinds += "control" }
                c.containsKey("header") -> { video(c, name); kinds += "video" }
                c.int("kind") == ClientKind.INPUT.code -> { input(c, name); kinds += "input" }
                c.int("kind") == ClientKind.NACK.code -> { nackDatagram(c, name); kinds += "nack" }
                else -> error("unrecognized vector $name")
            }
        }
        assertEquals(setOf("control", "video", "input", "nack"), kinds)
    }

    // len (u32) ‖ ciphertext ‖ tag, sealed under the implicit counter with AAD = the prefix.
    private fun controlFrame(c: JsonObject, name: String) {
        val keyName = c.string("key")
        assertTrue(keyName == "ctrl_c2h" || keyName == "ctrl_h2c", name)
        val counter = c.u64("counter")
        val body = c.bytes("body")

        val aad = ByteArray(CONTROL_LENGTH_PREFIX)
        writeFrameLength(aad, 0, body.size + GCM_TAG)
        assertEquals(c.string("aad"), aad.toHex(), name)
        val sealed = assertNotNull(channel(keyName).seal(counter, aad, body), name)
        assertEquals(c.string("frame"), (aad + sealed).toHex(), name)

        // Receive side.
        val frame = c.bytes("frame")
        val len = readFrameLength(frame, 0)
        assertEquals((frame.size - CONTROL_LENGTH_PREFIX).toLong(), len, name)
        assertTrue(isValidFrameLength(len, sealed = true), name)
        val opened = assertNotNull(
            channel(keyName).open(counter, frame.copyOf(4), frame.copyOfRange(4, frame.size)),
            name,
        )
        assertEquals(body.toHex(), opened.toHex(), name)
        assertIs<ControlDecodeResult.Ok>(decodeControl(opened), name)
    }

    private fun video(c: JsonObject, name: String) {
        assertEquals("video", c.string("key"), name)
        val h = c.obj("header")
        val header = VideoHeader(
            flags = h.int("flags"),
            epoch = h.int("epoch"),
            seq = h.u64("seq"),
            frameId = h.u32("frame_id"),
            packetIndex = h.int("packet_index"),
            packetCount = h.int("packet_count"),
            hostSendTsUs = h.u32("host_send_ts_us"),
        )
        val plaintext = c.bytes("plaintext")
        val datagram = ByteArray(VIDEO_HEADER_SIZE + plaintext.size + GCM_TAG)
        assertTrue(writeVideoHeader(datagram, 0, header), name)
        assertTrue(
            channel("video").seal(
                header.seq, datagram, 0, VIDEO_HEADER_SIZE,
                plaintext, 0, plaintext.size, datagram, VIDEO_HEADER_SIZE,
            ),
            name,
        )
        assertEquals(c.string("datagram"), datagram.toHex(), name)

        // Receive side: parse, then check -> open -> commit, then the copy is a replay.
        val received = c.bytes("datagram")
        val parsed = VideoHeader()
        assertTrue(parseVideoDatagram(received, 0, received.size, parsed), name)
        assertEquals(header, parsed, name)
        val rx = channel("video")
        val window = ReplayWindow()
        val out = ByteArray(received.size - VIDEO_HEADER_SIZE - GCM_TAG)
        fun receive() = openWithReplay(
            window, rx, parsed.seq, received, 0, VIDEO_HEADER_SIZE,
            received, VIDEO_HEADER_SIZE, received.size - VIDEO_HEADER_SIZE, out, 0,
        )
        assertEquals(OpenResult.OK, receive(), name)
        assertEquals(plaintext.toHex(), out.toHex(), name)
        assertEquals(OpenResult.REPLAYED, receive(), name)
    }

    /** Builds header ‖ seal(plaintext) for a client packet, checks it, and returns the opened plaintext. */
    private fun clientDatagram(c: JsonObject, name: String, kind: ClientKind, plaintext: ByteArray): ByteArray {
        val keyName = c.string("key")
        val channel = channelForVectorKey(keyName)
        assertEquals(if (kind == ClientKind.INPUT) Channel.INPUT else Channel.NACK, channel, name)
        val seq = c.u64("seq")

        val datagram = ByteArray(CLIENT_UDP_HEADER_SIZE + plaintext.size + GCM_TAG)
        assertTrue(writeClientUdpHeader(datagram, 0, kind, seq), name)
        assertTrue(
            channel(keyName).seal(
                seq, datagram, 0, CLIENT_UDP_HEADER_SIZE,
                plaintext, 0, plaintext.size, datagram, CLIENT_UDP_HEADER_SIZE,
            ),
            name,
        )
        assertEquals(c.string("datagram"), datagram.toHex(), name)

        val received = c.bytes("datagram")
        val parsed = ClientUdpHeader()
        assertTrue(parseClientUdpDatagram(received, 0, received.size, parsed), name)
        assertEquals(ClientUdpHeader(kind, seq), parsed, name)
        val out = ByteArray(received.size - CLIENT_UDP_HEADER_SIZE - GCM_TAG)
        assertTrue(
            channel(keyName).open(
                seq, received, 0, CLIENT_UDP_HEADER_SIZE,
                received, CLIENT_UDP_HEADER_SIZE, received.size - CLIENT_UDP_HEADER_SIZE, out, 0,
            ),
            name,
        )
        return out
    }

    private fun input(c: JsonObject, name: String) {
        val e = event(c.obj("decoded"))
        val plaintext = ByteArray(INPUT_PLAINTEXT_SIZE)
        assertEquals(INPUT_PLAINTEXT_SIZE, encodeInput(e, plaintext, 0))
        assertEquals(c.string("plaintext"), plaintext.toHex(), name)
        val opened = clientDatagram(c, name, ClientKind.INPUT, plaintext)
        assertEquals(InputDecodeResult.Ok(e), decodeInput(opened), name)
    }

    private fun nackDatagram(c: JsonObject, name: String) {
        val n = nack(c.obj("decoded"))
        val buf = ByteArray(MAX_NACK_PLAINTEXT)
        val plaintext = buf.copyOf(encodeNack(n, buf, 0))
        assertEquals(c.string("plaintext"), plaintext.toHex(), name)
        val opened = clientDatagram(c, name, ClientKind.NACK, plaintext)
        val decoded = Nack()
        assertTrue(decodeNack(opened, 0, opened.size, decoded), name)
        assertNackEquals(n, decoded, name)
    }
}
