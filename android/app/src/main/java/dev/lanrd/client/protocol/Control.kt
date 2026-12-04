package dev.lanrd.client.protocol

// Control channel messages (PLAN.md 5.3, protocol/PROTOCOL.md section 4). Mirrors
// common/include/lanrd/wire.h. Decoders check structure only (sizes, counts, fixed fields); what a
// valid message means for the session is up to the caller. See Bytes.kt for how unsigned fields
// are represented. Control messages are not on a hot path, so encoding and decoding allocate.

enum class ControlType(val code: Int) {
    HELLO(0x01),
    HELLO_ACK(0x02),
    AUTH(0x03),
    PAIR_REQUEST(0x04),
    PAIR_HOST_KEY(0x05),
    PAIR_REVEAL(0x06),
    PAIR_RESULT(0x07),
    STREAM_CONFIG(0x10),
    START(0x11),
    STOP(0x12),
    PING(0x13),
    PONG(0x14),
    RESTART_ENCODER(0x15),
    CLIENT_STATS(0x16),
    MOUSE_BUTTON(0x20),
    KEY(0x21),
    TEXT(0x22),
    RELEASE_ALL(0x23),
    ERROR(0x30),
    ;

    companion object {
        fun fromCode(code: Int): ControlType? = entries.firstOrNull { it.code == code }
    }
}

/** ERROR codes. Unknown codes are kept as received. */
object ErrorCode {
    const val VERSION_MISMATCH: Int = 1
    const val BUSY: Int = 2
    const val ENCODER_FAILED: Int = 3
    const val CAPTURE_LOST: Int = 4
    const val INTERNAL: Int = 5
}

const val CODEC_H264: Int = 1

const val KEY_FLAG_DOWN: Int = 0x01
const val KEY_FLAG_EXTENDED: Int = 0x02

sealed interface ControlMessage {
    val type: ControlType
}

// Messages with byte-array fields compare them by content. Their toString() leaves the bytes out,
// because they include proofs (PLAN.md 7.7: never log proofs).

class Hello(
    val version: Int = PROTOCOL_VERSION,
    val nc: ByteArray,
    val videoPort: Int,
    val clientScreenW: Int,
    val clientScreenH: Int,
    val deviceName: String,
    /** Which paired phone this is; the host looks up its secret. On the wire it follows [nc]. */
    val deviceId: ByteArray = ByteArray(DEVICE_ID_SIZE),
) : ControlMessage {
    override val type: ControlType get() = ControlType.HELLO

    override fun equals(other: Any?): Boolean =
        other is Hello && version == other.version && nc.contentEquals(other.nc) &&
            deviceId.contentEquals(other.deviceId) &&
            videoPort == other.videoPort && clientScreenW == other.clientScreenW &&
            clientScreenH == other.clientScreenH && deviceName == other.deviceName

    override fun hashCode(): Int =
        listOf(
            version, nc.contentHashCode(), deviceId.contentHashCode(), videoPort, clientScreenW,
            clientScreenH, deviceName,
        ).hashCode()

    override fun toString(): String =
        "Hello(version=$version, videoPort=$videoPort, screen=${clientScreenW}x$clientScreenH, " +
            "deviceName=$deviceName)"
}

class HelloAck(
    val version: Int = PROTOCOL_VERSION,
    val nh: ByteArray,
    val hostProof: ByteArray,
) : ControlMessage {
    override val type: ControlType get() = ControlType.HELLO_ACK

    override fun equals(other: Any?): Boolean =
        other is HelloAck && version == other.version && nh.contentEquals(other.nh) &&
            hostProof.contentEquals(other.hostProof)

    override fun hashCode(): Int =
        listOf(version, nh.contentHashCode(), hostProof.contentHashCode()).hashCode()

    override fun toString(): String = "HelloAck(version=$version)"
}

class Auth(val clientProof: ByteArray) : ControlMessage {
    override val type: ControlType get() = ControlType.AUTH

    override fun equals(other: Any?): Boolean =
        other is Auth && clientProof.contentEquals(other.clientProof)

    override fun hashCode(): Int = clientProof.contentHashCode()

    override fun toString(): String = "Auth"
}

/**
 * The pairing exchange (D-068), on its own connection before any session: the client commits to
 * its key and proves it holds the QR token; the host sends its key and proves the same; the client
 * reveals its key; the user at the PC decides; the host answers with the phone's own secret, sealed.
 */
