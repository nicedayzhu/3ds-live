// Capture only the displayed left-eye framebuffer of each LCD and the DSP final
// mix.
#include "capture.h"
#include "capture_schedule.h"
#include "buffers.h"
#include "live_stream.h"
#include <string.h>

#define VRAM_PHYS 0x18000000u
#define VRAM_MAPPED 0x1F000000u
#define VRAM_BYTES 0x00600000u
#define FCRAM_PHYS 0x20000000u
#define MIX_WORDS 160u

typedef enum {
	BUFFER_FREE,
	CONVERT_PENDING,
	CONVERTED,
	CONVERT_FAILED
} ConvertState;
typedef struct {
	u8 *pixels;
#ifdef LIVE_SMALL_MEMORY
	Handle snapshot_block;
	u32 shared_attempt_bytes;
#endif
	Handle dma;
	u32 addr, observedAddr, selection, mode, stride, bytes, capacity,
	    submittedPts;
	u64 captured, modeChanged, retryAfter, lastPoll;
	u32 lastSwapUs, retryDelayUs;
	LiveVramCadence fixedVram;
	bool valid, wide, pendingChange, preciseSwap;
	u32 dmaMode, dmaStride;
	u64 dmaTick;
	ConvertState conversion;
} Screen;

static Screen screens[2];
static u64 epoch;
static u32 appPid, appBase;
static u64 nextAppLookup;
static Thread audioThread;
static Thread converter;
static LightEvent frameReady;
static bool stopping;
static bool audioReset;

static u32 timestamp(u64 ticks)
{
	const u64 elapsed = ticks - epoch;
	return (u32)((elapsed / SYSCLOCK_ARM11) * 1000000ull +
		     (elapsed % SYSCLOCK_ARM11) * 1000000ull / SYSCLOCK_ARM11);
}

static void release_pixels(Screen *s)
{
#ifdef LIVE_SMALL_MEMORY
	if (s->snapshot_block) {
		svcUnmapMemoryBlock(s->snapshot_block, (u32)s->pixels);
		svcCloseHandle(s->snapshot_block);
		s->snapshot_block = 0;
	} else
#endif
	    if (s->pixels)
		live_free_pages((u32)s->pixels, s->capacity);
	s->pixels = NULL;
	s->capacity = 0;
}

static bool in_vram(u32 addr)
{
	return addr >= VRAM_PHYS && addr - VRAM_PHYS < VRAM_BYTES;
}

static Handle open_display_application(void)
{
	Handle app;
	if (appPid && R_SUCCEEDED(svcOpenProcess(&app, appPid)))
		return app;
	appPid = appBase = 0;
	const u64 now = svcGetSystemTick();
	if (now < nextAppLookup)
		return 0;
	nextAppLookup = now + SYSCLOCK_ARM11 / 2;
	u32 pids[64];
	s32 count;
	if (R_FAILED(svcGetProcessList(&count, pids, 64)))
		return 0;
	for (s32 i = count < 64 ? count : 64; i > 0; --i) {
		if (R_FAILED(svcOpenProcess(&app, pids[i - 1])))
			continue;
		s64 title;
		if (R_SUCCEEDED(svcGetProcessInfo(&title, app, 0x10001))) {
			const u32 kind = (u64)title >> 32;
			if (kind == 0x00040000 || kind == 0x00040010 ||
			    kind == 0x00040002) {
				appPid = pids[i - 1];
				return app;
			}
		}
		svcCloseHandle(app);
	}
	return 0;
}

u32 capture_application_pid(void)
{
	Handle app = open_display_application();
	if (app)
		svcCloseHandle(app);
	return appPid;
}

static bool framebuffer_mapped(Handle app, u32 va, u32 bytes)
{
	const u32 end = va + bytes;
	for (unsigned part = 0; part < 8 && va < end; ++part) {
		MemInfo info;
		PageInfo page;
		if (R_FAILED(svcQueryProcessMemory(&info, &page, app, va)) ||
		    !(info.perm & MEMPERM_READ) ||
		    info.state == MEMSTATE_FREE ||
		    info.state == MEMSTATE_RESERVED ||
		    info.base_addr + info.size <= va)
			return false;
		va = info.base_addr + info.size;
	}
	return va >= end;
}

static Handle start_display_dma(const Screen *screen, Handle source,
				u32 address, bool dest_may_be_dirty)
{
	Handle dma = 0;
	DmaConfig config;
	dmaConfigInitDefault(&config);
	config.flags = 0;
	// Only touch the destination cache after establishing a readable
	// source.
	if (dest_may_be_dirty &&
	    R_FAILED(svcInvalidateProcessDataCache(
		CUR_PROCESS_HANDLE, (u32)screen->pixels, screen->bytes)))
		return 0;
	if (R_FAILED(svcStartInterProcessDma(&dma, CUR_PROCESS_HANDLE,
					     (u32)screen->pixels, source,
					     address, screen->bytes, &config)))
		return 0;
	return dma;
}

#ifndef LIVE_SMALL_MEMORY
/* Whole-frame DMA into the screen buffer. Only the New 3DS poller copies a
 * complete LCD at once; the Old 3DS module reads bands or columns directly. */
