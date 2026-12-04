package dev.lanrd.client.vectors

import dev.lanrd.client.pairing.PairingUri
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlin.test.Test
import kotlin.test.assertContentEquals
import kotlin.test.assertEquals
import kotlin.test.assertNotNull
import kotlin.test.assertNull
import kotlin.test.assertTrue

/** protocol/test-vectors/pairing_uri.json: the Kotlin parser accepts and rejects exactly what C++ does. */
class PairingUriVectorsTest {
    private val v = TestVectors.obj("pairing_uri.json")

    @Test
    fun validUrisParseToTheirFields() {
        val valid = v.array("valid")
        assertTrue(valid.size >= 4)
        for (e in valid) {
            val o = e.jsonObject
            val parsed = assertNotNull(PairingUri.parse(o.string("uri")), o.string("name"))
            assertEquals(o.string("h"), parsed.host)
            assertEquals(o.int("p"), parsed.port)
            assertContentEquals(hex(o.string("id")), parsed.hostId)
            assertContentEquals(hex(o.string("t")), parsed.token)
            assertEquals(o.string("id"), parsed.hostIdHex)
            o.bool("canonical") // Read, so every field of the vector is used.
        }
    }

    @Test
    fun invalidUrisAreRejected() {
        val invalid = v.array("invalid")
        assertTrue(invalid.size >= 20)
        for (e in invalid) {
            val o = e.jsonObject
            assertNull(PairingUri.parse(o.string("uri")), o["reason"]!!.jsonPrimitive.content)
        }
    }

    @Test
    fun toStringNeverShowsTheToken() {
        val uri = v.array("valid")[0].jsonObject.string("uri")
        val parsed = PairingUri.parse(uri)!!
        val t = uri.substringAfter("&t=")
        assertTrue(!parsed.toString().contains(t) && !parsed.toString().contains("token"))
    }
}
