package dev.lanrd.client.crypto

import dev.lanrd.client.protocol.PAIR_CHANNEL_ID
import dev.lanrd.client.protocol.PAIR_CODE_LABEL
import dev.lanrd.client.protocol.PAIR_COMMIT_LABEL
import dev.lanrd.client.protocol.PAIR_HOST_LABEL
import dev.lanrd.client.protocol.PAIR_KEY_LABEL
import dev.lanrd.client.protocol.PAIR_PUBLIC_KEY_SIZE
import dev.lanrd.client.protocol.PAIR_REQUEST_LABEL
import dev.lanrd.client.protocol.PAIR_SEALED_SECRET_SIZE
import dev.lanrd.client.protocol.PAIR_TRANSCRIPT_LABEL
import dev.lanrd.client.protocol.SECRET_SIZE
import dev.lanrd.client.protocol.SESSION_KEY_SIZE
import java.math.BigInteger
import java.security.AlgorithmParameters
import java.security.GeneralSecurityException
import java.security.KeyFactory
import java.security.KeyPairGenerator
import java.security.PrivateKey
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import java.security.spec.ECParameterSpec
import java.security.spec.ECPoint
import java.security.spec.ECPrivateKeySpec
import java.security.spec.ECPublicKeySpec
import javax.crypto.KeyAgreement

// Pairing cryptography (protocol/PROTOCOL.md section 7, D-068). Mirrors the pairing part of
// common/include/lanrd/crypto.h; checked byte for byte against protocol/test-vectors/pairing.json.

private val P = BigInteger("ffffffff00000001000000000000000000000000ffffffffffffffffffffffff", 16)
private val B = BigInteger("5ac635d8aa3a93e7b3ebbd55769886bc651d06b0cc53b0f63bce3c3e27d2604b", 16)

private val p256: ECParameterSpec by lazy {
    AlgorithmParameters.getInstance("EC").apply { init(ECGenParameterSpec("secp256r1")) }
        .getParameterSpec(ECParameterSpec::class.java)
}

private fun fixed32(v: BigInteger): ByteArray {
    val raw = v.toByteArray() // Big-endian, maybe with a leading sign byte.
    val out = ByteArray(32)
    val n = minOf(raw.size, 32)
    raw.copyInto(out, 32 - n, raw.size - n, raw.size)
    return out
}

/** The 65-byte uncompressed encoding of [point]: 0x04 ‖ x ‖ y. */
private fun encodePoint(point: ECPoint): ByteArray =
    byteArrayOf(0x04) + fixed32(point.affineX) + fixed32(point.affineY)

/**
 * The point in [bytes] (0x04 ‖ x ‖ y), or null unless it is a valid point on the curve. Checked
 * here, whatever the provider does: y² = x³ − 3x + b (mod p), with x and y below p.
 */
private fun decodePoint(bytes: ByteArray): ECPoint? {
    if (bytes.size != PAIR_PUBLIC_KEY_SIZE || bytes[0] != 0x04.toByte()) return null
    val x = BigInteger(1, bytes.copyOfRange(1, 33))
    val y = BigInteger(1, bytes.copyOfRange(33, 65))
    if (x >= P || y >= P) return null
    val lhs = y.multiply(y).mod(P)
    val rhs = x.multiply(x).multiply(x).subtract(x.multiply(BigInteger.valueOf(3))).add(B).mod(P)
    return if (lhs == rhs) ECPoint(x, y) else null
}

/** A P-256 key pair that lives for one pairing. */
class EphemeralKey private constructor(private val privateKey: PrivateKey, val publicKey: ByteArray) {
    /** The ECDH shared secret with [peer], or null if [peer] is not a valid point. */
    fun agree(peer: ByteArray): ByteArray? {
        val point = decodePoint(peer) ?: return null
        return try {
            val peerKey = KeyFactory.getInstance("EC").generatePublic(ECPublicKeySpec(point, p256))
            val agreement = KeyAgreement.getInstance("ECDH")
            agreement.init(privateKey)
            agreement.doPhase(peerKey, true)
            agreement.generateSecret().takeIf { it.size == SECRET_SIZE }
        } catch (e: GeneralSecurityException) {
            null
        }
    }

