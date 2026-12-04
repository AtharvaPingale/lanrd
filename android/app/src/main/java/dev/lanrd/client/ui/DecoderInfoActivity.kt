package dev.lanrd.client.ui

import android.content.ClipData
import android.content.ClipboardManager
import android.os.Bundle
import android.widget.Button
import android.widget.TextView
import android.widget.Toast
import androidx.appcompat.app.AppCompatActivity
import dev.lanrd.client.R
import dev.lanrd.client.media.DecoderProbe
import dev.lanrd.client.media.formatDecoderReport

/** P0.6 debug screen: the device's H.264 decoders and what they support. */
class DecoderInfoActivity : AppCompatActivity() {
    private var reportText: String? = null

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_decoder_info)

        val output = findViewById<TextView>(R.id.decoder_report)
        findViewById<Button>(R.id.copy_report).setOnClickListener {
            val text = reportText ?: return@setOnClickListener
            val clipboard = getSystemService(ClipboardManager::class.java)
            clipboard?.setPrimaryClip(ClipData.newPlainText("lanrd decoder report", text))
            Toast.makeText(this, R.string.copied, Toast.LENGTH_SHORT).show()
        }

        // Creating codecs to read vendor parameters can take a while: never on the main thread.
        Thread({
            val text = try {
                formatDecoderReport(DecoderProbe.collect())
            } catch (e: RuntimeException) {
                getString(R.string.decoder_report_failed, e.toString())
            }
            runOnUiThread {
                if (!isDestroyed) {
                    reportText = text
                    output.text = text
                }
            }
        }, "decoder-info").start()
    }
}
