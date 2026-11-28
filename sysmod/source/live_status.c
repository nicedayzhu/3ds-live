/*
 * R7ST/R9ST and the accompanying status burst.
 */
#include "live_status.h"

#include "live_audio.h"
#include "live_config.h"
#include "live_fps.h"
#include "live_pair.h"
#include "live_repair.h"
#include "live_wire.h"

#include <string.h>

#define HEADER_BYTES 4u
#define WORD_BYTES 4u
#define AUDIO_WORDS 26u
#define VIDEO_WORDS 18u

static void put32(uint8_t *p, uint32_t value)
{
	p[0] = (uint8_t)value;
	p[1] = (uint8_t)(value >> 8);
	p[2] = (uint8_t)(value >> 16);
	p[3] = (uint8_t)(value >> 24);
}

size_t live_status_main_build(uint8_t *buffer, size_t capacity,
			      const struct live_status_main *status)
{
	uint32_t values[AUDIO_WORDS];
	size_t words = status->audio_enabled ? AUDIO_WORDS : VIDEO_WORDS;
	size_t length = HEADER_BYTES + words * WORD_BYTES;
	size_t i;

	if (!buffer || capacity < length)
		return 0;

	values[0] = status->session;
	values[1] = status->duration_ms;
	values[2] = status->rate;
	values[3] = status->video_rate;
	values[4] = status->fps;
	values[5] = status->encoded_top;
	values[6] = status->encoded_bottom;
	values[7] = status->sent_top;
	values[8] = status->sent_bottom;
	values[9] = status->send_errors;
	values[10] = status->expired_pairs;
	values[11] = status->feedback_count;
	values[12] = (uint32_t)status->encoder_core_top;
	values[13] = (uint32_t)status->encoder_core_bottom;
	values[14] = status->last_encode_us_top;
	values[15] = status->last_encode_us_bottom;
	values[16] = status->old_model ? LIVE_OLD_MAX_RATE : LIVE_MAX_RATE;
	values[17] = LIVE_FPS_MASK;
	if (status->old_model)
		values[17] = status->old_20fps_supported
				 ? LIVE_OLD_FPS_MASK
				 : live_fps_flag(LIVE_OLD_FPS);

	if (status->audio_enabled) {
		values[18] = 1;
		values[19] = LIVE_AUDIO_RATE_MHZ;
		values[20] = LIVE_AUDIO_CHANNELS;
		values[21] = LIVE_AUDIO_SAMPLES;
		values[22] = status->audio_blocks_queued;
		values[23] = status->audio_blocks_dropped;
		values[24] = status->audio_packets_sent;
		values[25] = status->audio_queue_depth;
	}

	memcpy(buffer,
	       status->audio_enabled ? LIVE_TAG_STATUS_AUDIO : LIVE_TAG_STATUS,
	       HEADER_BYTES);
	for (i = 0; i < words; i++)
		put32(buffer + HEADER_BYTES + i * WORD_BYTES, values[i]);

	return length;
}

struct status_burst {
	uint8_t *buffer;
	size_t capacity, offset;
	struct live_status_packet *packets;
	unsigned max_packets, count;
};

static uint8_t *reserve_packet(struct status_burst *burst, size_t size)
{
	size_t offset = burst->offset;
	if (burst->count >= burst->max_packets ||
	    size > burst->capacity - offset || offset > UINT16_MAX ||
	    size > UINT16_MAX)
		return NULL;
	burst->packets[burst->count++] =
	    (struct live_status_packet){.offset = offset, .size = size};
	burst->offset += size;
	return burst->buffer + offset;
}

static void append_words(struct status_burst *burst, const char *tag,
			 const uint32_t *words, size_t bytes)
{
	uint8_t *packet = reserve_packet(burst, HEADER_BYTES + bytes);
	if (!packet)
		return;
	memcpy(packet, tag, HEADER_BYTES);
	for (size_t i = 0; i < bytes / WORD_BYTES; i++)
		put32(packet + HEADER_BYTES + i * WORD_BYTES, words[i]);
}

/* Derive the wire length from the fields of each packet. */
#define STATUS_WORDS(burst, tag, ...)                                          \
	do {                                                                   \
		const uint32_t fields[] = {__VA_ARGS__};                       \
		append_words(burst, tag, fields, sizeof fields);               \
	} while (0)

unsigned live_status_build_burst(uint8_t *buffer, size_t capacity,
				 const struct live_status_main *main_status,
				 const struct live_status_aux *aux,
				 struct live_status_packet *packets,
				 unsigned max_packets)
{
	if (!buffer || !main_status || !aux || !packets || !max_packets)
		return 0;

	size_t main_size =
	    live_status_main_build(buffer, capacity, main_status);
	if (!main_size)
		return 0;
	packets[0] =
	    (struct live_status_packet){.offset = 0, .size = main_size};
	struct status_burst burst = {.buffer = buffer,
				     .capacity = capacity,
				     .offset = main_size,
				     .packets = packets,
				     .max_packets = max_packets,
				     .count = 1};

	if (main_status->old_model) {
		/* The only Old 3DS frame format is the native gray JPEG. */
		STATUS_WORDS(&burst, LIVE_TAG_GRAY_OFFER, aux->session, 1);
	} else {
		STATUS_WORDS(&burst, LIVE_TAG_QUALITY_OFFER, aux->session, 1,
			     aux->quality_target, aux->duration_ms);
		STATUS_WORDS(&burst, LIVE_TAG_QUALITY_CAPABILITY, aux->session,
			     1, LIVE_JPEG_EXTRA_QUALITY);
	}

	STATUS_WORDS(&burst, LIVE_TAG_ROW_REPORT, aux->session,
		     aux->duration_ms,
		     (uint32_t)(aux->audio_wire_bytes + aux->video_wire_bytes),
		     (uint32_t)aux->video_wire_bytes);

	if (aux->rows_enabled && aux->compact_jpeg) {
		STATUS_WORDS(&burst, LIVE_TAG_ROW_OFFER, aux->session, 1);
		if (aux->combined_fec)
			STATUS_WORDS(&burst, LIVE_TAG_DICT_OFFER, aux->session,
				     1);
	}

	if (aux->combined_fec && !main_status->old_model)
		STATUS_WORDS(&burst, LIVE_TAG_REPAIR_OFFER, aux->session, 1,
			     LIVE_REPAIR_MAX);

	STATUS_WORDS(&burst, LIVE_TAG_REPAIR_REPORT, aux->session,
		     aux->duration_ms, aux->overwritten, aux->row_repeats,
		     aux->repair_requests, aux->repair_packets,
		     aux->repair_wire_bytes, aux->audio_dropped,
		     aux->audio_expired, aux->send_active_us);
	STATUS_WORDS(&burst, LIVE_TAG_PACING_OFFER, aux->session, 1,
		     aux->pacing_mode);
	uint8_t *packet = reserve_packet(&burst, sizeof aux->pacing_words);
	if (packet)
		memcpy(packet, aux->pacing_words, sizeof aux->pacing_words);

	return burst.count;
}
