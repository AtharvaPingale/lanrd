package dev.lanrd.client.protocol

// UDP packets (PLAN.md 5.4-5.5, protocol/PROTOCOL.md sections 5-6). Mirrors
// common/include/lanrd/wire.h. These run on hot paths (video-rx, input-tx), so nothing here
// allocates (except decodeInput): parsers fill caller-owned objects and encoders write into
// caller-owned arrays, without creating ByteReader/ByteWriter instances.
// See Bytes.kt for how unsigned fields are represented.

const val PACKET_VERSION: Int = 1

// ---------------------------------------------------------------------------------------------
// Video packet (host -> client)
// ---------------------------------------------------------------------------------------------

const val KIND_VIDEO: Int = 0x01
const val VIDEO_FLAG_KEYFRAME: Int = 0x01
const val VIDEO_FLAG_LAST: Int = 0x02

/** The 24-byte video header, which is also the AAD. Mutable so video-rx can reuse one. */
data class VideoHeader(
    var flags: Int = 0,
    var epoch: Int = 0,
    var seq: Long = 0, // u64
    var frameId: Long = 0, // u32
    var packetIndex: Int = 0,
    var packetCount: Int = 0,
    var hostSendTsUs: Long = 0, // u32
) {
    val keyframe: Boolean get() = (flags and VIDEO_FLAG_KEYFRAME) != 0
    val last: Boolean get() = (flags and VIDEO_FLAG_LAST) != 0
}

private fun isU8(v: Int) = v in 0..0xFF

private fun isU16(v: Int) = v in 0..0xFFFF

private fun isU32(v: Long) = v in 0..0xFFFF_FFFFL

private fun isI16(v: Int) = v in Short.MIN_VALUE..Short.MAX_VALUE

/**
 * Writes the header (version and kind included) at [off]. False, writing nothing, if [out] is too
 * small or a field is out of range.
 */
fun writeVideoHeader(out: ByteArray, off: Int, header: VideoHeader): Boolean {
    val h = header
    if (!inBounds(out, off, VIDEO_HEADER_SIZE) || !isU8(h.flags) || !isU8(h.epoch) ||
        !isU32(h.frameId) || !isU16(h.packetIndex) || !isU16(h.packetCount) ||
        !isU32(h.hostSendTsUs)
    ) {
        return false
    }
    out[off] = PACKET_VERSION.toByte()
    out[off + 1] = KIND_VIDEO.toByte()
    out[off + 2] = h.flags.toByte()
    out[off + 3] = h.epoch.toByte()
    putU64Le(out, off + 4, h.seq)
    putU32Le(out, off + 12, h.frameId)
    putU16Le(out, off + 16, h.packetIndex)
    putU16Le(out, off + 18, h.packetCount)
    putU32Le(out, off + 20, h.hostSendTsUs)
    return true
}

/**
 * Parses the datagram at buf[off, off + len) into [out]. Checks the version, kind, sizes, index and
 * count, and the LAST flag against the index; false means drop it (PLAN.md 7.9). On success the
 * AAD is buf[off, off + 24) and the sealed part (ciphertext ‖ tag) is the rest.
 */
fun parseVideoDatagram(buf: ByteArray, off: Int, len: Int, out: VideoHeader): Boolean {
    if (!inBounds(buf, off, len) || len < VIDEO_HEADER_SIZE + 1 + GCM_TAG ||
        len > MAX_VIDEO_DATAGRAM
    ) {
        return false
    }
    if (buf[off].toInt() != PACKET_VERSION || buf[off + 1].toInt() != KIND_VIDEO) return false
    val flags = buf[off + 2].toInt() and 0xFF
    val packetIndex = getU16Le(buf, off + 16)
    val packetCount = getU16Le(buf, off + 18)
    if (packetCount == 0 || packetCount > MAX_PACKETS_PER_FRAME || packetIndex >= packetCount) {
        return false
    }
    val isLastIndex = packetIndex == packetCount - 1
    if (((flags and VIDEO_FLAG_LAST) != 0) != isLastIndex) return false
    val ciphertext = len - VIDEO_HEADER_SIZE - GCM_TAG
    if (!isLastIndex && ciphertext != VIDEO_CHUNK) {
        return false // Every packet but the last carries exactly 1200 bytes.
    }
    out.flags = flags
    out.epoch = buf[off + 3].toInt() and 0xFF
    out.seq = getU64Le(buf, off + 4)
    out.frameId = getU32Le(buf, off + 12)
    out.packetIndex = packetIndex
    out.packetCount = packetCount
    out.hostSendTsUs = getU32Le(buf, off + 20)
    return true
}

// ---------------------------------------------------------------------------------------------
// Client -> host packets
// ---------------------------------------------------------------------------------------------

