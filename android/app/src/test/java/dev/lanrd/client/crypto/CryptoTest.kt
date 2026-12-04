package dev.lanrd.client.crypto

import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.encodeControl
import dev.lanrd.client.vectors.hex
import dev.lanrd.client.vectors.toHex
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFailsWith
import kotlin.test.assertFalse
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

class CryptoTest {
    @Test
    fun sha256KnownAnswer() {
        val d = sha256("abc".encodeToByteArray())
        assertEquals("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", d.toHex())
        // Concatenation of parts equals hashing the whole.
        assertContentEquals(d, sha256("a".encodeToByteArray(), ByteArray(0), "bc".encodeToByteArray()))
    }

    @Test
    fun hmacSha256Rfc4231Case1() {
        val mac = hmacSha256(ByteArray(20) { 0x0b }, "Hi ".encodeToByteArray(), "There".encodeToByteArray())
        assertEquals("b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", mac.toHex())
    }

    @Test
    fun hkdfRfc5869Cases() {
        // Case 1 (also in hkdf.json).
        assertEquals(
            "3cb25f25faacd57a90434f64d0362f2a2d2d0a90cf1a5a4c5db02d56ecc4c5bf34007208d5b887185865",
            hkdfSha256(
                ByteArray(22) { 0x0b }, hex("000102030405060708090a0b0c"), hex("f0f1f2f3f4f5f6f7f8f9"), 42,
            ).toHex(),
        )
        // Case 3: empty salt and info.
        assertEquals(
            "8da4e775a563c18f715f802a063c5a31b8a11f5c5ee1879ec3454e5f3c738d2d9d201395faa4b61a96c8",
            hkdfSha256(ByteArray(22) { 0x0b }, ByteArray(0), ByteArray(0), 42).toHex(),
        )
        // Multi-block output is a prefix-consistent stream.
        val long = hkdfSha256(ByteArray(22) { 0x0b }, ByteArray(0), ByteArray(0), 100)
        assertContentEquals(long.copyOf(42), hkdfSha256(ByteArray(22) { 0x0b }, ByteArray(0), ByteArray(0), 42))
        assertFailsWith<IllegalArgumentException> { hkdfSha256(ByteArray(1), ByteArray(0), ByteArray(0), 0) }
        assertFailsWith<IllegalArgumentException> { hkdfSha256(ByteArray(1), ByteArray(0), ByteArray(0), 8161) }
    }

    @Test
    fun randomBytesAndConstantTimeEqual() {
        val a = randomBytes(32)
        val b = randomBytes(32)
        assertFalse(a.contentEquals(b)) // 2^-256 chance of a false failure.
        assertTrue(constantTimeEqual(a, a.copyOf()))
        assertFalse(constantTimeEqual(a, b))
        assertFalse(constantTimeEqual(a.copyOf(31), a))
        assertTrue(constantTimeEqual(ByteArray(0), ByteArray(0)))
    }

    @Test
    fun nonceLayout() {
        assertEquals("030000000807060504030201", makeNonce(Channel.VIDEO.id, 0x0102030405060708L).toHex())
        assertEquals("05000000ffffffffffffffff", makeNonce(Channel.NACK.id, -1L).toHex())
    }

    // AES-128-GCM test case 4 from McGrew and Viega, "The Galois/Counter Mode of Operation (GCM)".
    // Its IV cafebabe facedbad decaf888 is expressed as channel_id 0xbebafeca and a counter.
    @Test
    fun aesGcmKnownAnswerWithAad() {
        val channelId = 0xbebafeca.toInt()
        val counter = 0x88f8cadeaddbcefaUL.toLong()
        assertEquals("cafebabefacedbaddecaf888", makeNonce(channelId, counter).toHex())

        val plaintext = hex(
            "d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72" +
                "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b39",
        )
        val aad = hex("feedfacedeadbeeffeedfacedeadbeefabaddad2")
        val expected = "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e" +
            "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091" +
            "5bc94fbc3221a5db94fae95ae7121a47"

        val aead = AeadChannel(hex("feffe9928665731c6d6a8f9467308308"), channelId)
        val sealed = assertNotNull(aead.seal(counter, aad, plaintext))
        assertEquals(expected, sealed.toHex())
        assertContentEquals(plaintext, aead.open(counter, aad, sealed))
    }

    @Test
    fun aesGcmDetectsTampering() {
        val key = randomBytes(16)
        val aead = AeadChannel(key, Channel.CTRL_C2H)
        val plaintext = byteArrayOf(0x13, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12)
        val aad = byteArrayOf(0x1D, 0, 0, 0)
        val sealed = assertNotNull(aead.seal(7, aad, plaintext))
        assertContentEquals(plaintext, aead.open(7, aad, sealed))

        for (i in sealed.indices) { // Every ciphertext and tag byte.
            val bad = sealed.copyOf().also { it[i] = (it[i].toInt() xor 1).toByte() }
            assertNull(aead.open(7, aad, bad), "byte $i")
        }
        assertNull(aead.open(7, aad.copyOf().also { it[0] = (it[0].toInt() xor 0x80).toByte() }, sealed))
        assertNull(aead.open(8, aad, sealed)) // Wrong counter means a wrong nonce.
        assertNull(AeadChannel(key, Channel.CTRL_H2C).open(7, aad, sealed)) // Same key, other channel_id.

        // Still works after the failures (the Cipher is reusable).
        assertContentEquals(plaintext, aead.open(7, aad, sealed))
    }

