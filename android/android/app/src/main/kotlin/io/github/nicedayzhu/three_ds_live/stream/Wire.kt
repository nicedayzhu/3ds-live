package io.github.nicedayzhu.three_ds_live.stream

import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Wire helpers for the 3DS Live protocol.
 *
 * All integers are little-endian (live/docs/PROTOCOL.md). Lengths are checked by
 * callers; these helpers only decode already-validated datagrams. The tags
 * themselves live in [Tags].
 */
object Wire {
    const val CHUNK = 1168
    /** Old 3DS wide-MTU fragment; the receiver only gets it after asking for it. */
    const val WIDE_CHUNK = 1336
    const val MAX_SCREEN_BYTES = 128000
    const val STRIPES = 4
    const val GRAY_STRIPES = 2
    const val ROWS = 15
    const val HEADER_R10 = 32
    /** Old 3DS top-only media header: the split header, so the payload starts later. */
    const val HEADER_GRAY = 36
    const val HEADER_R9A1 = 24
    const val RECORD_R9A1 = 175

    fun tag(data: ByteArray, length: Int): String =
        if (length < 4) "" else String(data, 0, 4, Charsets.US_ASCII)

    fun u32(data: ByteArray, offset: Int): Long =
        (data[offset].toLong() and 0xFF) or
            ((data[offset + 1].toLong() and 0xFF) shl 8) or
            ((data[offset + 2].toLong() and 0xFF) shl 16) or
            ((data[offset + 3].toLong() and 0xFF) shl 24)

    fun u16(data: ByteArray, offset: Int): Int =
        (data[offset].toInt() and 0xFF) or ((data[offset + 1].toInt() and 0xFF) shl 8)

    fun int(data: ByteArray, offset: Int): Int = u32(data, offset).toInt()

    fun putU32(buffer: ByteBuffer, value: Int) {
        buffer.order(ByteOrder.LITTLE_ENDIAN).putInt(value)
    }

    fun message(tag: String, vararg words: Int): ByteArray {
        val buffer = ByteBuffer.allocate(4 + words.size * 4).order(ByteOrder.LITTLE_ENDIAN)
        buffer.put(tag.toByteArray(Charsets.US_ASCII))
        for (word in words) buffer.putInt(word)
        return buffer.array()
    }

    /** The four-screen layout constants used when composing decoded frames. */
    const val TOP_WIDTH = 400
    const val TOP_HEIGHT = 240
    const val BOTTOM_WIDTH = 320
    const val BOTTOM_HEIGHT = 240

    /** Compact JPEG header emitted by the handheld (629-byte JPEGENC header omitted). */
    fun isCompactJpeg(data: ByteArray): Boolean =
        data.size >= 8 && tag(data, data.size) == Tags.COMPACT_JPEG

    fun compactWidth(data: ByteArray): Int = u16(data, 6)

    fun compactQuality(data: ByteArray): Int = data[5].toInt() and 0xFF

    fun isReferenceKey(data: ByteArray): Boolean =
        data.size >= 8 && tag(data, data.size) == Tags.ROW_KEY

    fun isFullJpeg(data: ByteArray): Boolean =
        data.size > 4 && (data[0].toInt() and 0xFF) == 0xFF && (data[1].toInt() and 0xFF) == 0xD8

    fun isDelta(data: ByteArray): Boolean = data.size >= 20 && tag(data, data.size) == Tags.ROW_DELTA

    fun isCompressedDelta(data: ByteArray): Boolean =
        data.size >= 20 && tag(data, data.size) == Tags.DICT_DELTA

    /** Keep memory bounded: a JPEG larger than the protocol limit is never valid. */
    fun validScreen(data: ByteArray?): Boolean =
        data != null && data.size in 12..MAX_SCREEN_BYTES
}
