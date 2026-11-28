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
static u32 gray_clock_us(void)
{
	return trace_time_us(svcGetSystemTick());
}
static u32 captureGeneration;
static u64 lastKick;
bool small_capture_current(u32 generation)
{
	/* A queued wake can outlive HOME invalidation and observe the new
	 * generation while the LCDs are still changing owners. */
	return !live_stream_capture_paused() && live_peer_ready() &&
	       !__atomic_load_n(&stopping, __ATOMIC_ACQUIRE) &&
	       generation ==
		   __atomic_load_n(&captureGeneration, __ATOMIC_ACQUIRE);
}

static bool finish_group(Handle dma, u8 *chunk, u32 bytes, u32 generation,
			 bool (*current)(u32))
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
	return done && R_SUCCEEDED(svcInvalidateProcessDataCache(
			   CUR_PROCESS_HANDLE, (u32)chunk, bytes));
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

/* The encoder's output bank is idle until small_capture_gray_top returns.
 * Its published and in-flight frames have their own copies. Round the
 * scratch inward to whole cache lines before invalidating it for DMA. */
struct gray_group {
	u8 *pixels;
	unsigned columns;
};

/* A DMA group holds whole column pairs so the group converter never has to
 * split one across two transfers. */
static unsigned even_columns(unsigned columns)
{
	return columns > 2u ? columns & ~1u : 2u;
}

/*
 * Copy the top screen in column groups and pack four-bit luma straight from
 * the copied pixels. The DMA moves complete columns because they are
 * contiguous; the conversion then runs on cached memory.
 */