static Handle copy_display(const Screen *screen)
{
	if (in_vram(screen->addr)) {
		const u32 offset = screen->addr - VRAM_PHYS;
		if (screen->bytes > VRAM_BYTES - offset)
			return 0;
		return start_display_dma(screen, CUR_PROCESS_HANDLE,
					 VRAM_MAPPED + offset, true);
	}
	const u32 appBytes = OS_KernelConfig->memregion_sz[0];
	if (screen->addr < FCRAM_PHYS || screen->bytes > appBytes)
		return 0;
	const u32 offset = screen->addr - FCRAM_PHYS;
	if (offset > appBytes - screen->bytes)
		return 0;
	Handle app = open_display_application();
	if (!app)
		return 0;
	Handle dma = 0;
	const u32 bases[] = {0x14000000u, 0x30000000u};
	for (unsigned i = 0; i < 2; ++i) {
		if (appBase && appBase != bases[i])
			continue;
		const u32 va = bases[i] + offset;
		if (!framebuffer_mapped(app, va, screen->bytes))
			continue;
		dma = start_display_dma(screen, app, va, true);
		if (dma) {
			appBase = bases[i];
			break;
		}
	}
	// The game must remain free to close or switch between any two display
	// copies.
	svcCloseHandle(app);
	if (!dma)
		appPid = appBase = 0;
	return dma;
}
#endif /* !LIVE_SMALL_MEMORY */

#ifdef LIVE_SMALL_MEMORY
#include "small_video.h"
#include "capture_trace.h"
#include "session_report.h"
#include "live_stream_internal.h"
#include "convert.h"
struct capture_trace small_capture_trace;

static u32 trace_time_us(u64 tick)
{
	return (u32)((tick - stream.runtime.started) * 1000000ull /
		     SYSCLOCK_ARM11);
}

/* Encoder diagnostics clock: the same session microsecond scale the trace
 * uses, so the per-block split lines up with the per-frame times. */
#ifdef LIVE_FRAME_TIMING
static u32 gray_clock_us(void)
{
	return trace_time_us(svcGetSystemTick());
}
#endif
static u32 captureGeneration;
static u64 lastKick;
static u32 status_updates;

void capture_note_status_update(void)
{
	++status_updates;
}

bool small_capture_current(u32 generation)
{
	/* A queued wake can outlive HOME invalidation and observe the new
	 * generation while the LCDs are still changing owners. */
	return !live_stream_capture_paused() && live_peer_ready() &&
	       !__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) &&
	       generation ==
		   __atomic_load_n(&captureGeneration, __ATOMIC_ACQUIRE);
}

static bool wait_display_dma(Handle dma, u32 generation, bool (*current)(u32))
{
	if (!dma)
		return false;
	DmaState state;
	const u64 deadline = svcGetSystemTick() + SYSCLOCK_ARM11 / 40;
	bool done = false;
	while (R_SUCCEEDED(svcGetDmaState(&state, dma))) {
		if (state == DMASTATE_DONE) {
			done = true;
			break;
		}
		if (svcGetSystemTick() >= deadline || !current(generation))
			break;
		svcSleepThread(50000);
	}
	if (!done)
		svcStopDma(dma);
	svcCloseHandle(dma);
	return done;
}

static bool read_dma_cache(u8 *chunk, u32 bytes)
{
	return R_SUCCEEDED(svcInvalidateProcessDataCache(CUR_PROCESS_HANDLE,
							 (u32)chunk, bytes));
}

/* Keep the checked source handle only until this single LCD capture ends.
 * Validation and address resolution need not be repeated for every group. */
static Handle native_first_group(u32 addr, u32 span, const Screen *block,
				 Handle *source, u32 *va)
{
	if (in_vram(addr)) {
		*va = VRAM_MAPPED + (addr - VRAM_PHYS);
		*source = CUR_PROCESS_HANDLE;
		return start_display_dma(block, *source, *va, true);
	}
	const u32 app_bytes = OS_KernelConfig->memregion_sz[0];
	if (addr < FCRAM_PHYS || span > app_bytes ||
	    addr - FCRAM_PHYS > app_bytes - span)
		return 0;
	Handle app = open_display_application();
	if (!app)
		return 0;
	/* A readable mapping can still reject DMA. Try both aliases before
	 * dropping the frame, preferring the most recently working one. */
	const u32 first = appBase == 0x30000000u ? 0x30000000u : 0x14000000u;
	const u32 bases[] = {first,
			     first == 0x14000000u ? 0x30000000u : 0x14000000u};
	for (unsigned i = 0; i < 2; ++i) {
		*va = bases[i] + (addr - FCRAM_PHYS);
		if (!framebuffer_mapped(app, *va, span))
			continue;
		Handle dma = start_display_dma(block, app, *va, true);
		if (dma) {
			appBase = bases[i];
			*source = app;
			return dma;
		}
	}
	svcCloseHandle(app);
	appBase = appPid = 0;
	return 0;
}

static u32 top_display_address(void)
{
	const volatile u32 *lcd = (const volatile u32 *)0x1EF00400u;
	return lcd[(lcd[0x78 / 4] & 1) ? 0x6c / 4 : 0x68 / 4];
}

/* Both cores read the same displayed field. Each half owns one raw DMA
 * bank and a disjoint, cache-line-aligned half of the unpublished gray slot.
 * The capture worker joins its peer even after cancellation. */
struct vram_half {
	u8 *gray;
	u32 address, pitch, row_bytes, format, generation;
	u64 deadline, wait, sample, bytes;
	unsigned groups;
	bool ok, flipped, late;
};