class PairRequest(
    val version: Int = PROTOCOL_VERSION,
    val commit: ByteArray,
    val tokenProof: ByteArray,
    val deviceName: String,
) : ControlMessage {
    override val type: ControlType get() = ControlType.PAIR_REQUEST

    override fun equals(other: Any?): Boolean =
        other is PairRequest && version == other.version && commit.contentEquals(other.commit) &&
            tokenProof.contentEquals(other.tokenProof) && deviceName == other.deviceName

    override fun hashCode(): Int =
        listOf(version, commit.contentHashCode(), tokenProof.contentHashCode(), deviceName).hashCode()

    override fun toString(): String = "PairRequest(version=$version, deviceName=$deviceName)"
}

class PairHostKey(val hostKey: ByteArray, val hostProof: ByteArray) : ControlMessage {
    override val type: ControlType get() = ControlType.PAIR_HOST_KEY

    override fun equals(other: Any?): Boolean =
        other is PairHostKey && hostKey.contentEquals(other.hostKey) &&
            hostProof.contentEquals(other.hostProof)

    override fun hashCode(): Int = listOf(hostKey.contentHashCode(), hostProof.contentHashCode()).hashCode()

    override fun toString(): String = "PairHostKey"
}

class PairReveal(val clientKey: ByteArray, val nc: ByteArray) : ControlMessage {
    override val type: ControlType get() = ControlType.PAIR_REVEAL

    override fun equals(other: Any?): Boolean =
        other is PairReveal && clientKey.contentEquals(other.clientKey) && nc.contentEquals(other.nc)

    override fun hashCode(): Int = listOf(clientKey.contentHashCode(), nc.contentHashCode()).hashCode()

    override fun toString(): String = "PairReveal"
}

/** Denied: [approved] false and nothing else. Approved: the device id, control port and sealed secret. */
class PairResult(
    val approved: Boolean,
    val deviceId: ByteArray = ByteArray(DEVICE_ID_SIZE),
    val controlPort: Int = 0,
    val sealedSecret: ByteArray = ByteArray(PAIR_SEALED_SECRET_SIZE),
) : ControlMessage {
    override val type: ControlType get() = ControlType.PAIR_RESULT

    override fun equals(other: Any?): Boolean =
        other is PairResult && approved == other.approved &&
            (!approved || (deviceId.contentEquals(other.deviceId) && controlPort == other.controlPort &&
                sealedSecret.contentEquals(other.sealedSecret)))

    override fun hashCode(): Int = approved.hashCode()

    override fun toString(): String = "PairResult(approved=$approved)"
}

data class StreamConfig(
    val epoch: Int,
    val firstFrameId: Long,
    val width: Int,
    val height: Int,
    val fps: Int,
    val bitrateKbps: Long,
    val codec: Int = CODEC_H264,
    val inputPort: Int,
) : ControlMessage {
    override val type: ControlType get() = ControlType.STREAM_CONFIG
}

data class Start(val epoch: Int) : ControlMessage {
    override val type: ControlType get() = ControlType.START
}

data object Stop : ControlMessage {
    override val type: ControlType get() = ControlType.STOP
}

data class Ping(val pingId: Long, val clientTsUs: Long) : ControlMessage {
    override val type: ControlType get() = ControlType.PING
}

data class Pong(val pingId: Long, val clientTsUs: Long, val hostTsUs: Long) : ControlMessage {
    override val type: ControlType get() = ControlType.PONG
}

/** [epoch] is the epoch the client wants replaced. */
data class RestartEncoder(val epoch: Int) : ControlMessage {
    override val type: ControlType get() = ControlType.RESTART_ENCODER
}

/** [decodeP50] and [netP50] are in 0.1 ms units. */
data class ClientStats(
    val framesRendered: Long,
    val framesUnrecovered: Long,
    val packetsLost: Long,
    val packetsRecovered: Long,
    val decodeP50: Int,
    val netP50: Int,
) : ControlMessage {
    override val type: ControlType get() = ControlType.CLIENT_STATS
}

/** [button]: 1 = left, 2 = right, 3 = middle. [down]: 0 or 1. [x], [y]: normalized like MOUSE_ABS. */
data class MouseButton(val button: Int, val down: Int, val x: Int, val y: Int) : ControlMessage {
    override val type: ControlType get() = ControlType.MOUSE_BUTTON
}

