/*
 * live-stats.txt writer.
 *
 * The streaming threads keep counters in their own modules; live_stop()
 * copies them into one snapshot so this writer has no dependency on socket,
 * encoder or thread state.
 */
#ifndef LIVE_STATS_H
#define LIVE_STATS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct live_stats_screen {
	uint32_t attempts;
	uint32_t jpeg;
	uint64_t encode_sum_us;
	uint32_t encode_max_us;
	uint32_t max_bytes;
	int32_t encoder_core;
	uint64_t changed_mcus;
	uint32_t source_reused;
	uint32_t dma_converted;
	uint64_t convert_sum_us;
	uint32_t convert_max_us;
	uint64_t converted_mcus;
};

struct live_capture_source_stats {
	uint64_t read_us, overlapping_read_us;
	uint32_t ok, failed, max_us, over_period, overlapping_reads;
};

struct live_tile_phase {
	uint32_t frames, overlap;
	uint64_t us, overlap_us;
};

struct live_gray_capture_stats {
	uint64_t dma_wait_us, sample_us, dma_bytes;
	uint32_t attempts, dma_groups, vram_dma_frames, dma_frames;
	uint32_t direct_frames, dma_failures, cancelled, flipped_frames;
	uint32_t parallel_attempts, parallel_late;
	uint32_t snapshot_create_result, snapshot_map_result,
	    vram_snapshot_frames;
	uint32_t format_frames[5], wide_frames;
	uint32_t probe_dma_attempts, probe_dma_failed, probe_dma_unfinished;
};

struct live_gray_dma_probe {
	uint32_t bytes, used_bytes, observed, submit_us, observed_us;
	uint32_t convert_us, direct_us;
};

/* Five minutes of published-frame costs, keyed to the session clock. */
#define LIVE_GRAY_WINDOW_SECONDS 5u
#define LIVE_GRAY_WINDOWS 60u
struct live_gray_window {
	uint32_t first_seq, frames, vram_frames, first_vram_seq,
	    first_fcram_seq;
	uint32_t capture_us, dma_wait_us, sample_us, jpeg_us, jpeg_bytes;
	uint32_t flat_blocks, reused_dct_rows, direct_vram_frames;
	uint32_t direct_vram_us, dma_vram_us;
	uint32_t band_frames, pipeline_us, within_period, cached_blocks;
	uint32_t observed_flip_frames;
	uint32_t probe_bytes, probe_read_us, probe_convert_us, probe_direct_us;
	struct live_gray_dma_probe dma_probe;
};

#define LIVE_GRAY_DISPLAY_EVENTS 32u
struct live_gray_display_event {
	uint32_t elapsed_ms, last_seq, notification;
};

struct live_top_capture_stats {
	struct live_gray_capture_stats gray_capture;
	struct live_capture_source_stats vram, other;
	struct live_tile_phase gray_tiles;
	uint64_t gray_jpeg_bytes;
	uint32_t gray_jpeg_peak_bytes, gray_jpeg_limited_frames;
	uint32_t gray_jpeg_limited_blocks, gray_jpeg_failed,
	    gray_jpeg_last_quality;
	/* Per-block split of the encoder, only filled when a clock is bound. */
	uint64_t gray_dct_us, gray_entropy_us, gray_timed_blocks;
	uint32_t gray_timed_frames;
};

struct live_stats {
	uint32_t stop_to_stats_ms;
	uint32_t hotkey_sample_to_action_us, hotkey_max_us, hotkey_count;
	struct live_top_capture_stats top_capture;
	const struct live_gray_window *gray_windows;
	const struct live_gray_display_event *display_events;
	uint32_t display_event_count;
	const uint8_t *top_started, *top_completed;
	uint32_t top_last_sequence;
	/* Old 3DS: native top-screen gray JPEG at 30 FPS. */
	bool old_model;
	bool combined_fec;
	uint32_t sent_top;
	uint32_t sent_bottom;
	uint32_t replaced;
	uint32_t send_errors;
	uint32_t rate;
	uint32_t fps;
	uint64_t duration_ms;
	uint32_t expired_pairs;
	int last_send_errno;
	uint32_t payload_target_percent;
	uint32_t quality_target;
	uint32_t pair_payload_budget;
	uint32_t rate_pending_kept;
	uint32_t rate_encoding_kept;
	uint32_t pairs_attempted;
	uint32_t pairs_oversize;
	uint32_t requantize_passes;
	uint32_t quality;
	uint32_t config_changes;
	uint32_t manual_render_failures;
	uint32_t manual_wire_budget_drops;

	uint32_t repair_requests;
	uint32_t repair_packets;
	uint32_t repair_wire_bytes;
	uint32_t repair_nack_cache_miss;
	uint32_t repair_nack_stale;
	uint32_t repair_nack_duplicate;
	uint32_t repair_nack_invalid;
	uint32_t repair_fragments_expired;
	uint32_t repair_fragments_evicted;

	uint32_t send_calls;
	uint64_t send_sum_us;
	uint32_t send_max_us;
	uint32_t feedback_count;
	uint64_t video_wire_bytes;
	uint32_t snapshot_count;
	uint64_t snapshot_sum_us;
	uint32_t snapshot_max_us;

	bool compact_jpeg;
	uint32_t compact_frames;
	uint64_t compact_saved_bytes;
	uint32_t compact_fallbacks;
	uint32_t row_keys;
	uint32_t row_key_repeats;
	uint32_t row_key_acks;
	uint32_t row_delta_panels;
	uint64_t row_bytes_saved;

	uint32_t r20_attempts;
	uint32_t r20_skipped;
	uint32_t r20_panels;
	uint64_t r20_bytes_saved;
	uint64_t r20_encode_sum_us;
	uint32_t r20_encode_max_us;

	bool audio_enabled;
	uint32_t audio_blocks_queued;
	uint32_t audio_blocks_dropped;
	uint32_t audio_blocks_expired;
	uint32_t audio_packets_sent;
	uint32_t audio_send_errors;
	uint64_t audio_wire_bytes;
	uint32_t audio_encoded_blocks;
	uint64_t audio_encode_sum_us;
	uint32_t audio_encode_max_us;

	bool timing_present;
	uint32_t timing_session;
	bool timing_saved;

	struct live_stats_screen screens[2];
};

/* One bit per published sequence. Two bitmaps use 2 KiB in the old module. */
#define LIVE_TOP_TRACKED_SEQUENCES 8192u
static inline void live_mark_top_sequence(uint8_t *map, uint32_t sequence)
{
	uint32_t i = sequence - 1u;
	if (i < LIVE_TOP_TRACKED_SEQUENCES)
		map[i / 8u] |= (uint8_t)(1u << (i % 8u));
}

/*
 * Write one complete live-stats.txt.  network_text/network_bytes are the
 * already formatted network-status block that historically prefixes the file.
 * Returns false when the file cannot be opened or written.
 */
bool live_stats_write(const char *path, const struct live_stats *stats,
		      const char *network_text, size_t network_bytes);

#endif /* LIVE_STATS_H */