static Thread vram_worker;
static LightEvent vram_ready, vram_done;
static struct vram_half *vram_job;

static bool vram_field_open(struct vram_half *part, u64 now)
{
	part->flipped = top_display_address() != part->address;
	part->late = now >= part->deadline;
	return !part->flipped && !part->late;
}

static void capture_vram_half(struct vram_half *part, unsigned half)
{
	unsigned x = half * 200, end = x + 200;
	unsigned group =
	    1 + (SMALL_DMA_BANK_BYTES - part->row_bytes) / part->pitch;
	u8 *bank = small_capture_storage.dma[half];
	while (x < end && small_capture_current(part->generation)) {
		if (!vram_field_open(part, svcGetSystemTick()))
			return;
		unsigned n = end - x < group ? end - x : group;
		Screen block = {.pixels = bank,
				.bytes =
				    (n - 1) * part->pitch + part->row_bytes};
		u64 start = svcGetSystemTick();
		Handle dma = start_display_dma(
		    &block, CUR_PROCESS_HANDLE,
		    VRAM_MAPPED + (part->address - VRAM_PHYS) + x * part->pitch,
		    x == half * 200);
		if (!wait_display_dma(dma, part->generation,
				      small_capture_current))
			return;
		u64 copied = svcGetSystemTick();
		part->wait += copied - start;
		++part->groups;
		part->bytes += block.bytes;
		if (!vram_field_open(part, copied) ||
		    !read_dma_cache(bank, block.bytes))
			return;
		fb_to_gray4_native(part->gray + x * 120, bank, part->format, n,
				   part->pitch);
		part->sample += svcGetSystemTick() - copied;
		x += n;
	}
	part->ok = x == end;
}

static void vram_half_worker(void *unused)
{
	(void)unused;
	for (;;) {
		LightEvent_Wait(&vram_ready);
		struct vram_half *part =
		    __atomic_load_n(&vram_job, __ATOMIC_ACQUIRE);
		if (!part)
			break;
		capture_vram_half(part, 1);
		__atomic_store_n(&vram_job, NULL, __ATOMIC_RELEASE);
		LightEvent_Signal(&vram_done);
	}
}

static bool capture_vram_field(struct vram_half first,
			       struct live_gray_capture_stats *stats, u64 *wait,
			       u64 *sample)
{
	struct vram_half second = first;
	__atomic_store_n(&vram_job, &second, __ATOMIC_RELEASE);
	LightEvent_Signal(&vram_ready);
	capture_vram_half(&first, 0);
	do {
		LightEvent_Wait(&vram_done);
	} while (__atomic_load_n(&vram_job, __ATOMIC_ACQUIRE));
	*wait = first.wait + second.wait;
	*sample = first.sample + second.sample;
	stats->dma_groups += first.groups + second.groups;
	stats->dma_bytes += first.bytes + second.bytes;
	++stats->parallel_attempts;
	stats->parallel_late += first.late || second.late;
	stats->flipped_frames += first.flipped || second.flipped;
	bool ok = first.ok && second.ok;
	stats->vram_dma_frames += ok;
	return ok;
}

static void stop_vram_worker(void)
{
	if (!vram_worker)
		return;
	__atomic_store_n(&vram_job, NULL, __ATOMIC_RELEASE);
	LightEvent_Signal(&vram_ready);
	threadJoin(vram_worker, U64_MAX);
	threadFree(vram_worker);
	vram_worker = NULL;
}

static void restore_capture_priority(s32 *previous)
{
	if (*previous >= 0) {
		svcSetThreadPriority(CUR_THREAD_HANDLE, *previous);
		*previous = -1;
	}
}

/*
 * Copy the top screen in column groups and pack four-bit luma straight from
 * the copied pixels. The DMA moves complete columns because they are
 * contiguous; the conversion then runs on cached memory.
 */
