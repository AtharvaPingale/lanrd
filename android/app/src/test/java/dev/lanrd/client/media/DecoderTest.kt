package dev.lanrd.client.media

import kotlinx.coroutines.runBlocking
import kotlinx.coroutines.withTimeout
import java.nio.ByteBuffer
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicInteger
import kotlin.test.AfterTest
import kotlin.test.Test
import kotlin.test.assertEquals
import kotlin.test.assertFalse
import kotlin.test.assertTrue

/** A codec whose queued inputs become outputs; failures and output timing are scripted. */
private class FakeCodec(
    private val id: Int,
    private val failAttempts: Set<ConfigureAttempt>,
    val inputCapacity: Int,
) : VideoCodec {
    override val name = "fake$id"
    val events = CopyOnWriteArrayList<String>()
    val renders = CopyOnWriteArrayList<Pair<Long, Boolean>>()
    @Volatile var freeInputs = 4
    @Volatile var failNextQueue: CodecError? = null
    @Volatile var gateOpen = true
    private val outputs = ArrayDeque<Long>()
    private val ptsByIndex = HashMap<Int, Long>()
    private var nextOut = 0
    private var lastPts = 0L
    @Volatile var released = false

    override fun configure(width: Int, height: Int, attempt: ConfigureAttempt, surface: Any) {
        events.add("configure ${width}x$height $attempt")
        if (attempt in failAttempts) throw CodecError(false, "rejected $attempt")
    }
    override fun start() { events.add("start") }
    override fun flush() { events.add("flush") }
    override fun stop() { events.add("stop") }
    override fun release() {
        events.add("release")
        released = true
    }
    override fun dequeueInputBuffer(timeoutUs: Long): Int = if (freeInputs > 0) { freeInputs--; 0 } else -1
    override fun inputBuffer(index: Int): ByteBuffer = ByteBuffer.allocate(inputCapacity)
    override fun queueInputBuffer(index: Int, size: Int, ptsUs: Long) {
        failNextQueue?.let { failNextQueue = null; throw it }
        if (size > 0) synchronized(outputs) { outputs.addLast(ptsUs) }
        freeInputs++
    }
    override fun dequeueOutputBuffer(timeoutUs: Long): Int {
        val pts = synchronized(outputs) { if (gateOpen) outputs.removeFirstOrNull() else null }
        if (pts == null) {
            if (timeoutUs > 0) Thread.sleep(1)
            return -1
        }
        val index = nextOut++
        ptsByIndex[index] = pts
        lastPts = pts
        return index
    }
    override fun lastOutputPtsUs() = lastPts
    override fun releaseOutputBuffer(index: Int, render: Boolean) {
        check(!released) { "used after release" }
        renders.add(ptsByIndex.getValue(index) to render)
    }
}

private fun waitFor(timeoutMs: Long = 3000, condition: () -> Boolean): Boolean {
    val end = System.currentTimeMillis() + timeoutMs
    while (System.currentTimeMillis() < end) {
        if (condition()) return true
        Thread.sleep(2)
    }
    return condition()
}

class DecoderTest {
    private val created = CopyOnWriteArrayList<FakeCodec>()
    private val count = AtomicInteger()
    private var failAttempts = emptySet<ConfigureAttempt>()
    private var capacity = 4096
    private val logs = CopyOnWriteArrayList<String>()
    private val decoder = Decoder(
        factory = { FakeCodec(count.incrementAndGet(), failAttempts, capacity).also { created.add(it) } },
        log = { logs.add(it) },
    )
    private val surface = Any()

    init {
        decoder.start()
    }

    @AfterTest
    fun tearDown() = decoder.shutdown()

    private fun recreate(w: Int = 1920, h: Int = 1080) = runBlocking { withTimeout(3000) { decoder.recreate(w, h).await() } }

    @Test
    fun recreateNeedsASurface() {
        assertFalse(recreate())
        assertTrue(created.isEmpty())
        assertEquals(EmitResult.ABANDON, decoder.tryQueueFrame(ByteArray(10), 10, 1, true))
    }

    @Test
    fun queuedFramesAreDecodedAndRendered() {
        decoder.setSurface(surface)
        assertTrue(recreate())
        val c = created.single()
        assertEquals(listOf("configure 1920x1080 ${ConfigureAttempt.SEQUENCE[0]}", "start"), c.events.toList())
        assertEquals(EmitResult.QUEUED, decoder.tryQueueFrame(ByteArray(100), 100, 42, true))
        assertTrue(waitFor { c.renders.contains(42L to true) })
        assertEquals(1, decoder.framesRendered.get())
    }

