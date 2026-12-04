package dev.lanrd.client.protocol

import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class PacketsTest {
    private fun bytes(vararg v: Int) = ByteArray(v.size) { v[it].toByte() }

    // --- Video ---

    private fun header(index: Int, count: Int) = VideoHeader(
        flags = if (index == count - 1) VIDEO_FLAG_LAST else 0,
        epoch = 3,
        seq = 0x0102030405060708L,
        frameId = 0xAABBCCDDL,
        packetIndex = index,
        packetCount = count,
        hostSendTsUs = 0x11223344L,
    )

    private fun videoDatagram(h: VideoHeader, ciphertext: Int): ByteArray {
        val d = ByteArray(VIDEO_HEADER_SIZE + ciphertext + GCM_TAG) { 0xEE.toByte() }
        assertTrue(writeVideoHeader(d, 0, h))
        return d
    }

    private fun parses(d: ByteArray) = parseVideoDatagram(d, 0, d.size, VideoHeader())

    @Test
    fun videoHeaderLayoutAndRoundTrip() {
        val h = header(1, 2).apply { flags = flags or VIDEO_FLAG_KEYFRAME }
        val d = videoDatagram(h, 10)
        assertContentEquals(
            bytes(0x01, 0x01, 0x03, 0x03, 0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,
                0xDD, 0xCC, 0xBB, 0xAA, 0x01, 0x00, 0x02, 0x00, 0x44, 0x33, 0x22, 0x11),
            d.copyOf(24),
        )
        val parsed = VideoHeader()
        assertTrue(parseVideoDatagram(d, 0, d.size, parsed))
        assertEquals(h, parsed)
        assertTrue(parsed.keyframe)
        assertTrue(parsed.last)
    }

    @Test
    fun videoParsesAtAnOffset() {
        val d = videoDatagram(header(0, 1), 5)
        val buf = ByteArray(3) + d + ByteArray(3)
        val parsed = VideoHeader()
        assertTrue(parseVideoDatagram(buf, 3, d.size, parsed))
        assertEquals(header(0, 1), parsed)
        assertFalse(parseVideoDatagram(buf, 3, d.size + 4, parsed)) // Past the end of the array.
    }

    @Test
    fun videoSizesAndChunking() {
        assertTrue(parses(videoDatagram(header(0, 1), 1))) // Smallest.
        assertTrue(parses(videoDatagram(header(0, 1), 1200))) // Largest.
        assertFalse(parses(videoDatagram(header(0, 1), 0))) // No ciphertext.
        assertFalse(parses(videoDatagram(header(0, 1), 1201)))
        assertTrue(parses(videoDatagram(header(0, 2), 1200))) // Non-last, full chunk.
        assertFalse(parses(videoDatagram(header(0, 2), 1199))) // Non-last, short.
        assertFalse(parses(ByteArray(40)))
    }

    @Test
    fun videoRejectsBadFields() {
        assertFalse(parses(videoDatagram(header(0, 1), 5).also { it[0] = 2 })) // Version.
        assertFalse(parses(videoDatagram(header(0, 1), 5).also { it[1] = 0x02 })) // Kind.
        assertFalse(parses(videoDatagram(header(0, 0), 5))) // Count 0.
        assertFalse(parses(videoDatagram(header(0, 2).apply { packetIndex = 2; flags = VIDEO_FLAG_LAST }, 5)))
        assertFalse(parses(videoDatagram(header(1, 2).apply { flags = 0 }, 5))) // Missing LAST.
        assertFalse(parses(videoDatagram(header(0, 2).apply { flags = VIDEO_FLAG_LAST }, 1200))) // Early LAST.

        assertEquals(3496, MAX_PACKETS_PER_FRAME)
        assertFalse(parses(videoDatagram(header(0, 3497), 1200)))
        assertTrue(parses(videoDatagram(header(3495, 3496), 1)))

        // Unknown flag bits are ignored.
        assertTrue(parses(videoDatagram(header(0, 1).apply { flags = flags or 0x80 }, 5)))
    }

    @Test
    fun videoHeaderWriterRejectsOutOfRangeFields() {
        val d = ByteArray(VIDEO_HEADER_SIZE)
        assertFalse(writeVideoHeader(d, 0, header(0, 1).apply { epoch = 256 }))
        assertFalse(writeVideoHeader(d, 0, header(0, 1).apply { frameId = -1 }))
        assertFalse(writeVideoHeader(d, 0, header(0, 1).apply { packetCount = 65536 }))
        assertFalse(writeVideoHeader(d, 1, header(0, 1))) // Doesn't fit.
        assertContentEquals(ByteArray(VIDEO_HEADER_SIZE), d) // Nothing written.
    }

    // --- Client UDP ---

    private fun clientDatagram(kind: ClientKind, seq: Long, plaintext: Int): ByteArray {
        val d = ByteArray(CLIENT_UDP_HEADER_SIZE + plaintext + GCM_TAG) { 0xEE.toByte() }
        assertTrue(writeClientUdpHeader(d, 0, kind, seq))
        return d
    }

    private fun parsesClient(d: ByteArray) = parseClientUdpDatagram(d, 0, d.size, ClientUdpHeader())

    @Test
    fun clientHeaderLayoutAndSizes() {
        val d = clientDatagram(ClientKind.NACK, 0x0807060504030201L, 10)
        assertContentEquals(bytes(0x01, 0x03, 0x00, 0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08), d.copyOf(12))
        val parsed = ClientUdpHeader()
        assertTrue(parseClientUdpDatagram(d, 0, d.size, parsed))
        assertEquals(ClientUdpHeader(ClientKind.NACK, 0x0807060504030201L), parsed)

        assertTrue(parsesClient(clientDatagram(ClientKind.INPUT, 1, 5)))
        assertFalse(parsesClient(clientDatagram(ClientKind.INPUT, 1, 4)))
        assertFalse(parsesClient(clientDatagram(ClientKind.INPUT, 1, 6)))
        assertTrue(parsesClient(clientDatagram(ClientKind.NACK, 1, 10))) // 1 range
        assertTrue(parsesClient(clientDatagram(ClientKind.NACK, 1, 134))) // 32 ranges
        assertFalse(parsesClient(clientDatagram(ClientKind.NACK, 1, 9)))
        assertFalse(parsesClient(clientDatagram(ClientKind.NACK, 1, 135)))
    }

    @Test
    fun clientRejectsBadFixedFields() {
        assertFalse(parsesClient(clientDatagram(ClientKind.INPUT, 1, 5).also { it[3] = 1 })) // Reserved.
        assertFalse(parsesClient(clientDatagram(ClientKind.INPUT, 1, 5).also { it[0] = 0 })) // Version.
        assertFalse(parsesClient(clientDatagram(ClientKind.INPUT, 1, 5).also { it[1] = 0x01 })) // VIDEO kind.
        assertFalse(parsesClient(ByteArray(28)))
    }

    // --- INPUT ---

    @Test
    fun inputRoundTripAndLayout() {
        val buf = ByteArray(INPUT_PLAINTEXT_SIZE)
        assertEquals(5, encodeMouseAbs(0x1234, 0xFFFF, buf, 0))
        assertContentEquals(bytes(0x01, 0x34, 0x12, 0xFF, 0xFF), buf)
        assertEquals(InputDecodeResult.Ok(InputEvent.MouseAbs(0x1234, 0xFFFF)), decodeInput(buf))

        assertEquals(5, encodeScroll(-120, 360, buf, 0))
        assertContentEquals(bytes(0x03, 0x88, 0xFF, 0x68, 0x01), buf)
        assertEquals(InputDecodeResult.Ok(InputEvent.Scroll(-120, 360)), decodeInput(buf))

        assertEquals(0, encodeMouseAbs(0, 0, ByteArray(4), 0)) // Too small.
        assertEquals(0, encodeMouseAbs(65536, 0, buf, 0))
        assertEquals(0, encodeScroll(0, 32768, buf, 0))
        assertEquals(0, encodeScroll(0, 0, ByteArray(8), 4)) // Doesn't fit at the offset.
    }

    @Test
    fun inputUnknownAndMalformed() {
        assertEquals(InputDecodeResult.UnknownType, decodeInput(bytes(0x02, 0, 0, 0, 0))) // MOUSE_REL
        assertEquals(InputDecodeResult.UnknownType, decodeInput(bytes(0x09, 0, 0, 0, 0)))
        assertEquals(InputDecodeResult.Malformed, decodeInput(bytes(0x01, 0, 0, 0)))
        assertEquals(InputDecodeResult.Malformed, decodeInput(bytes(0x03, 0, 0, 0, 0, 0)))
        assertEquals(InputDecodeResult.Malformed, decodeInput(ByteArray(0)))
    }

    // --- NACK ---

    @Test
    fun nackRoundTripAndLayout() {
        val n = Nack().apply {
            epoch = 4
            frameId = 0x01020304
            addRange(3, 1)
            addRange(10, 5)
        }
        val buf = ByteArray(MAX_NACK_PLAINTEXT)
        val len = encodeNack(n, buf, 0)
        assertEquals(14, len)
        assertContentEquals(
            bytes(0x04, 0x04, 0x03, 0x02, 0x01, 0x02, 0x03, 0x00, 0x01, 0x00, 0x0A, 0x00, 0x05, 0x00),
            buf.copyOf(len),
        )
        val d = Nack()
        assertTrue(decodeNack(buf, 0, len, d))
        assertEquals(4, d.epoch)
        assertEquals(0x01020304L, d.frameId)
        assertEquals(2, d.rangeCount)
        assertEquals(10, d.firstIndex[1])
        assertEquals(5, d.count[1])
    }

    @Test
    fun nackWholeFrameAndLimits() {
        val whole = Nack().apply { setWholeFrame(epoch = 0, frameId = 99) }
        val buf = ByteArray(MAX_NACK_PLAINTEXT)
        val len = encodeNack(whole, buf, 0)
        assertEquals(10, len)
        assertContentEquals(bytes(0x00, 0x00, 0xFF, 0xFF), buf.copyOfRange(6, 10))
        val d = Nack()
        assertTrue(decodeNack(buf, 0, len, d))
        assertTrue(d.isWholeFrame(0))

        val full = Nack()
        repeat(MAX_NACK_RANGES) { assertTrue(full.addRange(1, 1)) }
        assertFalse(full.addRange(1, 1)) // A 33rd range doesn't fit.
        assertEquals(MAX_NACK_PLAINTEXT, encodeNack(full, buf, 0))
        assertTrue(decodeNack(buf, 0, MAX_NACK_PLAINTEXT, d))

        assertEquals(0, encodeNack(Nack(), buf, 0)) // range_count 0
        full.rangeCount = 33
        assertEquals(0, encodeNack(full, buf, 0))
        assertEquals(0, encodeNack(Nack().apply { addRange(0, 0) }, buf, 0)) // count 0
        assertEquals(0, encodeNack(Nack().apply { addRange(0, 1) }, ByteArray(9), 0)) // Too small.

        fun decodes(vararg v: Int) = bytes(*v).let { decodeNack(it, 0, it.size, Nack()) }
        assertFalse(decodes(0, 0, 0, 0, 0, 0)) // range_count 0
        assertFalse(decodes(0, 0, 0, 0, 0, 33)) // range_count 33
        assertFalse(decodes(0, 0, 0, 0, 0, 1, 0, 0, 0, 0)) // count 0
        assertFalse(decodes(0, 0, 0, 0, 0, 1, 0, 0, 1)) // Truncated.
        assertFalse(decodes(0, 0, 0, 0, 0, 1, 0, 0, 1, 0, 0)) // Trailing byte.
    }

    // --- Serial arithmetic ---

    @Test
    fun isNewerHandlesWraparound() {
        assertTrue(isNewer(1, 0))
        assertFalse(isNewer(0, 1))
        assertFalse(isNewer(5, 5))
        assertTrue(isNewer(0, 0xFFFF_FFFFL)) // 0 follows 0xFFFFFFFF.
        assertTrue(isNewer(10, 0xFFFF_FFF0L))
        assertTrue(isNewer(0x7FFF_FFFFL, 0))
        assertFalse(isNewer(0x8000_0000L, 0)) // Exactly half way is not newer.
    }
}
