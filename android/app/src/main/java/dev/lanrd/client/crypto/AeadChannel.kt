package dev.lanrd.client.crypto

import dev.lanrd.client.protocol.AEAD_NONCE_SIZE
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.SESSION_KEY_SIZE
import dev.lanrd.client.protocol.inBounds
import java.security.GeneralSecurityException
import javax.crypto.Cipher
import javax.crypto.spec.GCMParameterSpec
import javax.crypto.spec.SecretKeySpec

/**
 * AES-128-GCM with a 16-byte tag for one key and channel (PLAN.md 5.2, 6.2.4). The caller supplies
 * the counter: the implicit control counter, or the `seq` field of a UDP packet.
 *
 * Not thread-safe: each channel's counter and Cipher belong to one thread (PLAN.md 7.4), so create
 * one instance per channel per thread. seal() and open() write into caller-provided arrays; the
 * only per-call allocation is the GCMParameterSpec that javax.crypto requires (PLAN.md 8).
 * Input and output ranges must not overlap.
 */
class AeadChannel(key: ByteArray, val channelId: Int) {
    constructor(key: ByteArray, channel: Channel) : this(key, channel.id)

    private val keySpec: SecretKeySpec
    private val cipher: Cipher = Cipher.getInstance("AES/GCM/NoPadding")
    private val nonce = ByteArray(AEAD_NONCE_SIZE)

    init {
        require(key.size == SESSION_KEY_SIZE) { "AES-128 key must be $SESSION_KEY_SIZE bytes" }
        keySpec = SecretKeySpec(key, "AES") // Copies the key.
    }

    /**
     * Seals plaintext[ptOff, ptOff + ptLen) and writes ciphertext ‖ tag (ptLen + 16 bytes) at
     * out[outOff]. Returns false on a bad range or a provider error, including an attempt to
     * reuse the last (key, counter) for encryption.
     */
    fun seal(
        counter: Long,
        aad: ByteArray, aadOff: Int, aadLen: Int,
        plaintext: ByteArray, ptOff: Int, ptLen: Int,
        out: ByteArray, outOff: Int,
    ): Boolean {
        if (!inBounds(aad, aadOff, aadLen) || !inBounds(plaintext, ptOff, ptLen) ||
            ptLen > Int.MAX_VALUE - GCM_TAG || !inBounds(out, outOff, ptLen + GCM_TAG)
        ) {
            return false
        }
        return try {
            init(Cipher.ENCRYPT_MODE, counter, aad, aadOff, aadLen)
            cipher.doFinal(plaintext, ptOff, ptLen, out, outOff) == ptLen + GCM_TAG
        } catch (e: GeneralSecurityException) {
            false
        }
    }

    /**
     * Opens sealed[sealedOff, sealedOff + sealedLen) (ciphertext ‖ tag) and writes the plaintext
     * (sealedLen - 16 bytes) at out[outOff]. Returns false if authentication fails or a range is
     * bad; the output range is then unspecified and must not be used.
     */
    fun open(
        counter: Long,
        aad: ByteArray, aadOff: Int, aadLen: Int,
        sealed: ByteArray, sealedOff: Int, sealedLen: Int,
        out: ByteArray, outOff: Int,
    ): Boolean {
        if (!inBounds(aad, aadOff, aadLen) || !inBounds(sealed, sealedOff, sealedLen) ||
            sealedLen < GCM_TAG || !inBounds(out, outOff, sealedLen - GCM_TAG)
        ) {
            return false
        }
        return try {
            init(Cipher.DECRYPT_MODE, counter, aad, aadOff, aadLen)
            cipher.doFinal(sealed, sealedOff, sealedLen, out, outOff) == sealedLen - GCM_TAG
        } catch (e: GeneralSecurityException) {
            false // AEADBadTagException is a GeneralSecurityException.
        }
    }

    /** Allocating convenience form for the control channel and tests: ciphertext ‖ tag, or null. */
    fun seal(counter: Long, aad: ByteArray, plaintext: ByteArray): ByteArray? {
        val out = ByteArray(plaintext.size + GCM_TAG)
        return if (seal(counter, aad, 0, aad.size, plaintext, 0, plaintext.size, out, 0)) out else null
    }

    /** Allocating convenience form: the plaintext, or null if authentication fails. */
    fun open(counter: Long, aad: ByteArray, sealed: ByteArray): ByteArray? {
        if (sealed.size < GCM_TAG) return null
        val out = ByteArray(sealed.size - GCM_TAG)
        return if (open(counter, aad, 0, aad.size, sealed, 0, sealed.size, out, 0)) out else null
    }

    private fun init(mode: Int, counter: Long, aad: ByteArray, aadOff: Int, aadLen: Int) {
        writeNonce(channelId, counter, nonce)
        cipher.init(mode, keySpec, GCMParameterSpec(GCM_TAG * 8, nonce))
        if (aadLen > 0) cipher.updateAAD(aad, aadOff, aadLen)
    }
}
