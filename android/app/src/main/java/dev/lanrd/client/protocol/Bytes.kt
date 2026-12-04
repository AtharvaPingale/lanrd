package dev.lanrd.client.protocol

// Bounds-checked little-endian access to byte arrays (PLAN.md 5.1, section 8).
//
// Integer representation, used throughout the protocol package:
// - u8 and u16 are Int (0..255, 0..65535); i16 is Int (-32768..32767).
// - u32 is Long holding the unsigned value (0..4294967295).
// - u64 is Long holding the raw 64 bits; compare with java.lang.Long.compareUnsigned.
//
// Readers and writers never throw: a read or write out of bounds, or a value out of range for its
// field, sets a sticky failure flag, so callers check `ok` once after a sequence of operations.
// Both work on (array, offset, length) and can be reset, so hot paths reuse one instance.

private val EMPTY = ByteArray(0)

/** True if [off, off + len) is a valid range of [buf]. */
fun inBounds(buf: ByteArray, off: Int, len: Int): Boolean =
    off >= 0 && len >= 0 && off <= buf.size - len

fun getU16Le(buf: ByteArray, at: Int): Int =
    (buf[at].toInt() and 0xFF) or ((buf[at + 1].toInt() and 0xFF) shl 8)

fun getU32Le(buf: ByteArray, at: Int): Long =
    (getU16Le(buf, at).toLong()) or (getU16Le(buf, at + 2).toLong() shl 16)

fun getU64Le(buf: ByteArray, at: Int): Long =
    getU32Le(buf, at) or (getU32Le(buf, at + 4) shl 32)

fun putU16Le(buf: ByteArray, at: Int, v: Int) {
    buf[at] = v.toByte()
    buf[at + 1] = (v ushr 8).toByte()
}

fun putU32Le(buf: ByteArray, at: Int, v: Long) {
    for (i in 0 until 4) buf[at + i] = (v ushr (8 * i)).toByte()
}

fun putU64Le(buf: ByteArray, at: Int, v: Long) {
    for (i in 0 until 8) buf[at + i] = (v ushr (8 * i)).toByte()
}

class ByteReader() {
    private var buf: ByteArray = EMPTY
    private var end = 0
    private var pos = 0

    /** False once any read went past the end (or the range given to [reset] was invalid). */
    var ok: Boolean = true
        private set

    constructor(buf: ByteArray, off: Int = 0, len: Int = buf.size - off) : this() {
        reset(buf, off, len)
    }

    fun reset(buf: ByteArray, off: Int = 0, len: Int = buf.size - off): ByteReader {
        if (inBounds(buf, off, len)) {
            this.buf = buf
            pos = off
            end = off + len
            ok = true
        } else {
            this.buf = EMPTY
            pos = 0
            end = 0
            ok = false
        }
        return this
    }

    /** Array index of the next unread byte. */
    val position: Int get() = pos

    val remaining: Int get() = if (ok) end - pos else 0

    /** True if every read succeeded and nothing is left over: the input had exactly the right size. */
    fun consumedExactly(): Boolean = ok && pos == end

    fun u8(): Int {
        val at = take(1)
        return if (at < 0) 0 else buf[at].toInt() and 0xFF
    }

    fun u16(): Int {
        val at = take(2)
        return if (at < 0) 0 else getU16Le(buf, at)
    }

    fun u32(): Long {
        val at = take(4)
        return if (at < 0) 0 else getU32Le(buf, at)
    }

    fun u64(): Long {
        val at = take(8)
        return if (at < 0) 0 else getU64Le(buf, at)
    }

    fun i16(): Int = u16().toShort().toInt()

    /** Skips [n] bytes and returns the array index where they start, or -1 (and failure). */
    fun skip(n: Int): Int = take(n)

    /** A copy of the next [n] bytes, or an empty array (and failure) if fewer remain. */
    fun bytes(n: Int): ByteArray {
        val at = take(n)
        return if (at < 0) EMPTY else buf.copyOfRange(at, at + n)
    }

    /** The next [n] bytes decoded as UTF-8 (malformed sequences become U+FFFD). */
    fun utf8(n: Int): String {
        val at = take(n)
        return if (at < 0) "" else buf.decodeToString(at, at + n)
    }

    private fun take(n: Int): Int {
        if (!ok || n < 0 || n > end - pos) {
            ok = false
            return -1
        }
        val at = pos
        pos += n
        return at
    }
}

class ByteWriter() {
    private var buf: ByteArray = EMPTY
    private var start = 0
    private var end = 0
    private var pos = 0

    /** False once any write didn't fit or a value was out of range for its field. */
    var ok: Boolean = true
        private set

    constructor(buf: ByteArray, off: Int = 0, len: Int = buf.size - off) : this() {
        reset(buf, off, len)
    }

    fun reset(buf: ByteArray, off: Int = 0, len: Int = buf.size - off): ByteWriter {
        if (inBounds(buf, off, len)) {
            this.buf = buf
            start = off
            pos = off
            end = off + len
            ok = true
        } else {
            this.buf = EMPTY
            start = 0
            pos = 0
            end = 0
            ok = false
        }
        return this
    }

    /** Bytes written since the last reset. */
    val size: Int get() = pos - start

    fun u8(v: Int) {
        if (v in 0..0xFF) {
            val at = take(1)
            if (at >= 0) buf[at] = v.toByte()
        } else {
            ok = false
        }
    }

    fun u16(v: Int) {
        if (v in 0..0xFFFF) {
            val at = take(2)
            if (at >= 0) putU16Le(buf, at, v)
        } else {
            ok = false
        }
    }

    fun u32(v: Long) {
        if (v in 0..0xFFFF_FFFFL) {
            val at = take(4)
            if (at >= 0) putU32Le(buf, at, v)
        } else {
            ok = false
        }
    }

    fun u64(v: Long) {
        val at = take(8)
        if (at >= 0) putU64Le(buf, at, v)
    }

    fun i16(v: Int) {
        if (v in Short.MIN_VALUE..Short.MAX_VALUE) {
            val at = take(2)
            if (at >= 0) putU16Le(buf, at, v and 0xFFFF)
        } else {
            ok = false
        }
    }

    fun bytes(src: ByteArray, off: Int = 0, len: Int = src.size - off) {
        if (!inBounds(src, off, len)) {
            ok = false
            return
        }
        val at = take(len)
        if (at >= 0) src.copyInto(buf, at, off, off + len)
    }

    private fun take(n: Int): Int {
        if (!ok || n > end - pos) {
            ok = false
            return -1
        }
        val at = pos
        pos += n
        return at
    }
}
