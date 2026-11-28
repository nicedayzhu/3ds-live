#ifndef LIVE_HOTKEY_WATCH_H
#define LIVE_HOTKEY_WATCH_H

#include "live_hotkeys.h"

struct live_hotkey_timing {
	uint32_t sample_to_action_us, count, max_us;
};

void hotkey_watch_init(void);
void hotkey_watch_slow_begin(void);
void hotkey_watch_slow_end(void);
void hotkey_watch_discard(void);
bool hotkey_watch_pending(void);
struct live_hotkey_press hotkey_watch_next(void);
void hotkey_watch_dispatched(uint64_t sample_tick);
void hotkey_timing_snapshot(struct live_hotkey_timing *out);

#endif