enum class ClientKind(val code: Int) {
    INPUT(0x02),
    NACK(0x03),
}

/** The 12-byte client header, which is also the AAD. */
data class ClientUdpHeader(var kind: ClientKind = ClientKind.INPUT, var seq: Long = 0)

/** Writes version, kind, reserved (0) and seq (u64) at [off]. False if [out] is too small. */
fun writeClientUdpHeader(out: ByteArray, off: Int, kind: ClientKind, seq: Long): Boolean {
    if (!inBounds(out, off, CLIENT_UDP_HEADER_SIZE)) return false
    out[off] = PACKET_VERSION.toByte()
    out[off + 1] = kind.code.toByte()
    putU16Le(out, off + 2, 0) // reserved
    putU64Le(out, off + 4, seq)
    return true
}

/**
 * Parses a client datagram into [out]: checks the version, kind, reserved field, and the sealed
 * size for the kind. On success the AAD is buf[off, off + 12) and the sealed part is the rest.
 */
fun parseClientUdpDatagram(buf: ByteArray, off: Int, len: Int, out: ClientUdpHeader): Boolean {
    if (!inBounds(buf, off, len) || len < CLIENT_UDP_HEADER_SIZE + 1 + GCM_TAG) return false
    if (buf[off].toInt() != PACKET_VERSION || getU16Le(buf, off + 2) != 0) return false
    val plaintext = len - CLIENT_UDP_HEADER_SIZE - GCM_TAG
    val kind = when (buf[off + 1].toInt()) {
        ClientKind.INPUT.code -> {
            if (plaintext != INPUT_PLAINTEXT_SIZE) return false
            ClientKind.INPUT
        }
        ClientKind.NACK.code -> {
            if (plaintext < NACK_HEADER_SIZE + 4 || plaintext > MAX_NACK_PLAINTEXT) return false
            ClientKind.NACK
        }
        else -> return false
    }
    out.kind = kind
    out.seq = getU64Le(buf, off + 4)
    return true
}

// --- INPUT plaintext ---

const val INPUT_MOUSE_ABS: Int = 0x01
const val INPUT_MOUSE_REL_RESERVED: Int = 0x02
const val INPUT_SCROLL: Int = 0x03
const val INPUT_PLAINTEXT_SIZE: Int = 5

sealed interface InputEvent {
    /** 0 = left/top edge, 65535 = right/bottom edge of the captured monitor. */
    data class MouseAbs(val x: Int, val y: Int) : InputEvent

    /** Wheel units (120 = one notch). +dx scrolls right, +dy is wheel forward. */
    data class Scroll(val dx: Int, val dy: Int) : InputEvent
}

/** Returns [INPUT_PLAINTEXT_SIZE], or 0 (writing nothing) if [out] is too small or a value is out of range. */
fun encodeMouseAbs(x: Int, y: Int, out: ByteArray, off: Int): Int {
    if (!inBounds(out, off, INPUT_PLAINTEXT_SIZE) || !isU16(x) || !isU16(y)) return 0
    out[off] = INPUT_MOUSE_ABS.toByte()
    putU16Le(out, off + 1, x)
    putU16Le(out, off + 3, y)
    return INPUT_PLAINTEXT_SIZE
}

/** Returns [INPUT_PLAINTEXT_SIZE], or 0 (writing nothing) if [out] is too small or a value is out of range. */
fun encodeScroll(dx: Int, dy: Int, out: ByteArray, off: Int): Int {
    if (!inBounds(out, off, INPUT_PLAINTEXT_SIZE) || !isI16(dx) || !isI16(dy)) return 0
    out[off] = INPUT_SCROLL.toByte()
    putU16Le(out, off + 1, dx and 0xFFFF)
    putU16Le(out, off + 3, dy and 0xFFFF)
    return INPUT_PLAINTEXT_SIZE
}

fun encodeInput(event: InputEvent, out: ByteArray, off: Int): Int = when (event) {
    is InputEvent.MouseAbs -> encodeMouseAbs(event.x, event.y, out, off)
    is InputEvent.Scroll -> encodeScroll(event.dx, event.dy, out, off)
}

sealed interface InputDecodeResult {
    data class Ok(val event: InputEvent) : InputDecodeResult
    data object Malformed : InputDecodeResult

    /** Includes the reserved MOUSE_REL (0x02). */
    data object UnknownType : InputDecodeResult
}

/** Allocates the result; used by tests and tools, not by the client's hot path. */
fun decodeInput(buf: ByteArray, off: Int = 0, len: Int = buf.size - off): InputDecodeResult {
    if (!inBounds(buf, off, len) || len == 0) return InputDecodeResult.Malformed
    val r = ByteReader(buf, off, len)
    val event = when (r.u8()) {
        INPUT_MOUSE_ABS -> InputEvent.MouseAbs(r.u16(), r.u16())
        INPUT_SCROLL -> InputEvent.Scroll(r.i16(), r.i16())
        else -> return InputDecodeResult.UnknownType
    }
    return if (r.consumedExactly()) InputDecodeResult.Ok(event) else InputDecodeResult.Malformed
}

