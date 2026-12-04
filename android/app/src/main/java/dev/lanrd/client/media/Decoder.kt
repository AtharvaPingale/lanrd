package dev.lanrd.client.media

import kotlinx.coroutines.CompletableDeferred
import java.util.concurrent.CountDownLatch
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock

/**
 * The decoder (PLAN.md 6.2.7). decoder-out is the only thread that creates, configures,
 * starts, flushes, stops or releases the codec; other threads post requests. `codecLock` guards
 * the codec's state: decoder-out holds it while running requests (never inside
 * dequeueOutputBuffer), video-rx only inside [tryQueueFrame]. After any recovery,
 * [codecResetCount] increments, which puts the assembler into awaiting-epoch.
 */
class Decoder(
    private val factory: CodecFactory,
    private val log: (String) -> Unit = {},
    private val outputTimeoutUs: Long = 10_000,
) : FrameSink {
    private sealed interface Request {
        class Recreate(val width: Int, val height: Int, val ack: CompletableDeferred<Boolean>) : Request
        class Flush(val ack: CompletableDeferred<Boolean>) : Request
        class Recover(val error: CodecError?) : Request
        class Release(val done: CountDownLatch) : Request
        data object Quit : Request
    }

    val codecResetCount = AtomicLong()
    /** Frames rendered (the newest output of each drain). */
    val framesRendered = AtomicLong()
    /** Outputs released without rendering because a newer one was ready. */
    val framesSkipped = AtomicLong()
    /** Called on decoder-out for each rendered frame with its ptsUs (decode-time stats). */
    @Volatile var onRendered: ((ptsUs: Long) -> Unit)? = null

    private val requests = LinkedBlockingQueue<Request>()
    private val codecLock = ReentrantLock()
    @Volatile private var surface: Any? = null
    @Volatile private var running = false
    private var codec: VideoCodec? = null // Guarded by codecLock.
    private var width = 0
    private var height = 0
    private var attempt = ConfigureAttempt.SEQUENCE.first()
    private val thread = Thread(::loop, "decoder-out")

    fun start() = thread.start()

    /** The Surface to render to (android.view.Surface); null after it is destroyed. */
    fun setSurface(s: Any?) {
        surface = s
    }

    /** Ends the thread; releases the codec. */
    fun shutdown() {
        requests.add(Request.Quit)
        thread.join(2000)
    }

    fun recreate(width: Int, height: Int): CompletableDeferred<Boolean> =
        CompletableDeferred<Boolean>().also { requests.add(Request.Recreate(width, height, it)) }

    fun flush(): CompletableDeferred<Boolean> = CompletableDeferred<Boolean>().also { requests.add(Request.Flush(it)) }

    /**
     * Stops rendering and releases the codec, waiting up to `timeoutMs` (surfaceDestroyed,
     * PLAN.md 6.2.8). Once acknowledged, decoder-out doesn't touch the Surface until the next
     * Recreate. True if acknowledged in time.
     */
    fun release(timeoutMs: Long): Boolean {
        val done = CountDownLatch(1)
        requests.add(Request.Release(done))
        return done.await(timeoutMs, TimeUnit.MILLISECONDS)
    }

    /** On video-rx (PLAN.md 6.2.7). */
    override fun tryQueueFrame(data: ByteArray, len: Int, ptsUs: Long, keyframe: Boolean): EmitResult {
        if (!running || requests.isNotEmpty()) return EmitResult.ABANDON
        codecLock.withLock {
            val c = codec
            if (!running || c == null) return EmitResult.ABANDON
            return try {
                val index = c.dequeueInputBuffer(0)
                if (index < 0) return EmitResult.NO_BUFFER
                val buffer = c.inputBuffer(index)
                if (buffer == null || buffer.capacity() < len) {
                    c.queueInputBuffer(index, 0, ptsUs) // Hand the buffer back empty.
                    return EmitResult.ABANDON
                }
                buffer.clear()
                buffer.put(data, 0, len)
                c.queueInputBuffer(index, len, ptsUs)
                EmitResult.QUEUED
            } catch (e: CodecError) {
                requests.add(Request.Recover(e))
                EmitResult.ABANDON
            }
        }
    }

    private fun loop() {
        while (true) {
            // Lifecycle requests, holding codecLock, only between output dequeues.
            var r: Request? = if (running) requests.poll() else requests.poll(100, TimeUnit.MILLISECONDS)
            while (r != null) {
                val request: Request = r
                if (request == Request.Quit) {
                    codecLock.withLock { releaseCodec() }
                    return
                }
                codecLock.withLock { handle(request) }
                r = requests.poll()
            }
            if (running) drainOutput()
        }
    }

    private fun handle(r: Request) {
        when (r) {
            is Request.Recreate -> r.ack.complete(recreateCodec(r.width, r.height))
            is Request.Flush -> r.ack.complete(
                running && runCatching { codec!!.flush() }.isSuccess,
            )
            is Request.Recover -> recover(r.error)
            is Request.Release -> {
                releaseCodec()
                r.done.countDown()
            }
            Request.Quit -> Unit
        }
    }

    private fun releaseCodec() {
        running = false
        val c = codec ?: return
        codec = null
        runCatching { c.stop() }
        runCatching { c.release() }
    }

    /** Creates and configures a codec, trying the fallbacks in order. */
    private fun recreateCodec(w: Int, h: Int): Boolean {
        releaseCodec()
        val s = surface ?: run {
            log("Recreate without a Surface")
            return false // The session ends (PLAN.md 6.2.7).
        }
        width = w
        height = h
        for (a in ConfigureAttempt.SEQUENCE) {
            val c = try {
                factory.create()
            } catch (e: Exception) {
                log("cannot create a decoder: $e")
                return false
            }
            try {
                c.configure(w, h, a, s)
                c.start()
                codec = c
                attempt = a
                running = true
                log("decoder ${c.name} ${w}x$h configured with $a")
                return true
            } catch (e: CodecError) {
                log("configure with $a failed: ${e.message}")
                runCatching { c.release() }
            }
        }
        return false
    }

    /** A CodecException or a Recover request (PLAN.md 6.2.7 "Errors"). */
    private fun recover(error: CodecError?) {
        val c = codec
        var ok = false
        if (c != null && error?.recoverable == true) {
            val s = surface
            ok = s != null && runCatching {
                c.stop()
                c.configure(width, height, attempt, s)
                c.start()
            }.isSuccess
        }
        if (!ok && width > 0) ok = recreateCodec(width, height)
        log("decoder recovered: $ok")
        codecResetCount.incrementAndGet()
    }

    private fun drainOutput() {
        val c = codec ?: return
        try {
            var newest = c.dequeueOutputBuffer(outputTimeoutUs) // Without codecLock.
            if (newest < 0) return
            var newestPts = c.lastOutputPtsUs()
            while (true) {
                val next = c.dequeueOutputBuffer(0)
                if (next < 0) break
                c.releaseOutputBuffer(newest, false)
                framesSkipped.incrementAndGet()
                newest = next
                newestPts = c.lastOutputPtsUs()
            }
            if (requests.any { it is Request.Release }) {
                c.releaseOutputBuffer(newest, false) // Don't render into a Surface being destroyed.
                return
            }
            c.releaseOutputBuffer(newest, true)
            framesRendered.incrementAndGet()
            onRendered?.invoke(newestPts)
        } catch (e: CodecError) {
            codecLock.withLock { recover(e) }
        }
    }
}