static bool native_dma_frame(u8 *dst, u32 addr, u32 span, u32 format,
			     u32 row_bytes, u32 pitch, unsigned columns,
			     u32 generation, bool (*current)(u32),
			     u64 *wait_ticks, u64 *sample_ticks)
{
	if (!current(generation))
		return false;
	struct live_gray_capture_stats *stats =
	    &stream.counters.top_capture.gray_capture;
	uintptr_t bank = (uintptr_t)stream.buffers.gray_dma_scratch;
	u8 *aligned = (u8 *)((bank + 31u) & ~(uintptr_t)31u);
	size_t capacity = (bank + sizeof stream.buffers.gray_dma_scratch -
			   (uintptr_t)aligned) &
			  ~(size_t)31u;
	u8 *dmaChunk = live_jpeg_capture_scratch();
	struct gray_group groups[2] = {
	    {dmaChunk,
	     even_columns(1 + (LIVE_SMALL_JPEG_BYTES - row_bytes) / pitch)},
	    {aligned, even_columns(1 + (capacity - row_bytes) / pitch)}};
	unsigned first_count =
	    columns < groups[0].columns ? columns : groups[0].columns;
	Screen block = {.pixels = dmaChunk,
			.bytes = (first_count - 1) * pitch + row_bytes};
	u32 va;
	Handle source;
	Handle dma = native_first_group(addr, span, &block, &source, &va);
	if (!dma)
		return false;
	unsigned next = 0, x = 0;
	bool ok = true;
	while (x < columns && current(generation)) {
		struct gray_group *g = &groups[next];
		unsigned n =
		    columns - x < g->columns ? columns - x : g->columns;
		u32 bytes = (n - 1) * pitch + row_bytes;
		u64 wait = svcGetSystemTick();
		ok = finish_group(dma, g->pixels, bytes, generation, current);
		dma = 0;
		*wait_ticks += svcGetSystemTick() - wait;
		if (!ok)
			break;
		stats->dma_groups++;
		stats->dma_bytes += bytes;
		if (!current(generation))
			break;
		next ^= 1;
		unsigned left = columns - x - n;
		if (left) {
			struct gray_group *ahead = &groups[next];
			unsigned count =
			    left < ahead->columns ? left : ahead->columns;
			Screen block = {.pixels = ahead->pixels,
					.bytes =
					    (count - 1) * pitch + row_bytes};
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
		fb_to_gray4_half(dst + x * 60, g->pixels, format, pitch, n,
				 false);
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

/*
 * Read a mapped framebuffer in place. Every byte load from VRAM is its own
 * bus transaction, so the BGR8 reader stages each column with 64-bit loads
 * before converting it; other formats fall back to the generic reader.
 */
static bool native_direct_frame(u8 *dst, u32 address, u32 format, u32 pitch,
				u32 generation, bool (*current)(u32))
{
	const u8 *src = (const u8 *)(VRAM_MAPPED + (address - VRAM_PHYS));

	/* Eight LCD columns per check: about 11 KiB of VRAM in flight. */
	for (unsigned x = 0; x < 400; x += 8) {
		if (!current(generation))
			return false;
		unsigned n = 400 - x < 8 ? 400 - x : 8;
		fb_to_gray4_half(dst + x * 60, src + x * pitch, format, pitch,
				 n, true);
	}
	return true;
}

/*
 * Reader for the top screen: a 400x120 four-bit frame, every column and every
 * second row, 60 bytes a column with the upper sample in the low nibble. An
 * FCRAM framebuffer is copied in groups by DMA; mapped VRAM is read in place.
 * Cancellation (HOME, stop, format change) aborts the frame instead of
 * publishing a torn one.
 */
/*
 * Start a capture on a fresh field. A read that crosses a flip mixes two
 * framebuffers, which is what the user saw as ripples across a still screen;
 * waiting for the swap costs at most a few milliseconds and keeps the whole
 * read inside the 16.7 ms the display shows one buffer.
 */
static void align_to_flip(const volatile u32 *lcd)
{
	const u32 before = lcd[0x78 / 4] & 1u;
	const u64 deadline = svcGetSystemTick() + SYSCLOCK_ARM11 / 250;

	while (svcGetSystemTick() < deadline) {
		if ((lcd[0x78 / 4] & 1u) != before)
			return;
		svcSleepThread(20000);
	}
}

bool small_capture_gray_top(u8 *gray, u32 generation, bool (*current)(u32),
			    bool *vram)
{
	const volatile u32 *lcd = (const volatile u32 *)0x1EF00400u;
	const u32 mode = lcd[0x70 / 4], stride = lcd[0x90 / 4];
	const u32 address = lcd[(lcd[0x78 / 4] & 1) ? 0x6C / 4 : 0x68 / 4];
	const u32 format = mode & 7;
	const u32 row_bytes = 240 * (format == 0 ? 4 : format == 1 ? 3 : 2);
	enum { columns = 400 };
	const bool mapped_vram = in_vram(address);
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
	s->attempts++;
	s->format_frames[format]++;
	if (pitch != stride)
		s->wide_frames++;
	bool copied = false;
	/*
	 * FCRAM is copied through DMA (the application's mapping is not ours
	 * to read); a mapped VRAM framebuffer is read in place, one staged
	 * column at a time. Both start just after a flip so the copy stays
	 * inside one displayed field.
	 */
	align_to_flip(lcd);
	if (!mapped_vram)
		copied = native_dma_frame(gray, address, span, format,
					  row_bytes, pitch, columns, generation,
					  current, &wait, &sample);
	if (copied)
		s->dma_frames++;
	else if (current(generation))
		s->dma_failures++;
	if (!copied && current(generation)) {
		u64 begin = svcGetSystemTick();
		copied = native_direct_frame(gray, address, format, pitch,
					     generation, current);
		sample += svcGetSystemTick() - begin;
		if (copied)
			s->direct_frames++;
	}
	/* A flip during the read mixes two buffers: count it for live-stats. */
	if (copied && lcd[0x70 / 4] == mode &&
	    lcd[(lcd[0x78 / 4] & 1) ? 0x6c / 4 : 0x68 / 4] != address)
		++s->flipped_frames;
	s->sample_us += sample * 1000000ull / SYSCLOCK_ARM11;
	s->dma_wait_us += wait * 1000000ull / SYSCLOCK_ARM11;
	if (!current(generation)) {
		s->cancelled++;
		return false;
	}
	return copied && lcd[0x70 / 4] == mode && lcd[0x90 / 4] == stride;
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
	/* Per-block JPEG diagnostics for live-stats.txt. */
	live_jpeg_gray4_bind_clock(gray_clock_us);
	capture_trace_reset(&small_capture_trace, stream.runtime.session,
			    trace_time_us(epoch));
	__atomic_add_fetch(&captureGeneration, 1, __ATOMIC_RELEASE);
	/* The JPEG runs on the system core, the capture read on core 1. */
	if (!small_video_encoder_start())
		return false;
	/*
	 * The sender shares core 1 and outranks the capture worker: its
	 * sendto calls must not slip past the next 30 Hz slot. The capture
	 * worker's own budget is a quarter frame, so it can wait.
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
	for (unsigned i = 0; i < 2; ++i) {
		Screen *s = &screens[i];
		while (__atomic_load_n(&s->conversion, __ATOMIC_ACQUIRE) ==
		       CONVERT_PENDING)
			svcSleepThread(1000000);
		__atomic_store_n(&s->conversion, BUFFER_FREE, __ATOMIC_RELEASE);
		release_pixels(s);
	}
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
			setvbuf(f, (char *)small_pixels, _IOFBF, 4096);
			bool ok = capture_trace_write(f, &small_capture_trace);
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
