/*
 * Old 3DS video pipeline: two threads on two cores.
 *
 * The capture worker (core 1) packs the native 400x240 top screen
 * into a four-bit frame and hands it to the encoder
 * through a two-slot ring. The encoder runs on core 0 and writes the JPEG
 * that the sender puts on the wire.
 *
 * The split follows rec3ds (3ds-recorder/sysmod/source/main.c): its converter
 * runs on the game's core and its packer on the system core because keeping
 * both stages on one core dropped two frames in three at 400x240 and about
 * 35 ms a frame. On the Old 3DS core 1 carries the game, the capture read and
 * the sender, so the JPEG is the one stage that fits in the idle system core.
 */
#include "small_video.h"

#include "capture.h"
#include "capture_trace.h"
#include "live_jpeg.h"
#include "live_stream.h"
#include "live_stream_internal.h"

#include <string.h>

struct small_capture_storage small_capture_storage;
_Static_assert(LIVE_GRAY_FRAME_BYTES % 32 == 0 &&
		   SMALL_DMA_BANK_BYTES % 32 == 0,
	       "DMA must not invalidate cache lines owned by the encoder");
_Static_assert(sizeof stream.buffers.encoded[0] >= LIVE_GRAY_JPEG_MAX_BYTES &&
		   sizeof stream.buffers.pending_bytes >=
		       LIVE_GRAY_JPEG_MAX_BYTES &&
		   sizeof stream.buffers.send_arena >= LIVE_GRAY_JPEG_MAX_BYTES,
	       "one top frame must fit each stage of the low-memory pipeline");

static u32 elapsed_us(u64 start, u64 end)
{
	return (end - start) * 1000000ull / SYSCLOCK_ARM11;
}

static u32 video_send_count(void)
{
	return __atomic_load_n(&stream.counters.send_calls, __ATOMIC_RELAXED);
}

/* One captured frame waiting for the encoder. The pixels stay in the slot. */
struct gray_job {
	u32 pts, generation, epoch;
	u64 begin;
	u32 capture_us;
	bool vram;
};

static struct {
	LightLock lock;
	LightEvent ready;
	unsigned head,
	    tail; /* queued jobs are [head, tail), slot = index % 2 */
	struct gray_job jobs[2];
	unsigned dropped;
} stage;

static Thread gray_encoder;
static bool encoder_stopping;
static Handle native_cache_block;
static bool native_cache_tried;
enum { NATIVE_CACHE_ADDRESS = 0x11800000u };

/* Try only after a VRAM frame has been acquired. Snapshot storage takes
 * precedence. The encoder still works if the optional block is denied. */
static void open_native_cache(void)
{
	native_cache_tried = true;
	u32 bytes = (live_jpeg_gray4_native_cache_size() + 4095u) & ~4095u;
	Handle block;
	if (R_FAILED(svcCreateMemoryBlock(&block, 0, bytes, MEMPERM_READWRITE,
					  MEMPERM_READ)))
		return;
	if (R_FAILED(svcMapMemoryBlock(block, NATIVE_CACHE_ADDRESS,
				       MEMPERM_READWRITE, MEMPERM_DONTCARE))) {
		svcCloseHandle(block);
		return;
	}
	native_cache_block = block;
	live_jpeg_gray4_bind_native_cache((void *)NATIVE_CACHE_ADDRESS);
}

static u8 *gray_slot(unsigned index)
{
	return small_capture_storage.frames[index % 2];
}

static struct capture_stage_point stage_point(void)
{
	struct capture_stage_point p;
	p.send_before = video_send_count();
	p.turn_before =
	    __atomic_load_n(&stream.counters.sender_turns, __ATOMIC_RELAXED);
	p.kick_before =
	    __atomic_load_n(&small_capture_trace.kick_count, __ATOMIC_RELAXED);
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	u64 now = svcGetSystemTick();
	__atomic_signal_fence(__ATOMIC_SEQ_CST);
	p.send_after = video_send_count();
	p.turn_after =
	    __atomic_load_n(&stream.counters.sender_turns, __ATOMIC_RELAXED);
	p.kick_after =
	    __atomic_load_n(&small_capture_trace.kick_count, __ATOMIC_RELAXED);
	p.us = elapsed_us(stream.runtime.started, now);
	return p;
}

