package dev.lanrd.client.crypto

import dev.lanrd.client.protocol.REPLAY_WINDOW

/**
 * Anti-replay window over 64-bit sequence numbers (PLAN.md 5.4, 7.2; PROTOCOL.md section 5), with
 * the same semantics as common/include/lanrd/replay_window.h. Sequence numbers are u64 held in a
 * Long and compared unsigned.
 *
 * Accepts each seq at most once, and rejects anything [SIZE] or more behind the newest accepted
 * seq. check() has no side effects; commit() records a seq and must only be called after the
 * packet authenticated. One window per key, owned by one thread.
 */
class ReplayWindow {
    private val bits = LongArray(SIZE / 64)

    /** The newest committed seq (meaningless while [isEmpty]). */
    var newest: Long = 0
        private set

    var isEmpty: Boolean = true
        private set

    /** True if [seq] would be accepted: newer than everything so far, or in the window and unseen. */
    fun check(seq: Long): Boolean {
        if (isEmpty || java.lang.Long.compareUnsigned(seq, newest) > 0) return true
        if (java.lang.Long.compareUnsigned(newest - seq, SIZE.toLong()) >= 0) {
            return false // Too old to tell whether it was seen.
        }
        return !test(seq)
    }

    /**
     * Records [seq] as seen. Call only after check(seq) returned true and the packet authenticated;
     * committing a rejected seq is a no-op.
     */
    fun commit(seq: Long) {
        if (!check(seq)) return
        if (isEmpty) {
            bits.fill(0)
            newest = seq
            isEmpty = false
        } else if (java.lang.Long.compareUnsigned(seq, newest) > 0) {
            // Slide the window forward: forget the seqs that fall out of it, which share bit
            // positions with the new seqs (newest, seq].
            val advance = seq - newest
            if (java.lang.Long.compareUnsigned(advance, SIZE.toLong()) >= 0) {
                bits.fill(0)
            } else {
                // Counted loop, so seq == 2^64 - 1 can't overflow the bound.
                for (i in 1..advance.toInt()) clear(newest + i)
            }
            newest = seq
        }
        set(seq)
    }

    fun reset() {
        bits.fill(0)
        newest = 0
        isEmpty = true
    }

    private fun word(seq: Long): Int = ((seq and (SIZE - 1).toLong()) ushr 6).toInt()

    private fun mask(seq: Long): Long = 1L shl (seq and 63).toInt()

    private fun test(seq: Long): Boolean = (bits[word(seq)] and mask(seq)) != 0L

    private fun set(seq: Long) {
        bits[word(seq)] = bits[word(seq)] or mask(seq)
    }

    private fun clear(seq: Long) {
        bits[word(seq)] = bits[word(seq)] and mask(seq).inv()
    }

    companion object {
        const val SIZE: Int = REPLAY_WINDOW

        init {
            check(SIZE % 64 == 0 && SIZE and (SIZE - 1) == 0) { "window must be a power of two" }
        }
    }
}

enum class OpenResult {
    OK,

    /** Duplicate or too old: dropped before decryption. */
    REPLAYED,

    /** Tag mismatch: dropped; the window is unchanged. */
    AUTH_FAILED,
}

/**
 * The receiver order from PLAN.md 5.4: window.check(seq), then AEAD open, then window.commit(seq)
 * only if open succeeded. The plaintext (sealedLen - 16 bytes) goes to out[outOff].
 */
fun openWithReplay(
    window: ReplayWindow,
    channel: AeadChannel,
    seq: Long,
    aad: ByteArray, aadOff: Int, aadLen: Int,
    sealed: ByteArray, sealedOff: Int, sealedLen: Int,
    out: ByteArray, outOff: Int,
): OpenResult {
    if (!window.check(seq)) return OpenResult.REPLAYED
    if (!channel.open(seq, aad, aadOff, aadLen, sealed, sealedOff, sealedLen, out, outOff)) {
        return OpenResult.AUTH_FAILED
    }
    window.commit(seq)
    return OpenResult.OK
}
