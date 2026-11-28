/*
 * Host test for the live-stats.txt snapshot writer.
 */
#include "live_stats.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *test_path = "live-stats-test.txt";

static void read_file(char *text, size_t capacity)
{
	FILE *file = fopen(test_path, "r");
	size_t size;

	assert(file);
	size = fread(text, 1, capacity - 1, file);
	text[size] = '\0';
	fclose(file);
}

static void test_writes_snapshot(void)
{
	struct live_stats stats = {
	    .combined_fec = true,
	    .sent_top = 101,
	    .sent_bottom = 102,
	    .rate = 2000000,
	    .fps = 30,
	    .duration_ms = 1234,
	    .pair_payload_budget = 33000,
	    .compact_jpeg = true,
	    .r20_attempts = 4,
	    .r20_encode_sum_us = 400,
	    .audio_enabled = true,
	    .audio_packets_sent = 9,
	    .screens =
		{
		    {.attempts = 11,
		     .jpeg = 10,
		     .encode_sum_us = 500,
		     .encoder_core = 2},
		    {.attempts = 12,
		     .jpeg = 11,
		     .encode_sum_us = 600,
		     .encoder_core = 3},
		},
	};
	char text[4096];

	assert(live_stats_write(test_path, &stats, "session=test\n", 13));
	read_file(text, sizeof(text));
	assert(strstr(text, "session=test\n"));
	assert(strstr(text, "version=live-r10-fec4-candidate\n"));
	assert(strstr(text, "sent_top=101\nsent_bottom=102\n"));
	assert(strstr(text, "pair_jpeg_budget="));
	assert(strstr(text, "r20_encode_mean_us=100\n"));
	assert(strstr(text, "audio_packets_sent=9\n"));
	assert(strstr(text, "screen0_attempts=11\n"));
	assert(strstr(text, "screen0_encode_mean_us=45\n"));
	assert(strstr(text, "screen1_encoder_core=3\n"));
}

static void test_capture_sources(void)
{
	uint8_t started[LIVE_TOP_TRACKED_SEQUENCES / 8u] = {0};
	uint8_t completed[sizeof started] = {0};
	live_mark_top_sequence(started, 1);
	live_mark_top_sequence(completed, 1);
	live_mark_top_sequence(started, 3);
	live_mark_top_sequence(completed, 0);
	live_mark_top_sequence(completed, LIVE_TOP_TRACKED_SEQUENCES + 1);
	live_mark_top_sequence(completed, LIVE_TOP_TRACKED_SEQUENCES);
	assert(completed[0] == 1 && completed[sizeof completed - 1] == 128);
	struct live_gray_window windows[LIVE_GRAY_WINDOWS] = {
	    [5] = {.first_seq = 660,
		   .frames = 2,
		   .vram_frames = 1,
		   .first_vram_seq = 661,
		   .first_fcram_seq = 660,
		   .capture_us = 80000,
		   .dma_wait_us = 6000,
		   .sample_us = 40000,
		   .jpeg_us = 60000,
		   .jpeg_bytes = 17400,
		   .flat_blocks = 90,
		   .reused_dct_rows = 150,
		   .direct_vram_frames = 1,
		   .direct_vram_us = 52000,
		   .band_frames = 1,
		   .pipeline_us = 140000,
		   .within_period = 1,
		   .cached_blocks = 73,
		   .probe_bytes = 1536,
		   .probe_read_us = 18,
		   .probe_convert_us = 43,
		   .probe_direct_us = 56,
		   .dma_probe = {.bytes = 11520,
				 .used_bytes = 6144,
				 .observed = 1,
				 .submit_us = 12,
				 .observed_us = 900,
				 .convert_us = 300,
				 .direct_us = 440}}};
	struct live_gray_display_event event = {25231, 660, 0x10c};
	struct live_stats s = {.old_model = true,
			       .display_events = &event,
			       .display_event_count = 1,
			       .gray_windows = windows,
			       .top_started = started,
			       .top_completed = completed,
			       .top_last_sequence = 4,
			       .top_capture.gray_tiles = {.frames = 4,
							  .overlap = 2,
							  .us = 20,
							  .overlap_us = 14},
			       .top_capture.gray_jpeg_failed = 1,
			       .top_capture.gray_jpeg_bytes = 3900,
			       .top_capture.gray_capture.vram_dma_frames = 2,
			       .top_capture.gray_capture.probe_dma_attempts = 2,
			       .top_capture.vram = {.ok = 3,
						    .failed = 1,
						    .read_us = 90,
						    .overlapping_reads = 1,
						    .overlapping_read_us = 50}};
	char text[8192];
	assert(live_stats_write(test_path, &s, NULL, 0));
	read_file(text, sizeof text);
	assert(strstr(text, "capture_vram_mean_us=30\n"));
	assert(strstr(text, "capture_vram_send_overlap_mean_us=50\n"));
	assert(strstr(text, "capture_vram_no_send_completion_mean_us=20\n"));
	assert(strstr(text, "capture_non_vram_ok=0\n"));
	assert(strstr(
	    text,
	    "top_submit_none_sequences=2,4\ntop_submit_partial_sequences=3\n"));
	assert(strstr(text, "gray_jpeg_frames=3\ngray_jpeg_failed=1\n"));
	assert(strstr(text, "gray_jpeg_mean_bytes=1300\n"));
	assert(strstr(text, "gray_capture_vram_dma_frames=2\n"));
	assert(strstr(text, "version=live-r28-native-gray-jpeg\n"));
	assert(strstr(
	    text,
	    "gray_window_5=25,660,2,1,661,660,40000,3000,20000,"
	    "30000,8700,90,150,1,52000,0,1,70000,1,73,1536,18,43,56,0\n"));
	assert(!strstr(text, "gray_window_0="));
	assert(strstr(text, "gray_probe_dma_attempts=2\n"));
	assert(
	    strstr(text, "gray_dma_probe_5=25,11520,6144,1,12,900,300,440\n"));
	assert(!strstr(text, "gray_dma_probe_0="));
	assert(strstr(text, "gray_display_event_0=25231,660,10c\n"));
	assert(strstr(text,
		      "source_layout=gray4_200x120_point_vram_or_dma\n"));
}

static void test_rejects_invalid_path(void)
{
	struct live_stats stats = {0};

	assert(!live_stats_write("Z:/no-such-dir/live-stats.txt", &stats, NULL,
				 0));
	assert(!live_stats_write(NULL, &stats, NULL, 0));
}

#include "session_report.h"

static void test_archive_commit(void)
{
	const char *path = "test-live-session-archive.txt";
	char tmp[96];
	assert(live_report_stage(path, tmp));
	FILE *out = fopen(tmp, "wb");
	assert(out && fputs("partial", out) >= 0 && fclose(out) == 0);
	assert(!live_report_commit(tmp, path, false));
	assert(!fopen(path, "rb") && !fopen(tmp, "rb"));
	assert(live_report_stage(path, tmp));
	out = fopen(tmp, "wb");
	assert(out && fputs("complete", out) >= 0 && fclose(out) == 0);
	assert(live_report_commit(tmp, path, true));
	assert(!live_report_stage(path, tmp));
	out = fopen(path, "rb");
	char data[16];
	assert(out && fgets(data, sizeof data, out) && !strcmp(data, "complete"));
	fclose(out);
	assert(remove(path) == 0);
}

int main(void)
{
	test_writes_snapshot();
	test_capture_sources();
	test_rejects_invalid_path();
	test_archive_commit();
	remove(test_path);
	puts("test_live_stats: ok");
	return 0;
}