static bool native_dma_frame(u8 *dst, u32 addr, u32 span, u32 format,
			     u32 row_bytes, u32 pitch, unsigned columns,
			     u32 generation, bool (*current)(u32),
			     u64 *wait_ticks, u64 *sample_ticks, s32 *previous)
{
	if (!current(generation))
		return false;
	struct live_gray_capture_stats *stats =
	    &stream.counters.top_capture.gray_capture;
	Screen *screen = &screens[0];
	bool snapshot = screen->capacity >= span;
	u8 *first = snapshot ? screen->pixels : small_capture_storage.dma[0];
	const unsigned group_cols =
	    snapshot ? columns : 1 + (SMALL_DMA_BANK_BYTES - row_bytes) / pitch;
	const unsigned first_count =
	    columns < group_cols ? columns : group_cols;
	Screen block = {.pixels = first,
			.bytes = (first_count - 1) * pitch + row_bytes};
	u32 va;
	Handle source;
	Handle dma = native_first_group(addr, span, &block, &source, &va);
	if (!dma)
		return false;
	unsigned next = 0, x = 0;
	bool ok = true;
	while (x < columns && current(generation)) {
		u8 *pixels = next ? small_capture_storage.dma[1] : first;
		unsigned n =
		    columns - x < group_cols ? columns - x : group_cols;
		u32 bytes = (n - 1) * pitch + row_bytes;
		u64 wait = svcGetSystemTick();
		ok = wait_display_dma(dma, generation, current);
		dma = 0;
		*wait_ticks += svcGetSystemTick() - wait;
		if (!ok)
			break;
		stats->dma_groups++;
		stats->dma_bytes += bytes;
		if (top_display_address() != addr) {
			++stats->flipped_frames;
			break;
		}
		if (!current(generation))
			break;
		/* A completed whole-frame DMA belongs to this worker. The
		 * display can flip while we invalidate its cache and convert it
		 * to luma. */
		if (snapshot)
			restore_capture_priority(previous);
		ok = read_dma_cache(pixels, bytes);
		if (!ok)
			break;
		next ^= 1;
		unsigned left = columns - x - n;
		if (left) {
			unsigned count = left < group_cols ? left : group_cols;
			Screen block = {
			    .pixels = small_capture_storage.dma[next],
			    .bytes = (count - 1) * pitch + row_bytes};
			/* Invalidate old CPU writes once per bank. Only DMA
			 * writes it again until the encoder gets it back;
			 * finish_group still invalidates before every read. */
			dma = start_display_dma(&block, source,
						va + (x + n) * pitch, x == 0);
			if (!dma) {
				ok = false;
				break;
			}
		}
		u64 sample = svcGetSystemTick();
		fb_to_gray4_native(dst + x * 120, pixels, format, n, pitch);
		*sample_ticks += svcGetSystemTick() - sample;
		x += n;
	}
	if (dma) {
		svcStopDma(dma);
		svcCloseHandle(dma);
	}
	if (source != CUR_PROCESS_HANDLE) {
		svcCloseHandle(source);
		if (!ok)
			appBase = appPid = 0;
	}
	return ok && x == columns;
}

/* Read a fixed VRAM source in small groups and check for a flip between them.
 */
static bool native_direct_frame(u8 *dst, u32 address, u32 format, u32 pitch,
				u32 generation, bool (*current)(u32))
{
	const u8 *src = (const u8 *)(VRAM_MAPPED + (address - VRAM_PHYS));

	/* Eight LCD columns per check: about 11 KiB of VRAM in flight. */
	for (unsigned x = 0; x < 400; x += 8) {
		if (!current(generation) || top_display_address() != address)
			return false;
		unsigned n = 400 - x < 8 ? 400 - x : 8;
		fb_to_gray4_native(dst + x * 120, src + x * pitch, format, n,
				   pitch);
	}
	return true;
}

/* Select the source address only after waiting for the next displayed field. */
static u64 align_to_flip(const volatile u32 *lcd)
{
	u64 last = svcGetSystemTick(), deadline = last + SYSCLOCK_ARM11 / 55;
	const u32 before = lcd[0x78 / 4] & 1u;
	if (lcd[0x68 / 4] == lcd[0x6c / 4])
		return 0;
	while (svcGetSystemTick() < deadline) {
		u64 now = svcGetSystemTick();
		if ((lcd[0x78 / 4] & 1u) != before)
			return last + SYSCLOCK_ARM11 / 60;
		last = now;
		svcSleepThread(20000);
	}
	return 0;
}

/* A single DMA into an owned raw snapshot isolates source acquisition
 * from grayscale conversion and JPEG. The module keeps the handle local. */
static void prepare_snapshot(Screen *screen, u32 span, bool vram,
			     struct live_gray_capture_stats *stats)
{
	if (screen->capacity >= span)
		return;
	u32 bytes = (span + 4095u) & ~4095u;
	if (!screen->retryAfter) {
		release_pixels(screen);
		screen->pixels = live_map_pages(0x0d000000u, bytes);
		screen->capacity = screen->pixels ? bytes : 0;
		screen->retryAfter = U64_MAX;
	}
	if (!vram || screen->capacity >= span ||
	    screen->shared_attempt_bytes == bytes)
		return;
	screen->shared_attempt_bytes = bytes;
	Handle block = 0;
	Result rc = svcCreateMemoryBlock(&block, 0, bytes, MEMPERM_READWRITE,
					 MEMPERM_READ);
	stats->snapshot_create_result = (u32)rc;
	if (R_FAILED(rc))
		return;
	/* The kernel checks this mapping for overlap. No handle is exported. */
	const u32 address = 0x11000000u;
	rc = svcMapMemoryBlock(block, address, MEMPERM_READWRITE,
			       MEMPERM_DONTCARE);
	stats->snapshot_map_result = (u32)rc;
	if (R_FAILED(rc)) {
		svcCloseHandle(block);
		return;
	}
	release_pixels(screen);
	screen->pixels = (u8 *)address;
	screen->capacity = bytes;
	screen->snapshot_block = block;
}

