package dev.lanrd.client.protocol

// Protocol version 2 constants (PLAN.md 5.1, protocol/PROTOCOL.md). Mirrors
// common/include/lanrd/constants.h; host-only constants (FFmpeg, capture, retransmission budget,
// auth rate limiting) live only there.

const val PROTOCOL_VERSION: Int = 2

// Ports
const val HOST_CONTROL_PORT: Int = 9002 // TCP
const val HOST_INPUT_PORT: Int = 9001 // UDP: INPUT and NACK to the host; video from it
const val CLIENT_VIDEO_PORT: Int = 9000 // UDP default; the client reports its own in HELLO

// Sizes
const val VIDEO_CHUNK: Int = 1200
const val GCM_TAG: Int = 16
const val MAX_FRAME_BYTES: Int = 4 * 1024 * 1024
const val MAX_CONTROL_FRAME: Int = 65536
const val MIN_SEALED_CONTROL: Int = 1 + GCM_TAG // type byte + tag
const val CONTROL_LENGTH_PREFIX: Int = 4
const val VIDEO_HEADER_SIZE: Int = 24
const val CLIENT_UDP_HEADER_SIZE: Int = 12
const val MAX_VIDEO_DATAGRAM: Int = VIDEO_HEADER_SIZE + VIDEO_CHUNK + GCM_TAG // 1240
const val MAX_PACKETS_PER_FRAME: Int = (MAX_FRAME_BYTES + VIDEO_CHUNK - 1) / VIDEO_CHUNK // 3496
const val MAX_TEXT_BYTES: Int = 1024 // TEXT payload
const val MAX_SHORT_STRING: Int = 255 // u8-length strings (device name, ERROR)
const val NONCE_SIZE: Int = 16 // Nc, Nh
const val PROOF_SIZE: Int = 32 // HMAC-SHA256
const val SECRET_SIZE: Int = 32 // S
const val HOST_ID_SIZE: Int = 8
const val DEVICE_ID_SIZE: Int = 8 // One per paired phone
const val PAIR_TOKEN_SIZE: Int = 32 // The one-time token in the pairing QR code
const val PAIR_PUBLIC_KEY_SIZE: Int = 65 // Uncompressed P-256 point
const val PAIR_SEALED_SECRET_SIZE: Int = SECRET_SIZE + GCM_TAG
const val PAIR_CHANNEL_ID: Int = 6 // The nonce channel of the sealed device secret
const val SESSION_KEY_SIZE: Int = 16 // AES-128
const val AEAD_NONCE_SIZE: Int = 12

// Timing, in milliseconds
const val PING_INTERVAL_MS: Long = 1000
const val SESSION_TIMEOUT_MS: Long = 3000
const val HANDSHAKE_TIMEOUT_MS: Long = 5000
const val START_TIMEOUT_MS: Long = 3000
const val NACK_HOLDOFF_MS: Long = 1
const val TAIL_TIMEOUT_MS: Long = 2
const val NACK_RETRY_MIN_MS: Long = 3 // NACK_RETRY = max(3 ms, 1.5 x min RTT)
const val FRAME_GIVEUP_MIN_MS: Long = 10 // FRAME_GIVEUP = max(10 ms, 3 x NACK_RETRY)
const val KEYFRAME_GIVEUP_MS: Long = 250
const val DECODER_INPUT_WAIT_FRAMES: Int = 2
const val RESTART_MIN_INTERVAL_MS: Long = 2000
const val RESTART_RESEND_MS: Long = 2000
const val PAIR_STEP_TIMEOUT_MS: Long = 10_000 // Each step of the exchange, before the prompt
const val PAIR_APPROVAL_TIMEOUT_MS: Long = 60_000 // How long the user has to approve

// Limits
const val REPLAY_WINDOW: Int = 8192
const val ASSEMBLER_SLOTS: Int = 8
const val NACK_MAX_TRIES: Int = 3
const val MAX_NACK_RANGES: Int = 32

// Key schedule (PLAN.md 5.2)
const val HOST_PROOF_LABEL: String = "lanrd-v1-host"
const val CLIENT_PROOF_LABEL: String = "lanrd-v1-client"

// Pairing (D-068)
const val PAIR_COMMIT_LABEL: String = "lanrd-v2-pair-commit"
const val PAIR_REQUEST_LABEL: String = "lanrd-v2-pair-request"
const val PAIR_HOST_LABEL: String = "lanrd-v2-pair-host"
const val PAIR_TRANSCRIPT_LABEL: String = "lanrd-v2-pair-transcript"
const val PAIR_CODE_LABEL: String = "lanrd-v2-pair-code"
const val PAIR_KEY_LABEL: String = "lanrd-v2-pair-secret"

/** AEAD channels: [id] is the channel_id in the GCM nonce, [keyLabel] the HKDF info string. */
enum class Channel(val id: Int, val keyLabel: String) {
    CTRL_C2H(1, "lanrd-v1-ctrl-c2h"),
    CTRL_H2C(2, "lanrd-v1-ctrl-h2c"),
    VIDEO(3, "lanrd-v1-video-h2c"),
    INPUT(4, "lanrd-v1-input-c2h"),
    NACK(5, "lanrd-v1-nack-c2h"),
}
