package dev.lanrd.client.crypto

import dev.lanrd.client.protocol.AEAD_NONCE_SIZE
import dev.lanrd.client.protocol.CLIENT_PROOF_LABEL
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ControlType
import dev.lanrd.client.protocol.HOST_PROOF_LABEL
import dev.lanrd.client.protocol.NONCE_SIZE
import dev.lanrd.client.protocol.SECRET_SIZE
import dev.lanrd.client.protocol.SESSION_KEY_SIZE
import dev.lanrd.client.protocol.putU16Le
import dev.lanrd.client.protocol.putU32Le
import dev.lanrd.client.protocol.putU64Le
import java.security.MessageDigest
import java.security.SecureRandom
import javax.crypto.Mac
import javax.crypto.spec.SecretKeySpec

// Cryptography for protocol version 1 (PLAN.md 5.2, 6.2.4; protocol/PROTOCOL.md section 3).
// Mirrors common/include/lanrd/crypto.h on the platform JCA providers. Size errors in arguments
// are programming errors and throw IllegalArgumentException.

const val SHA256_SIZE: Int = 32

private const val HMAC_SHA256 = "HmacSHA256"

private val secureRandom = SecureRandom()

// --- Primitives ---

/** SHA-256 of the concatenation of [parts]. */
fun sha256(vararg parts: ByteArray): ByteArray {
    val md = MessageDigest.getInstance("SHA-256")
    for (part in parts) md.update(part)
    return md.digest()
}

/** HMAC-SHA256([key], concatenation of [parts]). An empty key is allowed (RFC 2104). */
fun hmacSha256(key: ByteArray, vararg parts: ByteArray): ByteArray {
    val mac = Mac.getInstance(HMAC_SHA256)
    mac.init(hmacKey(key))
    for (part in parts) mac.update(part)
    return mac.doFinal()
}

/**
 * HKDF-SHA256 (RFC 5869): extract with [salt], expand with [info] to [length] bytes
 * (1..8160). Android has no public HKDF API, so this is built on [Mac].
 */
fun hkdfSha256(ikm: ByteArray, salt: ByteArray, info: ByteArray, length: Int): ByteArray {
    require(length in 1..255 * SHA256_SIZE) { "HKDF length $length out of range" }
    val mac = Mac.getInstance(HMAC_SHA256)
    // Extract: PRK = HMAC(salt, IKM). An absent salt means HashLen zero bytes, which HMAC
    // treats the same as an empty key.
    mac.init(hmacKey(salt))
    val prk = mac.doFinal(ikm)
    // Expand: T(i) = HMAC(PRK, T(i-1) ‖ info ‖ i), OKM = first `length` bytes of T(1) ‖ T(2) ‖ ...
    mac.init(SecretKeySpec(prk, HMAC_SHA256))
    prk.fill(0)
    val okm = ByteArray(length)
    var t = ByteArray(0)
    var written = 0
    var i = 1
    while (written < length) {
        mac.update(t)
        mac.update(info)
        mac.update(i.toByte())
        t = mac.doFinal()
        val n = minOf(t.size, length - written)
        t.copyInto(okm, written, 0, n)
        written += n
        i++
    }
    t.fill(0)
    return okm
}

/** [n] bytes from the platform CSPRNG. */
fun randomBytes(n: Int): ByteArray = ByteArray(n).also { secureRandom.nextBytes(it) }

/** Constant-time comparison (MessageDigest.isEqual). False if the sizes differ. */
fun constantTimeEqual(a: ByteArray, b: ByteArray): Boolean = MessageDigest.isEqual(a, b)

// SecretKeySpec rejects empty keys; HMAC pads keys with zeros, so 64 zero bytes are equivalent.
private fun hmacKey(key: ByteArray): SecretKeySpec =
    SecretKeySpec(if (key.isEmpty()) ByteArray(64) else key, HMAC_SHA256)

// --- Handshake and key schedule (PLAN.md 5.2) ---