    @Test
    fun aesGcmOffsetsAndBounds() {
        val aead = AeadChannel(ByteArray(16) { 0x42 }, Channel.VIDEO)
        // Header-style AAD and plaintext inside larger arrays, output at an offset.
        val src = byteArrayOf(9, 9, 1, 2, 3, 4, 5, 9)
        val aad = byteArrayOf(7, 0xA, 0xB, 7)
        val out = ByteArray(3 + 5 + 16)
        assertTrue(aead.seal(0, aad, 1, 2, src, 2, 5, out, 3))
        // Same bytes as the array form (another instance: the JDK refuses to reuse a GCM IV).
        val whole = AeadChannel(ByteArray(16) { 0x42 }, Channel.VIDEO)
            .seal(0, byteArrayOf(0xA, 0xB), byteArrayOf(1, 2, 3, 4, 5))
        assertContentEquals(assertNotNull(whole), out.copyOfRange(3, out.size))
        val opened = ByteArray(6)
        assertTrue(aead.open(0, aad, 1, 2, out, 3, 21, opened, 1))
        assertContentEquals(byteArrayOf(0, 1, 2, 3, 4, 5), opened)

        assertFalse(aead.seal(2, aad, 0, 0, src, 0, 5, ByteArray(20), 0)) // Output one byte short.
        assertFalse(aead.seal(2, aad, 0, 5, src, 0, 5, ByteArray(21), 0)) // AAD past its array.
        assertFalse(aead.open(0, aad, 1, 2, out, 3, 15, opened, 0)) // Shorter than a tag.
        assertFalse(aead.open(0, aad, 1, 2, out, 3, 21, ByteArray(4), 0)) // Output too small.
        assertNull(aead.open(0, aad, ByteArray(15)))
        assertFailsWith<IllegalArgumentException> { AeadChannel(ByteArray(32), Channel.VIDEO) }
    }

    @Test
    fun emptyPlaintextAndAad() {
        val aead = AeadChannel(ByteArray(16), Channel.INPUT)
        val sealed = assertNotNull(aead.seal(0, ByteArray(0), ByteArray(0)))
        assertEquals(16, sealed.size)
        assertContentEquals(ByteArray(0), aead.open(0, ByteArray(0), sealed))
    }

    @Test
    fun helloAckCoreLayout() {
        val nh = ByteArray(16) { (0xA0 + it).toByte() }
        assertEquals("020100a0a1a2a3a4a5a6a7a8a9aaabacadaeaf", helloAckCore(1, nh).toHex())
        assertFailsWith<IllegalArgumentException> { helloAckCore(1, ByteArray(15)) }
    }

    private fun sampleHello(deviceName: String = "Example Phone 01", videoPort: Int = 9000) =
        Hello(1, ByteArray(16) { (0xC0 + it).toByte() }, videoPort, 3120, 1440, deviceName)

    private val secret = ByteArray(32) { it.toByte() }

    private fun transcriptFor(hello: Hello): ByteArray = transcriptHash(
        assertNotNull(encodeControl(hello)),
        helloAckCore(1, ByteArray(16) { (0xA0 + it).toByte() }),
    )

    @Test
    fun proofsAndKeysAreDistinctAndDeterministic() {
        val t = transcriptFor(sampleHello())
        val keys = deriveSessionKeys(secret, t)
        val all = Channel.entries.map { keys.forChannel(it).toHex() } +
            hostProof(secret, t).toHex() + clientProof(secret, t).toHex()
        assertEquals(all.size, all.toSet().size)
        assertEquals(keys.video.toHex(), deriveSessionKeys(secret, t).video.toHex())
        assertEquals("SessionKeys", keys.toString())
        keys.wipe()
        assertContentEquals(ByteArray(16), keys.nack)
    }

    @Test
    fun changingAnyHelloFieldChangesTheTranscriptProofsAndKeys() {
        val base = transcriptFor(sampleHello())
        for (variant in listOf(sampleHello(deviceName = "Example Phone 02"), sampleHello(videoPort = 9001))) {
            val t = transcriptFor(variant)
            assertFalse(t.contentEquals(base))
            assertFalse(hostProof(secret, t).contentEquals(hostProof(secret, base)))
            assertFalse(deriveSessionKeys(secret, t).ctrlC2H.contentEquals(deriveSessionKeys(secret, base).ctrlC2H))
        }
        assertFailsWith<IllegalArgumentException> { hostProof(ByteArray(31), base) }
        assertFailsWith<IllegalArgumentException> { deriveSessionKeys(secret, ByteArray(31)) }
    }
}
