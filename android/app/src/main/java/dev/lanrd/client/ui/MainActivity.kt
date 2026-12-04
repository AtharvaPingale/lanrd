package dev.lanrd.client.ui

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.provider.Settings
import android.text.InputType
import android.view.View
import android.widget.Button
import android.widget.EditText
import android.widget.TextView
import android.widget.Toast
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AlertDialog
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import com.google.android.material.dialog.MaterialAlertDialogBuilder
import com.google.mlkit.vision.barcode.common.Barcode
import com.google.mlkit.vision.codescanner.GmsBarcodeScannerOptions
import com.google.mlkit.vision.codescanner.GmsBarcodeScanning
import dev.lanrd.client.R
import dev.lanrd.client.net.LocalNetworkAccess
import dev.lanrd.client.pairing.KeystoreSecretCipher
import dev.lanrd.client.pairing.PairingClient
import dev.lanrd.client.pairing.PairingOffer
import dev.lanrd.client.pairing.PairingResult
import dev.lanrd.client.pairing.PairingUri
import dev.lanrd.client.pairing.SecretStore
import dev.lanrd.client.pairing.SharedPreferencesStore

/**
 * Home screen (PLAN.md 6.2.2, 6.2.3): the paired host or "Not paired", Scan QR, Paste URI,
 * Connect and Forget. Connect asks for the local network permission here, before
 * StreamActivity starts: the permission dialog pauses the current activity, and
 * StreamActivity.onPause would disconnect.
 */
class MainActivity : AppCompatActivity() {
    private lateinit var store: SecretStore
    private lateinit var status: TextView
    private lateinit var statusLabel: TextView
    private lateinit var statusDetail: TextView
    private lateinit var messageCard: View
    private lateinit var message: TextView
    private lateinit var openSettings: Button
    private lateinit var connect: Button
    private lateinit var forget: Button

    /** The QR code waiting for the local network permission before pairing can start. */
    private var pendingOffer: PairingOffer? = null
    private var pairingClient: PairingClient? = null
    private var pairingDialog: AlertDialog? = null

    private val requestLocalNetwork =
        registerForActivityResult(ActivityResultContracts.RequestPermission()) { granted ->
            val offer = pendingOffer
            pendingOffer = null
            when {
                !granted -> showDenied()
                offer != null -> beginPairing(offer)
                else -> startStream()
            }
        }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContentView(R.layout.activity_main)
        store = secretStore(this)
        status = findViewById(R.id.status)
        statusLabel = findViewById(R.id.status_label)
        statusDetail = findViewById(R.id.status_detail)
        messageCard = findViewById(R.id.message_card)
        message = findViewById(R.id.message)
        openSettings = findViewById(R.id.open_settings)
        connect = findViewById(R.id.connect)
        forget = findViewById(R.id.forget)

