package dev.lanrd.client.pairing

import java.security.SecureRandom
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

/** A real AES-GCM cipher with an in-memory key: what the keystore does on a device. */
private class TestCipher : SecretCipher {
    private val key: SecretKey = KeyGenerator.getInstance("AES").apply { init(256) }.generateKey()

    override fun encrypt(plain: ByteArray): Pair<ByteArray, ByteArray> {
        val iv = ByteArray(12).also { SecureRandom().nextBytes(it) }
        val c = Cipher.getInstance("AES/GCM/NoPadding")
        c.init(Cipher.ENCRYPT_MODE, key, GCMParameterSpec(128, iv))
        return iv to c.doFinal(plain)
    }

    override fun decrypt(iv: ByteArray, ciphertext: ByteArray): ByteArray {
        val c = Cipher.getInstance("AES/GCM/NoPadding")
        c.init(Cipher.DECRYPT_MODE, key, GCMParameterSpec(128, iv))
        return c.doFinal(ciphertext)
    }
}

private class MapStore : KeyValueStore {
    val map = HashMap<String, String>()
    override fun get(key: String) = map[key]
    override fun putAll(values: Map<String, String>) = map.putAll(values)
    override fun clear() = map.clear()
}

class SecretStoreTest {
    private val info = PairingInfo(
        "192.168.1.5", 9002, ByteArray(8) { it.toByte() }, ByteArray(8) { (it + 40).toByte() },
        ByteArray(32) { (it * 3).toByte() },
    )

    @Test
    fun savesAndLoadsWithoutStoringTheSecretInTheClear() {
        val prefs = MapStore()
        val store = SecretStore(prefs, TestCipher())
        assertNull(store.load())
        store.save(info)
        assertEquals(info, store.load())
        val secretB64 = java.util.Base64.getEncoder().encodeToString(info.secret)
        assertFalse(prefs.map.values.any { it.contains(secretB64) })
        assertEquals(setOf("host", "port", "host_id", "device_id", "secret_iv", "secret_ct"), prefs.map.keys)
    }

    @Test
    fun forgetAndUnreadableDataLeaveNothingPaired() {
        val prefs = MapStore()
        val store = SecretStore(prefs, TestCipher())
        store.save(info)
        store.forget()
        assertNull(store.load())

        store.save(info)
        prefs.map["secret_ct"] = "AAAA" // Corrupt: fails authentication.
        assertNull(store.load())
        assertTrue(prefs.map.isEmpty()) // Cleared, so the app shows "Not paired".

        store.save(info)
        assertNull(SecretStore(prefs, TestCipher()).load()) // A different key (keystore reset).
    }
}
