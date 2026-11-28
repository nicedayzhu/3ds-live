#ifndef LIVE_HOTKEYS_H
#define LIVE_HOTKEYS_H

#include <stdbool.h>
#include <stdint.h>
enum live_hotkey { HOTKEY_NONE, HOTKEY_STREAM, HOTKEY_PROBE };

/* One action per SELECT + shoulder chord. Latch an ambiguous chord too,
 * so releasing one shoulder cannot turn the camera gesture into an action. */
static inline enum live_hotkey live_old_hotkey(bool *held, bool select,
					       bool left, bool right)
{
	if (!select || (!left && !right)) {
		*held = false;
		return HOTKEY_NONE;
	}
	if (*held)
		return HOTKEY_NONE;
	*held = true;
	if (left && right)
		return HOTKEY_NONE;
	return right ? HOTKEY_STREAM : HOTKEY_PROBE;
}

/* A short burst of deliberate press/release edges may arrive while the
 * owner is in SOC initialization or finishing a synchronous shutdown. */
struct live_hotkey_press {
	enum live_hotkey action;
	uint64_t tick;
};
struct live_hotkey_buffer {
	bool held;
	unsigned head, count;
	struct live_hotkey_press presses[8];
};

static inline void live_hotkey_push(struct live_hotkey_buffer *b,
				    enum live_hotkey action, uint64_t tick)
{
	unsigned capacity = sizeof b->presses / sizeof b->presses[0];
	if (action == HOTKEY_NONE || b->count == capacity)
		return;
	b->presses[(b->head + b->count++) % capacity] =
	    (struct live_hotkey_press){action, tick};
}

static inline struct live_hotkey_press
live_hotkey_pop(struct live_hotkey_buffer *b)
{
	if (!b->count)
		return (struct live_hotkey_press){0};
	unsigned capacity = sizeof b->presses / sizeof b->presses[0];
	struct live_hotkey_press press = b->presses[b->head];
	b->head = (b->head + 1) % capacity;
	b->count--;
	return press;
}

static inline void live_hotkey_discard(struct live_hotkey_buffer *b)
{
	b->held = true;
	b->count = b->head = 0;
}

/* While the last session is saved, a second stream chord cancels the
 * queued restart. An automatic lid resume keeps its original semantics. */
static inline bool live_hotkey_take_start(bool *pending, bool edge, bool resume,
					  bool saving)
{
	if (edge)
		*pending = !*pending;
	if (saving)
		return false;
	bool start = *pending || resume;
	*pending = false;
	return start;
}

#define LIVE_HOTKEY_POLL_NS 8000000
#define LIVE_HOTKEY_BUSY_POLL_NS 4000000

#endif