void capture_trace_stage_progress(unsigned completed)
{
	capture_trace_mark_stage(&small_capture_trace, stage_point(),
				 completed);
}

/*
 * Accumulate the per-block encoder split for live-stats.txt. Call it right
 * after a successful encode, while the counters still describe that frame.
 */
static void record_gray_encode_split(void)
{
	uint32_t dct_us, entropy_us, timed_blocks;

	if (!live_jpeg_gray4_timing(&dct_us, &entropy_us, &timed_blocks))
		return;
	struct live_top_capture_stats *stats = &stream.counters.top_capture;
	stats->gray_dct_us += dct_us;
	stats->gray_entropy_us += entropy_us;
	stats->gray_timed_blocks += timed_blocks;
	++stats->gray_timed_frames;
}

struct gray_frame_cost {
	bool vram;
	u32 capture_us, jpeg_us, pipeline_us;
	unsigned flat_blocks, reused_dct_rows, cached_blocks;
};

/* The encoder thread is the only writer. Save to the SD after streaming
 * stops. */
static void record_gray_frame(u32 seq, u64 queued, u32 bytes,
			      const struct gray_frame_cost *cost)
{
	u64 i = (queued - stream.runtime.started) /
		((u64)SYSCLOCK_ARM11 * LIVE_GRAY_WINDOW_SECONDS);
	if (i >= LIVE_GRAY_WINDOWS)
		return;
	struct live_gray_window *w = &stream.counters.gray_windows[i];
	if (!w->frames)
		w->first_seq = seq;
	++w->frames;
	u32 *first = cost->vram ? &w->first_vram_seq : &w->first_fcram_seq;
	if (!*first)
		*first = seq;
	w->vram_frames += cost->vram;
	if (cost->vram)
		w->dma_vram_us += cost->capture_us;
	w->capture_us += cost->capture_us;
	w->jpeg_us += cost->jpeg_us;
	w->jpeg_bytes += bytes;
	w->flat_blocks += cost->flat_blocks;
	w->reused_dct_rows += cost->reused_dct_rows;
	w->cached_blocks += cost->cached_blocks;
	w->pipeline_us += cost->pipeline_us;
	w->within_period += cost->pipeline_us <= 1000000u / LIVE_OLD_FPS;
}

static void record_gray_jpeg(unsigned quality, u32 size, unsigned limited,
			     u32 us, bool overlap)
{
	struct live_top_capture_stats *stats = &stream.counters.top_capture;
	stats->gray_jpeg_failed += !size;
	stats->gray_jpeg_bytes += size;
	if (stats->gray_jpeg_peak_bytes < size)
		stats->gray_jpeg_peak_bytes = size;
	stats->gray_jpeg_limited_frames += limited > 0;
	stats->gray_jpeg_limited_blocks += limited;
	stats->gray_jpeg_last_quality = quality;
	++stats->gray_tiles.frames;
	stats->gray_tiles.us += us;
	if (overlap) {
		++stats->gray_tiles.overlap;
		stats->gray_tiles.overlap_us += us;
	}
}

static void record_capture(bool vram, bool ok, u32 us, bool overlap)
{
	struct live_capture_source_stats *s =
	    vram ? &stream.counters.top_capture.vram
		 : &stream.counters.top_capture.other;
	if (ok) {
		s->ok++;
		s->read_us += us;
		if (us > s->max_us)
			s->max_us = us;
		if (us > 1000000u / LIVE_OLD_FPS)
			s->over_period++;
		if (overlap) {
			s->overlapping_reads++;
			s->overlapping_read_us += us;
		}
	} else {
		s->failed++;
	}
	if (!ok)
		return;
	stream.counters.convert_count[0]++;
	stream.counters.convert_sum_us[0] += us;
	if (us > stream.counters.convert_max_us[0])
		stream.counters.convert_max_us[0] = us;
}

static void record_encoder(u32 us, u32 size)
{
	stream.counters.attempts[0]++;
	stream.counters.sum_us[0] += us;
	__atomic_store_n(&stream.counters.last_encode_us[0], us,
			 __ATOMIC_RELAXED);
	if (us > stream.counters.max_us[0])
		stream.counters.max_us[0] = us;
	if (size > stream.counters.max_bytes[0])
		stream.counters.max_bytes[0] = size;
}

