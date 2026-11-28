#ifndef LIVE_WIRE_H
#define LIVE_WIRE_H
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

/*
 * Wire tags.
 *
 * Every datagram starts with a four-byte ASCII tag and continues with
 * little-endian u32 words; live/docs/PROTOCOL.md is authoritative for the
 * layouts. These tags used to be spelled out at every call site, which made
 * the protocol read like a soup of "R23C" strings. This header is the only
 * place in C or C++ where a tag is written down, and everything else uses
 * the name.
 *
 * The string is the wire format: do not change the bytes. A host test
 * (live/tests/native/test_live_wire.c) spells every tag out a second time,
 * so an accidental edit fails the test run instead of the next hardware
 * session.
 *
 * Naming: <what it does>. _OFFER is the handheld announcing a capability,
 * _ACK the receiver answering it, _REPORT is the handheld's diagnostics,
 * _DATA/_PARITY are media payload and its FEC stripe. The legacy section
 * keeps formats that no current build sends; they are decoded for
 * compatibility and must not be extended.
 */

/* ---- receiver -> handheld: configuration ----------------------------- */
/* 20-byte config: session, request, fps, rate. Pre-split header. */
#define LIVE_TAG_CONFIG_LEGACY "R6CF"
/* 24-byte config: the above plus the combined-FEC flag. */
#define LIVE_TAG_CONFIG_BUDGET "R10C"
/* 24-byte config for a receiver that predates the quality word. */
#define LIVE_TAG_CONFIG_SPLIT "R15C"
/* 28/32-byte config: adds the JPEG quality and, in v2, the screen mask. */
#define LIVE_TAG_CONFIG_QUALITY "R16C"

/* ---- receiver -> handheld: acknowledgements --------------------------- */
/* Row reuse accepted: session, flags, reference sequence. */
#define LIVE_TAG_ROW_ACK "R17A"
/* Repair offered by the receiver, which can answer R19N. */
#define LIVE_TAG_REPAIR_ACK "R19A"
/* Repair request: session, sequence, timestamp, indices. */
#define LIVE_TAG_REPAIR_NACK "R19N"
/* Row dictionary accepted (combined FEC). */
#define LIVE_TAG_DICT_ACK "R20A"
/* Packet pacing request: session, on/off, mode. */
#define LIVE_TAG_PACING_CONFIG "R21C"
/* Screen mask: 1 top, 2 bottom, 3 both. Ignored by the Old 3DS module. */
#define LIVE_TAG_SCREEN_MASK "R23C"
/* Grayscale stream accepted; the payload word is the stream capability. */
#define LIVE_TAG_GRAY_ACK "R28A"
/* Receiver statistics: session, counters, delay. */
#define LIVE_TAG_FEEDBACK "R3FB"

/* ---- receiver -> handheld: legacy acknowledgements -------------------- */
#define LIVE_TAG_HALF_JPEG_ACK "R24A"	/* sampled colour JPEG, 200x120 */
#define LIVE_TAG_PACKED_TILE_ACK "R25A" /* LTCZ compressed tile */
#define LIVE_TAG_SMOOTH_TILE_ACK "R26A" /* LTG1 200x120 gray tile */
#define LIVE_TAG_NATIVE_TILE_ACK "R27A" /* LTG2 native gray tile */
#define LIVE_TAG_GRAY_MID_ACK "R31A"	/* 250x150 gray */
#define LIVE_TAG_GRAY_FAST_ACK "R32A"	/* 250x150 gray, 6-bit */

/* ---- handheld -> receiver: status and capability offers -------------- */
/* 76-byte status, no audio. */
#define LIVE_TAG_STATUS "R7ST"
/* 108-byte status with the audio block. */
#define LIVE_TAG_STATUS_AUDIO "R9ST"
/* 68-byte status of the first generation, still decoded. */
#define LIVE_TAG_STATUS_LEGACY "R3ST"
/* Diagnostics burst: fourteen capture counters. */
#define LIVE_TAG_DIAGNOSTICS "R13S"
/* JPEG quality offer: session, 1, current target, elapsed ms. */
#define LIVE_TAG_QUALITY_OFFER "R16S"
/* Quality capability: the handheld knows the extra (Q70) level. */
#define LIVE_TAG_QUALITY_CAPABILITY "R16Q"
/* Row reuse can be enabled if the receiver acknowledges with R17A. */
#define LIVE_TAG_ROW_OFFER "R17S"
/* Row reuse and send diagnostics. */
#define LIVE_TAG_ROW_REPORT "R17T"
/* Repair service can be enabled if the receiver acknowledges with R19A. */
#define LIVE_TAG_REPAIR_OFFER "R19S"
/* Repair and send diagnostics. */
#define LIVE_TAG_REPAIR_REPORT "R19T"
/* Row dictionary available (only with combined FEC). */
#define LIVE_TAG_DICT_OFFER "R20S"
/* Pacing modes: session, 1, mode. */
#define LIVE_TAG_PACING_OFFER "R21S"
/* Pacing statistics: a fixed 192-byte table. */
#define LIVE_TAG_PACING_REPORT "R21T"
/* The only Old 3DS frame format: a 400x240 single-component JPEG. */
#define LIVE_TAG_GRAY_OFFER "R28S"
/* End of stream: session, 1. */
#define LIVE_TAG_STREAM_END "R33E"
/* Timing-build marker datagram emitted right after a status burst. */
#define LIVE_TAG_TIMING_MARKER "R12D"
/* Legacy capability offers, answered by the matching *_ACK above. */
#define LIVE_TAG_TOP_TILE_OFFER "R15S"
#define LIVE_TAG_SMOOTH_TILE_OFFER "R26S"
#define LIVE_TAG_NATIVE_TILE_OFFER "R27S"
#define LIVE_TAG_GRAY_MID_OFFER "R31S"
#define LIVE_TAG_GRAY_FAST_OFFER "R32S"