const val HELLO_ACK_CORE_SIZE: Int = 1 + 2 + NONCE_SIZE

/** HELLO_ACK_core = 0x02 ‖ version (u16 LE) ‖ Nh: HELLO_ACK without host_proof. */
fun helloAckCore(version: Int, nh: ByteArray): ByteArray {
    require(version in 0..0xFFFF) { "version out of range" }
    require(nh.size == NONCE_SIZE) { "Nh must be $NONCE_SIZE bytes" }
    val out = ByteArray(HELLO_ACK_CORE_SIZE)
    out[0] = ControlType.HELLO_ACK.code.toByte()
    putU16Le(out, 1, version)
    nh.copyInto(out, 3)
    return out
}

/** T = SHA-256(HELLO_msg ‖ HELLO_ACK_core), where HELLO_msg is the encoded HELLO body. */
fun transcriptHash(helloMessage: ByteArray, helloAckCore: ByteArray): ByteArray =
    sha256(helloMessage, helloAckCore)

fun hostProof(s: ByteArray, transcript: ByteArray): ByteArray =
    proof(s, HOST_PROOF_LABEL, transcript)

fun clientProof(s: ByteArray, transcript: ByteArray): ByteArray =
    proof(s, CLIENT_PROOF_LABEL, transcript)

private fun proof(s: ByteArray, label: String, transcript: ByteArray): ByteArray {
    checkSecretAndTranscript(s, transcript)
    return hmacSha256(s, label.encodeToByteArray(), transcript)
}

private fun checkSecretAndTranscript(s: ByteArray, transcript: ByteArray) {
    require(s.size == SECRET_SIZE) { "S must be $SECRET_SIZE bytes" }
    require(transcript.size == SHA256_SIZE) { "T must be $SHA256_SIZE bytes" }
}

/** The five AES-128 session keys. Never log them (PLAN.md 7.7). */
class SessionKeys(
    val ctrlC2H: ByteArray,
    val ctrlH2C: ByteArray,
    val video: ByteArray,
    val input: ByteArray,
    val nack: ByteArray,
) {
    fun forChannel(channel: Channel): ByteArray = when (channel) {
        Channel.CTRL_C2H -> ctrlC2H
        Channel.CTRL_H2C -> ctrlH2C
        Channel.VIDEO -> video
        Channel.INPUT -> input
        Channel.NACK -> nack
    }

    /** Overwrites every key with zeros once the session ends. */
    fun wipe() {
        for (channel in Channel.entries) forChannel(channel).fill(0)
    }

    override fun toString(): String = "SessionKeys"
}

/** key(label) = HKDF-SHA256(IKM = S, salt = T, info = label, L = 16) for all five channels. */
fun deriveSessionKeys(s: ByteArray, transcript: ByteArray): SessionKeys {
    checkSecretAndTranscript(s, transcript)
    fun key(channel: Channel) =
        hkdfSha256(s, transcript, channel.keyLabel.encodeToByteArray(), SESSION_KEY_SIZE)
    return SessionKeys(
        ctrlC2H = key(Channel.CTRL_C2H),
        ctrlH2C = key(Channel.CTRL_H2C),
        video = key(Channel.VIDEO),
        input = key(Channel.INPUT),
        nack = key(Channel.NACK),
    )
}

// --- AEAD nonce ---

/** Writes the 12-byte GCM nonce, channel_id (u32 LE) ‖ counter (u64 LE), at [off]. */
fun writeNonce(channelId: Int, counter: Long, out: ByteArray, off: Int = 0) {
    require(off >= 0 && off <= out.size - AEAD_NONCE_SIZE) { "nonce does not fit" }
    putU32Le(out, off, channelId.toLong() and 0xFFFF_FFFFL)
    putU64Le(out, off + 4, counter)
}

fun makeNonce(channelId: Int, counter: Long): ByteArray =
    ByteArray(AEAD_NONCE_SIZE).also { writeNonce(channelId, counter, it) }
