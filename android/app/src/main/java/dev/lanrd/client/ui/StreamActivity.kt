package dev.lanrd.client.ui

import android.content.Context
import android.content.pm.PackageManager
import android.net.ConnectivityManager
import android.graphics.Color
import android.graphics.Typeface
import android.net.wifi.WifiManager
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import android.view.Gravity
import android.view.KeyEvent
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.View
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.TextView
import androidx.appcompat.app.AppCompatActivity
import androidx.core.content.ContextCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import dev.lanrd.client.R
import dev.lanrd.client.input.KeySink
import dev.lanrd.client.input.KeyboardLogic
import dev.lanrd.client.media.Decoder
import dev.lanrd.client.media.MediaCodecVideoCodec
import dev.lanrd.client.net.AttemptResult
import dev.lanrd.client.net.ConnectionState
import dev.lanrd.client.net.ControlClient
import dev.lanrd.client.net.DeviceInfo
import dev.lanrd.client.net.HostLocator
import dev.lanrd.client.net.NsdHostLocator
import dev.lanrd.client.net.LocalNetworkAccess
import dev.lanrd.client.net.ReconnectPolicy
import dev.lanrd.client.net.runWithReconnect
import dev.lanrd.client.pairing.PairingInfo
import kotlinx.coroutines.CompletableJob
import kotlinx.coroutines.CoroutineScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.Job
import kotlinx.coroutines.MainScope
import kotlinx.coroutines.cancel
import kotlinx.coroutines.launch

private const val TAG = "lanrd.stream"
private const val DISCOVERY_TIMEOUT_MS = 2000L

/**
 * The streaming screen (PLAN.md 6.2.8): a SurfaceView letterboxed to the video's aspect ratio
 * (the hardware scaler scales; no TextureView), immersive, screen kept on, a low-latency
 * WifiLock while resumed. It connects only once it is resumed and the Surface exists; onPause
 * sends STOP and disconnects. A session lost to the network (or BUSY) is retried with backoff
 * (see [runWithReconnect]); once that gives up, tapping the message or resuming tries again.
 * surfaceDestroyed releases the decoder synchronously (up to 500 ms),
 * the one place the main thread waits.
 */
class StreamActivity : AppCompatActivity(), SurfaceHolder.Callback {
    private lateinit var root: FrameLayout
    private lateinit var surfaceView: SurfaceView
    private lateinit var message: TextView
    private lateinit var overlay: TextView
    private lateinit var zoomLabel: TextView
    private lateinit var keyboard: KeyboardInputView
    private lateinit var controls: StreamControls
    private val keys = object : KeySink {
        override fun key(vk: Int, down: Boolean, extended: Boolean) {
            session?.sendKey(vk, down, extended)
        }
        override fun text(text: String) {
            session?.sendText(text)
        }
        override fun preview(text: String) = controls.showPreview(text)
    }
    private val keyboardLogic = KeyboardLogic(keys)
    private val decoder = Decoder(MediaCodecVideoCodec.factory(), log = { Log.i(TAG, it) })
    private val scope: CoroutineScope = MainScope()
    private var wifiLock: WifiManager.WifiLock? = null

    private var resumed = false
    private var surfaceReady = false
    private var control: ControlClient? = null
    private var session: StreamSession? = null
    private var sessionJob: Job? = null
    /** Completed to end the reconnect loop when the user leaves. */
    private var stopSignal: CompletableJob? = null
    /** "Reconnecting (2 of 5)" while the loop is retrying; null otherwise. */
    private var retrying: String? = null
    private val locator: HostLocator by lazy { NsdHostLocator(this, ::phoneIpv4) }
    private var videoSize: Pair<Int, Int>? = null

    // Pinch zoom (see ZoomState): applied to the SurfaceView as a transform, so the Surface and
    // the decoder never notice it.
    private val zoom = ZoomState { scale, tx, ty -> applyZoom(scale, tx, ty) }
    private val handler = Handler(Looper.getMainLooper())
    private val hideZoomLabel = Runnable { zoomLabel.visibility = View.GONE }
    private var shownScale = 1f

    private val clockUs: () -> Long = { SystemClock.elapsedRealtimeNanos() / 1000 }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowInsetsControllerCompat(window, window.decorView).apply {
            hide(WindowInsetsCompat.Type.systemBars())
            systemBarsBehavior = WindowInsetsControllerCompat.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE
        }

