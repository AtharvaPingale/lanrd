package dev.lanrd.client.media

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import androidx.annotation.RequiresApi

/**
 * Reads the device's H.264 decoders for the P0.6 debug screen. Creates codec instances on
 * API 31+ to read supportedVendorParameters, so call it off the main thread.
 */
object DecoderProbe {
    fun collect(): DecoderReport {
        val device = DeviceInfo(
            manufacturer = Build.MANUFACTURER,
            model = Build.MODEL,
            androidRelease = Build.VERSION.RELEASE,
            sdkInt = Build.VERSION.SDK_INT,
        )
        val decoders = MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
            .filter { info -> !info.isEncoder && info.supportedTypes.any { it.equals(MIME_AVC, ignoreCase = true) } }
            .map(::describe)
            .sortedByDescending { it.hardwareAccelerated }
        return DecoderReport(device, decoders)
    }

    private fun describe(info: MediaCodecInfo): DecoderInfo {
        val base = DecoderInfo(
            name = info.name,
            canonicalName = info.canonicalName,
            hardwareAccelerated = info.isHardwareAccelerated,
            softwareOnly = info.isSoftwareOnly,
            vendor = info.isVendor,
        )
        return try {
            val caps = info.getCapabilitiesForType(MIME_AVC)
            val video = caps.videoCapabilities
            val lowLatency = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_LowLatency)
            } else {
                null
            }
            val sizes = CHECKED_SIZES.map { t ->
                SizeCheck(t, video?.areSizeAndRateSupported(t.width, t.height, t.fps) == true)
            }
            val maxLevel = caps.profileLevels.filter { it.profile == AVC_PROFILE_HIGH }.maxOfOrNull { it.level }
            val withCaps = base.copy(
                lowLatency = lowLatency,
                maxWidth = video?.supportedWidths?.upper,
                maxHeight = video?.supportedHeights?.upper,
                maxHighProfileLevel = maxLevel,
                sizes = sizes,
            )
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) withVendorKeys(withCaps) else withCaps
        } catch (e: RuntimeException) {
            base.copy(error = e.toString())
        }
    }

    @RequiresApi(Build.VERSION_CODES.S)
    private fun withVendorKeys(info: DecoderInfo): DecoderInfo {
        var codec: MediaCodec? = null
        return try {
            val created = MediaCodec.createByCodecName(info.name)
            codec = created
            val supported = created.supportedVendorParameters.toSet()
            info.copy(vendorKeys = VENDOR_LOW_LATENCY_KEYS.associateWith { it in supported })
        } catch (e: Exception) {
            info.copy(vendorKeysError = e.toString())
        } finally {
            codec?.release()
        }
    }
}