/* Read one native frame into dst. Runs on the capture thread. */
static bool capture_frame(u8 *dst, u32 generation, u64 begin,
			  struct gray_frame_cost *cost)
{
	bool vram = false;
	u32 sends = video_send_count();
	bool ok = small_capture_gray_top(dst, generation, small_capture_current,
					 &vram);
	cost->capture_us = elapsed_us(begin, svcGetSystemTick());
	cost->vram = vram;
	record_capture(vram, ok, cost->capture_us, video_send_count() != sends);
	return ok;
}

/*
 * Encode one job and hand it to the sender. Runs on the encoder thread; the
 * quality it starts from is whatever the previous frame left behind.
 */
static void encode_job(const struct gray_job *job, const u8 *pixels)
{
	unsigned target, ceiling, q;

	LightLock_Lock(&stream.runtime.lock);
	target = stream.settings.quality_target;
	ceiling = target ? target : LIVE_GRAY_QUALITY_MAX;
	q = target ? target : stream.settings.quality;
	LightLock_Unlock(&stream.runtime.lock);
	if (q > ceiling)
		q = ceiling;

	if (job->vram && !native_cache_tried)
		open_native_cache();
	u8 *out = stream.buffers.encoded[0];
	u32 sends = video_send_count();
	u64 encode_begin = svcGetSystemTick();
	unsigned limited = 0;
	u32 size = live_jpeg_encode_gray4(pixels, q, out, MAX_JPEG,
					  small_capture_current,
					  job->generation, &limited);
	u64 done = svcGetSystemTick();
	u32 jpeg_us = elapsed_us(encode_begin, done);
	record_gray_encode_split();
	record_gray_jpeg(q, size, limited, jpeg_us,
			 video_send_count() != sends);
	record_encoder(jpeg_us, size);
	if (!size) {
		bool current = small_capture_current(job->generation);
		/* Retry an oversized automatic JPEG at a lower Q next frame. */
		LightLock_Lock(&stream.runtime.lock);
		if (current && job->epoch == stream.settings.config_epoch &&
		    !target && q > 15)
			stream.settings.quality = q > 20 ? q - 5 : 15;
		LightLock_Unlock(&stream.runtime.lock);
		return;
	}

	struct gray_frame_cost cost = {
	    .vram = job->vram,
	    .capture_us = job->capture_us,
	    .jpeg_us = jpeg_us,
	    .pipeline_us = elapsed_us(job->begin, done),
	};
	live_jpeg_gray4_work(&cost.flat_blocks, &cost.reused_dct_rows);
	cost.cached_blocks = live_jpeg_gray4_cached_blocks();

	LivePendingPair pair = {
	    .epoch = job->epoch,
	    .stamp = job->pts,
	    .length = {size, 0},
	};
	u32 bytes = live_pending_bytes(&pair);
	bool notify_sender = false;
	LightLock_Lock(&stream.runtime.lock);
	if (job->epoch != stream.settings.config_epoch ||
	    !small_capture_current(job->generation))
		goto unlock;
	stream.counters.pairs++;
	/*
	 * Hold the average frame near LIVE_GRAY_JPEG_TARGET_BYTES so the
	 * sender keeps its 15 Hz cadence with room for parity and headers.
	 * A hard ceiling is unnecessary: the encoder never exceeds
	 * LIVE_GRAY_JPEG_MAX_BYTES.
	 */
	if (bytes > LIVE_GRAY_JPEG_TARGET_BYTES + 512)
		q = live_lower_quality(q, bytes, LIVE_GRAY_JPEG_TARGET_BYTES);
	else if (bytes < LIVE_GRAY_JPEG_TARGET_BYTES * 7 / 8 && q < ceiling)
		++q;
	stream.settings.quality = q;
	while (!live_pending_fits(&stream.pending, bytes,
				  sizeof stream.buffers.pending_bytes)) {
		live_stream_discard_pending(stream.pending.head,
					    TIMING_REPLACED);
		stream.counters.replaced++;
	}
	pair.seq = ++stream.runtime.sequence;
	pair.queued = svcGetSystemTick();
	record_gray_frame(pair.seq, pair.queued, bytes, &cost);
	unsigned slot =
	    live_pending_append(&stream.pending, stream.buffers.pending_bytes,
				sizeof stream.buffers.pending_bytes, pair);
	u8 *store =
	    stream.buffers.pending_bytes + stream.pending.slots[slot].offset;
	memcpy(store, out, size);
	__atomic_add_fetch(&stream.counters.jpeg_frames[0], 1,
			   __ATOMIC_RELAXED);
	notify_sender = true;
unlock:
	LightLock_Unlock(&stream.runtime.lock);
	if (notify_sender)
		LightEvent_Signal(&stream.runtime.sender_wake);
}