        root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        surfaceView = SurfaceView(this)
        // Full size until STREAM_CONFIG gives the aspect ratio (a 0x0 view may get no Surface).
        root.addView(surfaceView, FrameLayout.LayoutParams(FrameLayout.LayoutParams.MATCH_PARENT, FrameLayout.LayoutParams.MATCH_PARENT))
        message = TextView(this).apply {
            setTextColor(Color.WHITE)
            setBackgroundResource(R.drawable.bg_stream_panel)
            setPadding(dp(24), dp(16), dp(24), dp(16))
            textSize = 16f
            gravity = Gravity.CENTER
            visibility = View.GONE
            setOnClickListener { maybeConnect() } // Does nothing while a session or retry runs.
        }
        root.addView(message, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.CENTER).apply {
            marginStart = dp(32)
            marginEnd = dp(32)
        })
        // The stats overlay (PLAN.md 6.2.11), toggled from the toolbar or a three-finger tap.
        overlay = TextView(this).apply {
            setTextColor(Color.WHITE)
            setBackgroundResource(R.drawable.bg_stream_panel)
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setPadding(dp(10), dp(8), dp(10), dp(8))
        }
        zoomLabel = TextView(this).apply {
            setTextColor(Color.WHITE)
            setBackgroundResource(R.drawable.bg_stream_panel)
            setPadding(dp(14), dp(6), dp(14), dp(6))
            textSize = 15f
            visibility = View.GONE
        }
        root.addView(zoomLabel, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
            bottomMargin = dp(24)
        })
        root.addView(overlay, FrameLayout.LayoutParams(FrameLayout.LayoutParams.WRAP_CONTENT, FrameLayout.LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.START).apply {
            setMargins(dp(8), dp(8), 0, 0)
        })
        root.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> layoutVideo() }
        setContentView(root)
        surfaceView.holder.addCallback(this)
        keyboard = KeyboardInputView(this, keyboardLogic)
        root.addView(keyboard, FrameLayout.LayoutParams(1, 1))
        controls = StreamControls(this, root, keyboardLogic, keyboard, ::toggleOverlay) { finish() }
        TouchController(root, zoom, { session }, ::toggleOverlay) {
            keyboardLogic.onClick()
            controls.refreshModifiers()
        }.attach()
        decoder.start()

        val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        wifiLock = wifi.createWifiLock(WifiManager.WIFI_MODE_FULL_LOW_LATENCY, "lanrd:stream").apply {
            setReferenceCounted(false)
        }
        showMessage("Connecting…")
    }

    private fun applyZoom(scale: Float, tx: Float, ty: Float) {
        surfaceView.scaleX = scale
        surfaceView.scaleY = scale
        surfaceView.translationX = tx
        surfaceView.translationY = ty
        if (scale != shownScale) { // The label follows the zoom level, not panning.
            shownScale = scale
            zoomLabel.text = if (scale == 1f) "Fit" else String.format(java.util.Locale.US, "%.1f×", scale)
            zoomLabel.visibility = View.VISIBLE
            handler.removeCallbacks(hideZoomLabel)
            handler.postDelayed(hideZoomLabel, 1200)
        }
    }

    private fun dp(value: Int) = (value * resources.displayMetrics.density).toInt()

    private fun toggleOverlay() {
        overlay.visibility = if (overlay.visibility == View.VISIBLE) View.GONE else View.VISIBLE
    }

    /** Hardware keyboards (PLAN.md 6.2.10): mapped keys go to the host; Back still leaves. */
    override fun dispatchKeyEvent(event: KeyEvent): Boolean {
        val down = event.action == KeyEvent.ACTION_DOWN
        if ((down || event.action == KeyEvent.ACTION_UP) && session != null &&
            keyboardLogic.keyEvent(event.keyCode, down)
        ) {
            controls.refreshModifiers()
            return true
        }
        return super.dispatchKeyEvent(event)
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        wifiLock?.acquire()
        maybeConnect()
    }

    override fun onPause() {
        resumed = false
        disconnect()
        wifiLock?.release()
        super.onPause()
    }

    override fun onDestroy() {
        handler.removeCallbacks(hideZoomLabel)
        disconnect()
        decoder.shutdown()
        scope.cancel()
        super.onDestroy()
    }

    // --- Surface ---

    override fun surfaceCreated(holder: SurfaceHolder) {
        decoder.setSurface(holder.surface)
        surfaceReady = true
        maybeConnect()
    }

    override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) = Unit

    override fun surfaceDestroyed(holder: SurfaceHolder) {
        surfaceReady = false
        disconnect()
        // Android requires that nothing renders to the Surface after this returns.
        if (!decoder.release(500)) Log.w(TAG, "decoder release not acknowledged within 500 ms")
        decoder.setSurface(null)
    }

    // --- Session ---

    private fun maybeConnect() {
        if (!resumed || !surfaceReady || sessionJob != null) return
        val pairing = MainActivity.secretStore(this).load()
        if (pairing == null) {
            showMessage("Not paired")
            return
        }
        val stop = Job()
        stopSignal = stop
        retrying = null
        var attempts = 0
        val job = scope.launch {
            val last = runWithReconnect(
                stopped = stop,
                onWaiting = { attempt, reason ->
                    retrying = "Reconnecting ($attempt of ${ReconnectPolicy.DELAYS_MS.size})…"
                    showMessage("$reason\n$retrying")
                },
            ) {
                // The first try uses the address from pairing; once one has failed, the host may
                // have moved, so ask the network where it is now (D-066).
                runSession(if (attempts++ == 0) pairing else relocated(pairing), stop)
            }
            if (!stop.isCompleted && last is ConnectionState.Error) showMessage("${last.reason}\nTap to try again")
        }
        sessionJob = job
        job.invokeOnCompletion {
            // Ended on its own (an error, or the host closed): a tap or resuming reconnects.
            scope.launch { if (sessionJob === job) sessionJob = null }
        }
    }

    /** The paired host at the address it announces now; the saved one if it does not answer. */
    private suspend fun relocated(pairing: PairingInfo): PairingInfo {
        val found = locator.locate(pairing.hostIdHex, DISCOVERY_TIMEOUT_MS) ?: return pairing
        if (found.host == pairing.host && found.port == pairing.port) return pairing
        Log.i(TAG, "the host moved: ${pairing.host}:${pairing.port} -> ${found.host}:${found.port}")
        val moved = pairing.withAddress(found.host, found.port)
        MainActivity.secretStore(this).save(moved) // Next time starts from the new address.
        return moved
    }

    /** The phone's own IPv4 address on the current network, to prefer the host's matching one. */
    private fun phoneIpv4(): String? {
        val cm = getSystemService(ConnectivityManager::class.java) ?: return null
        val properties = cm.getLinkProperties(cm.activeNetwork) ?: return null
        return properties.linkAddresses.map { it.address }.filterIsInstance<java.net.Inet4Address>()
            .firstOrNull()?.hostAddress
    }

    /** One session, from a new ControlClient to its end. Each starts again at epoch 1. */
    private suspend fun CoroutineScope.runSession(pairing: PairingInfo, stop: Job): AttemptResult {
        val granted = ContextCompat.checkSelfPermission(this@StreamActivity, LocalNetworkAccess.PERMISSION) == PackageManager.PERMISSION_GRANTED
        val metrics = resources.displayMetrics
        val s = StreamSession(decoder, pairing.host, clockUs)
        val c = ControlClient(
            pairing = pairing,
            pipeline = s,
            device = DeviceInfo(Build.MODEL, maxOf(metrics.widthPixels, metrics.heightPixels), minOf(metrics.widthPixels, metrics.heightPixels)),
            clockUs = clockUs,
            describeError = { LocalNetworkAccess.describe(it, Build.VERSION.SDK_INT, granted) },
        )
        s.control = c
        session = s
        control = c
        val ui = launch { c.state.collect { if (!stop.isCompleted) render(it) } }
        val stats = s.startStats(this) { overlay.text = it }
        c.run(this)
        stats.cancel()
        ui.cancel()
        return AttemptResult(c.state.value, c.streamedMs)
    }

    private fun disconnect() {
        stopSignal?.complete()
        stopSignal = null
        control?.stop()
        control = null
        session = null
        sessionJob = null // The job finishes on its own once the session ends.
    }

    private fun render(state: ConnectionState) {
        when (state) {
            ConnectionState.Idle -> Unit
            ConnectionState.Connecting -> showMessage(retrying ?: "Connecting…")
            is ConnectionState.Streaming -> {
                retrying = null
                videoSize = state.config.width to state.config.height
                layoutVideo()
                hideMessage()
            }
            is ConnectionState.HostUnavailable ->
                showMessage("Host screen unavailable (locked or a system prompt is open)")
            is ConnectionState.Error -> Unit // The reconnect loop says what happens next.
        }
    }

    private fun layoutVideo() {
        val (w, h) = videoSize ?: return
        val box = letterbox(root.width, root.height, w, h)
        zoom.setBox(box)
        val lp = surfaceView.layoutParams as FrameLayout.LayoutParams
        if (lp.width != box.width || lp.height != box.height || lp.leftMargin != box.left || lp.topMargin != box.top) {
            lp.width = box.width
            lp.height = box.height
            lp.leftMargin = box.left
            lp.topMargin = box.top
            surfaceView.layoutParams = lp
        }
    }

    private fun showMessage(text: String) {
        message.text = text
        message.visibility = View.VISIBLE
    }

    private fun hideMessage() {
        message.visibility = View.GONE
    }
}
