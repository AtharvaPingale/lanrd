package dev.lanrd.client.net

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.protocol.CONTROL_LENGTH_PREFIX
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.isValidFrameLength
import dev.lanrd.client.protocol.readFrameLength
import dev.lanrd.client.protocol.writeFrameLength
import java.io.DataInputStream
import java.io.IOException
import java.io.OutputStream

/** A frame length outside 1..MAX_CONTROL_FRAME (or too short once sealed). */
class ProtocolException(message: String) : IOException(message)

/**
 * Control-channel framing (PLAN.md 5.3): `u32 len ‖ body`, where the body is a plaintext
 * message before auth and `ciphertext ‖ tag` after, with the 4-byte prefix as AAD and an
 * implicit counter per direction. Not thread-safe: one reader, one writer.
 */
object ControlFraming {
    fun writePlain(out: OutputStream, body: ByteArray) {
        val frame = ByteArray(CONTROL_LENGTH_PREFIX + body.size)
        writeFrameLength(frame, 0, body.size)
        body.copyInto(frame, CONTROL_LENGTH_PREFIX)
        out.write(frame)
        out.flush()
    }

    /** Seals `body` with `counter` and writes the frame. */
    fun writeSealed(out: OutputStream, body: ByteArray, sealer: AeadChannel, counter: Long) {
        val len = body.size + GCM_TAG
        val frame = ByteArray(CONTROL_LENGTH_PREFIX + len)
        writeFrameLength(frame, 0, len)
        check(sealer.seal(counter, frame, 0, CONTROL_LENGTH_PREFIX, body, 0, body.size, frame, CONTROL_LENGTH_PREFIX))
        out.write(frame)
        out.flush()
    }

    /** One frame's prefix and body. Throws on EOF, timeout (SocketTimeoutException) or a bad length. */
    fun read(input: DataInputStream, sealed: Boolean): Pair<ByteArray, ByteArray> {
        val prefix = ByteArray(CONTROL_LENGTH_PREFIX)
        input.readFully(prefix)
        val len = readFrameLength(prefix, 0)
        if (!isValidFrameLength(len, sealed)) throw ProtocolException("bad control frame length $len")
        val body = ByteArray(len.toInt())
        input.readFully(body)
        return prefix to body
    }

    /** Opens a sealed body; null if it doesn't authenticate. */
    fun open(prefix: ByteArray, body: ByteArray, opener: AeadChannel, counter: Long): ByteArray? =
        opener.open(counter, prefix, body)
}
