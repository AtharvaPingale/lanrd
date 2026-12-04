package dev.lanrd.client.pairing

import dev.lanrd.client.crypto.EphemeralKey
import dev.lanrd.client.crypto.constantTimeEqual
import dev.lanrd.client.crypto.openPairSecret
import dev.lanrd.client.crypto.pairCode
import dev.lanrd.client.crypto.pairCommit
import dev.lanrd.client.crypto.pairHostProof
import dev.lanrd.client.crypto.pairKey
import dev.lanrd.client.crypto.pairRequestProof
import dev.lanrd.client.crypto.pairTranscript
import dev.lanrd.client.crypto.randomBytes
import dev.lanrd.client.protocol.ControlMessage
import dev.lanrd.client.protocol.ErrorCode
import dev.lanrd.client.protocol.ErrorMessage
import dev.lanrd.client.protocol.NONCE_SIZE
import dev.lanrd.client.protocol.PROTOCOL_VERSION
import dev.lanrd.client.protocol.PairHostKey
import dev.lanrd.client.protocol.PairRequest
import dev.lanrd.client.protocol.PairResult
import dev.lanrd.client.protocol.PairReveal

/**
 * The phone's side of the pairing exchange (protocol/PROTOCOL.md section 7, D-068) as a state
 * machine over messages, with no I/O, so it can be checked against the test vectors and against
 * a stand-in host. [PairingClient] runs it over a socket.
 *
 * Order: send [request]; give the host's answer to [onHostKey], send the [Step.Reveal] it returns
 * and show its code; give the host's decision to [onResult].
 */
class PairingExchange(
    private val token: ByteArray,
    deviceName: String,
    private val key: EphemeralKey = EphemeralKey.generate(),
    private val nc: ByteArray = randomBytes(NONCE_SIZE),
) {
    private val commit = pairCommit(key.publicKey, nc)

    val request: PairRequest = PairRequest(
        version = PROTOCOL_VERSION,
        commit = commit,
        tokenProof = pairRequestProof(token, PROTOCOL_VERSION, commit, deviceName.encodeToByteArray()),
        deviceName = deviceName,
    )

    private var shared: ByteArray? = null
    private var transcript: ByteArray? = null

    /** The six digits, once the host's key is in. */
    var code: String? = null
        private set

    sealed interface Step {
        class Reveal(val message: PairReveal, val code: String) : Step

        /** The host could not prove it holds the QR token: not the PC in the QR code. */
        data object HostNotRecognized : Step

        data object VersionMismatch : Step

        class Failed(val reason: String) : Step
    }

    sealed interface Outcome {
        class Approved(val deviceId: ByteArray, val controlPort: Int, val secret: ByteArray) : Outcome

        /** The user at the PC said no, or did not answer. */
        data object Denied : Outcome

        class Failed(val reason: String) : Outcome
    }

    fun onHostKey(message: ControlMessage): Step {
        if (message is ErrorMessage) {
            return if (message.code == ErrorCode.VERSION_MISMATCH) Step.VersionMismatch else Step.Failed(message.message)
        }
        if (message !is PairHostKey) return Step.Failed("the host sent an unexpected message")
        val expected = pairHostProof(token, commit, message.hostKey)
        if (!constantTimeEqual(expected, message.hostProof)) return Step.HostNotRecognized
        val agreed = key.agree(message.hostKey) ?: return Step.Failed("the host's key is not valid")
        val t = pairTranscript(commit, message.hostKey, key.publicKey, nc)
        shared = agreed
        transcript = t
        val digits = pairCode(t)
        code = digits
        return Step.Reveal(PairReveal(key.publicKey, nc), digits)
    }

    fun onResult(message: ControlMessage): Outcome {
        if (message is ErrorMessage) return Outcome.Failed(message.message)
        if (message !is PairResult) return Outcome.Failed("the host sent an unexpected message")
        if (!message.approved) return Outcome.Denied
        val agreed = shared
        val t = transcript
        if (agreed == null || t == null) return Outcome.Failed("the host decided before the keys were exchanged")
        val aad = message.deviceId + byteArrayOf(
            (message.controlPort and 0xFF).toByte(),
            ((message.controlPort shr 8) and 0xFF).toByte(),
        )
        val secret = openPairSecret(pairKey(agreed, t), aad, message.sealedSecret)
            ?: return Outcome.Failed("the device secret did not authenticate")
        agreed.fill(0)
        return Outcome.Approved(message.deviceId, message.controlPort, secret)
    }
}
