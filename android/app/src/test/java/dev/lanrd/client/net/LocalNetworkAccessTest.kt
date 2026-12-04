package dev.lanrd.client.net

import java.io.IOException
import java.net.ConnectException
import java.net.SocketException
import java.net.SocketTimeoutException
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

class LocalNetworkAccessTest {
    @Test
    fun onlyApi37AndLaterNeedTheRequest() {
        assertFalse(LocalNetworkAccess.needsRequest(36, granted = false))
        assertTrue(LocalNetworkAccess.needsRequest(37, granted = false))
        assertFalse(LocalNetworkAccess.needsRequest(37, granted = true))
        assertTrue(LocalNetworkAccess.needsRequest(40, granted = false))
    }

    @Test
    fun timeoutsAndEpermMapToTheLocalNetworkMessageWhenNotGranted() {
        val timeout = SocketTimeoutException("connect timed out")
        val eperm = SocketException("sendto failed: EPERM (Operation not permitted)")
        val wrapped = IOException("send", SocketException("Operation not permitted"))
        for (e in listOf(timeout, eperm, wrapped)) {
            assertEquals(LocalNetworkAccess.MESSAGE_OFF, LocalNetworkAccess.describe(e, 37, granted = false))
        }
        // Granted, or an older Android: the same failures mean something else.
        assertEquals(
            "The host didn't answer. Is lanrd-host running?",
            LocalNetworkAccess.describe(timeout, 37, granted = true),
        )
        assertEquals(
            "The host didn't answer. Is lanrd-host running?",
            LocalNetworkAccess.describe(timeout, 34, granted = false),
        )
    }

    @Test
    fun otherFailuresKeepTheirOwnMessage() {
        assertEquals(
            "The host refused the connection. Is lanrd-host running?",
            LocalNetworkAccess.describe(ConnectException("refused"), 37, granted = false),
        )
        assertEquals("Connection failed: boom", LocalNetworkAccess.describe(IOException("boom"), 37, granted = true))
        assertFalse(LocalNetworkAccess.looksLikeNoLocalAccess(ConnectException("ECONNREFUSED")))
    }
}
