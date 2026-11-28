/* Old 3DS offline top-screen measurement. The worker owns both pixel buffers
 * until joined. Keep filesystem operations outside the measured interval. */
#include "capture_probe.h"
#include "capture.h"
#include "buffers.h"
#include "live_jpeg.h"
#include "small_video.h"
#include <stdio.h>
#include <string.h>

extern const char live_module_build_id[];

enum { HZ = 30, SLOTS = 30 * HZ };
enum outcome { MISSED, FAILED, FIRST, SAME, CHANGED, INTERRUPTED };
struct sample {
	u32 start_us, capture_us;
	u8 outcome, on_time, vram;
};
struct probe_data {
	u8 pixels[LIVE_GRAY_FRAME_BYTES];
	struct sample samples[SLOTS];
};
#define PROBE_BYTES ((sizeof(struct probe_data) + 4095u) & ~4095u)
_Static_assert(PROBE_BYTES <= 65536,
	       "Probe must fit in the idle socket budget");

static Thread worker;
static struct probe_data *data;
static bool cancelled;
static Result worker_result;
static FILE *report;

static bool current(u32 unused)
{
	(void)unused;
	return !__atomic_load_n(&cancelled, __ATOMIC_ACQUIRE);
}

static u32 us(u64 ticks)
{
	return ticks * 1000000ull / SYSCLOCK_ARM11;
}

static u64 deadline(unsigned slot)
{
	return ((u64)slot * SYSCLOCK_ARM11 + HZ - 1) / HZ;
}

/* Read at most once per absolute slot, even after a long preemption. */
static unsigned measure(u64 *elapsed)
{
	unsigned next = 0;
	u8 *previous = data->pixels, *dest = (u8 *)small_pixels;
	bool have_previous = false;
	const u64 origin = svcGetSystemTick();
	while (next < SLOTS && current(0)) {
		u64 tick = svcGetSystemTick();
		u64 since = tick - origin;
		if (since < deadline(next)) {
			svcSleepThread((deadline(next) - since) *
				       1000000000ull / SYSCLOCK_ARM11);
			continue;
		}
		unsigned slot = since * HZ / SYSCLOCK_ARM11;
		if (slot >= SLOTS) {
			next = SLOTS;
			break;
		}
		struct sample *s = &data->samples[slot];
		bool vram = false, native = false;
		bool ok =
		    small_capture_gray_top(dest, 0, current, &vram, &native);
		u64 done = svcGetSystemTick();
		s->start_us = us(since);
		s->capture_us = us(done - tick);
		s->vram = vram;
		s->on_time = ok && done - origin <= deadline(slot + 1);
		next = slot + 1;
		if (!current(0)) {
			s->outcome = INTERRUPTED;
			s->on_time = false;
			break;
		}
		s->outcome = FAILED;
		if (!ok)
			continue;
		s->outcome = !have_previous ? FIRST
			     : memcmp(dest, previous, LIVE_GRAY_FRAME_BYTES)
				 ? CHANGED
				 : SAME;
		have_previous = true;
		u8 *swap = dest;
		dest = previous;
		previous = swap;
	}
	*elapsed = svcGetSystemTick() - origin;
	if (current(0))
		return SLOTS;
	u64 due = *elapsed * HZ / SYSCLOCK_ARM11 + 1;
	return due > SLOTS ? SLOTS : (unsigned)due;
}

static void probe_worker(void *unused)
{
	(void)unused;
	u64 elapsed;
	unsigned n = measure(&elapsed);
	static const char *const names[] = {"missed", "failed",	 "first",
					    "same",   "changed", "interrupted"};
	fprintf(report, "# build=%s hz=%u slots=%u elapsed_us=%lu result=%s\n",
		live_module_build_id, HZ, n, (unsigned long)us(elapsed),
		current(0) ? "complete" : "cancelled");
	fputs("slot,start_us,capture_us,on_time,outcome,source\n", report);
	for (unsigned i = 0; i < n; ++i) {
		const struct sample *s = &data->samples[i];
		fprintf(report, "%u,%lu,%lu,%u,%s,%s\n", i,
			(unsigned long)s->start_us,
			(unsigned long)s->capture_us, s->on_time,
			names[s->outcome],
			s->outcome == MISSED ? ""
			: s->vram	     ? "vram"
					     : "non_vram");
	}
	bool ok = !ferror(report);
	if (fclose(report) != 0 || !ok)
		worker_result = -1;
}

Result capture_probe_start(void)
{
	if (worker)
		return -1;
	data = live_map_pages(0x09000000, PROBE_BYTES);
	if (!data)
		return -1;
	memset(data->samples, 0, sizeof data->samples);
	char path[96];
	snprintf(path, sizeof path, "sdmc:/3ds/3ds-live/capture30-%016llx.csv",
		 (unsigned long long)svcGetSystemTick());
	report = fopen(path, "w");
	if (report) {
		worker_result = 0;
		small_capture_reset_app();
		__atomic_store_n(&cancelled, false, __ATOMIC_RELEASE);
		worker = threadCreate(probe_worker, NULL, 8192, 0x3f, 1, false);
		if (worker)
			return 0;
		fclose(report);
		remove(path);
	}
	live_free_pages((u32)data, PROBE_BYTES);
	return -1;
}

bool capture_probe_busy(void)
{
	return worker != NULL;
}

void capture_probe_cancel(void)
{
	__atomic_store_n(&cancelled, true, __ATOMIC_RELEASE);
}

bool capture_probe_reap(bool wait, Result *result)
{
	if (!worker || threadJoin(worker, wait ? U64_MAX : 0) != 0)
		return false;
	threadFree(worker);
	worker = NULL;
	live_free_pages((u32)data, PROBE_BYTES);
	*result = worker_result;
	return true;
}
