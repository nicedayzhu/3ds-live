package io.github.nicedayzhu.three_ds_live.stream

/**
 * Wire tags for the 3DS Live protocol.
 *
 * This is the Kotlin mirror of `codec/include/live_wire.h`, which stays the
 * authority: that header is what the handheld and the Windows client send, and
 * `live/tests/native/test_live_wire.c` pins every byte. Keep the two files in
 * the same order, add the matching line in both, and update [TagsTest] with the
 * new bytes - a tag is protocol, so a typo has to fail a test, not a session.
 *
 * Naming follows the header: OFFER is the handheld announcing a capability, ACK
 * is the receiver answering it, REPORT is the handheld's diagnostics, and
 * DATA/PARITY are a media payload and its XOR stripe. Only the four characters
 * travel on the wire; the name here exists for the reader.
 */
object Tags {
    // ---- receiver -> handheld: configuration ---------------------------
    /** 20-byte config: session, request, fps, rate. Pre-split header. */
    const val CONFIG_LEGACY = "R6CF"

    /** 24-byte config: the above plus the combined-FEC flag. */
    const val CONFIG_BUDGET = "R10C"

    /** 24-byte config for a receiver that predates the quality word. */
    const val CONFIG_SPLIT = "R15C"

    /** 28/32-byte config: adds the JPEG quality and, in v2, the screen mask. */
    const val CONFIG_QUALITY = "R16C"

    // ---- receiver -> handheld: acknowledgements -------------------------
    /** Row reuse accepted: session, flags, reference sequence. */
    const val ROW_ACK = "R17A"

    /** Repair offered by the receiver, which can answer [REPAIR_NACK]. */
    const val REPAIR_ACK = "R19A"

    /** Repair request: session, sequence, timestamp, indices. */
    const val REPAIR_NACK = "R19N"

    /** Row dictionary accepted (combined FEC). */
    const val DICT_ACK = "R20A"

    /** Packet pacing request: session, on/off, mode. */
    const val PACING_CONFIG = "R21C"

    /** Screen mask: 1 top, 2 bottom, 3 both. Ignored by the Old 3DS module. */
    const val SCREEN_MASK = "R23C"

    /** Grayscale stream accepted; the payload word is the stream capability. */
    const val GRAY_ACK = "R28A"

    /** Receiver statistics: session, counters, delay. */
    const val FEEDBACK = "R3FB"

    // ---- handheld -> receiver: status and capability offers -------------
    /** 76-byte status, no audio. */
    const val STATUS = "R7ST"

    /** 108-byte status with the audio block. */
    const val STATUS_AUDIO = "R9ST"

    /** 68-byte status of the first generation, still decoded. */
    const val STATUS_LEGACY = "R3ST"

    /** Diagnostics burst: fourteen capture counters. */
    const val DIAGNOSTICS = "R13S"

    /** JPEG quality offer: session, 1, current target, elapsed ms. */
    const val QUALITY_OFFER = "R16S"

    /** Quality capability: the handheld knows the extra (Q70) level. */
    const val QUALITY_CAPABILITY = "R16Q"

    /** Row reuse can be enabled if the receiver acknowledges with [ROW_ACK]. */
    const val ROW_OFFER = "R17S"

    /** Row reuse and send diagnostics. */
    const val ROW_REPORT = "R17T"

    /** Repair service can be enabled if the receiver acknowledges with [REPAIR_ACK]. */
    const val REPAIR_OFFER = "R19S"

    /** Repair and send diagnostics. */
    const val REPAIR_REPORT = "R19T"

    /** Row dictionary available (only with combined FEC). */
    const val DICT_OFFER = "R20S"

    /** Pacing modes: session, 1, mode. */
    const val PACING_OFFER = "R21S"

    /** Pacing statistics: a fixed 192-byte table. */
    const val PACING_REPORT = "R21T"

    /** The Old 3DS grayscale stream: a top-only single-component JPEG. */
    const val GRAY_OFFER = "R28S"

    /** End of stream: session, 1. */
    const val STREAM_END = "R33E"

    /** Timing-build marker datagram emitted right after a status burst. */
    const val TIMING_MARKER = "R12D"

    // ---- handheld -> receiver: media ------------------------------------
    /** Both screens in one stream: data and parity. */
    const val PAIR_DATA = "R10P"
    const val PAIR_PARITY = "R10F"

    /** One screen per stream (32-byte header): data and parity. */
    const val SINGLE_DATA = "R3P2"
    const val SINGLE_PARITY = "R3F2"

    /**
     * Old 3DS grayscale JPEG with the 36-byte split header: data and parity.
     * The lower-panel size and timestamp words are both zero, so the payload
     * starts at byte 36.
     */
    const val GRAY_DATA = "R28P"
    const val GRAY_PARITY = "R28F"

    /** The same stream with the 1336-byte fragment used by the wide MTU. */
    const val GRAY_WIDE_DATA = "R28W"
    const val GRAY_WIDE_PARITY = "R28Y"

    /** Repair answer to a [REPAIR_NACK]: the requested fragments only. */
    const val REPAIR_DATA = "R19P"

    /** Row reuse: full reference rows and the delta that follows one. */
    const val ROW_KEY = "R17K"
    const val ROW_DELTA = "R17D"

    /** Row dictionary delta (combined FEC). */
    const val DICT_DELTA = "R20D"

    /** Headerless-scan JPEG whose tables come from the fixed wire header. */
    const val COMPACT_JPEG = "R8J1"

    /** One ADPCM audio datagram: session, sequence, timestamp, format. */
    const val AUDIO = "R9A1"

    // ---- handheld -> receiver: legacy streams ---------------------------
    const val TOP_TILE_DATA = "R15P"
    const val TOP_TILE_PARITY = "R15F"
    const val SMOOTH_TILE_DATA = "R26P"
    const val SMOOTH_TILE_PARITY = "R26F"
    const val NATIVE_TILE_DATA = "R27P"
    const val NATIVE_TILE_PARITY = "R27F"
    const val GRAY_MID_DATA = "R31P"
    const val GRAY_MID_PARITY = "R31F"
    const val GRAY_FAST_DATA = "R32P"
    const val GRAY_FAST_PARITY = "R32F"
    const val LEGACY_PAIR_DATA = "R3LP"

    // ---- legacy offers and acknowledgements -----------------------------
    const val HALF_JPEG_ACK = "R24A"
    const val PACKED_TILE_ACK = "R25A"
    const val PACKED_TILE_OFFER = "R25S"
    const val SMOOTH_TILE_ACK = "R26A"
    const val SMOOTH_TILE_OFFER = "R26S"
    const val NATIVE_TILE_ACK = "R27A"
    const val NATIVE_TILE_OFFER = "R27S"
    const val GRAY_MID_ACK = "R31A"
    const val GRAY_MID_OFFER = "R31S"
    const val GRAY_FAST_ACK = "R32A"
    const val GRAY_FAST_OFFER = "R32S"
    const val TOP_TILE_OFFER = "R15S"

    // ---- legacy payload magics ------------------------------------------
    const val TILE_RAW = "LTC1"
    const val TILE_PACKED = "LTCZ"
    const val GRAY_TILE_SMOOTH = "LTG1"
    const val GRAY_TILE_NATIVE = "LTG2"

    // ---- discovery ------------------------------------------------------
    /** Broadcast probe from the handheld. */
    const val DISCOVERY_PROBE = "3DLS"

    /** Receiver invitation, answered with the same probe shape. */
    const val DISCOVERY_INVITE = "3DLP"

    /** Receiver's answer to a probe: it names the receiving socket. */
    const val DISCOVERY_ANSWER = "3DLA"
}