// --- NACK plaintext ---

const val NACK_HEADER_SIZE: Int = 6 // epoch, frame_id, range_count
const val MAX_NACK_PLAINTEXT: Int = NACK_HEADER_SIZE + 4 * MAX_NACK_RANGES

/** The range that asks for every packet of a frame whose packet count the client doesn't know. */
const val WHOLE_FRAME_FIRST_INDEX: Int = 0
const val WHOLE_FRAME_COUNT: Int = 0xFFFF

/** A NACK with fixed storage for [MAX_NACK_RANGES] ranges, reusable without allocation. */
class Nack {
    var epoch: Int = 0
    var frameId: Long = 0 // u32
    var rangeCount: Int = 0 // 1..MAX_NACK_RANGES when encoded
    val firstIndex: IntArray = IntArray(MAX_NACK_RANGES)
    val count: IntArray = IntArray(MAX_NACK_RANGES)

    fun clear() {
        epoch = 0
        frameId = 0
        rangeCount = 0
        firstIndex.fill(0)
        count.fill(0)
    }

    /** Appends a range; false if all [MAX_NACK_RANGES] are in use. */
    fun addRange(first: Int, n: Int): Boolean {
        if (rangeCount >= MAX_NACK_RANGES) return false
        firstIndex[rangeCount] = first
        count[rangeCount] = n
        rangeCount++
        return true
    }

    fun setWholeFrame(epoch: Int, frameId: Long) {
        clear()
        this.epoch = epoch
        this.frameId = frameId
        addRange(WHOLE_FRAME_FIRST_INDEX, WHOLE_FRAME_COUNT)
    }

    fun isWholeFrame(i: Int): Boolean =
        firstIndex[i] == WHOLE_FRAME_FIRST_INDEX && count[i] == WHOLE_FRAME_COUNT
}

/**
 * Returns the number of bytes written, or 0 (writing nothing) if rangeCount is outside 1..[MAX_NACK_RANGES], a
 * range count is 0, a value is out of range, or [out] is too small.
 */
fun encodeNack(nack: Nack, out: ByteArray, off: Int): Int {
    val n = nack.rangeCount
    if (n < 1 || n > MAX_NACK_RANGES) return 0
    val size = NACK_HEADER_SIZE + 4 * n
    if (!inBounds(out, off, size) || !isU8(nack.epoch) || !isU32(nack.frameId)) return 0
    for (i in 0 until n) {
        if (!isU16(nack.firstIndex[i]) || !isU16(nack.count[i]) || nack.count[i] == 0) return 0
    }
    out[off] = nack.epoch.toByte()
    putU32Le(out, off + 1, nack.frameId)
    out[off + 5] = n.toByte()
    for (i in 0 until n) {
        putU16Le(out, off + NACK_HEADER_SIZE + 4 * i, nack.firstIndex[i])
        putU16Le(out, off + NACK_HEADER_SIZE + 4 * i + 2, nack.count[i])
    }
    return size
}

/** Fills [out]. Rejects range_count outside 1..32, a zero-length range, or a size that doesn't match. */
fun decodeNack(buf: ByteArray, off: Int, len: Int, out: Nack): Boolean {
    if (!inBounds(buf, off, len) || len < NACK_HEADER_SIZE) return false
    val n = buf[off + 5].toInt() and 0xFF
    if (n < 1 || n > MAX_NACK_RANGES || len != NACK_HEADER_SIZE + 4 * n) return false
    for (i in 0 until n) {
        if (getU16Le(buf, off + NACK_HEADER_SIZE + 4 * i + 2) == 0) return false
    }
    out.clear()
    out.epoch = buf[off].toInt() and 0xFF
    out.frameId = getU32Le(buf, off + 1)
    out.rangeCount = n
    for (i in 0 until n) {
        out.firstIndex[i] = getU16Le(buf, off + NACK_HEADER_SIZE + 4 * i)
        out.count[i] = getU16Le(buf, off + NACK_HEADER_SIZE + 4 * i + 2)
    }
    return true
}

// ---------------------------------------------------------------------------------------------
// Serial arithmetic (PLAN.md 5.1)
// ---------------------------------------------------------------------------------------------

/** For u32 values: [a] is newer than [b] if (int32)(a - b) > 0. Exactly 2^31 apart is not newer. */
fun isNewer(a: Long, b: Long): Boolean = (a - b).toInt() > 0
