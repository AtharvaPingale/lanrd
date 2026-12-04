package dev.lanrd.client.net

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertNull
import kotlin.test.assertTrue

/** D-066: which announcements and addresses the phone uses. */
class HostDiscoveryTest {
    private fun txt(id: String?) = mapOf<String, ByteArray?>("id" to id?.toByteArray(), "v" to "1".toByteArray())

    @Test
    fun onlyTheExactHostIdMatches() {
        assertTrue(HostDiscovery.announcesHost(txt("1405eedb258aa968"), "1405eedb258aa968"))
        assertFalse(HostDiscovery.announcesHost(txt("1405eedb258aa969"), "1405eedb258aa968"))
        assertFalse(HostDiscovery.announcesHost(txt("1405EEDB258AA968"), "1405eedb258aa968"))
        assertFalse(HostDiscovery.announcesHost(txt(null), "1405eedb258aa968"))
        assertFalse(HostDiscovery.announcesHost(emptyMap(), "1405eedb258aa968"))
    }

    @Test
    fun theHostsAddressOnThePhonesSubnetWins() {
        val addresses = listOf("10.5.0.2", "192.168.1.86", "172.20.0.4")
        assertEquals("192.168.1.86", HostDiscovery.chooseAddress(addresses, "192.168.1.60"))
    }

    @Test
    fun otherwiseTheSameSixteenThenAnyPrivateThenLinkLocal() {
        assertEquals("192.168.7.9", HostDiscovery.chooseAddress(listOf("10.0.0.5", "192.168.7.9"), "192.168.1.60"))
        assertEquals("10.0.0.5", HostDiscovery.chooseAddress(listOf("169.254.3.4", "10.0.0.5"), "192.168.1.60"))
        assertEquals("169.254.3.4", HostDiscovery.chooseAddress(listOf("169.254.3.4"), "192.168.1.60"))
    }

    @Test
    fun publicLoopbackAndIpv6AddressesAreNeverChosen() {
        assertNull(HostDiscovery.chooseAddress(listOf("8.8.8.8", "127.0.0.1", "0.0.0.0", "fe80::1", "not an ip"), "192.168.1.60"))
        assertNull(HostDiscovery.chooseAddress(emptyList(), "192.168.1.60"))
    }

    @Test
    fun withoutThePhonesAddressAnyPrivateOneIsFine() {
        assertEquals("192.168.1.86", HostDiscovery.chooseAddress(listOf("8.8.8.8", "192.168.1.86"), null))
        assertEquals("192.168.1.86", HostDiscovery.chooseAddress(listOf("192.168.1.86"), "garbage"))
    }
}
