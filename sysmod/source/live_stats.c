/*
 * Formatting for live-stats.txt.  Pure file writer: all values come from the
 * snapshot, constants come from the codec headers.
 */
#include "live_stats.h"

#include "live_audio.h"
#include "live_audio_transport.h"
#include "live_jpeg.h"
#include "live_pair.h"

#include <stdio.h>

#define U64(v) ((unsigned long long)(v))
#define U32(v) ((unsigned long)(v))

/* An overlapping capture saw at least one completed video sendto call. */
static void write_capture_source(FILE *file, const char *source,
				 const struct live_capture_source_stats *s)
{
	fprintf(file,
		"capture_%s_ok=%lu\ncapture_%s_failed=%lu\ncapture_%s_mean_us=%"
		"llu\ncapture_%s_max_us=%lu\ncapture_%s_over_66666us=%lu\n",
		source, U32(s->ok), source, U32(s->failed), source,
		U64(s->ok ? s->read_us / s->ok : 0), source, U32(s->max_us),
		source, U32(s->over_period));
	uint32_t alone = s->ok - s->overlapping_reads;
	fprintf(file,
		"capture_%s_send_overlap_count=%lu\ncapture_%s_send_overlap_"
		"mean_us=%llu\ncapture_%s_no_send_completion_mean_us=%llu\n",
		source, U32(s->overlapping_reads), source,
		U64(s->overlapping_reads
			? s->overlapping_read_us / s->overlapping_reads
			: 0),
		source,
		U64(alone ? (s->read_us - s->overlapping_read_us) / alone : 0));
}

static void write_gray_jpeg(FILE *f, const struct live_top_capture_stats *s)
{
	const struct live_gray_capture_stats *c = &s->gray_capture;
	const struct live_tile_phase *phase = &s->gray_tiles;
	const unsigned ok = phase->frames - s->gray_jpeg_failed;
	fprintf(
	    f,
	    "gray_jpeg_frames=%u\ngray_jpeg_failed=%lu\n"
	    "gray_jpeg_bytes=%llu\ngray_jpeg_mean_bytes=%llu\n"
	    "gray_jpeg_peak_bytes=%lu\ngray_jpeg_target_bytes=%u\n"
	    "gray_jpeg_hard_cap_bytes=%u\ngray_jpeg_limited_frames=%lu\n"
	    "gray_jpeg_limited_blocks=%lu\ngray_jpeg_last_quality=%lu\n"
	    "gray_jpeg_encode_us=%llu\ngray_jpeg_send_overlap_frames=%lu\n"
	    "gray_jpeg_send_overlap_us=%llu\n",
	    ok, U32(s->gray_jpeg_failed), U64(s->gray_jpeg_bytes),
	    U64(ok ? s->gray_jpeg_bytes / ok : 0), U32(s->gray_jpeg_peak_bytes),
	    (unsigned)LIVE_GRAY_JPEG_TARGET_BYTES,
	    (unsigned)LIVE_GRAY_JPEG_MAX_BYTES,
	    U32(s->gray_jpeg_limited_frames), U32(s->gray_jpeg_limited_blocks),
	    U32(s->gray_jpeg_last_quality), U64(phase->us), U32(phase->overlap),
	    U64(phase->overlap_us));
	fprintf(
	    f,
	    "gray_capture_attempts=%lu\ngray_capture_dma_groups=%lu\n"
	    "gray_capture_dma_bytes=%llu\ngray_capture_dma_wait_us=%llu\n"
	    "gray_capture_sample_us=%llu\ngray_capture_vram_dma_frames=%lu\n"
	    "gray_capture_dma_frames=%lu\ngray_capture_direct_frames=%lu\n"
	    "gray_capture_flipped_frames=%lu\ngray_capture_dma_failures=%lu\n"
	    "gray_capture_cancelled=%lu\ngray_capture_wide_frames=%lu\n",
	    U32(c->attempts), U32(c->dma_groups), U64(c->dma_bytes),
	    U64(c->dma_wait_us), U64(c->sample_us), U32(c->vram_dma_frames),
	    U32(c->dma_frames), U32(c->direct_frames), U32(c->flipped_frames),
	    U32(c->dma_failures), U32(c->cancelled), U32(c->wide_frames));
	fprintf(
	    f, "gray_vram_parallel_attempts=%lu\ngray_vram_parallel_late=%lu\n",
	    U32(c->parallel_attempts), U32(c->parallel_late));
	fprintf(f,
		"gray_vram_snapshot_frames=%lu\ngray_snapshot_create_result=%"
		"08lx\ngray_snapshot_map_result=%08lx\n",
		U32(c->vram_snapshot_frames), U32(c->snapshot_create_result),
		U32(c->snapshot_map_result));
	for (unsigned i = 0; i < 5; ++i)
		fprintf(f, "gray_capture_format%u_frames=%lu\n", i,
			U32(c->format_frames[i]));
	/*
	 * Where the JPEG time goes: the transform/quantize/cache step versus
	 * the entropy step, measured per block inside the encoder. Only the
	 * Old 3DS module binds the clock, so other builds report zeros.
	 */
	fprintf(f,
		"gray_jpeg_dct_mean_us=%llu\ngray_jpeg_entropy_mean_us=%llu\n"
		"gray_jpeg_timed_frames=%lu\ngray_jpeg_timed_blocks=%llu\n",
		U64(s->gray_timed_frames ? s->gray_dct_us / s->gray_timed_frames
					 : 0),
		U64(s->gray_timed_frames
			? s->gray_entropy_us / s->gray_timed_frames
			: 0),
		U32(s->gray_timed_frames), U64(s->gray_timed_blocks));
	fprintf(f,
		"gray_probe_dma_attempts=%lu\ngray_probe_dma_failed=%lu\n"
		"gray_probe_dma_unfinished=%lu\n",
		U32(c->probe_dma_attempts), U32(c->probe_dma_failed),
		U32(c->probe_dma_unfinished));
}

