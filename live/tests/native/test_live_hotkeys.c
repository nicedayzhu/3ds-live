#include "live_hotkeys.h"
#include <assert.h>

static void sample(struct live_hotkey_buffer *b, unsigned ms, bool select,
		   bool left, bool right)
{
	enum live_hotkey edge = live_old_hotkey(&b->held, select, left, right);
	live_hotkey_push(b, edge, (uint64_t)ms * 1000000);
}

static void short_presses_during_work(void)
{
	struct live_hotkey_buffer b = {0};
	/* The chord at 4..13 ms falls between two old idle polls if the
	 * idle loop first sampled at 2 ms, then at 14 ms. */
	for (unsigned ms = 2; ms <= 18; ms += LIVE_HOTKEY_POLL_NS / 1000000)
		sample(&b, ms, ms >= 4 && ms < 13, false, true);
	struct live_hotkey_press first = live_hotkey_pop(&b);
	assert(first.action == HOTKEY_STREAM && first.tick == 10000000);
	assert(live_hotkey_pop(&b).action == HOTKEY_NONE);
	/* A complete second press and a later probe occur during startup.
	 * The owner is blocked until 200 ms and then drains them in order. */
	for (unsigned ms = 20; ms < 200; ms += LIVE_HOTKEY_BUSY_POLL_NS / 1000000)
		sample(&b, ms, (ms >= 51 && ms < 68) || ms >= 100,
		       ms >= 100, ms < 100);
	assert(b.count == 2);
	struct live_hotkey_press second = live_hotkey_pop(&b);
	struct live_hotkey_press probe = live_hotkey_pop(&b);
	assert(second.action == HOTKEY_STREAM && second.tick == 52000000);
	assert(probe.action == HOTKEY_PROBE && probe.tick == 100000000);
	sample(&b, 200, true, true, false);
	assert(live_hotkey_pop(&b).action == HOTKEY_NONE);
	/* HOME or a closed lid drops queued edges and disarms a still-held
	 * chord until a fresh release and press. */
	sample(&b, 210, false, false, false);
	sample(&b, 220, true, false, true);
	live_hotkey_discard(&b);
	sample(&b, 230, true, false, true);
	assert(live_hotkey_pop(&b).action == HOTKEY_NONE);
	sample(&b, 240, false, false, true);
	sample(&b, 250, true, false, true);
	assert(live_hotkey_pop(&b).action == HOTKEY_STREAM);
}

static void restart_while_saving(void)
{
	bool pending = false;
	assert(!live_hotkey_take_start(&pending, true, false, true) && pending);
	assert(!live_hotkey_take_start(&pending, false, false, true) && pending);
	assert(live_hotkey_take_start(&pending, false, false, false) && !pending);
	assert(!live_hotkey_take_start(&pending, true, false, true) && pending);
	assert(!live_hotkey_take_start(&pending, true, false, true) && !pending);
	assert(!live_hotkey_take_start(&pending, false, false, false));
	assert(!live_hotkey_take_start(&pending, false, true, true));
	assert(live_hotkey_take_start(&pending, false, true, false) && !pending);
}

int main(void)
{
	short_presses_during_work();
	restart_while_saving();
	bool held = false;
	assert(live_old_hotkey(&held, false, false, true) == HOTKEY_NONE);
	assert(live_old_hotkey(&held, true, false, true) == HOTKEY_STREAM);
	assert(live_old_hotkey(&held, true, false, true) == HOTKEY_NONE);
	assert(live_old_hotkey(&held, false, false, false) == HOTKEY_NONE);
	assert(live_old_hotkey(&held, true, false, true) == HOTKEY_STREAM);
	/* Both shoulders together latch until the chord is released. */
	for (unsigned left_first = 0; left_first < 2; ++left_first) {
		assert(live_old_hotkey(&held, false, false, false) ==
		       HOTKEY_NONE);
		assert(live_old_hotkey(&held, true, true, true) == HOTKEY_NONE);
		assert(live_old_hotkey(&held, true, !left_first, left_first) ==
		       HOTKEY_NONE);
	}
	assert(live_old_hotkey(&held, false, false, false) == HOTKEY_NONE);
	assert(live_old_hotkey(&held, true, true, false) == HOTKEY_PROBE);
	assert(live_old_hotkey(&held, true, true, true) == HOTKEY_NONE);
	return 0;
}
