package dev.lanrd.client.vectors

import dev.lanrd.client.protocol.Auth
import dev.lanrd.client.protocol.ClientStats
import dev.lanrd.client.protocol.ControlDecodeResult
import dev.lanrd.client.protocol.ControlMessage
import dev.lanrd.client.protocol.ControlType
import dev.lanrd.client.protocol.ErrorMessage
import dev.lanrd.client.protocol.Hello
import dev.lanrd.client.protocol.HelloAck
import dev.lanrd.client.protocol.Key
import dev.lanrd.client.protocol.MouseButton
import dev.lanrd.client.protocol.PairHostKey
import dev.lanrd.client.protocol.PairRequest
import dev.lanrd.client.protocol.PairResult
import dev.lanrd.client.protocol.PairReveal
import dev.lanrd.client.protocol.Ping
import dev.lanrd.client.protocol.Pong
import dev.lanrd.client.protocol.ReleaseAll
import dev.lanrd.client.protocol.RestartEncoder
import dev.lanrd.client.protocol.Start
import dev.lanrd.client.protocol.Stop
import dev.lanrd.client.protocol.StreamConfig
import dev.lanrd.client.protocol.Text
import dev.lanrd.client.protocol.decodeControl
import dev.lanrd.client.protocol.encodeControl
import kotlinx.serialization.json.JsonObject
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNotNull

/** control_messages.json: every control message type, both directions (PLAN.md 9.2). */
class ControlVectorsTest {
    /** Records which fields were read, so a field added to the vectors can't be ignored here. */
    private class Fields(private val json: JsonObject) {
        val used = mutableSetOf<String>()
        fun int(k: String) = json.int(k).also { used += k }
        fun u32(k: String) = json.u32(k).also { used += k }
        fun u64(k: String) = json.u64(k).also { used += k }
        fun bytes(k: String) = json.bytes(k).also { used += k }
        fun string(k: String): String = json.string(k).also { used += k }
        fun bool(k: String) = json.bool(k).also { used += k }
    }

    private fun message(name: String, f: Fields): ControlMessage = when (name) {
        "HELLO" -> Hello(
            f.int("version"), f.bytes("nc"), f.int("video_port"), f.int("client_screen_w"),
            f.int("client_screen_h"), f.string("device_name"), f.bytes("device_id"),
        )
        "HELLO_ACK" -> HelloAck(f.int("version"), f.bytes("nh"), f.bytes("host_proof"))
        "AUTH" -> Auth(f.bytes("client_proof"))
        "PAIR_REQUEST" -> PairRequest(
            f.int("version"), f.bytes("commit"), f.bytes("token_proof"), f.string("device_name"),
        )
        "PAIR_HOST_KEY" -> PairHostKey(f.bytes("host_key"), f.bytes("host_proof"))
        "PAIR_REVEAL" -> PairReveal(f.bytes("client_key"), f.bytes("nc"))
        "PAIR_RESULT" -> PairResult(
            f.bool("approved"), f.bytes("device_id"), f.int("control_port"), f.bytes("sealed_secret"),
        )
        "PAIR_RESULT_DENIED" -> PairResult(f.bool("approved"))
        "STREAM_CONFIG" -> StreamConfig(
            epoch = f.int("epoch"),
            firstFrameId = f.u32("first_frame_id"),
            width = f.int("width"),
            height = f.int("height"),
            fps = f.int("fps"),
            bitrateKbps = f.u32("bitrate_kbps"),
            codec = f.int("codec"),
            inputPort = f.int("input_port"),
        )
        "START" -> Start(f.int("epoch"))
        "STOP" -> Stop
        "PING" -> Ping(f.u32("ping_id"), f.u64("client_ts_us"))
        "PONG" -> Pong(f.u32("ping_id"), f.u64("client_ts_us"), f.u64("host_ts_us"))
        "RESTART_ENCODER" -> RestartEncoder(f.int("epoch"))
        "CLIENT_STATS" -> ClientStats(
            f.u32("frames_rendered"), f.u32("frames_unrecovered"), f.u32("packets_lost"),
            f.u32("packets_recovered"), f.int("decode_p50"), f.int("net_p50"),
        )
        "MOUSE_BUTTON" -> MouseButton(f.int("button"), f.int("down"), f.int("x"), f.int("y"))
        "KEY" -> Key(f.int("vk"), f.int("scan"), f.int("flags"))
        "TEXT" -> {
            val text = f.string("text")
            assertEquals(f.string("text_utf8"), text.encodeToByteArray().toHex())
            Text(text)
        }
        "RELEASE_ALL" -> ReleaseAll
        "ERROR" -> ErrorMessage(f.int("code"), f.string("message"))
        else -> error("unknown message $name")
    }

    @Test
    fun everyMessageTypeMatchesByteForByte() {
        val entries = TestVectors.array("control_messages.json").objects()
        val seen = mutableSetOf<ControlType>()
        for (e in entries) {
            val name = e.string("name")
            // PAIR_RESULT_DENIED is the denied form of PAIR_RESULT.
            val type = ControlType.valueOf(name.removeSuffix("_DENIED"))
            assertEquals(type.code, e.int("type"), name)

            val fields = Fields(e.obj("fields"))
            val m = message(name, fields)
            assertEquals<Set<String>>(e.obj("fields").keys, fields.used, "$name: fields read")
            assertEquals(type, m.type)

            val body = assertNotNull(encodeControl(m), name)
            assertEquals(e.string("body"), body.toHex(), name)
            assertEquals(ControlDecodeResult.Ok(m), decodeControl(e.bytes("body")), name)
            seen += type
        }
        assertEquals(ControlType.entries.toSet(), seen, "every type has a vector")
    }
}