static void write_gray_windows(FILE *f, const struct live_gray_window *windows)
{
	if (!windows)
		return;
	fprintf(f,
		"gray_dma_probe_fields=start_s,attempt_bytes,used_bytes,"
		"observed_done,submit_total_us,first_done_observation_total_us,"
		"cached_convert_total_us,paired_direct_total_us\n");
	fprintf(
	    f,
	    "gray_window_fields=start_s,first_seq,frames,vram_frames,"
	    "first_vram_seq,first_fcram_seq,capture_mean_us,dma_wait_mean_us,"
	    "sample_mean_us,jpeg_mean_us,mean_bytes,flat_blocks,reused_dct_"
	    "rows,direct_vram_frames,direct_vram_total_us,dma_vram_total_us,"
	    "band_frames,pipeline_mean_us,within_66666us,cached_blocks,"
	    "probe_source_bytes,probe_vram_copy_us,probe_cached_convert_us,"
	    "probe_direct_us,observed_flip_frames\n");
	for (unsigned i = 0; i < LIVE_GRAY_WINDOWS; ++i) {
		const struct live_gray_window *w = &windows[i];
		uint32_t n = w->frames;
		if (!n)
			continue;
		fprintf(f,
			"gray_window_%u=%u,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
			"%lu,%lu,%lu,%lu,%lu,%lu,"
			"%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu\n",
			i, i * LIVE_GRAY_WINDOW_SECONDS, U32(w->first_seq),
			U32(n), U32(w->vram_frames), U32(w->first_vram_seq),
			U32(w->first_fcram_seq), U32(w->capture_us / n),
			U32(w->dma_wait_us / n), U32(w->sample_us / n),
			U32(w->jpeg_us / n), U32(w->jpeg_bytes / n),
			U32(w->flat_blocks), U32(w->reused_dct_rows),
			U32(w->direct_vram_frames), U32(w->direct_vram_us),
			U32(w->dma_vram_us), U32(w->band_frames),
			U32(w->pipeline_us / n), U32(w->within_period),
			U32(w->cached_blocks), U32(w->probe_bytes),
			U32(w->probe_read_us), U32(w->probe_convert_us),
			U32(w->probe_direct_us), U32(w->observed_flip_frames));
		const struct live_gray_dma_probe *p = &w->dma_probe;
		if (p->bytes)
			fprintf(f,
				"gray_dma_probe_%u=%u,%lu,%lu,%lu,%lu,%lu,%lu,%"
				"lu\n",
				i, i * LIVE_GRAY_WINDOW_SECONDS, U32(p->bytes),
				U32(p->used_bytes), U32(p->observed),
				U32(p->submit_us), U32(p->observed_us),
				U32(p->convert_us), U32(p->direct_us));
	}
}

