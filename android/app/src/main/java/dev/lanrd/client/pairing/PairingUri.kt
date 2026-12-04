package dev.lanrd.client.pairing

import java.util.Base64

/**
 * What the QR code offers (protocol/PROTOCOL.md section 7, D-068):
 *   lanrd://pair?h=<host IPv4>&p=<port>&id=<16 hex chars>&t=<base64url, no padding, 32-byte token>
 * The token is good for one pairing and a few minutes; it is not the phone's secret. Parsed with
 * exactly the rules of the C++ parser (common/src/pairing_uri.cpp), checked against
 * protocol/test-vectors/pairing_uri.json. Pure; JVM-tested.
 */
class PairingOffer(
    /** Dotted-quad IPv4, as in the URI. */
    val host: String,
    val port: Int,
    val hostId: ByteArray,
    val token: ByteArray,
) {
    val hostIdHex: String get() = hostId.joinToString("") { "%02x".format(it.toInt() and 0xFF) }

    override fun equals(other: Any?): Boolean =
        other is PairingOffer && host == other.host && port == other.port &&
            hostId.contentEquals(other.hostId) && token.contentEquals(other.token)

    override fun hashCode(): Int = host.hashCode() * 31 + port

    /** Never prints the token (PLAN.md 7.7). */
    override fun toString(): String = "PairingOffer(host=$host, port=$port, id=$hostIdHex)"
}

/**
 * The paired host, as the phone keeps it after pairing was approved: where the host is, its id,
 * and this phone's own device id and secret (which only this phone and the host know).
 */
class PairingInfo(
    /** Dotted-quad IPv4. */
    val host: String,
    val port: Int,
    val hostId: ByteArray,
    val deviceId: ByteArray,
    val secret: ByteArray,
) {
    val hostIdHex: String get() = hostId.joinToString("") { "%02x".format(it.toInt() and 0xFF) }

    /** The same pairing at another address (the host was found elsewhere on the network). */
    fun withAddress(host: String, port: Int) = PairingInfo(host, port, hostId, deviceId, secret)

    override fun equals(other: Any?): Boolean =
        other is PairingInfo && host == other.host && port == other.port &&
            hostId.contentEquals(other.hostId) && deviceId.contentEquals(other.deviceId) &&
            secret.contentEquals(other.secret)

    override fun hashCode(): Int = host.hashCode() * 31 + port

    /** Never prints the secret (PLAN.md 7.7). */
    override fun toString(): String = "PairingInfo(host=$host, port=$port, id=$hostIdHex)"
}

object PairingUri {
    private const val PREFIX = "lanrd://pair?"
    private const val HOST_ID_SIZE = 8
    private const val TOKEN_SIZE = 32

    /** Null for anything that isn't exactly a valid pairing URI. */
    fun parse(uri: String): PairingOffer? {
        if (!uri.startsWith(PREFIX)) return null
        val params = HashMap<String, String>()
        for (param in uri.substring(PREFIX.length).split('&')) {
            val eq = param.indexOf('=')
            if (eq < 0) return null
            val key = param.substring(0, eq)
            if (key !in setOf("h", "p", "id", "t") || key in params) return null
            params[key] = param.substring(eq + 1)
        }
        val host = params["h"]?.takeIf(::isIpv4) ?: return null
        val port = params["p"]?.let(::decimal)?.takeIf { it in 1..65535 } ?: return null
        val hostId = params["id"]?.let(::lowerHex)?.takeIf { it.size == HOST_ID_SIZE } ?: return null
        val token = params["t"]?.let(::base64Url)?.takeIf { it.size == TOKEN_SIZE } ?: return null
        return PairingOffer(host, port, hostId, token)
    }

    /** Four decimal parts 0-255 without leading zeros ("0" itself is fine). */
    fun isIpv4(s: String): Boolean {
        val parts = s.split('.')
        return parts.size == 4 && parts.all { p -> decimal(p)?.let { it <= 255 && p.length <= 3 } == true }
    }

    /** Digits only, no leading zero except "0", at most 5 digits. */
    private fun decimal(s: String): Int? {
        if (s.isEmpty() || s.length > 5 || s.any { it !in '0'..'9' } || (s.length > 1 && s[0] == '0')) return null
        return s.toInt()
    }

    private fun lowerHex(s: String): ByteArray? {
        if (s.length % 2 != 0 || s.any { it !in '0'..'9' && it !in 'a'..'f' }) return null
        return ByteArray(s.length / 2) { i -> s.substring(2 * i, 2 * i + 2).toInt(16).toByte() }
    }

    /** Unpadded base64url in its one canonical form (unused low bits zero). */
    private fun base64Url(s: String): ByteArray? {
        if (s.any { it !in 'A'..'Z' && it !in 'a'..'z' && it !in '0'..'9' && it != '-' && it != '_' }) return null
        val bytes = try {
            Base64.getUrlDecoder().decode(s)
        } catch (e: IllegalArgumentException) {
            return null
        }
        // Reject non-zero unused bits: only the canonical encoding round-trips.
        return bytes.takeIf { Base64.getUrlEncoder().withoutPadding().encodeToString(it) == s }
    }
}
