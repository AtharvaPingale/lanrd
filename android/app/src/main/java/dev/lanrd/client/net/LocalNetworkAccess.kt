package dev.lanrd.client.net

import java.io.IOException
import java.net.ConnectException
import java.net.NoRouteToHostException
import java.net.PortUnreachableException
import java.net.SocketTimeoutException

/**
 * Local network access (PLAN.md 6.2.2). Apps targeting API 37 can't reach the LAN until
 * ACCESS_LOCAL_NETWORK (NEARBY_DEVICES group) is granted; below API 37 access is implicit.
 * Without it, TCP connects time out and UDP fails with EPERM. Pure, so it is JVM-tested.
 */
object LocalNetworkAccess {
    const val PERMISSION = "android.permission.ACCESS_LOCAL_NETWORK"

    /** The first API level that enforces the permission. */
    const val ENFORCED_FROM_SDK = 37

    const val MESSAGE_OFF = "Local network access is off for lanrd"

    /** True if the app must ask for the permission before connecting. */
    fun needsRequest(sdkInt: Int, granted: Boolean): Boolean = sdkInt >= ENFORCED_FROM_SDK && !granted

    /**
     * A message for a failed connection: the local network one if the failure looks like the
     * missing permission (a TCP timeout or EPERM) while it isn't granted, otherwise a generic one.
     */
    fun describe(error: Throwable, sdkInt: Int, granted: Boolean): String {
        if (needsRequest(sdkInt, granted) && looksLikeNoLocalAccess(error)) {
            return MESSAGE_OFF
        }
        return when (error) {
            is SocketTimeoutException -> "The host didn't answer. Is lanrd-host running?"
            is ConnectException -> "The host refused the connection. Is lanrd-host running?"
            is NoRouteToHostException -> "The host can't be reached on this network"
            is PortUnreachableException -> "The host isn't listening for video"
            else -> "Connection failed: ${error.message ?: error.javaClass.simpleName}"
        }
    }

    /** TCP connect timeouts and EPERM ("Operation not permitted") from a socket call. */
    fun looksLikeNoLocalAccess(error: Throwable): Boolean {
        var e: Throwable? = error
        while (e != null) {
            if (e is SocketTimeoutException) return true
            val m = e.message ?: ""
            if (e is IOException && (m.contains("EPERM") || m.contains("Operation not permitted"))) {
                return true
            }
            e = e.cause
        }
        return false
    }
}
