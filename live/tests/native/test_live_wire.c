/*
 * The four-byte tags are the protocol. This test spells every one of them out
 * again on purpose: the receivers on the other end and live/docs/PROTOCOL.md
 * depend on these bytes, so editing live_wire.h must fail here first.
 */
#include "live_wire.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define PIN(tag, text)                                                         \
	do {                                                                   \
		assert(sizeof tag == sizeof text);                             \
		assert(strcmp(tag, text) == 0);                                \
	} while (0)

int main(void)
{
	/* Receiver -> handheld. */
	PIN(LIVE_TAG_CONFIG_LEGACY, "R6CF");
	PIN(LIVE_TAG_CONFIG_BUDGET, "R10C");
	PIN(LIVE_TAG_CONFIG_SPLIT, "R15C");
	PIN(LIVE_TAG_CONFIG_QUALITY, "R16C");
	PIN(LIVE_TAG_ROW_ACK, "R17A");
	PIN(LIVE_TAG_REPAIR_ACK, "R19A");
	PIN(LIVE_TAG_REPAIR_NACK, "R19N");
	PIN(LIVE_TAG_DICT_ACK, "R20A");
	PIN(LIVE_TAG_PACING_CONFIG, "R21C");
	PIN(LIVE_TAG_SCREEN_MASK, "R23C");
	PIN(LIVE_TAG_GRAY_ACK, "R28A");
	PIN(LIVE_TAG_FEEDBACK, "R3FB");
	PIN(LIVE_TAG_HALF_JPEG_ACK, "R24A");
	PIN(LIVE_TAG_PACKED_TILE_ACK, "R25A");
	PIN(LIVE_TAG_SMOOTH_TILE_ACK, "R26A");
	PIN(LIVE_TAG_NATIVE_TILE_ACK, "R27A");
	PIN(LIVE_TAG_GRAY_MID_ACK, "R31A");
	PIN(LIVE_TAG_GRAY_FAST_ACK, "R32A");

	/* Handheld -> receiver. */
	PIN(LIVE_TAG_STATUS, "R7ST");
	PIN(LIVE_TAG_STATUS_AUDIO, "R9ST");
	PIN(LIVE_TAG_STATUS_LEGACY, "R3ST");
	PIN(LIVE_TAG_DIAGNOSTICS, "R13S");
	PIN(LIVE_TAG_QUALITY_OFFER, "R16S");
	PIN(LIVE_TAG_QUALITY_CAPABILITY, "R16Q");
	PIN(LIVE_TAG_ROW_OFFER, "R17S");
	PIN(LIVE_TAG_ROW_REPORT, "R17T");
	PIN(LIVE_TAG_REPAIR_OFFER, "R19S");
	PIN(LIVE_TAG_REPAIR_REPORT, "R19T");
	PIN(LIVE_TAG_DICT_OFFER, "R20S");
	PIN(LIVE_TAG_PACING_OFFER, "R21S");
	PIN(LIVE_TAG_PACING_REPORT, "R21T");
	PIN(LIVE_TAG_GRAY_OFFER, "R28S");
	PIN(LIVE_TAG_STREAM_END, "R33E");
	PIN(LIVE_TAG_TIMING_MARKER, "R12D");
	PIN(LIVE_TAG_TOP_TILE_OFFER, "R15S");
	PIN(LIVE_TAG_SMOOTH_TILE_OFFER, "R26S");
	PIN(LIVE_TAG_NATIVE_TILE_OFFER, "R27S");
	PIN(LIVE_TAG_GRAY_MID_OFFER, "R31S");
	PIN(LIVE_TAG_GRAY_FAST_OFFER, "R32S");

	/* Media. */
	PIN(LIVE_TAG_PAIR_DATA, "R10P");
	PIN(LIVE_TAG_PAIR_PARITY, "R10F");
	PIN(LIVE_TAG_SINGLE_DATA, "R3P2");
	PIN(LIVE_TAG_SINGLE_PARITY, "R3F2");
	PIN(LIVE_TAG_GRAY_DATA, "R28P");
	PIN(LIVE_TAG_GRAY_PARITY, "R28F");
	PIN(LIVE_TAG_GRAY_WIDE_DATA, "R28W");
	PIN(LIVE_TAG_GRAY_WIDE_PARITY, "R28Y");
	PIN(LIVE_TAG_REPAIR_DATA, "R19P");
	PIN(LIVE_TAG_ROW_KEY, "R17K");
	PIN(LIVE_TAG_ROW_DELTA, "R17D");
	PIN(LIVE_TAG_DICT_DELTA, "R20D");
	PIN(LIVE_TAG_COMPACT_JPEG, "R8J1");
	PIN(LIVE_TAG_AUDIO, "R9A1");
	PIN(LIVE_TAG_TOP_TILE_DATA, "R15P");
	PIN(LIVE_TAG_TOP_TILE_PARITY, "R15F");
	PIN(LIVE_TAG_SMOOTH_TILE_DATA, "R26P");
	PIN(LIVE_TAG_SMOOTH_TILE_PARITY, "R26F");
	PIN(LIVE_TAG_NATIVE_TILE_DATA, "R27P");
	PIN(LIVE_TAG_NATIVE_TILE_PARITY, "R27F");
	PIN(LIVE_TAG_GRAY_MID_DATA, "R31P");
	PIN(LIVE_TAG_GRAY_MID_PARITY, "R31F");
	PIN(LIVE_TAG_GRAY_FAST_DATA, "R32P");
	PIN(LIVE_TAG_GRAY_FAST_PARITY, "R32F");
	PIN(LIVE_TAG_LEGACY_PAIR_DATA, "R3LP");
	PIN(LIVE_TAG_PACKED_TILE_OFFER, "R25S");
	PIN(LIVE_TAG_TILE_RAW, "LTC1");
	PIN(LIVE_TAG_TILE_PACKED, "LTCZ");
	PIN(LIVE_TAG_GRAY_TILE_SMOOTH, "LTG1");
	PIN(LIVE_TAG_GRAY_TILE_NATIVE, "LTG2");

	/* Discovery. */
	PIN(LIVE_TAG_DISCOVERY_PROBE, "3DLS");
	PIN(LIVE_TAG_DISCOVERY_INVITE, "3DLP");
	PIN(LIVE_TAG_DISCOVERY_ANSWER, "3DLA");

	/* The helpers must read and write the same four bytes. */
	uint8_t packet[8];
	char text[5];

	memset(packet, 0, sizeof packet);
	live_wire_put_tag(packet, LIVE_TAG_GRAY_DATA);
	assert(!memcmp(packet, "R28P", 4));
	assert(packet[4] == 0);
	assert(live_wire_has_tag(packet, sizeof packet, LIVE_TAG_GRAY_DATA));
	assert(!live_wire_has_tag(packet, 3, LIVE_TAG_GRAY_DATA));
	assert(!live_wire_has_tag(packet, sizeof packet, LIVE_TAG_GRAY_PARITY));
	assert(live_wire_same_tag(LIVE_TAG_GRAY_DATA, "R28P"));
	assert(!live_wire_same_tag(LIVE_TAG_GRAY_DATA, LIVE_TAG_GRAY_PARITY));
	live_wire_tag_text(LIVE_TAG_GRAY_DATA, text);
	assert(!strcmp(text, "R28P"));

	puts("test_live_wire: ok");
	return 0;
}
