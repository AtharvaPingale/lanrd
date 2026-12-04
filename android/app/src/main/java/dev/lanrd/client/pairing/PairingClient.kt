package dev.lanrd.client.pairing

import dev.lanrd.client.net.ControlFraming
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.ControlMessage
import dev.lanrd.client.protocol.PAIR_APPROVAL_TIMEOUT_MS
import dev.lanrd.client.protocol.PAIR_STEP_TIMEOUT_MS
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.io.IOException
import java.net.InetSocketAddress
import java.net.Socket

sealed interface PairingResult {
    /** Approved at the PC: [info] is what to keep. */
    class Paired(val info: PairingInfo) : PairingResult

    /** The user at the PC said no, or did not answer in time. */
    data object Denied : PairingResult

    /** Whatever answered is not the PC in the QR code (or the code is old or someone else's). */
    data object HostNotRecognized : PairingResult

    data object VersionMismatch : PairingResult

    data object Cancelled : PairingResult

    class Failed(val message: String) : PairingResult
}

/**
 * Runs the pairing exchange with the host in [offer] over a TCP connection. [run] blocks (call it
 * off the main thread); [cancel] may be called from any thread.
 */
class PairingClient(
    private val offer: PairingOffer,
    private val deviceName: String,
    private val connectTimeoutMs: Int = 5000,
) {
    @Volatile private var socket: Socket? = null

    @Volatile private var cancelled = false

    fun cancel() {
        cancelled = true
        try {
            socket?.close()
        } catch (e: IOException) {
            // Closing is the point.
        }
    }

    /** [onCode] is called with the six-digit code once it is known, before the host decides. */
    fun run(onCode: (String) -> Unit): PairingResult {
        val exchange = PairingExchange(offer.token, deviceName)
        val s = Socket()
        socket = s
        try {
            s.tcpNoDelay = true
            s.connect(InetSocketAddress(offer.host, offer.port), connectTimeoutMs)
            if (cancelled) return PairingResult.Cancelled
            val input = DataInputStream(s.getInputStream().buffered())
            val output = BufferedOutputStream(s.getOutputStream())

            s.soTimeout = PAIR_STEP_TIMEOUT_MS.toInt()
            ControlFraming.writePlain(output, requireNotNull(encodeControl(exchange.request)))
            val first = readMessage(input) ?: return PairingResult.Failed("unreadable answer from the PC")
            when (val step = exchange.onHostKey(first)) {
                is PairingExchange.Step.Reveal -> {
                    ControlFraming.writePlain(output, requireNotNull(encodeControl(step.message)))
                    onCode(step.code)
                }
                PairingExchange.Step.HostNotRecognized -> return PairingResult.HostNotRecognized
                PairingExchange.Step.VersionMismatch -> return PairingResult.VersionMismatch
                is PairingExchange.Step.Failed -> return PairingResult.Failed(step.reason)
            }

            // The user at the PC has up to a minute to decide.
            s.soTimeout = (PAIR_APPROVAL_TIMEOUT_MS + PAIR_STEP_TIMEOUT_MS).toInt()
            val last = readMessage(input) ?: return PairingResult.Failed("unreadable answer from the PC")
            return when (val outcome = exchange.onResult(last)) {
                is PairingExchange.Outcome.Approved -> PairingResult.Paired(
                    PairingInfo(offer.host, outcome.controlPort, offer.hostId, outcome.deviceId, outcome.secret),
                )
                PairingExchange.Outcome.Denied -> PairingResult.Denied
                is PairingExchange.Outcome.Failed -> PairingResult.Failed(outcome.reason)
            }
        } catch (e: IOException) {
            return if (cancelled) PairingResult.Cancelled else PairingResult.Failed(e.message ?: e.javaClass.simpleName)
        } finally {
            try {
                s.close()
            } catch (e: IOException) {
                // Already closed.
            }
        }
    }

    private fun readMessage(input: DataInputStream): ControlMessage? {
        val (_, body) = ControlFraming.read(input, sealed = false)
        return (decodeControl(body) as? ControlDecodeResult.Ok)?.message
    }
}
