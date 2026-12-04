package dev.lanrd.client.pairing

import android.content.SharedPreferences
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import java.security.KeyStore
import java.util.Base64
import javax.crypto.Cipher
import javax.crypto.KeyGenerator
import javax.crypto.SecretKey
import javax.crypto.spec.GCMParameterSpec

/** Encrypts the device secret at rest. On a device: an AndroidKeyStore key; in JVM tests, a plain AES key. */
interface SecretCipher {
    /** (iv, ciphertext ‖ tag) */
    fun encrypt(plain: ByteArray): Pair<ByteArray, ByteArray>
    fun decrypt(iv: ByteArray, ciphertext: ByteArray): ByteArray
}

/** The few SharedPreferences operations the store needs, so tests can use a map. */
interface KeyValueStore {
    fun get(key: String): String?
    fun putAll(values: Map<String, String>)
    fun clear()
}

class SharedPreferencesStore(private val prefs: SharedPreferences) : KeyValueStore {
    override fun get(key: String): String? = prefs.getString(key, null)
    override fun putAll(values: Map<String, String>) {
        prefs.edit().apply { values.forEach { (k, v) -> putString(k, v) } }.commit()
    }
    override fun clear() {
        prefs.edit().clear().commit()
    }
}

/** AES-256-GCM in AndroidKeyStore, alias lanrd_master, no user authentication (PLAN.md 6.2.3). */
class KeystoreSecretCipher : SecretCipher {
    private fun key(): SecretKey {
        val ks = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }
        (ks.getKey(ALIAS, null) as? SecretKey)?.let { return it }
        val gen = KeyGenerator.getInstance(KeyProperties.KEY_ALGORITHM_AES, "AndroidKeyStore")
        gen.init(
            KeyGenParameterSpec.Builder(ALIAS, KeyProperties.PURPOSE_ENCRYPT or KeyProperties.PURPOSE_DECRYPT)
                .setBlockModes(KeyProperties.BLOCK_MODE_GCM)
                .setEncryptionPaddings(KeyProperties.ENCRYPTION_PADDING_NONE)
                .setKeySize(256)
                .setUserAuthenticationRequired(false)
                .build(),
        )
        return gen.generateKey()
    }

    override fun encrypt(plain: ByteArray): Pair<ByteArray, ByteArray> {
        val c = Cipher.getInstance(TRANSFORMATION)
        c.init(Cipher.ENCRYPT_MODE, key()) // The keystore picks the IV.
        return c.iv to c.doFinal(plain)
    }

    override fun decrypt(iv: ByteArray, ciphertext: ByteArray): ByteArray {
        val c = Cipher.getInstance(TRANSFORMATION)
        c.init(Cipher.DECRYPT_MODE, key(), GCMParameterSpec(128, iv))
        return c.doFinal(ciphertext)
    }

    companion object {
        const val ALIAS = "lanrd_master"
        private const val TRANSFORMATION = "AES/GCM/NoPadding"
    }
}

/**
 * The paired host: this phone's secret encrypted with [SecretCipher], plus the IV, host id, device
 * id, IP and port, as base64 strings (PLAN.md 6.2.3, D-068). Never logs the secret.
 */
class SecretStore(private val store: KeyValueStore, private val cipher: SecretCipher) {
    fun save(info: PairingInfo) {
        val (iv, ct) = cipher.encrypt(info.secret)
        store.clear()
        store.putAll(
            mapOf(
                K_HOST to info.host,
                K_PORT to info.port.toString(),
                K_ID to b64(info.hostId),
                K_DEVICE to b64(info.deviceId),
                K_IV to b64(iv),
                K_SECRET to b64(ct),
            ),
        )
    }

    /** Null if nothing is paired, or the stored pairing can't be read (it is then cleared). */
    fun load(): PairingInfo? {
        val host = store.get(K_HOST) ?: return null
        return try {
            val port = store.get(K_PORT)!!.toInt()
            val id = unb64(store.get(K_ID)!!)
            val deviceId = unb64(store.get(K_DEVICE)!!)
            val secret = cipher.decrypt(unb64(store.get(K_IV)!!), unb64(store.get(K_SECRET)!!))
            require(PairingUri.isIpv4(host) && port in 1..65535 && id.size == 8 && deviceId.size == 8 && secret.size == 32)
            PairingInfo(host, port, id, deviceId, secret)
        } catch (e: Exception) {
            // A keystore key lost (e.g. after a device restore), data from an older version (before
            // per-phone secrets) or corrupt data: pair again.
            store.clear()
            null
        }
    }

    fun forget() = store.clear()

    private fun b64(b: ByteArray) = Base64.getEncoder().encodeToString(b)
    private fun unb64(s: String) = Base64.getDecoder().decode(s)

    private companion object {
        const val K_HOST = "host"
        const val K_PORT = "port"
        const val K_ID = "host_id"
        const val K_DEVICE = "device_id"
        const val K_IV = "secret_iv"
        const val K_SECRET = "secret_ct"
    }
}