static bool read_gray_top(u8 *gray, u32 generation, bool (*current)(u32),
			  bool *vram, s32 *previous)
{
	const volatile u32 *lcd = (const volatile u32 *)0x1EF00400u;
	u64 field_end = align_to_flip(lcd);
	const u32 mode = lcd[0x70 / 4], stride = lcd[0x90 / 4];
	const u32 address = top_display_address();
	const u32 format = mode & 7;
	const u32 row_bytes = 240 * (format == 0 ? 4 : format == 1 ? 3 : 2);
	enum { columns = 400 };
	const bool mapped_vram = in_vram(address);
	if (!mapped_vram)
		restore_capture_priority(previous);
	if (vram)
		*vram = mapped_vram;
	if (format > 4 || stride < row_bytes ||
	    stride > LIVE_CAPTURE_MAX_STRIDE)
		return false;
	const u32 pitch = !(mode & 0x60) ? 2 * stride : stride;
	const u32 span = (columns - 1) * pitch + row_bytes;
	if ((u64)address + span > UINT32_MAX)
		return false;
	if (mapped_vram && span > VRAM_BYTES - (address - VRAM_PHYS))
		return false;
	struct live_gray_capture_stats *s =
	    &stream.counters.top_capture.gray_capture;
	u64 sample = 0, wait = 0;
	if (generation)
		prepare_snapshot(&screens[0], span, mapped_vram, s);
	s->attempts++;
	s->format_frames[format]++;
	if (pitch != stride)
		s->wide_frames++;
	bool parallel = generation && field_end && mapped_vram && vram_worker &&
			screens[0].retryAfter && screens[0].capacity < span;
	bool copied;
	if (parallel) {
		struct vram_half field = {.gray = gray,
					  .address = address,
					  .pitch = pitch,
					  .row_bytes = row_bytes,
					  .format = format,
					  .generation = generation,
					  .deadline = field_end};
		copied = capture_vram_field(field, s, &wait, &sample);
	} else {
		copied = native_dma_frame(gray, address, span, format,
					  row_bytes, pitch, columns, generation,
					  current, &wait, &sample, previous);
	}
	if (copied && mapped_vram && screens[0].capacity >= span)
		++s->vram_snapshot_frames;
	if (copied)
		s->dma_frames++;
	else if (current(generation))
		s->dma_failures++;
	if (!copied && !parallel && mapped_vram && current(generation) &&
	    top_display_address() == address) {
		u64 begin = svcGetSystemTick();
		copied = native_direct_frame(gray, address, format, pitch,
					     generation, current);
		sample += svcGetSystemTick() - begin;
		if (copied && top_display_address() != address) {
			++s->flipped_frames;
			copied = false;
		}
		if (copied)
			s->direct_frames++;
	}
	s->sample_us += sample * 1000000ull / SYSCLOCK_ARM11;
	s->dma_wait_us += wait * 1000000ull / SYSCLOCK_ARM11;
	if (!current(generation)) {
		s->cancelled++;
		return false;
	}
	return copied && lcd[0x70 / 4] == mode && lcd[0x90 / 4] == stride;
}

bool small_capture_gray_top(u8 *gray, u32 generation, bool (*current)(u32),
			    bool *vram)
{
	/* Catch the flip promptly on HOME; JPEG and normal game capture
	 * retain their background priorities. No busy waiting for VBlank. */
	s32 priority, previous = -1;
	if (generation && in_vram(top_display_address()) &&
	    R_SUCCEEDED(svcGetThreadPriority(&priority, CUR_THREAD_HANDLE)) &&
	    priority > 0x30 &&
	    R_SUCCEEDED(svcSetThreadPriority(CUR_THREAD_HANDLE, 0x30)))
		previous = priority;
	bool ok = read_gray_top(gray, generation, current, vram, &previous);
	restore_capture_priority(&previous);
	return ok;
}

void small_capture_reset_app(void)
{
	appBase = appPid = 0;
	nextAppLookup = 0;
}

/* The main thread owns lastKick. Leave the notification loop responsive
 * during a long interval and preserve the absolute deadline after jitter. */
u64 capture_top_sleep_ns(void)
{
	const u64 period = SYSCLOCK_ARM11 / live_fps();
	const u64 elapsed = svcGetSystemTick() - lastKick;
	if (elapsed >= period)
		return 0;
	const u64 ns = (period - elapsed) * 1000000000ull / SYSCLOCK_ARM11;
	return ns < 12000000 ? ns : 12000000;
}

static void small_capture_main(void *unused)
{
	(void)unused;
	u32 seen = 0;
	while (!__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
		u32 wait_start = trace_time_us(svcGetSystemTick());
		LightEvent_Wait(&frameReady);
		u32 first_signal =
		    capture_trace_take_signal(&small_capture_trace);
		u64 woke = svcGetSystemTick();
		capture_trace_wake(&small_capture_trace, wait_start,
				   first_signal, trace_time_us(woke));
		u32 generation =
		    __atomic_load_n(&captureGeneration, __ATOMIC_ACQUIRE);
		if (small_capture_current(generation)) {
			if (seen != generation) {
				small_capture_reset_app();
				screens[0].retryAfter = 0;
				screens[0].shared_attempt_bytes = 0;
				seen = generation;
			}
			small_video_frame(timestamp(svcGetSystemTick()),
					  generation);
		}
		capture_trace_finish(&small_capture_trace,
				     trace_time_us(svcGetSystemTick()));
	}
}
#else
// A screen's one DMA buffer stays owned by the converter until it publishes the
// result. The display poller can still observe swaps on both LCDs while RGB ->
// YCbCr is running.
static void convert_main(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
		LightEvent_Wait(&frameReady);
		for (unsigned index = 0; index < 2; ++index) {
			Screen *s = &screens[index];
			if (__atomic_load_n(&s->conversion, __ATOMIC_ACQUIRE) !=
			    CONVERT_PENDING)
				continue;
			bool ok = R_SUCCEEDED(svcInvalidateProcessDataCache(
			    CUR_PROCESS_HANDLE, (u32)s->pixels, s->bytes));
			if (ok) {
				// Read the same 400 even columns in 800-wide
				// mode without rewriting the DMA buffer.
				const u32 stride =
				    s->wide ? 2 * s->dmaStride : s->dmaStride;
				ok = live_submit(index, s->pixels, s->dmaMode,
						 stride, timestamp(s->dmaTick),
						 false);
			}
			__atomic_store_n(&s->conversion,
					 ok ? CONVERTED : CONVERT_FAILED,
					 __ATOMIC_RELEASE);
		}
	}
}