/** [scan] 0 means "derive from vk". [flags]: [KEY_FLAG_DOWN], [KEY_FLAG_EXTENDED]. */
data class Key(val vk: Int, val scan: Int, val flags: Int) : ControlMessage {
    override val type: ControlType get() = ControlType.KEY
}

/** At most [MAX_TEXT_BYTES] bytes of UTF-8. */
data class Text(val text: String) : ControlMessage {
    override val type: ControlType get() = ControlType.TEXT
}

data object ReleaseAll : ControlMessage {
    override val type: ControlType get() = ControlType.RELEASE_ALL
}

/** [code] is an [ErrorCode]; [message] is at most [MAX_SHORT_STRING] bytes of UTF-8. */
data class ErrorMessage(val code: Int, val message: String) : ControlMessage {
    override val type: ControlType get() = ControlType.ERROR
}

sealed interface ControlDecodeResult {
    data class Ok(val message: ControlMessage) : ControlDecodeResult

    /** Wrong length or a bad count for its type: closes the session. */
    data object Malformed : ControlDecodeResult

    /** Ignored after auth (forward compatibility). */
    data class UnknownType(val type: Int) : ControlDecodeResult
}

private val NO_BYTES = ByteArray(0)

// Body sizes (type byte included) excluding variable-length string bytes.
private const val HELLO_FIXED = 1 + 2 + NONCE_SIZE + DEVICE_ID_SIZE + 2 + 2 + 2 + 1
private const val HELLO_ACK_SIZE = 1 + 2 + NONCE_SIZE + PROOF_SIZE
private const val AUTH_SIZE = 1 + PROOF_SIZE
private const val PAIR_REQUEST_FIXED = 1 + 2 + PROOF_SIZE + PROOF_SIZE + 1
private const val PAIR_HOST_KEY_SIZE = 1 + PAIR_PUBLIC_KEY_SIZE + PROOF_SIZE
private const val PAIR_REVEAL_SIZE = 1 + PAIR_PUBLIC_KEY_SIZE + NONCE_SIZE
private const val PAIR_RESULT_DENIED = 1 + 1
private const val PAIR_RESULT_APPROVED = 1 + 1 + DEVICE_ID_SIZE + 2 + PAIR_SEALED_SECRET_SIZE
private const val STREAM_CONFIG_SIZE = 1 + 1 + 4 + 2 + 2 + 1 + 4 + 1 + 2
private const val START_SIZE = 1 + 1
private const val STOP_SIZE = 1
private const val PING_SIZE = 1 + 4 + 8
private const val PONG_SIZE = 1 + 4 + 8 + 8
private const val RESTART_ENCODER_SIZE = 1 + 1
private const val CLIENT_STATS_SIZE = 1 + 4 * 4 + 2 + 2
private const val MOUSE_BUTTON_SIZE = 1 + 1 + 1 + 2 + 2
private const val KEY_SIZE = 1 + 2 + 2 + 1
private const val TEXT_FIXED = 1 + 2
private const val RELEASE_ALL_SIZE = 1
private const val ERROR_FIXED = 1 + 2 + 1

/**
 * The message body (type byte + fields, no length prefix): the plaintext of a control frame.
 * Returns null if a string is longer than its limit, a byte-array field has the wrong size, or a
 * numeric field is out of range for its wire type.
 */
