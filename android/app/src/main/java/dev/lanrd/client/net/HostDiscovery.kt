package dev.lanrd.client.net

import dev.lanrd.client.pairing.PairingUri

/** Where a host was found on the network. */
data class HostAddress(val host: String, val port: Int)

/** Finds the paired host on the local network (D-066). */
interface HostLocator {
    /** The host announcing [hostIdHex], or null if none answers within [timeoutMs]. */
    suspend fun locate(hostIdHex: String, timeoutMs: Long): HostAddress?
}

/**
 * The rules for using the host's mDNS announcement (protocol/PROTOCOL.md section 9). Pure; the
 * Android side is [NsdHostLocator]. Nothing from an announcement is trusted: the handshake still
 * proves the host knows the pairing secret.
 */
object HostDiscovery {
    const val SERVICE_TYPE = "_lanrd._tcp"
    const val INSTANCE_PREFIX = "lanrd-"

    /** True if the announcement's TXT `id` is exactly the paired host's id. */
    fun announcesHost(attributes: Map<String, ByteArray?>, hostIdHex: String): Boolean =
        attributes["id"]?.toString(Charsets.US_ASCII) == hostIdHex

    /**
     * The address to connect to out of an announcement's addresses: IPv4 only, the phone's own
     * subnet first, then its /16, then any private address, then link-local. Null if none fits
     * (a PC with a VPN adapter announces its VPN address too).
     */
    fun chooseAddress(candidates: List<String>, phoneIpv4: String?): String? {
        val phone = phoneIpv4?.takeIf(PairingUri::isIpv4)?.split('.')?.map { it.toInt() }
        return candidates
            .filter(PairingUri::isIpv4)
            .mapNotNull { address ->
                val octets = address.split('.').map { it.toInt() }
                rank(octets, phone)?.let { it to address }
            }
            .minByOrNull { it.first }
            ?.second
    }

    private fun rank(a: List<Int>, phone: List<Int>?): Int? = when {
        a[0] == 0 || a[0] == 127 -> null
        phone != null && a.take(3) == phone.take(3) -> 0
        phone != null && a.take(2) == phone.take(2) -> 1
        a[0] == 10 || (a[0] == 172 && a[1] in 16..31) || (a[0] == 192 && a[1] == 168) -> 2
        a[0] == 169 && a[1] == 254 -> 3
        else -> null
    }
}
