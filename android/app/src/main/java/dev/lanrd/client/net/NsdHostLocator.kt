package dev.lanrd.client.net

import android.content.Context
import android.net.nsd.NsdManager
import android.net.nsd.NsdServiceInfo
import android.os.Build
import android.util.Log
import kotlinx.coroutines.suspendCancellableCoroutine
import kotlinx.coroutines.withTimeoutOrNull
import kotlin.coroutines.resume

private const val TAG = "lanrd.discovery"

/**
 * Looks for the host's `_lanrd._tcp` announcement with the system's NsdManager (D-066). Services
 * are resolved one at a time (NsdManager allows one resolve at once) and each is checked against
 * the paired host id, so another lanrd host on the same network is ignored.
 */
@Suppress("DEPRECATION") // resolveService is the only resolver before API 34 and still works.
class NsdHostLocator(
    context: Context,
    private val phoneIpv4: () -> String?,
) : HostLocator {
    private val nsd = context.applicationContext.getSystemService(Context.NSD_SERVICE) as NsdManager

    override suspend fun locate(hostIdHex: String, timeoutMs: Long): HostAddress? =
        withTimeoutOrNull(timeoutMs) {
            suspendCancellableCoroutine { cont ->
                val lock = Any()
                val pending = ArrayDeque<NsdServiceInfo>()
                var resolving = false
                var finished = false
                var listener: NsdManager.DiscoveryListener? = null

                fun stopDiscovery() {
                    val l = listener ?: return
                    listener = null
                    try {
                        nsd.stopServiceDiscovery(l)
                    } catch (e: IllegalArgumentException) {
                        // Discovery had not started, or already stopped.
                    }
                }

                fun finish(result: HostAddress?) {
                    synchronized(lock) {
                        if (finished) return
                        finished = true
                    }
                    stopDiscovery()
                    if (cont.isActive) cont.resume(result)
                }

                fun resolveNext() {
                    val next = synchronized(lock) {
                        if (finished || resolving) return
                        pending.removeFirstOrNull()?.also { resolving = true } ?: return
                    }
                    nsd.resolveService(
                        next,
                        object : NsdManager.ResolveListener {
                            override fun onResolveFailed(info: NsdServiceInfo, errorCode: Int) {
                                Log.d(TAG, "resolve ${info.serviceName} failed ($errorCode)")
                                synchronized(lock) { resolving = false }
                                resolveNext()
                            }

                            override fun onServiceResolved(info: NsdServiceInfo) {
                                val address = addressOf(info, hostIdHex)
                                synchronized(lock) { resolving = false }
                                if (address != null) finish(address) else resolveNext()
                            }
                        },
                    )
                }

                val discovery = object : NsdManager.DiscoveryListener {
                    override fun onDiscoveryStarted(serviceType: String) = Unit
                    override fun onDiscoveryStopped(serviceType: String) = Unit
                    override fun onServiceLost(info: NsdServiceInfo) = Unit

                    override fun onStartDiscoveryFailed(serviceType: String, errorCode: Int) {
                        Log.w(TAG, "discovery failed to start ($errorCode)")
                        finish(null)
                    }

                    override fun onStopDiscoveryFailed(serviceType: String, errorCode: Int) = Unit

                    override fun onServiceFound(info: NsdServiceInfo) {
                        if (!info.serviceName.startsWith(HostDiscovery.INSTANCE_PREFIX)) return
                        synchronized(lock) { pending.addLast(info) }
                        resolveNext()
                    }
                }
                listener = discovery
                cont.invokeOnCancellation { finish(null) }
                try {
                    nsd.discoverServices(HostDiscovery.SERVICE_TYPE, NsdManager.PROTOCOL_DNS_SD, discovery)
                } catch (e: RuntimeException) {
                    Log.w(TAG, "discovery not available: ${e.message}")
                    finish(null)
                }
            }
        }

    private fun addressOf(info: NsdServiceInfo, hostIdHex: String): HostAddress? {
        if (!HostDiscovery.announcesHost(info.attributes, hostIdHex)) return null
        val candidates = if (Build.VERSION.SDK_INT >= 34) {
            info.hostAddresses.mapNotNull { it.hostAddress }
        } else {
            listOfNotNull(info.host?.hostAddress)
        }
        val host = HostDiscovery.chooseAddress(candidates, phoneIpv4()) ?: return null
        Log.i(TAG, "found the host at $host:${info.port}")
        return HostAddress(host, info.port)
    }
}
