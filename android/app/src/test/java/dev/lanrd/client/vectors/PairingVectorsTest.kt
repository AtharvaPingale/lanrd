package dev.lanrd.client.vectors

import dev.lanrd.client.crypto.EphemeralKey
import dev.lanrd.client.crypto.openPairSecret
import dev.lanrd.client.crypto.pairCode
import dev.lanrd.client.crypto.pairCommit
import dev.lanrd.client.crypto.pairHostProof
import dev.lanrd.client.crypto.pairKey
import dev.lanrd.client.crypto.pairRequestProof
import dev.lanrd.client.crypto.pairTranscript
import dev.lanrd.client.crypto.sealPairSecret
import dev.lanrd.client.pairing.PairingExchange
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.PROTOCOL_VERSION
import dev.lanrd.client.protocol.PairHostKey
import dev.lanrd.client.protocol.PairResult
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertIs
import kotlin.test.assertNotNull
import kotlin.test.assertNull

/** protocol/test-vectors/pairing.json: the phone's side of the pairing exchange, byte for byte. */
class PairingVectorsTest {
    private val v = TestVectors.obj("pairing.json")
    private val token = v.bytes("token")
    private val nc = v.bytes("nc")
    private val name = v.string("device_name")

    private fun clientKey() = EphemeralKey.fromPrivate(v.bytes("client_private"), v.bytes("client_public"))

    @Test
    fun theFixedKeysAgreeOnTheSharedSecretFromBothSides() {
        val client = clientKey()
        val host = EphemeralKey.fromPrivate(v.bytes("host_private"), v.bytes("host_public"))
        assertContentEquals(v.bytes("shared_secret"), client.agree(v.bytes("host_public")))
        assertContentEquals(v.bytes("shared_secret"), host.agree(v.bytes("client_public")))
    }

    @Test
    fun commitProofsTranscriptCodeAndKeyMatch() {
        val commit = pairCommit(v.bytes("client_public"), nc)
        assertEquals(v.string("commit"), commit.toHex())
        val tokenProof = pairRequestProof(token, PROTOCOL_VERSION, commit, name.encodeToByteArray())
        assertEquals(v.string("token_proof"), tokenProof.toHex())
        assertEquals(v.string("host_proof"), pairHostProof(token, commit, v.bytes("host_public")).toHex())
        val t = pairTranscript(commit, v.bytes("host_public"), v.bytes("client_public"), nc)
        assertEquals(v.string("transcript"), t.toHex())
        assertEquals(v.string("code"), pairCode(t))
        assertEquals(v.string("pair_key"), pairKey(v.bytes("shared_secret"), t).toHex())
    }

    @Test
    fun theSealedSecretOpensWithTheKeyAndNotWithAnotherAad() {
        val key = v.bytes("pair_key")
        val aad = v.bytes("aad")
        assertContentEquals(v.bytes("device_secret"), openPairSecret(key, aad, v.bytes("sealed_secret")))
        assertContentEquals(v.bytes("sealed_secret"), sealPairSecret(key, aad, v.bytes("device_secret")))
        val otherAad = aad.copyOf().also { it[9] = (it[9].toInt() xor 1).toByte() }
        assertNull(openPairSecret(key, otherAad, v.bytes("sealed_secret")))
        val tampered = v.bytes("sealed_secret").also { it[0] = (it[0].toInt() xor 1).toByte() }
        assertNull(openPairSecret(key, aad, tampered))
    }

    @Test
    fun theExchangeProducesTheVectorMessagesAndTheSameCode() {
        val exchange = PairingExchange(token, name, clientKey(), nc)
        assertEquals(v.string("pair_request_msg"), assertNotNull(encodeControl(exchange.request)).toHex())

        val hostKey = assertIs<ControlDecodeResult.Ok>(decodeControl(v.bytes("pair_host_key_msg"))).message
        assertIs<PairHostKey>(hostKey)
        val step = assertIs<PairingExchange.Step.Reveal>(exchange.onHostKey(hostKey))
        assertEquals(v.string("code"), step.code)
        assertEquals(v.string("code"), exchange.code)
        assertEquals(v.string("pair_reveal_msg"), assertNotNull(encodeControl(step.message)).toHex())

        val result = assertIs<ControlDecodeResult.Ok>(decodeControl(v.bytes("pair_result_msg"))).message
        val outcome = assertIs<PairingExchange.Outcome.Approved>(exchange.onResult(result))
        assertContentEquals(v.bytes("device_id"), outcome.deviceId)
        assertEquals(v.int("control_port"), outcome.controlPort)
        assertContentEquals(v.bytes("device_secret"), outcome.secret)
    }

    @Test
    fun aDeniedResultGivesNothing() {
        val exchange = PairingExchange(token, name, clientKey(), nc)
        val hostKey = assertIs<ControlDecodeResult.Ok>(decodeControl(v.bytes("pair_host_key_msg"))).message
        assertIs<PairingExchange.Step.Reveal>(exchange.onHostKey(hostKey))
        val denied = assertIs<ControlDecodeResult.Ok>(decodeControl(v.bytes("pair_denied_msg"))).message
        assertIs<PairResult>(denied)
        assertEquals(PairingExchange.Outcome.Denied, exchange.onResult(denied))
    }
}
