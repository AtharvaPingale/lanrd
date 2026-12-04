package dev.lanrd.client.protocol

import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class BytesTest {
    private fun bytes(vararg v: Int) = ByteArray(v.size) { v[it].toByte() }

    @Test
    fun writesLittleEndian() {
        val buf = ByteArray(17)
        val w = ByteWriter(buf)
        w.u8(0xAB)
        w.u16(0x1234)
        w.u32(0xDEADBEEFL)
        w.u64(0x0102030405060708L)
        w.i16(-2)
        assertTrue(w.ok)
        assertEquals(17, w.size)
        assertContentEquals(
            bytes(0xAB, 0x34, 0x12, 0xEF, 0xBE, 0xAD, 0xDE, 8, 7, 6, 5, 4, 3, 2, 1, 0xFE, 0xFF),
            buf,
        )
    }

    @Test
    fun readsWhatItWrote() {
        val buf = ByteArray(17)
        ByteWriter(buf).apply {
            u8(0xFF)
            u16(0xFFFF)
            u32(0xFFFF_FFFFL)
            u64(-1L) // 2^64 - 1
            i16(-32768)
        }
        val r = ByteReader(buf)
        assertEquals(0xFF, r.u8())
        assertEquals(0xFFFF, r.u16())
        assertEquals(0xFFFF_FFFFL, r.u32())
        assertEquals(-1L, r.u64())
        assertEquals(-32768, r.i16())
        assertTrue(r.consumedExactly())
    }

    @Test
    fun readerFailsStickilyAtTheEnd() {
        val r = ByteReader(bytes(1, 2, 3))
        assertEquals(0x0201, r.u16())
        assertEquals(0, r.u16()) // Only one byte left.
        assertFalse(r.ok)
        assertEquals(0, r.u8()) // Sticky, even though a byte remains.
        assertEquals(0, r.remaining)
        assertFalse(r.consumedExactly())
    }

    @Test
    fun readerOffsetsBytesAndStrings() {
        val buf = bytes(0x99, 'h'.code, 'i'.code, 0xE2, 0x82, 0xAC, 0x99)
        val r = ByteReader(buf, 1, 5)
        assertEquals("hi", r.utf8(2))
        assertContentEquals(bytes(0xE2, 0x82, 0xAC), r.bytes(3))
        assertTrue(r.consumedExactly())
        assertEquals("€", ByteReader(buf, 3, 3).utf8(3))
        assertFalse(ByteReader(buf, 5, 5).ok) // Range past the end of the array.
        assertFalse(ByteReader(buf).apply { bytes(-1) }.ok)
    }

    @Test
    fun trailingBytesMeanNotConsumedExactly() {
        val r = ByteReader(bytes(1, 2, 3))
        r.u16()
        assertTrue(r.ok)
        assertFalse(r.consumedExactly())
    }

    @Test
    fun writerFailsStickilyWhenFull() {
        val buf = ByteArray(3)
        val w = ByteWriter(buf)
        w.u16(0x0102)
        w.u16(0x0304) // Doesn't fit.
        assertFalse(w.ok)
        w.u8(0x05) // Would fit, but the failure is sticky.
        assertEquals(2, w.size)
        assertContentEquals(bytes(2, 1, 0), buf)
    }

    @Test
    fun writerRejectsValuesOutOfRangeForTheField() {
        for (write in listOf<ByteWriter.() -> Unit>(
            { u8(256) }, { u8(-1) }, { u16(0x10000) }, { u16(-1) },
            { u32(0x1_0000_0000L) }, { u32(-1L) }, { i16(32768) }, { i16(-32769) },
        )) {
            val w = ByteWriter(ByteArray(8))
            w.write()
            assertFalse(w.ok)
            assertEquals(0, w.size)
        }
    }

    @Test
    fun absoluteHelpers() {
        val buf = ByteArray(8)
        putU64Le(buf, 0, Long.MIN_VALUE) // 2^63
        assertContentEquals(bytes(0, 0, 0, 0, 0, 0, 0, 0x80), buf)
        assertEquals(Long.MIN_VALUE, getU64Le(buf, 0))
        assertEquals(0x8000_0000L, getU32Le(buf, 4))
        assertTrue(inBounds(buf, 8, 0))
        assertFalse(inBounds(buf, 8, 1))
        assertFalse(inBounds(buf, -1, 1))
        assertFalse(inBounds(buf, 1, Int.MAX_VALUE))
    }
}
