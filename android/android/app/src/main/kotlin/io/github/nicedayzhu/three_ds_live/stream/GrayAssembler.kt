package io.github.nicedayzhu.three_ds_live.stream

/**
 * Reassembles the Old 3DS grayscale stream.
 *
 * R28P carries one top-only JPEG in 1168-byte fragments (1336 when the receiver
 * asked for the wide MTU); the split header has no lower panel, so its size and
 * timestamp words are both zero and the payload starts at byte 36. R28F adds two
 * XOR stripes, one per fragment parity, and a stripe with a single hole is
 * recovered the same way [Assembler] recovers R10F.
 *
 * The handheld only offers R19S on the New 3DS, so a gray stream has no repair
 * channel: an incomplete frame is simply dropped and counted.
 */
class GrayAssembler(
    private val onComplete: (Frame) -> Unit,
    private val onIncomplete: (seq: Int, missing: Int) -> Unit,
) {
    class Frame(
        val seq: Int,
        val pts: Long,
        val fps: Int,
        val jpeg: ByteArray,
        val completeAtNanos: Long,
    )

    private class Partial(
        val seq: Int,
        val pts: Long,
        val fps: Int,
        val total: Int,
        val chunk: Int,
        var lastProgress: Long,
    ) {
        val chunks = arrayOfNulls<ByteArray>((total + chunk - 1) / chunk)
        val parity = arrayOfNulls<ByteArray>(Wire.GRAY_STRIPES)
        var received = 0
    }

    private val partials = LinkedHashMap<Int, Partial>()
    private val completedRing = ArrayDeque<Int>()

    var framesCompleted = 0L
        private set
    var framesFailed = 0L
        private set
    var recoveredChunks = 0L
        private set

    fun reset() {
        partials.clear()
        completedRing.clear()
        framesCompleted = 0
        framesFailed = 0
        recoveredChunks = 0
    }

    /** Accepts one R28P/R28F/R28W/R28Y datagram; returns true when it was consumed. */
    fun submit(packet: ByteArray, length: Int, now: Long): Boolean {
        if (length < Wire.HEADER_GRAY) return false
        val tag = Wire.tag(packet, length)
        val wide = tag == Tags.GRAY_WIDE_DATA || tag == Tags.GRAY_WIDE_PARITY
        val parity = tag == Tags.GRAY_PARITY || tag == Tags.GRAY_WIDE_PARITY
        if (!wide && !parity && tag != Tags.GRAY_DATA) return false
        val chunk = if (wide) Wire.WIDE_CHUNK else Wire.CHUNK
        val seq = Wire.int(packet, 8)
        val pts = Wire.u32(packet, 12)
        val total = Wire.int(packet, 16)
        val bottomLength = Wire.int(packet, 20)
        val index = Wire.int(packet, 24)
        val fps = Wire.int(packet, 28)
        val lowerTimestamp = Wire.int(packet, 32)
        // A grayscale frame has no lower panel: both words must be zero, and the
        // payload then starts at byte 36 exactly as the sender writes it.
        if (total !in 12..Wire.MAX_SCREEN_BYTES) return false
        if (bottomLength != 0 || lowerTimestamp != 0) return false
        if (fps !in SUPPORTED_FPS) return false
        if (index < 0) return false
        if (completedRing.contains(seq)) return false
        val payloadLength = length - Wire.HEADER_GRAY
        if (payloadLength <= 0) return false

        var partial = partials[seq]
        if (partial == null) {
            if (parity) return false // parity without a data header has nothing to attach to
            partial = Partial(seq, pts, fps, total, chunk, now)
            partials[seq] = partial
            trim(now)
        } else if (partial.total != total || partial.chunk != chunk) {
            return false
        }

        if (parity) {
            if (index >= Wire.GRAY_STRIPES || payloadLength != chunk) return false
            if (partial.parity[index] == null) {
                partial.parity[index] = packet.copyOfRange(Wire.HEADER_GRAY, length)
                recover(partial, index, now)
            }
        } else {
            val expected = expectedLength(partial, index)
            if (index >= partial.chunks.size || payloadLength != expected) return false
            if (partial.chunks[index] == null) {
                partial.chunks[index] = packet.copyOfRange(Wire.HEADER_GRAY, length)
                partial.received++
                partial.lastProgress = now
                recover(partial, index % Wire.GRAY_STRIPES, now)
            }
        }
        finishIfComplete(partial, now)
        return true
    }

    /** Drops partials that stopped making progress; call once per engine tick. */
    fun poll(now: Long) {
        val expired = partials.values.filter { now - it.lastProgress > 1_000_000_000L }
        for (partial in expired) {
            framesFailed++
            onIncomplete(partial.seq, partial.chunks.size - partial.received)
            partials.remove(partial.seq)
        }
    }

    fun hasRecent(seq: Int): Boolean = completedRing.contains(seq)

    private fun expectedLength(partial: Partial, index: Int): Int {
        val remaining = partial.total - index * partial.chunk
        return if (remaining > partial.chunk) partial.chunk else remaining
    }

    private fun recover(partial: Partial, stripe: Int, now: Long) {
        val parity = partial.parity[stripe] ?: return
        var missing = -1
        for (i in partial.chunks.indices) {
            if (i % Wire.GRAY_STRIPES != stripe) continue
            if (partial.chunks[i] == null) {
                if (missing >= 0) return // two holes in one stripe cannot be recovered
                missing = i
            }
        }
        if (missing < 0) return
        val recovered = parity.copyOf()
        for (i in partial.chunks.indices) {
            if (i == missing || i % Wire.GRAY_STRIPES != stripe) continue
            val chunk = partial.chunks[i] ?: continue
            for (b in chunk.indices) recovered[b] = (recovered[b].toInt() xor chunk[b].toInt()).toByte()
        }
        val expected = expectedLength(partial, missing)
        if (expected <= 0 || expected > recovered.size) return
        partial.chunks[missing] = recovered.copyOf(expected)
        partial.received++
        recoveredChunks++
        partial.lastProgress = now
    }

    private fun finishIfComplete(partial: Partial, now: Long) {
        if (partial.received < partial.chunks.size) return
        val jpeg = ByteArray(partial.total)
        var offset = 0
        for (chunk in partial.chunks) {
            val data = chunk ?: return
            System.arraycopy(data, 0, jpeg, offset, data.size)
            offset += data.size
        }
        if (offset != partial.total) return
        framesCompleted++
        partials.remove(partial.seq)
        completedRing.addLast(partial.seq)
        while (completedRing.size > 32) completedRing.removeFirst()
        onComplete(Frame(partial.seq, partial.pts, partial.fps, jpeg, now))
    }

    private fun trim(now: Long) {
        val deadline = now - 1_000_000_000L
        val iterator = partials.entries.iterator()
        while (iterator.hasNext()) {
            val entry = iterator.next()
            if (entry.value.lastProgress < deadline) {
                framesFailed++
                onIncomplete(entry.key, entry.value.chunks.size - entry.value.received)
                iterator.remove()
            }
        }
        while (partials.size > 4) {
            val oldest = partials.entries.minByOrNull { it.value.lastProgress } ?: break
            framesFailed++
            onIncomplete(oldest.key, oldest.value.chunks.size - oldest.value.received)
            partials.remove(oldest.key)
        }
    }

    private companion object {
        /** The gray stream negotiates 30 FPS; the other two are the older modes. */
        val SUPPORTED_FPS = intArrayOf(15, 20, 30)
    }
}
