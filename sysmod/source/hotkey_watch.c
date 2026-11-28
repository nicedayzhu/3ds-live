#include <3ds.h>
#include "hotkey_watch.h"

static struct live_hotkey_buffer input;
static struct live_hotkey_timing timing;
static LightLock timing_lock;
static LightEvent done;
static Thread watcher;
static unsigned slow_depth;
static bool finished;

/* The main thread owns the FIFO except between threadCreate and threadJoin.
 * During that interval only the helper touches it; the main thread can block.
 */
static void sample(void)
{
	u32 keys = ~*(const volatile u32 *)0x1ec46000u;
	enum live_hotkey edge = live_old_hotkey(&input.held, keys & KEY_SELECT,
						keys & KEY_L, keys & KEY_R);
	if (edge != HOTKEY_NONE)
		live_hotkey_push(&input, edge, svcGetSystemTick());
}

static void watch(void *unused)
{
	(void)unused;
	while (!__atomic_load_n(&finished, __ATOMIC_ACQUIRE)) {
		sample();
		LightEvent_WaitTimeout(&done, LIVE_HOTKEY_BUSY_POLL_NS);
	}
}

void hotkey_watch_init(void)
{
	LightLock_Init(&timing_lock);
}

void hotkey_watch_slow_begin(void)
{
	if (slow_depth++ != 0)
		return;
	LightEvent_Init(&done, RESET_ONESHOT);
	__atomic_store_n(&finished, false, __ATOMIC_RELEASE);
	/* The sampler never uses files, services, formatting or allocation. */
	watcher = threadCreate(watch, NULL, 2048, 0x30, 1, false);
}

void hotkey_watch_slow_end(void)
{
	if (--slow_depth != 0)
		return;
	if (watcher) {
		__atomic_store_n(&finished, true, __ATOMIC_RELEASE);
		LightEvent_Signal(&done);
		threadJoin(watcher, U64_MAX);
		threadFree(watcher);
		watcher = NULL;
	}
	sample();
}

void hotkey_watch_discard(void)
{
	live_hotkey_discard(&input);
}

bool hotkey_watch_pending(void)
{
	return input.count != 0;
}

struct live_hotkey_press hotkey_watch_next(void)
{
	sample();
	return live_hotkey_pop(&input);
}

void hotkey_watch_dispatched(uint64_t sample_tick)
{
	u64 us =
	    (svcGetSystemTick() - sample_tick) * 1000000ull / SYSCLOCK_ARM11;
	u32 delay = us > UINT32_MAX ? UINT32_MAX : (u32)us;
	LightLock_Lock(&timing_lock);
	timing.count++;
	timing.sample_to_action_us = delay;
	if (delay > timing.max_us)
		timing.max_us = delay;
	LightLock_Unlock(&timing_lock);
}

void hotkey_timing_snapshot(struct live_hotkey_timing *out)
{
	LightLock_Lock(&timing_lock);
	*out = timing;
	LightLock_Unlock(&timing_lock);
}
