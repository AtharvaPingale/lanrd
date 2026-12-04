package dev.lanrd.client.media

import java.nio.ByteBuffer

/** A codec failure: MediaCodec.CodecException (with its isRecoverable) or an illegal state. */
class CodecError(val recoverable: Boolean, message: String?, cause: Throwable? = null) : Exception(message, cause)

/**
 * The format options of PLAN.md 6.2.7 that a configure attempt may include. If `configure`
 * throws, the next attempt drops KEY_OPERATING_RATE, then KEY_PRIORITY, then the vendor keys.
 */
data class ConfigureAttempt(val operatingRate: Boolean, val priority: Boolean, val vendorKeys: Boolean) {
    companion object {
        val SEQUENCE = listOf(
            ConfigureAttempt(operatingRate = true, priority = true, vendorKeys = true),
            ConfigureAttempt(operatingRate = false, priority = true, vendorKeys = true),
            ConfigureAttempt(operatingRate = false, priority = false, vendorKeys = true),
            ConfigureAttempt(operatingRate = false, priority = false, vendorKeys = false),
        )
    }
}

/**
 * Which vendor keys to set: on API 31+, only those the codec lists in
 * supportedVendorParameters; below API 31, all of them (unknown keys are ignored).
 */
fun vendorKeysToSet(sdkInt: Int, supported: Set<String>?): List<String> =
    if (sdkInt >= 31) VENDOR_LOW_LATENCY_KEYS.filter { supported?.contains(it) == true } else VENDOR_LOW_LATENCY_KEYS

/**
 * Every codec call goes through this, so the Decoder's threading and lifecycle can be
 * JVM-tested with a fake (PLAN.md 6.2.7). Methods throw [CodecError].
 */
interface VideoCodec {
    val name: String

    /** Configures for a `width x height` H.264 stream onto `surface` (an android.view.Surface). */
    fun configure(width: Int, height: Int, attempt: ConfigureAttempt, surface: Any)
    fun start()
    fun flush()
    fun stop()
    fun release()

    /** An input buffer index, or a negative value if none is free within `timeoutUs`. */
    fun dequeueInputBuffer(timeoutUs: Long): Int
    fun inputBuffer(index: Int): ByteBuffer?
    fun queueInputBuffer(index: Int, size: Int, ptsUs: Long)

    /** An output buffer index, or a negative value (try again, format or buffers changed). */
    fun dequeueOutputBuffer(timeoutUs: Long): Int

    /** The presentation time of the buffer the last dequeueOutputBuffer returned. */
    fun lastOutputPtsUs(): Long
    fun releaseOutputBuffer(index: Int, render: Boolean)
}

fun interface CodecFactory {
    fun create(): VideoCodec
}
