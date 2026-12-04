package dev.lanrd.client.media

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.util.Log
import android.view.Surface
import java.nio.ByteBuffer

private const val TAG = "lanrd.decoder"

/** [VideoCodec] over a real MediaCodec (PLAN.md 6.2.7). */
class MediaCodecVideoCodec(private val codec: MediaCodec, private val lowLatency: Boolean) : VideoCodec {
    private val info = MediaCodec.BufferInfo()
    override val name: String get() = codec.name

    private inline fun <T> call(block: () -> T): T = try {
        block()
    } catch (e: MediaCodec.CodecException) {
        throw CodecError(e.isRecoverable, e.diagnosticInfo, e)
    } catch (e: IllegalStateException) {
        throw CodecError(false, e.message, e)
    } catch (e: IllegalArgumentException) {
        throw CodecError(false, e.message, e)
    }

    override fun configure(width: Int, height: Int, attempt: ConfigureAttempt, surface: Any): Unit = call {
        val format = MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_AVC, width, height)
        if (lowLatency && Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
            format.setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
        }
        if (attempt.priority) format.setInteger(MediaFormat.KEY_PRIORITY, 0)
        if (attempt.operatingRate) format.setInteger(MediaFormat.KEY_OPERATING_RATE, Short.MAX_VALUE.toInt())
        val keys = if (!attempt.vendorKeys) emptyList() else vendorKeysToSet(
            Build.VERSION.SDK_INT,
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) codec.supportedVendorParameters.toSet() else null,
        )
        for (k in keys) format.setInteger(k, 1)
        codec.configure(format, surface as Surface, null, 0)
        Log.i(TAG, "configured ${codec.name} ${width}x$height: $attempt, vendor keys $keys")
    }

    override fun start() = call { codec.start() }
    override fun flush() = call { codec.flush() }
    override fun stop() = call { codec.stop() }
    override fun release() = codec.release()
    override fun dequeueInputBuffer(timeoutUs: Long): Int = call { codec.dequeueInputBuffer(timeoutUs) }
    override fun inputBuffer(index: Int): ByteBuffer? = call { codec.getInputBuffer(index) }
    override fun queueInputBuffer(index: Int, size: Int, ptsUs: Long) = call { codec.queueInputBuffer(index, 0, size, ptsUs, 0) }
    override fun dequeueOutputBuffer(timeoutUs: Long): Int = call { codec.dequeueOutputBuffer(info, timeoutUs) }
    override fun lastOutputPtsUs(): Long = info.presentationTimeUs
    override fun releaseOutputBuffer(index: Int, render: Boolean) = call { codec.releaseOutputBuffer(index, render) }

    companion object {
        /**
         * PLAN.md 6.2.7 selection: a hardware-accelerated, non-encoder H.264 decoder from
         * REGULAR_CODECS, preferring FEATURE_LowLatency; otherwise createDecoderByType.
         */
        fun factory(): CodecFactory = CodecFactory {
            val candidates = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.filter { i ->
                !i.isEncoder && i.isHardwareAccelerated &&
                    i.supportedTypes.any { it.equals(MediaFormat.MIMETYPE_VIDEO_AVC, ignoreCase = true) }
            }
            fun lowLatency(i: MediaCodecInfo) = Build.VERSION.SDK_INT >= Build.VERSION_CODES.R &&
                runCatching {
                    i.getCapabilitiesForType(MediaFormat.MIMETYPE_VIDEO_AVC)
                        .isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)
                }.getOrDefault(false)
            val chosen = candidates.firstOrNull(::lowLatency) ?: candidates.firstOrNull()
            if (chosen != null) {
                Log.i(TAG, "decoder ${chosen.name} (low latency: ${lowLatency(chosen)})")
                MediaCodecVideoCodec(MediaCodec.createByCodecName(chosen.name), lowLatency(chosen))
            } else {
                Log.w(TAG, "no hardware decoder listed; using createDecoderByType")
                MediaCodecVideoCodec(MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_VIDEO_AVC), lowLatency = false)
            }
        }
    }
}