static void defer_retry(Screen *s, u64 now)
{
	// A static FCRAM screen may never swap again. Retry the missed capture
	// once the deadline expires even if the display still uses that buffer.
	s->captured = 0;
	s->fixedVram = (LiveVramCadence){0};
	s->retryDelayUs = live_capture_retry_us(s->retryDelayUs, live_fps());
	s->retryAfter = now + (u64)SYSCLOCK_ARM11 * s->retryDelayUs / 1000000u;
}

static void poll_screen(unsigned index, u64 now, bool enabled)
{
	Screen *s = &screens[index];
	const volatile u32 *lcd =
	    (const volatile u32 *)(0x1EF00400u + index * 0x100u);
	const u32 selection = lcd[0x78 / 4] & 1;
	const u32 addr = lcd[selection ? 0x6C / 4 : 0x68 / 4];
	const u32 mode = lcd[0x70 / 4], stride = lcd[0x90 / 4];
	if (mode != s->mode || stride != s->stride ||
	    in_vram(addr) != in_vram(s->observedAddr)) {
		s->mode = mode;
		s->stride = stride;
		s->valid = false;
		s->captured = 0;
		s->fixedVram = (LiveVramCadence){0};
		s->modeChanged = now;
	}
	// Remember intervening swaps. A 60 Hz game can already be back on the
	// same buffer when the 30 Hz capture is due, even though its contents
	// changed twice in the meantime.
	const bool changed =
	    addr != s->observedAddr || selection != s->selection;
	const u32 nowUs = timestamp(now);
	if (changed) {
		s->fixedVram = (LiveVramCadence){0};
		s->pendingChange = true;
		s->lastSwapUs = nowUs;
		s->preciseSwap =
		    now - s->lastPoll <= SYSCLOCK_ARM11 * 3ull / 1000;
	}
	s->lastPoll = now;
	s->observedAddr = addr;
	s->selection = selection;
	if (s->dma) {
		DmaState state;
		Result rc = svcGetDmaState(&state, s->dma);
		if (R_SUCCEEDED(rc) && state == DMASTATE_DONE) {
			svcCloseHandle(s->dma);
			s->dma = 0;
			if (s->captured == s->dmaTick) {
				__atomic_store_n(&s->conversion,
						 CONVERT_PENDING,
						 __ATOMIC_RELEASE);
				LightEvent_Signal(&frameReady);
			}
		} else if (R_FAILED(rc) ||
			   now - s->dmaTick > SYSCLOCK_ARM11 / 10) {
			svcStopDma(s->dma);
			svcCloseHandle(s->dma);
			s->dma = 0;
			if (s->captured == s->dmaTick)
				defer_retry(s, now);
		} else
			return;
	}
	const ConvertState conversion =
	    __atomic_load_n(&s->conversion, __ATOMIC_ACQUIRE);
	if (conversion == CONVERT_PENDING)
		return;
	if (conversion == CONVERTED && s->captured == s->dmaTick) {
		s->submittedPts = timestamp(s->dmaTick);
		s->valid = true;
		s->retryDelayUs = 0;
	} else if (conversion == CONVERT_FAILED && s->captured == s->dmaTick) {
		defer_retry(s, now);
	}
	if (conversion != BUFFER_FREE)
		__atomic_store_n(&s->conversion, BUFFER_FREE, __ATOMIC_RELEASE);
	if (!enabled) {
		s->valid = false;
		s->captured = 0;
		release_pixels(s);
		return;
	}
	if (now - s->modeChanged < SYSCLOCK_ARM11 / 5)
		return;
	const unsigned format = mode & 7;
	const u32 pixelBytes = format == 0 ? 4 : format == 1 ? 3 : 2;
	if (format > 4 || stride < pixelBytes * 240 ||
	    stride > LIVE_CAPTURE_MAX_STRIDE)
		return;
	const unsigned fps = live_fps();
	const bool vram = in_vram(addr);
	const u32 sinceSwap = nowUs - s->lastSwapUs;
	if (s->captured &&
	    !live_capture_due(nowUs - timestamp(s->captured), fps, changed,
			      s->pendingChange, s->preciseSwap, sinceSwap,
			      vram ? &s->fixedVram : NULL, nowUs))
		return;
	s->wide = !index && !(mode & 0x60);
	s->bytes = (s->wide ? 800u : index ? 320u : 400u) * stride;
	s->addr = addr;
	if (now < s->retryAfter)
		return;
	if (s->capacity < s->bytes) {
		// Each LCD owns its own 2 MiB VA window, allocated to its
		// current format only.
		release_pixels(s);
		const u32 size = (s->bytes + 4095u) & ~4095u;
		s->pixels =
		    live_map_pages(0x0D000000u + index * 0x200000u, size);
		if (!s->pixels) {
			s->retryAfter = now + SYSCLOCK_ARM11 / 2;
			return;
		}
		s->capacity = size;
	}
	s->dma = copy_display(s);
	if (s->dma) {
		if (vram && sinceSwap >= 100000u)
			live_vram_captured(&s->fixedVram, nowUs, fps);
		s->dmaTick = s->captured = now;
		s->dmaMode = mode;
		s->dmaStride = stride;
		s->pendingChange = false;
	} else
		defer_retry(s, now);
}

