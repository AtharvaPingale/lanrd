package dev.lanrd.client.media

import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertNull
import kotlin.test.assertTrue

class DecoderReportTest {
    private val device = DeviceInfo("Acme", "Phone 1", "17", 37)

    private fun sizes(vararg supported: Boolean) =
        CHECKED_SIZES.zip(supported.toList()).map { (t, s) -> SizeCheck(t, s) }

    @Test
    fun avcLevelNamesMatchCodecProfileLevelConstants() {
        assertEquals("4.1", avcLevelName(0x1000))
        assertEquals("5.1", avcLevelName(0x8000))
        assertEquals("5.2", avcLevelName(0x10000))
        assertEquals("6.2", avcLevelName(0x80000))
        assertEquals("1b", avcLevelName(0x02))
        assertEquals("0x3", avcLevelName(0x03))
    }

    @Test
    fun checkedSizesIncludeThePlanSizesAndTheHostMonitor() {
        assertEquals(
            listOf("1920x1080", "2560x1440", "3440x1440"),
            CHECKED_SIZES.map { "${it.width}x${it.height}" },
        )
        assertTrue(CHECKED_SIZES.all { it.fps == 60.0 })
    }

    @Test
    fun selectionPrefersHardwareWithLowLatency() {
        val software = DecoderInfo("c2.android.avc.decoder", softwareOnly = true)
        val hw = DecoderInfo("c2.vendor.avc.decoder", hardwareAccelerated = true, lowLatency = false)
        val hwLow = DecoderInfo("c2.vendor.avc.decoder.low_latency", hardwareAccelerated = true, lowLatency = true)
        assertEquals(hwLow.name, selectDecoder(listOf(software, hw, hwLow))?.name)
        assertEquals(hw.name, selectDecoder(listOf(software, hw))?.name)
        assertNull(selectDecoder(listOf(software)))
        val broken = hwLow.copy(error = "boom")
        assertEquals(hw.name, selectDecoder(listOf(broken, hw))?.name)
    }

    @Test
    fun reportShowsEverythingH1NeedsForEachDecoder() {
        val report = DecoderReport(
            device,
            listOf(
                DecoderInfo(
                    name = "c2.qti.avc.decoder",
                    hardwareAccelerated = true,
                    vendor = true,
                    lowLatency = true,
                    maxWidth = 8192,
                    maxHeight = 4320,
                    maxHighProfileLevel = 0x10000,
                    sizes = sizes(true, true, false),
                    vendorKeys = VENDOR_LOW_LATENCY_KEYS.associateWith { it.startsWith("vendor.qti") },
                ),
                DecoderInfo(name = "c2.android.avc.decoder", softwareOnly = true, error = "IllegalArgumentException"),
            ),
        )
        val text = formatDecoderReport(report)
        listOf(
            "Device: Acme Phone 1, Android 17 (API 37)",
            "H.264 decoders: 2 (hardware: 1)",
            "Selected (PLAN 6.2.7): c2.qti.avc.decoder",
            "hardware: yes  software-only: no  vendor: yes",
            "FEATURE_LowLatency: yes",
            "max size: 8192x4320  max High level: 5.2",
            "1920x1080@60: yes",
            "2560x1440@60: yes",
            "3440x1440@60: no",
            "vendor.qti-ext-dec-low-latency.enable: yes",
            "vendor.rtc-ext-dec-low-latency.enable: no",
            "error: IllegalArgumentException",
        ).forEach { assertTrue(it in text, "missing \"$it\" in:\n$text") }
    }

    @Test
    fun unknownValuesOnOlderApiLevelsAreExplained() {
        val text = formatDecoderReport(
            DecoderReport(device.copy(sdkInt = 29), listOf(DecoderInfo("x", hardwareAccelerated = true))),
        )
        assertTrue("FEATURE_LowLatency: unknown (needs API 30)" in text, text)
        assertTrue("vendor keys: unknown (needs API 31)" in text, text)
        assertTrue("max High level: none listed" in text, text)
    }
}
