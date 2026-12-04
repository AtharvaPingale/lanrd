package dev.lanrd.client.protocol

import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertIs
import kotlin.test.assertNotNull
import kotlin.test.assertNull

class ControlTest {
    private fun bytes(vararg v: Int) = ByteArray(v.size) { v[it].toByte() }

    private fun seq(start: Int, n: Int) = ByteArray(n) { (start + it).toByte() }

    private fun encode(m: ControlMessage): ByteArray = assertNotNull(encodeControl(m), m.toString())

    /** One sample of every control message, with non-default values in every field. */
    private val samples: List<ControlMessage> = listOf(
        Hello(2, seq(0x10, 16), 9000, 3120, 1440, "Example Phone 01", seq(0x30, 8)),
        HelloAck(2, seq(0x40, 16), seq(0x80, 32)),
        Auth(seq(0xA0, 32)),
        PairRequest(2, seq(0x10, 32), seq(0x50, 32), "Example Phone 01"),
        PairHostKey(seq(0x04, 65), seq(0x90, 32)),
        PairReveal(seq(0x04, 65), seq(0xC0, 16)),
        PairResult(true, seq(0x50, 8), 9002, seq(0x70, 48)),
        PairResult(false),
        StreamConfig(7, 0x01020304, 3440, 1440, 60, 20000, CODEC_H264, 9001),
        Start(7),
        Stop,
        Ping(42, 0x1122334455667788L),
        Pong(42, 0x1122334455667788L, 0x99AABBCCDDEEFF00uL.toLong()),
        RestartEncoder(7),
        ClientStats(3600, 2, 50, 48, 85, 31),
        MouseButton(2, 1, 65535, 0),
        Key(0x5B, 0, KEY_FLAG_DOWN or KEY_FLAG_EXTENDED),
        Text("Hello, 世界 👋"),
        ReleaseAll,
        ErrorMessage(ErrorCode.CAPTURE_LOST, "screen locked"),
    )

    @Test
    fun samplesCoverEveryType() {
        assertEquals(ControlType.entries.toSet(), samples.map { it.type }.toSet())
    }

    @Test
    fun everySampleRoundTrips() {
        for (m in samples) {
            val body = encode(m)
            assertEquals(m.type.code, body[0].toInt() and 0xFF)
            assertEquals(ControlDecodeResult.Ok(m), decodeControl(body), m.type.name)
        }
    }

    @Test
    fun oneByteShortOrLongIsMalformed() {
        for (m in samples) {
            val body = encode(m)
            assertEquals(ControlDecodeResult.Malformed, decodeControl(body.copyOf(body.size - 1)), "short ${m.type}")
            assertEquals(ControlDecodeResult.Malformed, decodeControl(body.copyOf(body.size + 1)), "long ${m.type}")
        }
        assertEquals(ControlDecodeResult.Malformed, decodeControl(ByteArray(0)))
    }

    @Test
    fun decodesAtAnOffset() {
        val body = encode(Start(3))
        val framed = byteArrayOf(0x55) + body + byteArrayOf(0x55)
        assertEquals(ControlDecodeResult.Ok(Start(3)), decodeControl(framed, 1, body.size))
        assertEquals(ControlDecodeResult.Malformed, decodeControl(framed, 1, body.size + 1))
        assertEquals(ControlDecodeResult.Malformed, decodeControl(framed, 3, 5)) // Out of bounds.
    }

    @Test
    fun exactLayouts() {
        assertContentEquals(
            bytes(0x10, 0x01, 0x04, 0x03, 0x02, 0x01, 0x70, 0x0D, 0xA0, 0x05, 0x3C, 0x20, 0x4E,
                0x00, 0x00, 0x01, 0x29, 0x23),
            encode(StreamConfig(1, 0x01020304, 3440, 1440, 60, 20000, CODEC_H264, 9001)),
        )
        assertContentEquals(
            bytes(0x13, 0x04, 0x03, 0x02, 0x01, 0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11),
            encode(Ping(0x01020304, 0x1122334455667788L)),
        )
        assertContentEquals(bytes(0x20, 0x01, 0x01, 0x34, 0x12, 0xCD, 0xAB), encode(MouseButton(1, 1, 0x1234, 0xABCD)))
        assertContentEquals(bytes(0x21, 0x41, 0x00, 0x1E, 0x00, 0x01), encode(Key(0x41, 0x1E, KEY_FLAG_DOWN)))
        assertContentEquals(bytes(0x22, 0x02, 0x00, 'h'.code, 'i'.code), encode(Text("hi")))
        assertContentEquals(
            bytes(0x30, 0x02, 0x00, 0x04, 'b'.code, 'u'.code, 's'.code, 'y'.code),
            encode(ErrorMessage(2, "busy")),
        )
        assertContentEquals(bytes(0x12), encode(Stop))
        assertContentEquals(bytes(0x15, 0x09), encode(RestartEncoder(9)))

        val hello = encode(Hello(2, seq(0, 16), 9000, 1080, 2400, "ab", seq(0x30, 8)))
        assertEquals(1 + 2 + 16 + 8 + 2 + 2 + 2 + 1 + 2, hello.size)
        assertEquals(0x02, hello[1].toInt()) // version LE
        assertEquals(0x0F, hello[18].toInt()) // Nc[15]
        assertEquals(0x30, hello[19].toInt()) // device_id[0]
        assertEquals(0x37, hello[26].toInt()) // device_id[7]
        assertEquals(0x28, hello[27].toInt()) // video_port 9000 = 0x2328
        assertEquals(0x23, hello[28].toInt())
        assertEquals(2, hello[33].toInt()) // name_len

        // Fixed sizes from PROTOCOL.md.
        assertEquals(51, encode(HelloAck(2, ByteArray(16), ByteArray(32))).size)
        assertEquals(68, encode(PairRequest(2, ByteArray(32), ByteArray(32), "")).size)
        assertEquals(98, encode(PairHostKey(ByteArray(65), ByteArray(32))).size)
        assertEquals(82, encode(PairReveal(ByteArray(65), ByteArray(16))).size)
        assertEquals(2, encode(PairResult(false)).size)
        assertEquals(60, encode(PairResult(true)).size)
        assertEquals(33, encode(Auth(ByteArray(32))).size)
        assertEquals(21, encode(Pong(0, 0, 0)).size)
        assertEquals(21, encode(ClientStats(0, 0, 0, 0, 0, 0)).size)
    }