        findViewById<Button>(R.id.scan_qr).setOnClickListener { scan() }
        findViewById<Button>(R.id.paste_uri).setOnClickListener { paste() }
        connect.setOnClickListener { onConnect() }
        forget.setOnClickListener { confirmForget() }
        findViewById<Button>(R.id.open_decoder_info).setOnClickListener {
            startActivity(Intent(this, DecoderInfoActivity::class.java))
        }
        openSettings.setOnClickListener {
            startActivity(
                Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", packageName, null)),
            )
        }
    }

    override fun onResume() {
        super.onResume()
        showPairing()
        // Coming back from the settings page with the permission granted clears the message.
        if (!LocalNetworkAccess.needsRequest(Build.VERSION.SDK_INT, localNetworkGranted())) {
            hideMessage()
        }
    }

    // --- Pairing ---

    private fun showPairing() {
        val p = store.load()
        statusLabel.visibility = if (p == null) View.GONE else View.VISIBLE
        status.text = if (p == null) getString(R.string.not_paired) else getString(R.string.host_title, p.hostIdHex)
        statusDetail.text = if (p == null) getString(R.string.unpaired_hint) else getString(R.string.host_address, p.host, p.port)
        connect.isEnabled = p != null
        forget.isEnabled = p != null
    }

    private fun scan() {
        val options = GmsBarcodeScannerOptions.Builder().setBarcodeFormats(Barcode.FORMAT_QR_CODE).build()
        GmsBarcodeScanning.getClient(this, options).startScan()
            .addOnSuccessListener { barcode -> accept(barcode.rawValue ?: "") }
            .addOnFailureListener { e -> toast(getString(R.string.scan_failed, e.message ?: "")) }
    }

    private fun paste() {
        val input = EditText(this).apply {
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI or
                InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS
            hint = "lanrd://pair?…"
        }
        MaterialAlertDialogBuilder(this)
            .setTitle(R.string.paste_uri)
            .setView(input)
            .setPositiveButton(R.string.pair) { _, _ -> accept(input.text.toString().trim()) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun accept(text: String) {
        val offer = PairingUri.parse(text)
        if (offer == null) {
            toast(getString(R.string.not_a_pairing_code))
            return
        }
        if (!LocalNetworkAccess.needsRequest(Build.VERSION.SDK_INT, localNetworkGranted())) {
            beginPairing(offer)
            return
        }
        pendingOffer = offer
        MaterialAlertDialogBuilder(this)
            .setMessage(R.string.local_network_rationale)
            .setPositiveButton(R.string.continue_label) { _, _ -> requestLocalNetwork.launch(LocalNetworkAccess.PERMISSION) }
            .setNegativeButton(android.R.string.cancel) { _, _ -> pendingOffer = null }
            .show()
    }

    /**
     * Pairs with the host in the QR code (D-068): waits for the user to approve at the PC,
     * and keeps the phone's own secret when they do.
     */
    private fun beginPairing(offer: PairingOffer) {
        val client = PairingClient(offer, Build.MODEL ?: "Android")
        pairingClient = client
        val view = layoutInflater.inflate(R.layout.dialog_pairing, null)
        val dialogMessage = view.findViewById<TextView>(R.id.pairing_message)
        val dialog = MaterialAlertDialogBuilder(this)
            .setTitle(R.string.pairing_title)
            .setView(view)
            .setCancelable(false)
            .setNegativeButton(android.R.string.cancel) { _, _ -> client.cancel() }
            .show()
        pairingDialog = dialog
        Thread({
            val result = client.run {
                runOnUiThread { dialogMessage.setText(R.string.pairing_waiting) }
            }
            runOnUiThread { finishPairing(client, dialog, result) }
        }, "pairing").start()
    }

    private fun finishPairing(client: PairingClient, dialog: AlertDialog, result: PairingResult) {
        if (pairingClient === client) pairingClient = null
        if (pairingDialog === dialog) pairingDialog = null
        if (dialog.isShowing) dialog.dismiss()
        if (isDestroyed) return
        when (result) {
            is PairingResult.Paired -> {
                store.save(result.info)
                showPairing()
                toast(getString(R.string.paired_toast, result.info.hostIdHex))
            }
            PairingResult.Denied -> toast(getString(R.string.pairing_denied))
            PairingResult.HostNotRecognized -> toast(getString(R.string.pairing_not_recognized))
            PairingResult.VersionMismatch -> toast(getString(R.string.pairing_version))
            PairingResult.Cancelled -> toast(getString(R.string.pairing_cancelled))
            is PairingResult.Failed -> toast(getString(R.string.pairing_failed, result.message))
        }
    }

    override fun onDestroy() {
        pairingClient?.cancel() // Without this the exchange would outlive the screen.
        pairingDialog?.dismiss()
        super.onDestroy()
    }

    private fun confirmForget() {
        MaterialAlertDialogBuilder(this)
            .setMessage(R.string.forget_confirm)
            .setPositiveButton(R.string.forget) { _, _ ->
                store.forget()
                showPairing()
            }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    // --- Connect and the local network permission (PLAN.md 6.2.2) ---

    private fun localNetworkGranted(): Boolean =
        ContextCompat.checkSelfPermission(this, LocalNetworkAccess.PERMISSION) == PackageManager.PERMISSION_GRANTED

    private fun onConnect() {
        if (store.load() == null) {
            showPairing()
            return
        }
        if (!LocalNetworkAccess.needsRequest(Build.VERSION.SDK_INT, localNetworkGranted())) {
            startStream()
            return
        }
        MaterialAlertDialogBuilder(this)
            .setMessage(R.string.local_network_rationale)
            .setPositiveButton(R.string.continue_label) { _, _ -> requestLocalNetwork.launch(LocalNetworkAccess.PERMISSION) }
            .setNegativeButton(android.R.string.cancel, null)
            .show()
    }

    private fun showDenied() {
        message.text = getString(R.string.local_network_denied, LocalNetworkAccess.MESSAGE_OFF)
        messageCard.visibility = View.VISIBLE
        openSettings.visibility = View.VISIBLE
    }

    private fun hideMessage() {
        messageCard.visibility = View.GONE
        openSettings.visibility = View.GONE
    }

    private fun startStream() {
        hideMessage()
        startActivity(Intent(this, StreamActivity::class.java))
    }

    private fun toast(text: String) = Toast.makeText(this, text, Toast.LENGTH_LONG).show()

    companion object {
        fun secretStore(context: Context) = SecretStore(
            SharedPreferencesStore(context.getSharedPreferences("pairing", Context.MODE_PRIVATE)),
            KeystoreSecretCipher(),
        )
    }
}