    @Test
    fun configureFallsBackOptionByOption() {
        failAttempts = ConfigureAttempt.SEQUENCE.take(2).toSet()
        decoder.setSurface(surface)
        assertTrue(recreate())
        // Each failed attempt used (and released) its own codec; the third one stuck.
        assertEquals(3, created.size)
        assertTrue(created[0].released && created[1].released && !created[2].released)
        assertTrue(created[2].events.first().endsWith(ConfigureAttempt.SEQUENCE[2].toString()))
        failAttempts = ConfigureAttempt.SEQUENCE.toSet()
        assertFalse(recreate()) // Nothing works: the session ends.
    }

    @Test
    fun noBufferAndAbandonResults() {
        decoder.setSurface(surface)
        capacity = 50
        assertTrue(recreate())
        val c = created.single()
        assertEquals(EmitResult.ABANDON, decoder.tryQueueFrame(ByteArray(100), 100, 1, false)) // Too big.
        c.freeInputs = 0
        assertEquals(EmitResult.NO_BUFFER, decoder.tryQueueFrame(ByteArray(10), 10, 2, false))
    }

    @Test
    fun aCodecErrorRecoversAndCountsAReset() {
        decoder.setSurface(surface)
        assertTrue(recreate())
        val c = created.single()
        c.failNextQueue = CodecError(true, "transient")
        assertEquals(EmitResult.ABANDON, decoder.tryQueueFrame(ByteArray(10), 10, 1, false))
        assertTrue(waitFor { decoder.codecResetCount.get() == 1L })
        assertEquals(1, created.size) // Recoverable: the same codec, stopped and reconfigured.
        assertTrue(c.events.containsAll(listOf("stop", "configure 1920x1080 ${ConfigureAttempt.SEQUENCE[0]}")))
        assertTrue(waitFor { decoder.tryQueueFrame(ByteArray(10), 10, 7, false) == EmitResult.QUEUED })

        // Not recoverable: release and recreate.
        c.failNextQueue = CodecError(false, "fatal")
        decoder.tryQueueFrame(ByteArray(10), 10, 8, false)
        assertTrue(waitFor { decoder.codecResetCount.get() == 2L && created.size == 2 })
        assertTrue(c.released)
    }

    @Test
    fun onlyTheNewestOutputIsRendered() {
        decoder.setSurface(surface)
        assertTrue(recreate())
        val c = created.single()
        c.gateOpen = false
        for (pts in 1L..3L) assertEquals(EmitResult.QUEUED, decoder.tryQueueFrame(ByteArray(10), 10, pts, false))
        c.gateOpen = true
        assertTrue(waitFor { c.renders.size == 3 })
        assertEquals(listOf(1L to false, 2L to false, 3L to true), c.renders.toList())
        assertEquals(2, decoder.framesSkipped.get())
    }

    @Test
    fun releaseIsAcknowledgedAndNothingRendersAfterIt() {
        decoder.setSurface(surface)
        assertTrue(recreate())
        val c = created.single()
        assertTrue(decoder.release(500))
        assertTrue(c.released) // FakeCodec fails any releaseOutputBuffer after this.
        assertEquals(EmitResult.ABANDON, decoder.tryQueueFrame(ByteArray(10), 10, 1, false))
        decoder.setSurface(null)
        assertFalse(recreate())
    }

    @Test
    fun flushIsAcknowledged() {
        assertFalse(runBlocking { decoder.flush().await() }) // Nothing running.
        decoder.setSurface(surface)
        assertTrue(recreate())
        assertTrue(runBlocking { decoder.flush().await() })
        assertTrue(created.single().events.contains("flush"))
    }

    @Test
    fun vendorKeysFollowTheApiLevel() {
        assertEquals(VENDOR_LOW_LATENCY_KEYS, vendorKeysToSet(30, null))
        assertEquals(listOf(VENDOR_LOW_LATENCY_KEYS[0]), vendorKeysToSet(31, setOf(VENDOR_LOW_LATENCY_KEYS[0], "other")))
        assertEquals(emptyList(), vendorKeysToSet(34, null))
    }
}
