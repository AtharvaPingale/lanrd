package dev.lanrd.client.input

import dev.lanrd.client.crypto.AeadChannel
import dev.lanrd.client.media.DatagramOut
import dev.lanrd.client.protocol.CLIENT_UDP_HEADER_SIZE
import dev.lanrd.client.protocol.Channel
import dev.lanrd.client.protocol.ClientKind
import dev.lanrd.client.protocol.GCM_TAG
import dev.lanrd.client.protocol.INPUT_PLAINTEXT_SIZE
import dev.lanrd.client.protocol.encodeMouseAbs
import dev.lanrd.client.protocol.encodeScroll
import dev.lanrd.client.protocol.writeClientUdpHeader
import java.io.IOException
import java.util.concurrent.Semaphore
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.atomic.AtomicLong

/**
 * InputSender (PLAN.md 6.2.9): MOUSE_ABS and SCROLL over UDP, sealed with K_input. Only the
 * newest MOUSE_ABS is kept (an atomic plus a signal), and SCROLL accumulates between sends, so a
 * busy finger never queues stale moves. [drain] is the input-tx thread's whole job and is
 * JVM-tested without the thread.
 */
class InputSenderCore(inputKey: ByteArray, private val out: DatagramOut) {
    private val sealer = AeadChannel(inputKey, Channel.INPUT)
    private val plain = ByteArray(INPUT_PLAINTEXT_SIZE)
    private val datagram = ByteArray(CLIENT_UDP_HEADER_SIZE + INPUT_PLAINTEXT_SIZE + GCM_TAG)
    private var seq = 0L // K_input counter: owned by input-tx.

    private val latestMove = AtomicLong(NONE)
    private val scrollX = AtomicInteger()
    private val scrollY = AtomicInteger()

    @Volatile var sent = 0L
        private set
    @Volatile var sendErrors = 0L
        private set

    /** Any thread: replace the pending move. */
    fun move(x: Int, y: Int) = latestMove.set((x.toLong() shl 16) or y.toLong())

    /** Any thread: add to the pending scroll. */
    fun scroll(dx: Int, dy: Int) {
        scrollX.addAndGet(dx)
        scrollY.addAndGet(dy)
    }

    /** input-tx: send the newest move and the accumulated scroll, if any. */
    fun drain() {
        val m = latestMove.getAndSet(NONE)
        if (m != NONE) {
            encodeMouseAbs((m shr 16).toInt(), (m and 0xFFFF).toInt(), plain, 0)
            send()
        }
        val dx = takeI16(scrollX)
        val dy = takeI16(scrollY)
        if (dx != 0 || dy != 0) {
            encodeScroll(dx, dy, plain, 0)
            send()
        }
    }

    /** Takes what fits in an i16 and leaves the rest for the next send. */
    private fun takeI16(a: AtomicInteger): Int {
        while (true) {
            val v = a.get()
            val take = v.coerceIn(Short.MIN_VALUE.toInt(), Short.MAX_VALUE.toInt())
            if (a.compareAndSet(v, v - take)) return take
        }
    }

    private fun send() {
        val s = seq++
        writeClientUdpHeader(datagram, 0, ClientKind.INPUT, s)
        sealer.seal(s, datagram, 0, CLIENT_UDP_HEADER_SIZE, plain, 0, INPUT_PLAINTEXT_SIZE, datagram, CLIENT_UDP_HEADER_SIZE)
        try {
            out.write(datagram, 0, datagram.size)
            sent++
        } catch (e: IOException) {
            sendErrors++ // Includes PortUnreachableException; the next event tries again.
        }
    }

    private companion object {
        const val NONE = -1L
    }
}

/** The input-tx thread around [InputSenderCore]. */
class InputSender(private val core: InputSenderCore) {
    private val signal = Semaphore(0)
    @Volatile private var running = false
    private var thread: Thread? = null

    fun start() {
        running = true
        thread = Thread({
            while (running) {
                if (signal.tryAcquire(100, TimeUnit.MILLISECONDS)) {
                    signal.drainPermits()
                    core.drain()
                }
            }
        }, "input-tx").apply {
            priority = Thread.MAX_PRIORITY
            start()
        }
    }

    fun move(x: Int, y: Int) {
        core.move(x, y)
        signal.release()
    }

    fun scroll(dx: Int, dy: Int) {
        core.scroll(dx, dy)
        signal.release()
    }

    fun stop() {
        running = false
        signal.release()
        thread?.join(500)
    }
}