#endif

static bool dsp_running(void)
{
	return (*(const volatile u8 *)0x1EC41230u & 3u) == 3u;
}

static void audio_main(void *unused)
{
	(void)unused;
	struct Mix {
		u32 last[MIX_WORDS], prev[MIX_WORDS], data[MIX_WORDS];
		u64 changed;
	} mix[2];
	bool primed = false;
	while (!__atomic_load_n(&stopping, __ATOMIC_ACQUIRE)) {
		if (__atomic_exchange_n(&audioReset, false, __ATOMIC_ACQ_REL))
			primed = false;
		if (!live_peer_ready() || !live_audio_active() ||
		    !dsp_running()) {
			primed = false;
			svcSleepThread(5000000);
			continue;
		}
		const u64 now = svcGetSystemTick();
		bool stable[2] = {false, false};
		bool readable = true;
		for (unsigned r = 0; r < 2; ++r) {
			struct Mix *m = &mix[r];
			const u32 address = 0x1FF50A80u + r * 0x20000u;
			if (R_FAILED(svcInvalidateProcessDataCache(
				CUR_PROCESS_HANDLE, address, sizeof m->data))) {
				readable = false;
				break;
			}
			const volatile u32 *src = (const volatile u32 *)address;
			for (unsigned i = 0; i < MIX_WORDS; ++i)
				m->data[i] = src[i];
			if (!primed)
				memcpy(m->last, m->data, sizeof m->data);
			if (!memcmp(m->last, m->data, sizeof m->data))
				m->changed = 0;
			else if (!m->changed)
				m->changed = now;
			else
				stable[r] =
				    !memcmp(m->prev, m->data, sizeof m->data);
			memcpy(m->prev, m->data, sizeof m->data);
		}
		primed = readable && dsp_running();
		if (primed) {
			unsigned first =
			    stable[1] &&
			    (!stable[0] || mix[1].changed < mix[0].changed);
			for (unsigned i = 0; i < 2; ++i) {
				unsigned r = first ^ i;
				if (!stable[r])
					continue;
				struct Mix *m = &mix[r];
				live_audio_submit((const s16 *)m->data,
						  timestamp(m->changed));
				memcpy(m->last, m->data, sizeof m->data);
				m->changed = 0;
			}
		}
		svcSleepThread(1000000);
	}
}

bool capture_start(bool old_model)
{
	memset(screens, 0, sizeof screens);
	appPid = appBase = 0;
	nextAppLookup = 0;
	epoch = svcGetSystemTick();
	__atomic_store_n(&stopping, false, __ATOMIC_RELEASE);
	LightEvent_Init(&frameReady, RESET_ONESHOT);
#ifdef LIVE_SMALL_MEMORY
	(void)old_model;
	lastKick = 0;
	status_updates = 0;
	/* Retail reports time each frame; the timing build also measures
	 * DCT and entropy separately (three clock calls per MCU). */
#ifdef LIVE_FRAME_TIMING
	live_jpeg_gray4_bind_clock(gray_clock_us);
#endif
	capture_trace_reset(&small_capture_trace, stream.runtime.session,
			    trace_time_us(epoch));
	__atomic_add_fetch(&captureGeneration, 1, __ATOMIC_RELEASE);
	/* The JPEG runs on the system core, the capture read on core 1. */
	if (!small_video_encoder_start())
		return false;
	/*
	 * The sender shares core 1 and outranks the capture worker: its
	 * sendto calls share the 15 Hz capture period with this worker.
	 */
	converter =
	    threadCreate(small_capture_main, NULL, 8192, 0x3f, 1, false);
#else
	if (old_model)
		converter =
		    threadCreate(convert_main, NULL, 8192, 0x3e, 1, false);
	else
		converter =
		    threadCreate(convert_main, NULL, 8192, 0x30, 2, false);
	if (!converter && !old_model)
		converter =
		    threadCreate(convert_main, NULL, 8192, 0x3f, 1, false);
#endif
	if (!converter) {
#ifdef LIVE_SMALL_MEMORY
		small_video_encoder_stop();
#endif
		return false;
	}
	if (!live_audio_active())
		return true;
	// A DSP mix block lasts 4.89 ms. Poll above the display/DMA thread
	// (0x28) so video work cannot postpone both reads past the buffer's
	// next overwrite.
	audioThread = threadCreate(audio_main, NULL, 8192, 0x18, 1, false);
	return audioThread != NULL;
}

#ifdef LIVE_SMALL_MEMORY
/* A whole-frame DMA snapshot works without this optional fallback. Start
 * it after the threads required for video, user input and status updates. */
void capture_start_vram_worker(void)
{
	LightEvent_Init(&vram_ready, RESET_ONESHOT);
	LightEvent_Init(&vram_done, RESET_ONESHOT);
	vram_worker =
	    threadCreate(vram_half_worker, NULL, 4096, 0x30, 0, false);
}
#endif

