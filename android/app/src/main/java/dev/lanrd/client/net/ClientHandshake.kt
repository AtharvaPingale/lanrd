package dev.lanrd.client.net

import dev.lanrd.client.crypto.SessionKeys
import dev.lanrd.client.crypto.clientProof
import dev.lanrd.client.crypto.constantTimeEqual
import dev.lanrd.client.crypto.deriveSessionKeys
import dev.lanrd.client.crypto.helloAckCore
import dev.lanrd.client.crypto.hostProof
import dev.lanrd.client.crypto.transcriptHash
import dev.lanrd.client.protocol.Auth
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.HelloAck
import dev.lanrd.client.protocol.PROTOCOL_VERSION
import dev.lanrd.client.protocol.encodeControl

/**
 * The client side of the handshake (PLAN.md 5.2), as pure functions over messages so it can be
 * checked byte for byte against protocol/test-vectors/handshake.json.
 */
class ClientHandshake(private val secret: ByteArray, hello: Hello) {
    /** The encoded HELLO body, sent as is and hashed into T exactly as sent. */
    val helloBytes: ByteArray = requireNotNull(encodeControl(hello)) { "HELLO doesn't encode" }

    sealed interface Result {
        class Authenticated(val authBytes: ByteArray, val keys: SessionKeys) : Result
        /** The host's proof didn't verify: a different (or re-paired) host. */
        data object HostNotRecognized : Result
        data object VersionMismatch : Result
    }

    fun onHelloAck(ack: HelloAck): Result {
        if (ack.version != PROTOCOL_VERSION) return Result.VersionMismatch
        val transcript = transcriptHash(helloBytes, helloAckCore(ack.version, ack.nh))
        if (!constantTimeEqual(hostProof(secret, transcript), ack.hostProof)) {
            return Result.HostNotRecognized
        }
        val auth = requireNotNull(encodeControl(Auth(clientProof(secret, transcript))))
        return Result.Authenticated(auth, deriveSessionKeys(secret, transcript))
    }
}
