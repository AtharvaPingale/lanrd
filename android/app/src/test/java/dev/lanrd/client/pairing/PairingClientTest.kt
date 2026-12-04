package dev.lanrd.client.pairing

import dev.lanrd.client.crypto.EphemeralKey
import dev.lanrd.client.crypto.constantTimeEqual
import dev.lanrd.client.crypto.pairCode
import dev.lanrd.client.crypto.pairCommit
import dev.lanrd.client.crypto.pairHostProof
import dev.lanrd.client.crypto.pairKey
import dev.lanrd.client.crypto.pairRequestProof
import dev.lanrd.client.crypto.pairTranscript
import dev.lanrd.client.crypto.randomBytes
import dev.lanrd.client.crypto.sealPairSecret
import dev.lanrd.client.net.ControlFraming
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.ControlMessage
import dev.lanrd.client.protocol.PairHostKey
import dev.lanrd.client.protocol.PairRequest
import dev.lanrd.client.protocol.PairResult
import dev.lanrd.client.protocol.PairReveal
import dev.lanrd.client.protocol.PROTOCOL_VERSION
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import java.io.BufferedOutputStream
import java.io.DataInputStream
import java.net.ServerSocket
import kotlin.concurrent.thread
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertIs
import kotlin.test.assertNotEquals
import kotlin.test.assertTrue

/**
 * The phone's pairing over a real loopback socket against a stand-in host that does the host's
 * part of the exchange with the same primitives (the C++ host is covered by the shared vectors
 * and by host/tests/pair_server_test.cpp).
 */
class PairingClientTest {
    /** What the stand-in host does. */
    private class FakeHost(
        private val token: ByteArray,
        private val approve: Boolean = true,
        private val knowsToken: Boolean = true,
        private val pickAnotherKeyAtReveal: Boolean = false,
    ) {
        val server = ServerSocket(0, 1, java.net.InetAddress.getByName("127.0.0.1"))
        val deviceId = randomBytes(8)
        val deviceSecret = randomBytes(32)
        @Volatile var codeSeen: String? = null
        @Volatile var failure: Throwable? = null
        private val worker = thread(name = "fake-host") {
            try {
                serve()
            } catch (e: Throwable) {
                failure = e
            } finally {
                server.close()
            }
        }

        val port: Int get() = server.localPort

        fun join() = worker.join(5000)

        private fun read(input: DataInputStream): ControlMessage {
            val (_, body) = ControlFraming.read(input, sealed = false)
            return (decodeControl(body) as ControlDecodeResult.Ok).message
        }

        private fun serve() {
            val s = server.accept()
            s.use {
                val input = DataInputStream(s.getInputStream().buffered())
                val output = BufferedOutputStream(s.getOutputStream())
                val request = read(input) as PairRequest
                val expected = pairRequestProof(token, request.version, request.commit, request.deviceName.encodeToByteArray())
                assertTrue(constantTimeEqual(expected, request.tokenProof), "the phone must prove it holds the token")

                val key = EphemeralKey.generate()
                val proofToken = if (knowsToken) token else ByteArray(32)
                val hostProof = pairHostProof(proofToken, request.commit, key.publicKey)
                ControlFraming.writePlain(output, encodeControl(PairHostKey(key.publicKey, hostProof))!!)
                if (!knowsToken) return

                val reveal = read(input) as PairReveal
                if (pickAnotherKeyAtReveal) return
                assertContentEquals(request.commit, pairCommit(reveal.clientKey, reveal.nc))
                val transcript = pairTranscript(request.commit, key.publicKey, reveal.clientKey, reveal.nc)
                codeSeen = pairCode(transcript)
                if (!approve) {
                    ControlFraming.writePlain(output, encodeControl(PairResult(false))!!)
                    return
                }
                val shared = key.agree(reveal.clientKey)!!
                val port = 9002
                val aad = deviceId + byteArrayOf((port and 0xFF).toByte(), (port shr 8).toByte())
                val sealed = sealPairSecret(pairKey(shared, transcript), aad, deviceSecret)
                ControlFraming.writePlain(output, encodeControl(PairResult(true, deviceId, port, sealed))!!)
            }
        }
    }

    private fun offer(host: FakeHost, token: ByteArray) =
        PairingOffer("127.0.0.1", host.port, ByteArray(8) { it.toByte() }, token)

    @Test
    fun anApprovedPhoneKeepsItsOwnSecretAndSeesTheSameCodeAsTheHost() {
        val token = randomBytes(32)
        val host = FakeHost(token)
        var shownCode: String? = null
        val result = PairingClient(offer(host, token), "Test Phone").run { shownCode = it }
        host.join()
        assertEquals(null, host.failure)

        val paired = assertIs<PairingResult.Paired>(result)
        assertEquals(host.codeSeen, shownCode)
        assertEquals(6, shownCode!!.length)
        assertContentEquals(host.deviceId, paired.info.deviceId)
        assertContentEquals(host.deviceSecret, paired.info.secret)
        assertEquals(9002, paired.info.port)
        assertEquals("127.0.0.1", paired.info.host)
        assertNotEquals(token.toList(), paired.info.secret.toList()) // The QR token is not the secret.
    }

    @Test
    fun aDeniedPhoneIsToldSoAndStillSawTheCode() {
        val token = randomBytes(32)
        val host = FakeHost(token, approve = false)
        var shownCode: String? = null
        val result = PairingClient(offer(host, token), "phone").run { shownCode = it }
        host.join()
        assertEquals(PairingResult.Denied, result)
        assertEquals(host.codeSeen, shownCode)
    }

    @Test
    fun aHostThatDoesNotKnowTheTokenIsNotTrusted() {
        val token = randomBytes(32)
        val host = FakeHost(token, knowsToken = false)
        var shownCode: String? = null
        val result = PairingClient(offer(host, token), "phone").run { shownCode = it }
        host.join()
        assertEquals(PairingResult.HostNotRecognized, result)
        assertEquals(null, shownCode) // No code is shown for a host that failed the check.
    }

    @Test
    fun aConnectionThatDropsMidExchangeFailsCleanly() {
        val token = randomBytes(32)
        val host = FakeHost(token, pickAnotherKeyAtReveal = true)
        val result = PairingClient(offer(host, token), "phone").run { }
        host.join()
        assertIs<PairingResult.Failed>(result)
    }

    @Test
    fun nobodyListeningFailsAndCancelStopsAnExchange() {
        val closed = ServerSocket(0, 1, java.net.InetAddress.getByName("127.0.0.1"))
        val port = closed.localPort
        closed.close()
        val refused = PairingClient(PairingOffer("127.0.0.1", port, ByteArray(8), ByteArray(32)), "phone")
        assertIs<PairingResult.Failed>(refused.run { })

        // A host that accepts and never answers: cancel() ends the wait.
        val silent = ServerSocket(0, 1, java.net.InetAddress.getByName("127.0.0.1"))
        val accepted = thread { silent.accept().use { Thread.sleep(3000) } }
        val client = PairingClient(PairingOffer("127.0.0.1", silent.localPort, ByteArray(8), ByteArray(32)), "phone")
        var result: PairingResult? = null
        val running = thread { result = client.run { } }
        Thread.sleep(300)
        client.cancel()
        running.join(2000)
        assertFalse(running.isAlive)
        assertEquals(PairingResult.Cancelled, result)
        accepted.interrupt()
        silent.close()
    }
}
