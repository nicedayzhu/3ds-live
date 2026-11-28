/*
 * Host test for the R7ST/R9ST status layout.
 */
#include "live_status.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint32_t get32(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

static void test_burst_bounds(const struct live_status_main *main_status,
			      const struct live_status_aux *aux)
{
	uint8_t complete[512], burst[sizeof complete + 1];
	struct live_status_packet layout[LIVE_STATUS_MAX_PACKETS];
	struct live_status_packet packets[LIVE_STATUS_MAX_PACKETS + 1];
	unsigned total =
	    live_status_build_burst(complete, sizeof complete, main_status, aux,
				    layout, LIVE_STATUS_MAX_PACKETS);
	assert(total > 1);
	for (size_t cap = 0; cap <= sizeof complete; cap++) {
		for (unsigned slots = 0; slots <= LIVE_STATUS_MAX_PACKETS;
		     slots++) {
			memset(burst, 0xab, sizeof burst);
			memset(packets, 0xab, sizeof packets);
			unsigned count = live_status_build_burst(
			    burst, cap, main_status, aux, packets, slots);
			unsigned expected = 0;
			size_t used = 0;
			for (unsigned i = 0; i < total && expected < slots;
			     i++) {
				if (layout[i].size > cap - used) {
					if (!i)
						break; /* The main status is
							  required. */
					continue;
				}
				assert(expected < count);
				assert(packets[expected].offset == used &&
				       packets[expected].size ==
					   layout[i].size);
				assert(!memcmp(burst + used,
					       complete + layout[i].offset,
					       layout[i].size));
				used += layout[i].size;
				expected++;
			}
			assert(count == expected);
			for (size_t i = used; i < sizeof burst; i++)
				assert(burst[i] == 0xab);
			for (unsigned i = count; i <= LIVE_STATUS_MAX_PACKETS;
			     i++)
				assert(packets[i].offset == 0xabab &&
				       packets[i].size == 0xabab);
		}
	}
}

static void test_burst_layout(void)
{
	struct live_status_main main_status = {
	    .session = 7,
	    .duration_ms = 8,
	    .rate = 2000000,
	    .fps = 30,
	    .encoder_core_top = 2,
	    .encoder_core_bottom = 3,
	};
	struct live_status_aux aux = {
	    .session = 7,
	    .duration_ms = 8,
	    .quality_target = 40,
	    .compact_jpeg = true,
	    .rows_enabled = true,
	    .combined_fec = true,
	    .pacing_mode = 1,
	};
	struct live_status_packet packets[LIVE_STATUS_MAX_PACKETS];
	uint8_t burst[512];
	unsigned count;

	count = live_status_build_burst(burst, sizeof(burst), &main_status,
					&aux, packets, LIVE_STATUS_MAX_PACKETS);
	assert(count == 10);
	assert(memcmp(burst + packets[0].offset, "R7ST", 4) == 0);
	assert(memcmp(burst + packets[1].offset, "R16S", 4) == 0);
	assert(memcmp(burst + packets[2].offset, "R16Q", 4) == 0);
	assert(memcmp(burst + packets[3].offset, "R17T", 4) == 0);
	assert(memcmp(burst + packets[4].offset, "R17S", 4) == 0);
	assert(memcmp(burst + packets[5].offset, "R20S", 4) == 0);
	assert(get32(burst + packets[5].offset + 4) == aux.session);
	assert(get32(burst + packets[5].offset + 8) == 1);
	assert(memcmp(burst + packets[6].offset, "R19S", 4) == 0);
	assert(memcmp(burst + packets[7].offset, "R19T", 4) == 0);
	assert(memcmp(burst + packets[8].offset, "R21S", 4) == 0);
	assert(packets[9].size == 192);
	test_burst_bounds(&main_status, &aux);

	/* Old 3DS: one fixed gray format. The only capability packet is R28S
	 * and the media always runs at 15 FPS within 600000 B/s. */
	main_status.old_model = true;
	main_status.fps = 15;
	count = live_status_build_burst(burst, sizeof burst, &main_status, &aux,
					packets, LIVE_STATUS_MAX_PACKETS);
	assert(count == 8 && packets[1].size == 12);
	const uint8_t *offer = burst + packets[1].offset;
	assert(!memcmp(offer, "R28S", 4) && get32(offer + 4) == aux.session &&
	       get32(offer + 8) == 1);
	assert(!memcmp(burst + packets[2].offset, "R17T", 4));
	assert(get32(burst + 20) == 15 && get32(burst + 72) == (1u << 15));
	test_burst_bounds(&main_status, &aux);
}

int main(void)
{
	struct live_status_main status = {
	    .session = 0x1234,
	    .duration_ms = 5678,
	    .rate = 2000000,
	    .video_rate = 1900000,
	    .fps = 30,
	    .encoded_top = 11,
	    .encoded_bottom = 12,
	    .sent_top = 13,
	    .sent_bottom = 14,
	    .send_errors = 15,
	    .expired_pairs = 16,
	    .feedback_count = 17,
	    .encoder_core_top = 2,
	    .encoder_core_bottom = 3,
	    .last_encode_us_top = 400,
	    .last_encode_us_bottom = 500,
	    .audio_enabled = false,
	    .audio_blocks_queued = 21,
	    .audio_blocks_dropped = 22,
	    .audio_packets_sent = 23,
	    .audio_queue_depth = 24,
	};
	uint8_t packet[108];

	assert(live_status_main_build(packet, sizeof(packet), &status) == 76);
	assert(memcmp(packet, "R7ST", 4) == 0);
	assert(get32(packet + 4) == 0x1234);
	assert(get32(packet + 8) == 5678);
	assert(get32(packet + 12) == 2000000);
	assert(get32(packet + 24) == 11);
	assert(get32(packet + 28) == 12);
	assert(get32(packet + 52) == 2);
	assert(get32(packet + 56) == 3);

	assert(get32(packet + 68) == 2000000);
	assert(get32(packet + 72) & (1u << 30));
	status.old_model = true;
	status.rate = status.video_rate = 600000;
	status.fps = 15;
	assert(live_status_main_build(packet, sizeof(packet), &status) == 76);
	assert(get32(packet + 68) == 600000 &&
	       get32(packet + 72) == (1u << 15));
	status.old_20fps_supported = true;
	assert(live_status_main_build(packet, sizeof(packet), &status) == 76);
	assert(get32(packet + 20) == 15 &&
	       get32(packet + 72) == ((1u << 15) | (1u << 20)));
	status.fps = 20;
	assert(live_status_main_build(packet, sizeof(packet), &status) == 76);
	assert(get32(packet + 20) == 20);
	status.audio_enabled = true;
	assert(live_status_main_build(packet, sizeof(packet), &status) == 108);
	assert(memcmp(packet, "R9ST", 4) == 0);
	assert(get32(packet + 76) == 1);
	assert(get32(packet + 80) == 32728498u);
	assert(get32(packet + 92) == 21);
	assert(get32(packet + 96) == 22);
	assert(get32(packet + 100) == 23);
	assert(get32(packet + 104) == 24);

	assert(live_status_main_build(packet, 8, &status) == 0);
	assert(live_status_main_build(NULL, 108, &status) == 0);
	test_burst_layout();
	puts("test_live_status: ok");
	return 0;
}
