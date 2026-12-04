package dev.lanrd.client.media

/** MIME type of H.264, the only codec in protocol version 1 (PLAN.md 5.3, STREAM_CONFIG codec 1). */
const val MIME_AVC = "video/avc"

/** Vendor low-latency keys from PLAN.md 6.2.7, in the order they are applied. */
val VENDOR_LOW_LATENCY_KEYS: List<String> = listOf(
    "vendor.qti-ext-dec-low-latency.enable",
    "vendor.qti-ext-dec-picture-order.enable",
    "vendor.rtc-ext-dec-low-latency.enable",
)

/** MediaCodecInfo.CodecProfileLevel.AVCProfileHigh; the host encodes High profile (PLAN.md 6.1.2). */
const val AVC_PROFILE_HIGH = 0x08

/**
 * Sizes checked with VideoCapabilities.areSizeAndRateSupported (P0.6). 3440x1440 is the host
 * monitor found by the P0.5 probe, wider than the plan's 2560x1440 target (DECISIONS.md D-024).
 */
val CHECKED_SIZES: List<SizeTarget> = listOf(
    SizeTarget(1920, 1080, 60.0),
    SizeTarget(2560, 1440, 60.0),
    SizeTarget(3440, 1440, 60.0),
)

data class SizeTarget(val width: Int, val height: Int, val fps: Double)

data class SizeCheck(val target: SizeTarget, val supported: Boolean)

data class DeviceInfo(
    val manufacturer: String,
    val model: String,
    val androidRelease: String,
    val sdkInt: Int,
)

data class DecoderInfo(
    val name: String,
    val canonicalName: String? = null,
    val hardwareAccelerated: Boolean = false,
    val softwareOnly: Boolean = false,
    val vendor: Boolean = false,
    /** FEATURE_LowLatency; null when the API level can't report it (below 30). */
    val lowLatency: Boolean? = null,
    val maxWidth: Int? = null,
    val maxHeight: Int? = null,
    /** Highest CodecProfileLevel.level advertised for High profile, or null if none. */
    val maxHighProfileLevel: Int? = null,
    val sizes: List<SizeCheck> = emptyList(),
    /** Vendor key -> listed in supportedVendorParameters; null below API 31. */
    val vendorKeys: Map<String, Boolean>? = null,
    val vendorKeysError: String? = null,
    /** Set if the capabilities couldn't be read at all. */
    val error: String? = null,
)

data class DecoderReport(val device: DeviceInfo, val decoders: List<DecoderInfo>)

/**
 * The decoder PLAN.md 6.2.7 would choose: a hardware-accelerated one, preferring
 * FEATURE_LowLatency, in list order. Null means "fall back to createDecoderByType".
 */
fun selectDecoder(decoders: List<DecoderInfo>): DecoderInfo? {
    val hardware = decoders.filter { it.hardwareAccelerated && it.error == null }
    return hardware.firstOrNull { it.lowLatency == true } ?: hardware.firstOrNull()
}

/** "5.1" for CodecProfileLevel.AVCLevel51 (0x8000), and so on. */
fun avcLevelName(level: Int): String = AVC_LEVELS[level] ?: "0x%X".format(level)

private val AVC_LEVELS: Map<Int, String> = mapOf(
    0x01 to "1", 0x02 to "1b", 0x04 to "1.1", 0x08 to "1.2", 0x10 to "1.3",
    0x20 to "2", 0x40 to "2.1", 0x80 to "2.2",
    0x100 to "3", 0x200 to "3.1", 0x400 to "3.2",
    0x800 to "4", 0x1000 to "4.1", 0x2000 to "4.2",
    0x4000 to "5", 0x8000 to "5.1", 0x10000 to "5.2",
    0x20000 to "6", 0x40000 to "6.1", 0x80000 to "6.2",
)

private fun yesNo(value: Boolean): String = if (value) "yes" else "no"

/** Plain-text report shown on the debug screen and copied for H1. */
fun formatDecoderReport(report: DecoderReport): String = buildString {
    val d = report.device
    appendLine("Device: ${d.manufacturer} ${d.model}, Android ${d.androidRelease} (API ${d.sdkInt})")
    val hardwareCount = report.decoders.count { it.hardwareAccelerated }
    appendLine("H.264 decoders: ${report.decoders.size} (hardware: $hardwareCount)")
    val selected = selectDecoder(report.decoders)
    appendLine("Selected (PLAN 6.2.7): ${selected?.name ?: "none; would use createDecoderByType"}")

    for (dec in report.decoders) {
        appendLine()
        append(dec.name)
        if (dec.canonicalName != null && dec.canonicalName != dec.name) append(" (${dec.canonicalName})")
        appendLine()
        if (dec.error != null) {
            appendLine("  error: ${dec.error}")
            continue
        }
        appendLine(
            "  hardware: ${yesNo(dec.hardwareAccelerated)}  software-only: ${yesNo(dec.softwareOnly)}" +
                "  vendor: ${yesNo(dec.vendor)}",
        )
        val low = dec.lowLatency?.let(::yesNo) ?: "unknown (needs API 30)"
        appendLine("  FEATURE_LowLatency: $low")
        val maxSize = if (dec.maxWidth != null && dec.maxHeight != null) "${dec.maxWidth}x${dec.maxHeight}" else "?"
        val level = dec.maxHighProfileLevel?.let(::avcLevelName) ?: "none listed"
        appendLine("  max size: $maxSize  max High level: $level")
        for (s in dec.sizes) {
            appendLine("  ${s.target.width}x${s.target.height}@${s.target.fps.toInt()}: ${yesNo(s.supported)}")
        }
        when {
            dec.vendorKeysError != null -> appendLine("  vendor keys: error: ${dec.vendorKeysError}")
            dec.vendorKeys == null -> appendLine("  vendor keys: unknown (needs API 31)")
            else -> {
                appendLine("  vendor keys:")
                for ((key, listed) in dec.vendorKeys) appendLine("    $key: ${yesNo(listed)}")
            }
        }
    }
}
