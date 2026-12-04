package dev.lanrd.client.vectors

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.boolean
import kotlinx.serialization.json.int
import kotlinx.serialization.json.jsonArray
import kotlinx.serialization.json.jsonObject
import kotlinx.serialization.json.jsonPrimitive
import kotlinx.serialization.json.long

/**
 * Loads protocol/test-vectors/\*.json, which build.gradle.kts adds to the test resources.
 * Format (protocol/test-vectors/README.md): bytes are lowercase hex, u64 values are decimal
 * strings, other integers are JSON numbers. The accessors below are strict about that, so a
 * vector whose types change fails here instead of being read loosely.
 */
object TestVectors {
    fun text(name: String): String {
        val url = requireNotNull(TestVectors::class.java.classLoader?.getResource(name)) {
            "$name is not on the test classpath; check sourceSets in app/build.gradle.kts"
        }
        return url.readBytes().decodeToString()
    }

    fun obj(name: String): JsonObject = Json.parseToJsonElement(text(name)).jsonObject

    fun array(name: String): JsonArray = Json.parseToJsonElement(text(name)).jsonArray
}

fun hex(s: String): ByteArray {
    require(s.length % 2 == 0) { "odd-length hex" }
    return ByteArray(s.length / 2) { i -> s.substring(2 * i, 2 * i + 2).toInt(16).toByte() }
}

fun ByteArray.toHex(): String = joinToString("") { "%02x".format(it.toInt() and 0xFF) }

private fun JsonObject.primitive(key: String): JsonPrimitive =
    requireNotNull(this[key]) { "missing field $key" }.jsonPrimitive

fun JsonObject.obj(key: String): JsonObject =
    requireNotNull(this[key]) { "missing field $key" }.jsonObject

fun JsonObject.array(key: String): JsonArray =
    requireNotNull(this[key]) { "missing field $key" }.jsonArray

fun JsonObject.string(key: String): String =
    primitive(key).also { require(it.isString) { "$key is not a string" } }.content

fun JsonObject.int(key: String): Int =
    primitive(key).also { require(!it.isString) { "$key is not a number" } }.int

fun JsonObject.long(key: String): Long =
    primitive(key).also { require(!it.isString) { "$key is not a number" } }.long

fun JsonObject.bool(key: String): Boolean =
    primitive(key).also { require(!it.isString) { "$key is not a boolean" } }.boolean

fun JsonObject.bytes(key: String): ByteArray = hex(string(key))

/** A u64 stored as a decimal string, as the raw 64 bits in a Long. */
fun JsonObject.u64(key: String): Long = string(key).toULong().toLong()

/** A u32 stored as a JSON number. */
fun JsonObject.u32(key: String): Long = long(key).also { require(it in 0..0xFFFF_FFFFL) { "$key out of u32 range" } }

fun JsonArray.objects(): List<JsonObject> = map { it.jsonObject }