/* ---- handheld -> receiver: media ------------------------------------- */
/* Both screens in one stream: data and parity. */
#define LIVE_TAG_PAIR_DATA "R10P"
#define LIVE_TAG_PAIR_PARITY "R10F"
/* One screen per stream (32-byte header): data and parity. */
#define LIVE_TAG_SINGLE_DATA "R3P2"
#define LIVE_TAG_SINGLE_PARITY "R3F2"
/* Old 3DS grayscale JPEG, 36-byte split header: data and parity. */
#define LIVE_TAG_GRAY_DATA "R28P"
#define LIVE_TAG_GRAY_PARITY "R28F"
/* The same stream with the 1336-byte fragment used by the wide MTU. */
#define LIVE_TAG_GRAY_WIDE_DATA "R28W"
#define LIVE_TAG_GRAY_WIDE_PARITY "R28Y"
/* Repair answer to R19N: the requested fragments only. */
#define LIVE_TAG_REPAIR_DATA "R19P"
/* Row reuse: full reference rows and the delta that follows one. */
#define LIVE_TAG_ROW_KEY "R17K"
#define LIVE_TAG_ROW_DELTA "R17D"
/* Row dictionary delta (combined FEC). */
#define LIVE_TAG_DICT_DELTA "R20D"
/* Headerless-scan JPEG whose tables come from the fixed wire header. */
#define LIVE_TAG_COMPACT_JPEG "R8J1"
/* One ADPCM audio datagram: session, sequence, timestamp, format. */
#define LIVE_TAG_AUDIO "R9A1"

/* ---- handheld -> receiver: legacy streams ---------------------------- */
#define LIVE_TAG_TOP_TILE_DATA "R15P" /* LTC1 fixed 8x8 tiles */
#define LIVE_TAG_TOP_TILE_PARITY "R15F"
#define LIVE_TAG_SMOOTH_TILE_DATA "R26P" /* LTG1 200x120 gray tiles */
#define LIVE_TAG_SMOOTH_TILE_PARITY "R26F"
#define LIVE_TAG_NATIVE_TILE_DATA "R27P" /* LTG2 native gray tiles */
#define LIVE_TAG_NATIVE_TILE_PARITY "R27F"
#define LIVE_TAG_GRAY_MID_DATA "R31P" /* 250x150 gray JPEG */
#define LIVE_TAG_GRAY_MID_PARITY "R31F"
#define LIVE_TAG_GRAY_FAST_DATA "R32P" /* 250x150 gray, fast variant */
#define LIVE_TAG_GRAY_FAST_PARITY "R32F"
#define LIVE_TAG_LEGACY_PAIR_DATA "R3LP"  /* first single-screen pair tag */
#define LIVE_TAG_PACKED_TILE_OFFER "R25S" /* LTCZ compressed tile */
#define LIVE_TAG_TILE_RAW "LTC1"
#define LIVE_TAG_TILE_PACKED "LTCZ"
#define LIVE_TAG_GRAY_TILE_SMOOTH "LTG1"
#define LIVE_TAG_GRAY_TILE_NATIVE "LTG2"

/* ---- discovery -------------------------------------------------------- */
/* Broadcast probe from the handheld. */
#define LIVE_TAG_DISCOVERY_PROBE "3DLS"
/* Receiver invitation, answered with the same probe shape. */
#define LIVE_TAG_DISCOVERY_INVITE "3DLP"
/* Receiver's answer to a probe: it names the receiving socket. */
#define LIVE_TAG_DISCOVERY_ANSWER "3DLA"

/* True when msg starts with tag. */
static inline bool live_wire_has_tag(const void *msg, size_t size,
				     const char *tag)
{
	return size >= 4 && !memcmp(msg, tag, 4);
}

/* True when both four-byte tags are the same message type. */
static inline bool live_wire_same_tag(const char *a, const char *b)
{
	return !memcmp(a, b, 4);
}

/* Copy a tag into a packet being built. */
static inline void live_wire_put_tag(void *packet, const char *tag)
{
	memcpy(packet, tag, 4);
}

/* Render a tag for a log line; out must hold five bytes. */
static inline void live_wire_tag_text(const char *tag, char out[5])
{
	memcpy(out, tag, 4);
	out[4] = '\0';
}

#endif /* LIVE_WIRE_H */