    @Test
    fun stringLimitsCountUtf8Bytes() {
        assertNotNull(encodeControl(Hello(1, ByteArray(16), 0, 0, 0, "x".repeat(255))))
        assertNull(encodeControl(Hello(1, ByteArray(16), 0, 0, 0, "x".repeat(256))))
        assertNull(encodeControl(Hello(1, ByteArray(16), 0, 0, 0, "é".repeat(128)))) // 256 bytes
        val maxText = encode(Text("x".repeat(1024)))
        assertIs<ControlDecodeResult.Ok>(decodeControl(maxText))
        assertNull(encodeControl(Text("x".repeat(1025))))
        assertNull(encodeControl(ErrorMessage(1, "x".repeat(256))))

        // A TEXT whose length field claims more than 1024 bytes is malformed even if they're present.
        val big = bytes(0x22, 0x01, 0x04) + ByteArray(1025) { 'y'.code.toByte() } // len = 1025
        assertEquals(ControlDecodeResult.Malformed, decodeControl(big))
    }

    @Test
    fun outOfRangeFieldsAndWrongSizedArraysAreNotEncoded() {
        assertNull(encodeControl(Start(256)))
        assertNull(encodeControl(Start(-1)))
        assertNull(encodeControl(StreamConfig(1, 0x1_0000_0000L, 1, 1, 60, 1, CODEC_H264, 1)))
        assertNull(encodeControl(MouseButton(1, 1, 65536, 0)))
        assertNull(encodeControl(Hello(2, ByteArray(15), 0, 0, 0, "")))
        assertNull(encodeControl(Hello(2, ByteArray(16), 0, 0, 0, "", ByteArray(7))))
        assertNull(encodeControl(PairHostKey(ByteArray(64), ByteArray(32))))
        assertNull(encodeControl(PairResult(true, ByteArray(8), 65536, ByteArray(48))))
        assertNull(encodeControl(HelloAck(1, ByteArray(16), ByteArray(31))))
        assertNull(encodeControl(Auth(ByteArray(33))))
    }

    @Test
    fun unknownTypesAreReportedNotMalformed() {
        for (type in listOf(0x00, 0x08, 0x17, 0x7F, 0xFF)) {
            assertEquals(ControlDecodeResult.UnknownType(type), decodeControl(bytes(type, 1, 2, 3)))
        }
    }

    @Test
    fun frameLength() {
        val prefix = ByteArray(4)
        writeFrameLength(prefix, 0, 0x00010000)
        assertContentEquals(bytes(0x00, 0x00, 0x01, 0x00), prefix)
        assertEquals(65536L, readFrameLength(prefix, 0))
        assertEquals(0xFFFF_FFFFL, readFrameLength(bytes(0xFF, 0xFF, 0xFF, 0xFF), 0))

        assertEquals(false, isValidFrameLength(0, sealed = false))
        assertEquals(true, isValidFrameLength(1, sealed = false))
        assertEquals(true, isValidFrameLength(65536, sealed = false))
        assertEquals(false, isValidFrameLength(65537, sealed = false))
        assertEquals(false, isValidFrameLength(0xFFFF_FFFFL, sealed = false))
        assertEquals(false, isValidFrameLength(16, sealed = true)) // Shorter than MIN_SEALED_CONTROL.
        assertEquals(true, isValidFrameLength(17, sealed = true))
    }

    @Test
    fun byteArrayMessagesCompareByContentAndHideBytesInToString() {
        assertEquals(Auth(seq(1, 32)), Auth(seq(1, 32)))
        assertEquals(Auth(seq(1, 32)).hashCode(), Auth(seq(1, 32)).hashCode())
        assertEquals(false, Auth(seq(1, 32)) == Auth(seq(2, 32)))
        assertEquals("Auth", Auth(seq(1, 32)).toString())
        assertEquals("HelloAck(version=1)", HelloAck(1, seq(0, 16), seq(0, 32)).toString())
    }
}
