package io.github.nicedayzhu.three_ds_live.stream

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/**
 * The four-byte tags are the protocol.
 *
 * `codec/include/live_wire.h` is the authority and `live/tests/native/
 * test_live_wire.c` pins the same bytes on the handheld side; this test repeats
 * them on purpose so a Kotlin rename cannot quietly change what travels on the
 * wire.
 */
class TagsTest {
    @Test
    fun everyTagMatchesTheDocumentedBytes() {
        val expected = mapOf(
            Tags.CONFIG_LEGACY to "R6CF",
            Tags.CONFIG_BUDGET to "R10C",
            Tags.CONFIG_SPLIT to "R15C",
            Tags.CONFIG_QUALITY to "R16C",
            Tags.ROW_ACK to "R17A",
            Tags.REPAIR_ACK to "R19A",
            Tags.REPAIR_NACK to "R19N",
            Tags.DICT_ACK to "R20A",
            Tags.PACING_CONFIG to "R21C",
            Tags.SCREEN_MASK to "R23C",
            Tags.GRAY_ACK to "R28A",
            Tags.FEEDBACK to "R3FB",
            Tags.STATUS to "R7ST",
            Tags.STATUS_AUDIO to "R9ST",
            Tags.STATUS_LEGACY to "R3ST",
            Tags.DIAGNOSTICS to "R13S",
            Tags.QUALITY_OFFER to "R16S",
            Tags.QUALITY_CAPABILITY to "R16Q",
            Tags.ROW_OFFER to "R17S",
            Tags.ROW_REPORT to "R17T",
            Tags.REPAIR_OFFER to "R19S",
            Tags.REPAIR_REPORT to "R19T",
            Tags.DICT_OFFER to "R20S",
            Tags.PACING_OFFER to "R21S",
            Tags.PACING_REPORT to "R21T",
            Tags.GRAY_OFFER to "R28S",
            Tags.STREAM_END to "R33E",
            Tags.TIMING_MARKER to "R12D",
            Tags.PAIR_DATA to "R10P",
            Tags.PAIR_PARITY to "R10F",
            Tags.SINGLE_DATA to "R3P2",
            Tags.SINGLE_PARITY to "R3F2",
            Tags.GRAY_DATA to "R28P",
            Tags.GRAY_PARITY to "R28F",
            Tags.GRAY_WIDE_DATA to "R28W",
            Tags.GRAY_WIDE_PARITY to "R28Y",
            Tags.REPAIR_DATA to "R19P",
            Tags.ROW_KEY to "R17K",
            Tags.ROW_DELTA to "R17D",
            Tags.DICT_DELTA to "R20D",
            Tags.COMPACT_JPEG to "R8J1",
            Tags.AUDIO to "R9A1",
            Tags.TOP_TILE_DATA to "R15P",
            Tags.TOP_TILE_PARITY to "R15F",
            Tags.SMOOTH_TILE_DATA to "R26P",
            Tags.SMOOTH_TILE_PARITY to "R26F",
            Tags.NATIVE_TILE_DATA to "R27P",
            Tags.NATIVE_TILE_PARITY to "R27F",
            Tags.GRAY_MID_DATA to "R31P",
            Tags.GRAY_MID_PARITY to "R31F",
            Tags.GRAY_FAST_DATA to "R32P",
            Tags.GRAY_FAST_PARITY to "R32F",
            Tags.LEGACY_PAIR_DATA to "R3LP",
            Tags.HALF_JPEG_ACK to "R24A",
            Tags.PACKED_TILE_ACK to "R25A",
            Tags.PACKED_TILE_OFFER to "R25S",
            Tags.SMOOTH_TILE_ACK to "R26A",
            Tags.SMOOTH_TILE_OFFER to "R26S",
            Tags.NATIVE_TILE_ACK to "R27A",
            Tags.NATIVE_TILE_OFFER to "R27S",
            Tags.GRAY_MID_ACK to "R31A",
            Tags.GRAY_MID_OFFER to "R31S",
            Tags.GRAY_FAST_ACK to "R32A",
            Tags.GRAY_FAST_OFFER to "R32S",
            Tags.TOP_TILE_OFFER to "R15S",
            Tags.TILE_RAW to "LTC1",
            Tags.TILE_PACKED to "LTCZ",
            Tags.GRAY_TILE_SMOOTH to "LTG1",
            Tags.GRAY_TILE_NATIVE to "LTG2",
            Tags.DISCOVERY_PROBE to "3DLS",
            Tags.DISCOVERY_INVITE to "3DLP",
            Tags.DISCOVERY_ANSWER to "3DLA",
        )
        for ((tag, bytes) in expected) {
            assertEquals("tag $tag", 4, tag.length)
            assertEquals(bytes, tag)
        }
    }

    @Test
    fun messageAndTagRoundTrip() {
        val datagram = Wire.message(Tags.GRAY_DATA, 0x1111, 0x2222)
        assertEquals(12, datagram.size)
        assertEquals(Tags.GRAY_DATA, Wire.tag(datagram, datagram.size))
        assertEquals(0x1111, Wire.int(datagram, 4))
        assertEquals(0x2222L, Wire.u32(datagram, 8))
    }

    @Test
    fun payloadChecksUseTheNamedTags() {
        assertTrue(Wire.isCompactJpeg(Wire.message(Tags.COMPACT_JPEG, 0, 0)))
        assertFalse(Wire.isCompactJpeg(Wire.message(Tags.PAIR_DATA, 0, 0)))
        assertTrue(Wire.isReferenceKey(Wire.message(Tags.ROW_KEY, 0, 0)))
        assertTrue(Wire.isDelta(Wire.message(Tags.ROW_DELTA, 0, 0, 0, 0, 0)))
        assertTrue(Wire.isCompressedDelta(Wire.message(Tags.DICT_DELTA, 0, 0, 0, 0, 0)))
        assertTrue(Wire.validScreen(ByteArray(64)))
        assertFalse(Wire.validScreen(ByteArray(Wire.MAX_SCREEN_BYTES + 1)))
    }
}