    companion object {
        fun generate(): EphemeralKey {
            val generator = KeyPairGenerator.getInstance("EC")
            generator.initialize(ECGenParameterSpec("secp256r1"))
            val pair = generator.generateKeyPair()
            return EphemeralKey(pair.private, encodePoint((pair.public as ECPublicKey).w))
        }

        /** From a fixed private scalar and the matching public point: for the test vectors only. */
        fun fromPrivate(scalar: ByteArray, publicKey: ByteArray): EphemeralKey {
            require(decodePoint(publicKey) != null) { "not a point on the curve" }
            val key = KeyFactory.getInstance("EC")
                .generatePrivate(ECPrivateKeySpec(BigInteger(1, scalar), p256))
            return EphemeralKey(key, publicKey.copyOf())
        }
    }
}

private fun label(s: String) = s.encodeToByteArray()

/** commit = SHA-256("lanrd-v2-pair-commit" ‖ client_public_key ‖ nc) */
fun pairCommit(clientKey: ByteArray, nc: ByteArray): ByteArray =
    sha256(label(PAIR_COMMIT_LABEL), clientKey, nc)

/** HMAC(token, "lanrd-v2-pair-request" ‖ version (u16 LE) ‖ commit ‖ device_name) */
fun pairRequestProof(token: ByteArray, version: Int, commit: ByteArray, deviceName: ByteArray): ByteArray =
    hmacSha256(
        token,
        label(PAIR_REQUEST_LABEL),
        byteArrayOf((version and 0xFF).toByte(), ((version shr 8) and 0xFF).toByte()),
        commit,
        deviceName,
    )

/** HMAC(token, "lanrd-v2-pair-host" ‖ commit ‖ host_public_key) */
fun pairHostProof(token: ByteArray, commit: ByteArray, hostKey: ByteArray): ByteArray =
    hmacSha256(token, label(PAIR_HOST_LABEL), commit, hostKey)

/** T = SHA-256("lanrd-v2-pair-transcript" ‖ commit ‖ host_key ‖ client_key ‖ nc) */
fun pairTranscript(commit: ByteArray, hostKey: ByteArray, clientKey: ByteArray, nc: ByteArray): ByteArray =
    sha256(label(PAIR_TRANSCRIPT_LABEL), commit, hostKey, clientKey, nc)

/**
 * The six digits both screens show: the first 4 bytes of SHA-256("lanrd-v2-pair-code" ‖ T) as a
 * big-endian u32, modulo 1,000,000, zero-padded.
 */
fun pairCode(transcript: ByteArray): String {
    val d = sha256(label(PAIR_CODE_LABEL), transcript)
    val n = ((d[0].toLong() and 0xFF) shl 24) or ((d[1].toLong() and 0xFF) shl 16) or
        ((d[2].toLong() and 0xFF) shl 8) or (d[3].toLong() and 0xFF)
    return (n % 1_000_000).toString().padStart(6, '0')
}

/** HKDF-SHA256(IKM = ECDH secret, salt = T, info = "lanrd-v2-pair-secret", L = 16) */
fun pairKey(shared: ByteArray, transcript: ByteArray): ByteArray =
    hkdfSha256(shared, transcript, label(PAIR_KEY_LABEL), SESSION_KEY_SIZE)

/** The device secret from [sealed] (ciphertext ‖ tag, counter 0), or null if it doesn't authenticate. */
fun openPairSecret(key: ByteArray, aad: ByteArray, sealed: ByteArray): ByteArray? {
    if (sealed.size != PAIR_SEALED_SECRET_SIZE) return null
    return AeadChannel(key, PAIR_CHANNEL_ID).open(0, aad, sealed)
}

/** The inverse of [openPairSecret]: only the host seals it; here for the tests' stand-in host. */
fun sealPairSecret(key: ByteArray, aad: ByteArray, secret: ByteArray): ByteArray =
    checkNotNull(AeadChannel(key, PAIR_CHANNEL_ID).seal(0, aad, secret))
