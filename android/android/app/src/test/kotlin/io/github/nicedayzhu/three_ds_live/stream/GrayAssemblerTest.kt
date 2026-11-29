package io.github.nicedayzhu.three_ds_live.stream

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class GrayAssemblerTest {
    private class Recorder {
        val completed = ArrayList<GrayAssembler.Frame>()
        var incomplete = 0
        val assembler = GrayAssembler(
            onComplete = { completed.add(it) },
            onIncomplete = { _, _ -> incomplete++ },
        )
    }

    private fun datagram(
        tag: String,
        seq: Int,
        total: Int,
        index: Int,
        payload: ByteArray,
        fps: Int = 30,
        session: Int = 0x51,
        bottomLength: Int = 0,
        lowerTimestamp: Int = 0,
    ): ByteArray {
        val header = Wire.message(tag, session, seq, 33333, total, bottomLength, index, fps, lowerTimestamp)
        val out = ByteArray(header.size + payload.size)
        System.arraycopy(header, 0, out, 0, header.size)
        System.arraycopy(payload, 0, out, header.size, payload.size)
        return out
    }

    private fun payload(size: Int, seed: Int): ByteArray =
        ByteArray(size) { ((it * 31 + seed) and 0xFF).toByte() }

    @Test
    fun completesOutOfOrderFragments() {
        val recorder = Recorder()
        val total = Wire.CHUNK * 2 + 500
        val fragments = listOf(payload(Wire.CHUNK, 1), payload(Wire.CHUNK, 2), payload(500, 3))
        val parts = fragments.mapIndexed { i, data ->
            datagram(Tags.GRAY_DATA, 7, total, i, data)
        }
        assertTrue(recorder.assembler.submit(parts[2], parts[2].size, 0))
        assertEquals(0, recorder.completed.size)
        assertTrue(recorder.assembler.submit(parts[0], parts[0].size, 0))
        assertTrue(recorder.assembler.submit(parts[1], parts[1].size, 0))
        assertEquals(1, recorder.completed.size)
        val frame = recorder.completed[0]
        assertEquals(7, frame.seq)
        assertEquals(30, frame.fps)
        assertEquals(total, frame.jpeg.size)
        assertArrayEquals(fragments[1], frame.jpeg.copyOfRange(Wire.CHUNK, Wire.CHUNK * 2))
    }

    @Test
    fun recoversOneHoleFromParity() {
        val recorder = Recorder()
        val total = Wire.CHUNK * 3
        val fragments = listOf(payload(Wire.CHUNK, 4), payload(Wire.CHUNK, 5), payload(Wire.CHUNK, 6))
        // Stripe 0 covers fragments 0 and 2; the sender XORs them into one chunk.
        val stripe = ByteArray(Wire.CHUNK) { i ->
            (fragments[0][i].toInt() xor fragments[2][i].toInt()).toByte()
        }
        assertTrue(
            recorder.assembler.submit(
                datagram(Tags.GRAY_DATA, 9, total, 0, fragments[0]), 36 + Wire.CHUNK, 0,
            ),
        )
        assertTrue(
            recorder.assembler.submit(
                datagram(Tags.GRAY_DATA, 9, total, 1, fragments[1]), 36 + Wire.CHUNK, 0,
            ),
        )
        assertTrue(
            recorder.assembler.submit(
                datagram(Tags.GRAY_PARITY, 9, total, 0, stripe), 36 + Wire.CHUNK, 0,
            ),
        )
        assertEquals(1, recorder.completed.size)
        assertArrayEquals(fragments[2], recorder.completed[0].jpeg.copyOfRange(Wire.CHUNK * 2, total))
        assertEquals(1L, recorder.assembler.recoveredChunks)
    }

    @Test
    fun rejectsALowerPanelOrTimestamp() {
        val recorder = Recorder()
        val data = payload(64, 7)
        assertFalse(
            recorder.assembler.submit(
                datagram(Tags.GRAY_DATA, 3, 64, 0, data, bottomLength = 12), 36 + 64, 0,
            ),
        )
        assertFalse(
            recorder.assembler.submit(
                datagram(Tags.GRAY_DATA, 4, 64, 0, data, lowerTimestamp = 1), 36 + 64, 0,
            ),
        )
        assertEquals(0, recorder.completed.size)
    }

    @Test
    fun rejectsWrongLengthsAndFps() {
        val recorder = Recorder()
        val data = payload(64, 8)
        // A fragment that is not the declared length cannot be trusted.
        assertFalse(
            recorder.assembler.submit(datagram(Tags.GRAY_DATA, 5, 65, 0, data), 36 + 64, 0),
        )
        // 24 FPS is not a gray cadence.
        assertFalse(
            recorder.assembler.submit(datagram(Tags.GRAY_DATA, 5, 64, 0, data, fps = 24), 36 + 64, 0),
        )
        // Parity without a data header has nothing to attach to.
        assertFalse(
            recorder.assembler.submit(
                datagram(Tags.GRAY_PARITY, 6, 64, 0, payload(Wire.CHUNK, 9)), 36 + Wire.CHUNK, 0,
            ),
        )
        assertEquals(0, recorder.completed.size)
    }

    @Test
    fun ignoresRepeatedCompletedFrames() {
        val recorder = Recorder()
        val part = datagram(Tags.GRAY_DATA, 11, 64, 0, payload(64, 10))
        assertTrue(recorder.assembler.submit(part, part.size, 0))
        assertEquals(1, recorder.completed.size)
        assertFalse(recorder.assembler.submit(part, part.size, 0))
        assertEquals(1, recorder.completed.size)
    }

    @Test
    fun dropsStalePartials() {
        val recorder = Recorder()
        val part = datagram(Tags.GRAY_DATA, 12, Wire.CHUNK * 2, 0, payload(Wire.CHUNK, 11))
        assertTrue(recorder.assembler.submit(part, part.size, 0))
        recorder.assembler.poll(2_000_000_000L)
        assertEquals(1, recorder.incomplete)
        assertEquals(0, recorder.completed.size)
    }
}
