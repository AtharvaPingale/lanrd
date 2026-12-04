package dev.lanrd.client.protocol

import kotlin.test.Test
import kotlin.test.assertEquals

/** Derived sizes and channel ids, checked against protocol/PROTOCOL.md. */
class ConstantsTest {
    @Test
    fun versionAndDerivedSizes() {
        assertEquals(2, PROTOCOL_VERSION)
        assertEquals(1240, MAX_VIDEO_DATAGRAM)
        assertEquals(3496, MAX_PACKETS_PER_FRAME)
        assertEquals(17, MIN_SEALED_CONTROL)
        assertEquals(134, MAX_NACK_PLAINTEXT)
    }

    @Test
    fun channelIdsAreOneToFiveInOrder() {
        assertEquals(listOf(1, 2, 3, 4, 5), Channel.entries.map { it.id })
        assertEquals(Channel.entries.size, Channel.entries.map { it.keyLabel }.toSet().size)
    }
}