/* All other published sequences in the covered prefix were fully submitted,
 * including parity. These are socket results, independent of PC reception. */
static void write_submit_sequences(FILE *f, const struct live_stats *s)
{
	if (!s->top_started || !s->top_completed)
		return;
	uint32_t last = s->top_last_sequence;
	if (last > LIVE_TOP_TRACKED_SEQUENCES)
		last = LIVE_TOP_TRACKED_SEQUENCES;
	fprintf(f,
		"top_published_last_seq=%lu\ntop_submit_tracked_through=%lu\n",
		U32(s->top_last_sequence), U32(last));
	for (unsigned partial = 0; partial < 2; ++partial) {
		fprintf(f, "top_submit_%s_sequences=",
			partial ? "partial" : "none");
		const char *sep = "";
		for (uint32_t i = 0; i < last; ++i) {
			unsigned bit = 1u << (i % 8u);
			if ((s->top_completed[i / 8u] & bit) ||
			    ((s->top_started[i / 8u] & bit) != 0) !=
				(partial != 0))
				continue;
			fprintf(f, "%s%lu", sep, U32(i + 1u));
			sep = ",";
		}
		fputc('\n', f);
	}
}

bool live_stats_write(const char *path, const struct live_stats *stats,
		      const char *network_text, size_t network_bytes)
{
	FILE *file;
	unsigned i;

	if (!path || !stats)
		return false;

	file = fopen(path, "w");
	if (!file)
		return false;
	char buffer[1024];
	setvbuf(file, buffer, _IOFBF, sizeof(buffer));

	if (network_text && network_bytes)
		fwrite(network_text, 1, network_bytes, file);
	if (stats->old_model)
		fprintf(file,
			"stop_request_to_stats_begin_ms=%lu\n"
			"hotkey_sample_to_action_us=%lu\nhotkey_dispatch_count="
			"%lu\n"
			"hotkey_max_sample_to_action_us=%lu\n",
			U32(stats->stop_to_stats_ms),
			U32(stats->hotkey_sample_to_action_us),
			U32(stats->hotkey_count), U32(stats->hotkey_max_us));

	if (stats->timing_present)
		fprintf(file, "timing_session=%08lx\ntiming_saved=%u\n",
			U32(stats->timing_session),
			stats->timing_saved ? 1u : 0u);

	fprintf(file,
		"version=%s\nsent_top=%lu\nsent_bottom=%lu\nreplaced=%lu\nsend_"
		"errors=%lu\nrate=%lu\nfps=%lu\n",
		stats->old_model      ? "live-r28-native-gray-jpeg"
		: stats->combined_fec ? "live-r10-fec4-candidate"
				      : "live-r9-audio",
		U32(stats->sent_top), U32(stats->sent_bottom),
		U32(stats->replaced), U32(stats->send_errors), U32(stats->rate),
		U32(stats->fps));
	fprintf(
	    file,
	    "duration_ms=%llu\nexpired_pairs=%lu\nlast_send_errno=%d\nadaptive="
	    "0\npair_jpeg_budget=%lu\n",
	    U64(stats->duration_ms), U32(stats->expired_pairs),
	    stats->last_send_errno,
	    stats->old_model
		? U32(LIVE_GRAY_JPEG_MAX_BYTES)
		: U32(live_pair_budget(
		      live_av_video_rate(stats->rate, stats->audio_enabled),
		      stats->fps)));
	fprintf(file, "payload_target_percent=%lu\n",
		U32(stats->payload_target_percent));
	fprintf(file,
		"r20_attempts=%lu\nr20_skipped_for_time=%lu\nr20_panels_queued="
		"%lu\nr20_bytes_saved_queued=%llu\nr20_encode_mean_us=%"
		"llu\nr20_encode_max_us=%lu\n",
		U32(stats->r20_attempts), U32(stats->r20_skipped),
		U32(stats->r20_panels), U64(stats->r20_bytes_saved),
		U64(stats->r20_attempts
			? stats->r20_encode_sum_us / stats->r20_attempts
			: 0),
		U32(stats->r20_encode_max_us));
	fprintf(
	    file,
	    "combined_fec=%u\npair_payload_budget=%lu\nquality_target=%lu\n",
	    stats->combined_fec && !stats->old_model ? 1u : 0u,
	    U32(stats->pair_payload_budget), U32(stats->quality_target));
	fprintf(file, "rate_pending_kept=%lu\nrate_encoding_kept=%lu\n",
		U32(stats->rate_pending_kept), U32(stats->rate_encoding_kept));
	fprintf(file,
		"pairs_attempted=%lu\npairs_oversize=%lu\nrequantize_passes=%"
		"lu\nquality=%lu\nfec_stripes=%u\nconfig_changes=%lu\n",
		U32(stats->pairs_attempted), U32(stats->pairs_oversize),
		U32(stats->requantize_passes), U32(stats->quality),
		stats->old_model      ? LIVE_PARITY
		: stats->combined_fec ? LIVE_PAIR_PARITY
				      : LIVE_PARITY,
		U32(stats->config_changes));
	fprintf(file,
		"manual_render_failures=%lu\nmanual_wire_budget_drops=%lu\n",
		U32(stats->manual_render_failures),
		U32(stats->manual_wire_budget_drops));
	fprintf(
	    file,
	    "repair_requests=%lu\nrepair_packets=%lu\nrepair_ipv4_bytes=%lu\n",
	    U32(stats->repair_requests), U32(stats->repair_packets),
	    U32(stats->repair_wire_bytes));
	fprintf(
	    file,
	    "repair_nack_cache_miss=%lu\nrepair_nack_stale=%lu\nrepair_"
	    "nack_duplicate=%lu\nrepair_nack_invalid=%lu\n"
	    "repair_fragments_expired=%lu\nrepair_fragments_evicted=%lu\n",
	    U32(stats->repair_nack_cache_miss), U32(stats->repair_nack_stale),
	    U32(stats->repair_nack_duplicate), U32(stats->repair_nack_invalid),
	    U32(stats->repair_fragments_expired),
	    U32(stats->repair_fragments_evicted));
	fprintf(file, "fec_scope=%s\nbudget_basis=%s\n",
		stats->old_model      ? "top"
		: stats->combined_fec ? "pair"
				      : "screen",
		stats->old_model      ? "gray_jpeg"
		: stats->combined_fec ? "wire_payload"
				      : "full_jpeg");
	fprintf(
	    file,
	    "send_calls=%lu\nsend_mean_us=%llu\nsend_max_us=%lu\nfeedback_"
	    "count=%lu\n",
	    U32(stats->send_calls),
	    U64(stats->send_calls ? stats->send_sum_us / stats->send_calls : 0),
	    U32(stats->send_max_us), U32(stats->feedback_count));
	fprintf(file, "video_wire_bytes=%llu\n", U64(stats->video_wire_bytes));
	fprintf(file, "send_timeout_ms=%u\n", LIVE_SEND_TIMEOUT_MS);
	fprintf(file,
		"source_layout=%s\nsnapshot_mean_us=%llu\nsnapshot_"
		"max_us=%lu\n",
		stats->old_model ? "gray4_400x240_native" : "ycbcr420_mcu",
		U64(stats->snapshot_count
			? stats->snapshot_sum_us / stats->snapshot_count
			: 0),
		U32(stats->snapshot_max_us));
	fprintf(file,
		"compact_jpeg=%u\ncompact_frames_queued=%lu\ncompact_bytes_"
		"saved_queued=%llu\ncompact_fallbacks=%lu\n",
		stats->compact_jpeg ? 1u : 0u, U32(stats->compact_frames),
		U64(stats->compact_saved_bytes), U32(stats->compact_fallbacks));
	fprintf(file,
		"row_keys=%lu\nrow_key_repeats=%lu\nrow_key_acks=%lu\nrow_"
		"delta_panels=%lu\nrow_bytes_saved_queued=%llu\n",
		U32(stats->row_keys), U32(stats->row_key_repeats),
		U32(stats->row_key_acks), U32(stats->row_delta_panels),
		U64(stats->row_bytes_saved));
	fprintf(
	    file,
	    "audio_enabled=%u\naudio_rate_mhz=%u\naudio_samples_per_block=%"
	    "u\naudio_blocks_queued=%lu\n"
	    "audio_queue_full=%lu\naudio_expired_blocks=%lu\naudio_packets_"
	    "sent=%lu\naudio_send_errors=%lu\n"
	    "audio_wire_bytes=%llu\naudio_encoded_blocks=%lu\naudio_encode_"
	    "mean_us=%llu\naudio_encode_max_us=%lu\n"
	    "audio_reserved_bytes_per_second=%lu\n",
	    stats->audio_enabled ? 1u : 0u, LIVE_AUDIO_RATE_MHZ,
	    LIVE_AUDIO_SAMPLES, U32(stats->audio_blocks_queued),
	    U32(stats->audio_blocks_dropped), U32(stats->audio_blocks_expired),
	    U32(stats->audio_packets_sent), U32(stats->audio_send_errors),
	    U64(stats->audio_wire_bytes), U32(stats->audio_encoded_blocks),
	    U64(stats->audio_encoded_blocks
		    ? stats->audio_encode_sum_us / stats->audio_encoded_blocks
		    : 0),
	    U32(stats->audio_encode_max_us),
	    U32(stats->audio_enabled ? LIVE_AUDIO_RESERVE_BYTES : 0u));

	for (i = 0; i < 2; i++) {
		const struct live_stats_screen *screen = &stats->screens[i];

		fprintf(
		    file,
		    "screen%u_attempts=%lu\nscreen%u_jpeg=%lu\nscreen%u_encode_"
		    "mean_us=%llu\nscreen%u_encode_max_us=%lu\n"
		    "screen%u_max_bytes=%lu\nscreen%u_encoder_core=%ld\nscreen%"
		    "u_changed_mcus=%llu\nscreen%u_source_reused=%lu\n"
		    "screen%u_dma_converted=%lu\nscreen%u_convert_mean_us=%"
		    "llu\nscreen%u_convert_max_us=%lu\nscreen%u_converted_mcus="
		    "%llu\n",
		    i, U32(screen->attempts), i, U32(screen->jpeg), i,
		    U64(screen->attempts
			    ? screen->encode_sum_us / screen->attempts
			    : 0),
		    i, U32(screen->encode_max_us), i, U32(screen->max_bytes), i,
		    (long)screen->encoder_core, i, U64(screen->changed_mcus), i,
		    U32(screen->source_reused), i, U32(screen->dma_converted),
		    i,
		    U64(screen->dma_converted
			    ? screen->convert_sum_us / screen->dma_converted
			    : 0),
		    i, U32(screen->convert_max_us), i,
		    U64(screen->converted_mcus));
	}

	if (stats->old_model) {
		const struct live_top_capture_stats *s = &stats->top_capture;
		write_gray_jpeg(file, s);
		write_gray_windows(file, stats->gray_windows);
		fprintf(file,
			"gray_display_event_count=%lu\n"
			"gray_display_event_fields=ms,last_seq,"
			"notification_hex\n",
			U32(stats->display_event_count));
		for (unsigned j = 0;
		     stats->display_events && j < stats->display_event_count &&
		     j < LIVE_GRAY_DISPLAY_EVENTS;
		     ++j) {
			const struct live_gray_display_event *e =
			    &stats->display_events[j];
			fprintf(file, "gray_display_event_%u=%lu,%lu,%lx\n", j,
				U32(e->elapsed_ms), U32(e->last_seq),
				U32(e->notification));
		}
		write_submit_sequences(file, stats);
		write_capture_source(file, "vram", &stats->top_capture.vram);
		write_capture_source(file, "non_vram",
				     &stats->top_capture.other);
	}
	bool ok = !ferror(file);
	return fclose(file) == 0 && ok;
}