fun encodeControl(message: ControlMessage): ByteArray? {
    // UTF-8 bytes of the message's string field, if it has one.
    val utf8: ByteArray = when (message) {
        is Hello -> message.deviceName.encodeToByteArray()
        is PairRequest -> message.deviceName.encodeToByteArray()
        is Text -> message.text.encodeToByteArray()
        is ErrorMessage -> message.message.encodeToByteArray()
        else -> NO_BYTES
    }
    val size = when (message) {
        is Hello -> {
            if (utf8.size > MAX_SHORT_STRING || message.nc.size != NONCE_SIZE ||
                message.deviceId.size != DEVICE_ID_SIZE
            ) {
                return null
            }
            HELLO_FIXED + utf8.size
        }
        is PairRequest -> {
            if (utf8.size > MAX_SHORT_STRING || message.commit.size != PROOF_SIZE ||
                message.tokenProof.size != PROOF_SIZE
            ) {
                return null
            }
            PAIR_REQUEST_FIXED + utf8.size
        }
        is PairHostKey -> {
            if (message.hostKey.size != PAIR_PUBLIC_KEY_SIZE || message.hostProof.size != PROOF_SIZE) return null
            PAIR_HOST_KEY_SIZE
        }
        is PairReveal -> {
            if (message.clientKey.size != PAIR_PUBLIC_KEY_SIZE || message.nc.size != NONCE_SIZE) return null
            PAIR_REVEAL_SIZE
        }
        is PairResult -> {
            if (!message.approved) {
                PAIR_RESULT_DENIED
            } else {
                if (message.deviceId.size != DEVICE_ID_SIZE || message.controlPort !in 0..0xFFFF ||
                    message.sealedSecret.size != PAIR_SEALED_SECRET_SIZE
                ) {
                    return null
                }
                PAIR_RESULT_APPROVED
            }
        }
        is HelloAck -> {
            if (message.nh.size != NONCE_SIZE || message.hostProof.size != PROOF_SIZE) return null
            HELLO_ACK_SIZE
        }
        is Auth -> {
            if (message.clientProof.size != PROOF_SIZE) return null
            AUTH_SIZE
        }
        is StreamConfig -> STREAM_CONFIG_SIZE
        is Start -> START_SIZE
        Stop -> STOP_SIZE
        is Ping -> PING_SIZE
        is Pong -> PONG_SIZE
        is RestartEncoder -> RESTART_ENCODER_SIZE
        is ClientStats -> CLIENT_STATS_SIZE
        is MouseButton -> MOUSE_BUTTON_SIZE
        is Key -> KEY_SIZE
        is Text -> {
            if (utf8.size > MAX_TEXT_BYTES) return null
            TEXT_FIXED + utf8.size
        }
        ReleaseAll -> RELEASE_ALL_SIZE
        is ErrorMessage -> {
            if (utf8.size > MAX_SHORT_STRING) return null
            ERROR_FIXED + utf8.size
        }
    }
    val out = ByteArray(size)
    val w = ByteWriter(out)
    w.u8(message.type.code)
    when (message) {
        is Hello -> {
            w.u16(message.version)
            w.bytes(message.nc)
            w.bytes(message.deviceId)
            w.u16(message.videoPort)
            w.u16(message.clientScreenW)
            w.u16(message.clientScreenH)
            w.u8(utf8.size)
            w.bytes(utf8)
        }
        is HelloAck -> {
            w.u16(message.version)
            w.bytes(message.nh)
            w.bytes(message.hostProof)
        }
        is Auth -> w.bytes(message.clientProof)
        is PairRequest -> {
            w.u16(message.version)
            w.bytes(message.commit)
            w.bytes(message.tokenProof)
            w.u8(utf8.size)
            w.bytes(utf8)
        }
        is PairHostKey -> {
            w.bytes(message.hostKey)
            w.bytes(message.hostProof)
        }
        is PairReveal -> {
            w.bytes(message.clientKey)
            w.bytes(message.nc)
        }
        is PairResult -> {
            w.u8(if (message.approved) 1 else 0)
            if (message.approved) {
                w.bytes(message.deviceId)
                w.u16(message.controlPort)
                w.bytes(message.sealedSecret)
            }
        }
        is StreamConfig -> {
            w.u8(message.epoch)
            w.u32(message.firstFrameId)
            w.u16(message.width)
            w.u16(message.height)
            w.u8(message.fps)
            w.u32(message.bitrateKbps)
            w.u8(message.codec)
            w.u16(message.inputPort)
        }
        is Start -> w.u8(message.epoch)
        is Ping -> {
            w.u32(message.pingId)
            w.u64(message.clientTsUs)
        }
        is Pong -> {
            w.u32(message.pingId)
            w.u64(message.clientTsUs)
            w.u64(message.hostTsUs)
        }
        is RestartEncoder -> w.u8(message.epoch)
        is ClientStats -> {
            w.u32(message.framesRendered)
            w.u32(message.framesUnrecovered)
            w.u32(message.packetsLost)
            w.u32(message.packetsRecovered)
            w.u16(message.decodeP50)
            w.u16(message.netP50)
        }
        is MouseButton -> {
            w.u8(message.button)
            w.u8(message.down)
            w.u16(message.x)
            w.u16(message.y)
        }
        is Key -> {
            w.u16(message.vk)
            w.u16(message.scan)
            w.u8(message.flags)
        }
        is Text -> {
            w.u16(utf8.size)
            w.bytes(utf8)
        }
        is ErrorMessage -> {
            w.u16(message.code)
            w.u8(utf8.size)
            w.bytes(utf8)
        }
        Stop, ReleaseAll -> Unit // No fields.
    }
    return if (w.ok && w.size == size) out else null
}

