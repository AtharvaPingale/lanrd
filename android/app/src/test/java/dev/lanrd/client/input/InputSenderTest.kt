package dev.lanrd.client.input

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.protocol.CLIENT_UDP_HEADER_SIZE
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ClientKind
import dev.lanrd.client.protocol.ClientUdpHeader
import dev.lanrd.client.protocol.InputDecodeResult
import dev.lanrd.client.protocol.InputEvent
import dev.lanrd.client.protocol.decodeInput
import dev.lanrd.client.protocol.parseClientUdpDatagram
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertTrue

class InputSenderTest {
    private val key = ByteArray(16) { 7 }
    private val sent = mutableListOf<ByteArray>()
    private val core = InputSenderCore(key) { buf, off, len -> sent.add(buf.copyOfRange(off, off + len)) }

    /** Decrypts a sent datagram back into (seq, event). */
    private fun open(d: ByteArray): Pair<Long, InputEvent> {
        val h = ClientUdpHeader()
        assertTrue(parseClientUdpDatagram(d, 0, d.size, h))
        assertEquals(ClientKind.INPUT, h.kind)
        val plain = AeadChannel(key, Channel.INPUT).open(h.seq, d.copyOfRange(0, CLIENT_UDP_HEADER_SIZE), d.copyOfRange(CLIENT_UDP_HEADER_SIZE, d.size))!!
        return h.seq to (decodeInput(plain) as InputDecodeResult.Ok).event
    }

    @Test
    fun onlyTheNewestMoveIsSentAndScrollAccumulates() {
        core.move(1, 1)
        core.move(2, 2)
        core.move(65535, 0)
        core.scroll(0, 120)
        core.scroll(-10, 120)
        core.drain()
        assertEquals(2, sent.size)
        val (s0, e0) = open(sent[0])
        val (s1, e1) = open(sent[1])
        assertEquals(0L, s0)
        assertEquals(1L, s1) // One K_input counter for both kinds.
        assertEquals(InputEvent.MouseAbs(65535, 0), e0)
        assertEquals(InputEvent.Scroll(-10, 240), e1)
        core.drain()
        assertEquals(2, sent.size) // Nothing pending: nothing sent.
    }

    @Test
    fun scrollBeyondAnI16IsCarriedOver() {
        core.scroll(0, 40000)
        core.drain()
        assertEquals(InputEvent.Scroll(0, 32767), open(sent[0]).second)
        core.drain()
        assertEquals(InputEvent.Scroll(0, 40000 - 32767), open(sent[1]).second)
    }
}