void capture_invalidate(void)
{
#ifdef LIVE_SMALL_MEMORY
	__atomic_add_fetch(&captureGeneration, 1, __ATOMIC_RELEASE);
	__atomic_store_n(&audioReset, true, __ATOMIC_RELEASE);
#else
	appPid = appBase = 0;
	nextAppLookup = 0;
	live_schedule(0, 0, 0, 0);
	__atomic_store_n(&audioReset, true, __ATOMIC_RELEASE);
	const u64 now = svcGetSystemTick();
	for (unsigned i = 0; i < 2; ++i) {
		Screen *s = &screens[i];
		if (s->dma) {
			svcStopDma(s->dma);
			svcCloseHandle(s->dma);
			s->dma = 0;
		}
		// A pending converter owns pixels, bytes, wide and dma* until
		// it publishes. Clear the matching capture tick to discard that
		// completion.
		s->valid = false;
		s->captured = 0;
		s->submittedPts = 0;
		s->fixedVram = (LiveVramCadence){0};
		s->retryAfter = 0;
		s->retryDelayUs = 0;
		s->pendingChange = false;
		s->preciseSwap = false;
		s->lastPoll = 0;
		s->modeChanged = now;
	}
#endif
}

void capture_reset(void)
{
	capture_invalidate();
	/* The small capture worker owns the DMA snapshot until it joins. */
#ifndef LIVE_SMALL_MEMORY
	for (unsigned i = 0; i < 2; ++i) {
		Screen *s = &screens[i];
		while (__atomic_load_n(&s->conversion, __ATOMIC_ACQUIRE) ==
		       CONVERT_PENDING)
			svcSleepThread(1000000);
		__atomic_store_n(&s->conversion, BUFFER_FREE, __ATOMIC_RELEASE);
		release_pixels(s);
	}
#endif
}

void capture_poll(void)
{
#ifdef LIVE_SMALL_MEMORY
	const u64 now = svcGetSystemTick();
	const u64 period = SYSCLOCK_ARM11 / live_fps();
	if (now - lastKick >= period) {
		if (stream.settings.old_model && lastKick)
			lastKick += ((now - lastKick) / period) * period;
		else
			lastKick = now;
		capture_trace_signal(&small_capture_trace,
				     trace_time_us(svcGetSystemTick()));
		LightEvent_Signal(&frameReady);
	}
#else
	const u64 now = svcGetSystemTick();
	const u32 selected = live_screen_mask();
	poll_screen(0, now, selected & 1);
	poll_screen(1, svcGetSystemTick(), selected & 2);
	const u32 mask =
	    (screens[0].valid ? 1 : 0) | (screens[1].valid ? 2 : 0);
	live_schedule(timestamp(now), screens[0].submittedPts,
		      screens[1].submittedPts, mask);
#endif
}

bool capture_stop(void)
{
	bool saved = true;
	__atomic_store_n(&stopping, true, __ATOMIC_RELEASE);
	if (converter) {
		LightEvent_Signal(&frameReady);
		threadJoin(converter, U64_MAX);
		threadFree(converter);
		converter = NULL;
	}
#ifdef LIVE_SMALL_MEMORY
	stop_vram_worker();
	small_video_encoder_stop();
#endif
	if (audioThread) {
		threadJoin(audioThread, U64_MAX);
		threadFree(audioThread);
		audioThread = NULL;
	}
#ifdef LIVE_SMALL_MEMORY
	if (small_capture_trace.session && small_capture_trace.attempts &&
	    stream.settings.old_model) {
		char path[88];
		snprintf(
		    path, sizeof(path),
		    "sdmc:/3ds/3ds-live/live-stats-%08lx-capture-trace.txt",
		    (unsigned long)small_capture_trace.session);
		char tmp[96];
		FILE *f =
		    live_report_stage(path, tmp) ? fopen(tmp, "wb") : NULL;
		saved = false;
		if (f) {
			/* The capture worker has joined. Its pixel buffer is
			 * free until the next session starts. */
			setvbuf(f, (char *)small_capture_storage.frames[0],
				_IOFBF, 4096);
			bool ok = capture_trace_write(f, &small_capture_trace);
			/* This file is saved after capture and JPEG have
			 * stopped, even when the sender cannot finish the main
			 * report. */
			ok = ok &&
			     fiprintf(
				 f,
				 "published_top=%lu\nvideo_sendto_returns=%lu\n"
				 "sender_loop_entries=%lu\nstatus_worker_"
				 "updates=%lu\nlocal_ip_mtu=%lu\n",
				 (unsigned long)stream.runtime.sequence,
				 (unsigned long)__atomic_load_n(
				     &stream.counters.send_calls,
				     __ATOMIC_RELAXED),
				 (unsigned long)__atomic_load_n(
				     &stream.counters.sender_turns,
				     __ATOMIC_RELAXED),
				 (unsigned long)status_updates,
				 (unsigned long)__atomic_load_n(
				     &stream.net.local_mtu,
				     __ATOMIC_RELAXED)) >= 0;
			ok = fclose(f) == 0 && ok;
			saved = live_report_commit(tmp, path, ok);
		}
		small_capture_trace.session = 0;
	}
#endif
	for (unsigned i = 0; i < 2; ++i) {
		if (screens[i].dma) {
			svcStopDma(screens[i].dma);
			svcCloseHandle(screens[i].dma);
		}
		release_pixels(&screens[i]);
	}
	memset(screens, 0, sizeof screens);
	return saved;
}