fun decodeControl(body: ByteArray, off: Int = 0, len: Int = body.size - off): ControlDecodeResult {
    if (!inBounds(body, off, len) || len == 0) return ControlDecodeResult.Malformed
    val r = ByteReader(body, off, len)
    val typeCode = r.u8()
    val message: ControlMessage = when (ControlType.fromCode(typeCode)) {
        ControlType.HELLO -> {
            val version = r.u16()
            val nc = r.bytes(NONCE_SIZE)
            val deviceId = r.bytes(DEVICE_ID_SIZE)
            val videoPort = r.u16()
            val w = r.u16()
            val h = r.u16()
            val nameLen = r.u8()
            Hello(version, nc, videoPort, w, h, r.utf8(nameLen), deviceId)
        }
        ControlType.HELLO_ACK -> HelloAck(r.u16(), r.bytes(NONCE_SIZE), r.bytes(PROOF_SIZE))
        ControlType.AUTH -> Auth(r.bytes(PROOF_SIZE))
        ControlType.PAIR_REQUEST -> {
            val version = r.u16()
            val commit = r.bytes(PROOF_SIZE)
            val tokenProof = r.bytes(PROOF_SIZE)
            val nameLen = r.u8()
            PairRequest(version, commit, tokenProof, r.utf8(nameLen))
        }
        ControlType.PAIR_HOST_KEY -> PairHostKey(r.bytes(PAIR_PUBLIC_KEY_SIZE), r.bytes(PROOF_SIZE))
        ControlType.PAIR_REVEAL -> PairReveal(r.bytes(PAIR_PUBLIC_KEY_SIZE), r.bytes(NONCE_SIZE))
        ControlType.PAIR_RESULT -> {
            val status = r.u8()
            if (status > 1) return ControlDecodeResult.Malformed
            if (status == 0) {
                PairResult(approved = false)
            } else {
                PairResult(true, r.bytes(DEVICE_ID_SIZE), r.u16(), r.bytes(PAIR_SEALED_SECRET_SIZE))
            }
        }
        ControlType.STREAM_CONFIG -> StreamConfig(
            epoch = r.u8(),
            firstFrameId = r.u32(),
            width = r.u16(),
            height = r.u16(),
            fps = r.u8(),
            bitrateKbps = r.u32(),
            codec = r.u8(),
            inputPort = r.u16(),
        )
        ControlType.START -> Start(r.u8())
        ControlType.STOP -> Stop
        ControlType.PING -> Ping(r.u32(), r.u64())
        ControlType.PONG -> Pong(r.u32(), r.u64(), r.u64())
        ControlType.RESTART_ENCODER -> RestartEncoder(r.u8())
        ControlType.CLIENT_STATS ->
            ClientStats(r.u32(), r.u32(), r.u32(), r.u32(), r.u16(), r.u16())
        ControlType.MOUSE_BUTTON -> MouseButton(r.u8(), r.u8(), r.u16(), r.u16())
        ControlType.KEY -> Key(r.u16(), r.u16(), r.u8())
        ControlType.TEXT -> {
            val textLen = r.u16()
            if (textLen > MAX_TEXT_BYTES) return ControlDecodeResult.Malformed
            Text(r.utf8(textLen))
        }
        ControlType.RELEASE_ALL -> ReleaseAll
        ControlType.ERROR -> {
            val code = r.u16()
            val msgLen = r.u8()
            ErrorMessage(code, r.utf8(msgLen))
        }
        null -> return ControlDecodeResult.UnknownType(typeCode)
    }
    return if (r.consumedExactly()) ControlDecodeResult.Ok(message) else ControlDecodeResult.Malformed
}

/** Control frame length prefix (u32): 1..[MAX_CONTROL_FRAME], and once sealed at least [MIN_SEALED_CONTROL]. */
fun isValidFrameLength(length: Long, sealed: Boolean): Boolean =
    length >= (if (sealed) MIN_SEALED_CONTROL else 1) && length <= MAX_CONTROL_FRAME

/** Writes the 4-byte prefix at [off]. [length] must be a valid frame length. */
fun writeFrameLength(out: ByteArray, off: Int, length: Int) {
    require(length in 1..MAX_CONTROL_FRAME) { "invalid control frame length $length" }
    putU32Le(out, off, length.toLong())
}

fun readFrameLength(buf: ByteArray, off: Int): Long = getU32Le(buf, off)