static void gray_encoder_main(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&encoder_stopping, __ATOMIC_ACQUIRE)) {
		LightEvent_Wait(&stage.ready);
		for (;;) {
			struct gray_job job;
			unsigned index;

			LightLock_Lock(&stage.lock);
			if (stage.head == stage.tail) {
				LightLock_Unlock(&stage.lock);
				break;
			}
			index = stage.head % 2;
			job = stage.jobs[index];
			LightLock_Unlock(&stage.lock);
			encode_job(&job, gray_slot(index));
			LightLock_Lock(&stage.lock);
			++stage.head;
			LightLock_Unlock(&stage.lock);
		}
	}
}

bool small_video_encoder_start(void)
{
	LightLock_Init(&stage.lock);
	LightEvent_Init(&stage.ready, RESET_ONESHOT);
	stage.head = stage.tail = 0;
	stage.dropped = 0;
	memset(stage.jobs, 0, sizeof stage.jobs);
	__atomic_store_n(&encoder_stopping, false, __ATOMIC_RELEASE);
	/*
	 * The system core runs the HOME Menu applet and every system service.
	 * At 0x30 the encoder split that core evenly with them and the HOME
	 * screen became sluggish; 0x3c puts it below all of them, and the idle
	 * time the core has left is still far more than the ~14 ms a frame the
	 * encoder needs. A frame lost while HOME renders its own screen costs
	 * nothing.
	 */
	gray_encoder =
	    threadCreate(gray_encoder_main, NULL, 8 * 1024, 0x3c, 0, false);
	return gray_encoder != NULL;
}

void small_video_encoder_stop(void)
{
	if (!gray_encoder)
		return;
	__atomic_store_n(&encoder_stopping, true, __ATOMIC_RELEASE);
	LightEvent_Signal(&stage.ready);
	threadJoin(gray_encoder, U64_MAX);
	threadFree(gray_encoder);
	gray_encoder = NULL;
	if (native_cache_block) {
		live_jpeg_gray4_bind_native_cache(NULL);
		svcUnmapMemoryBlock(native_cache_block, NATIVE_CACHE_ADDRESS);
		svcCloseHandle(native_cache_block);
		native_cache_block = 0;
	}
	native_cache_tried = false;
}

void small_video_frame(u32 pts, u32 generation)
{
	LightLock_Lock(&stream.runtime.lock);
	u32 epoch = stream.settings.config_epoch;
	LightLock_Unlock(&stream.runtime.lock);

	u64 begin = svcGetSystemTick();
	unsigned index;
	LightLock_Lock(&stage.lock);
	/* head stays owned by the encoder until it finishes reading. */
	if (stage.tail - stage.head >= 2) {
		++stage.dropped;
		LightLock_Unlock(&stage.lock);
		__atomic_add_fetch(&stream.counters.replaced, 1,
				   __ATOMIC_RELAXED);
		return;
	}
	index = stage.tail;
	LightLock_Unlock(&stage.lock);

	struct gray_frame_cost cost = {0};
	if (!capture_frame(gray_slot(index), generation, begin, &cost)) {
		enum capture_outcome why = CT_CAPTURE_FAILED;
		if (!small_capture_current(generation))
			why = CT_INVALIDATED;
		capture_trace_note(&small_capture_trace, why, 0, pts,
				   cost.capture_us, 0);
		return;
	}
	LightLock_Lock(&stage.lock);
	stage.jobs[index % 2] = (struct gray_job){
	    .pts = pts,
	    .generation = generation,
	    .epoch = epoch,
	    .begin = begin,
	    .capture_us = cost.capture_us,
	    .vram = cost.vram,
	};
	++stage.tail;
	LightLock_Unlock(&stage.lock);
	small_capture_trace.queue_ready =
	    elapsed_us(stream.runtime.started, svcGetSystemTick());
	capture_trace_note(&small_capture_trace, CT_QUEUED, 0, pts,
			   cost.capture_us, 0);
	LightEvent_Signal(&stage.ready);
}
