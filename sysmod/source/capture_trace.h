#ifndef LIVE_CAPTURE_TRACE_H
#define LIVE_CAPTURE_TRACE_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

enum capture_outcome {
	CT_QUEUED,
	CT_INACTIVE,
	CT_NEGOTIATING,
	CT_CAPTURE_FAILED,
	CT_ENCODE_FAILED,
	CT_INVALIDATED,
	CT_BUDGET,
	CT_OUTCOMES
};

struct capture_frame_trace {
	uint32_t seq, pts, start, end, capture, encode, queue_ready;
};

/* All times are microseconds relative to stream start, except pts, which
 * is the exact value on the wire. Timestamp differences wrap modulo 2^32. */
struct capture_retry_trace {
	uint32_t no_signal, runnable, unknown_wait;
	uint32_t first_retry, last_retry_end, failed_work,
	    failures[CT_OUTCOMES];
	uint32_t worst_work, worst_reason, failed_capture, failed_encode;
};

struct capture_gap_trace {
	struct capture_frame_trace previous, next;
	struct capture_retry_trace retries;
	uint32_t start_gap;
};

enum { CAPTURE_TRACE_KEEP = 12 };

enum capture_stage { CTS_CAPTURE, CTS_PACK, CTS_COUNT };
enum { CAPTURE_STAGE_KEEP = 4 };
/* Sender and kick counters are sampled on both sides of each clock read.
 * Only events strictly inside two consecutive timestamps are counted. */
struct capture_stage_point {
	uint32_t us, send_before, send_after, kick_before, kick_after;
	uint32_t turn_before, turn_after;
};
struct capture_stage_peak {
	uint32_t begin, wall, from, to, sends, kicks, turns;
};
struct capture_stage_record {
	struct capture_stage_peak peak;
	uint32_t start, wall, chunks, sends, kicks, seq, pts, outcome, vram;
	uint32_t turns;
};
struct capture_trace {
	struct capture_gap_trace worst[CAPTURE_TRACE_KEEP];
	struct capture_frame_trace previous;
	struct capture_retry_trace open;
	uint32_t attempts, totals[CT_OUTCOMES], kept, observed_gaps;
	uint32_t max_runnable, max_no_signal, max_unknown_wait;
	uint32_t start, first_signal, epoch_us, session;
	enum capture_outcome outcome;
	uint32_t seq, pts, capture, encode, queue_ready;
	uint32_t kick_count;
	struct capture_stage_point last_point;
	uint32_t last_unit;
	enum capture_stage stage;
	struct capture_stage_record pending[CTS_COUNT];
	struct capture_stage_record slow[CTS_COUNT][CAPTURE_STAGE_KEEP];
};

/* Only the kick producer calls signal. The capture worker owns all other
 * updates after reset; save runs after the worker has joined. */
void capture_trace_reset(struct capture_trace *t, uint32_t session,
			 uint32_t epoch_us);
void capture_trace_signal(struct capture_trace *t, uint32_t us);
uint32_t capture_trace_take_signal(struct capture_trace *t);
void capture_trace_wake(struct capture_trace *t, uint32_t wait_start,
			uint32_t first_signal, uint32_t woke);
void capture_trace_note(struct capture_trace *t, enum capture_outcome result,
			uint32_t seq, uint32_t pts, uint32_t capture,
			uint32_t encode);
void capture_trace_finish(struct capture_trace *t, uint32_t end);
void capture_trace_begin_stage(struct capture_trace *t,
			       enum capture_stage stage,
			       struct capture_stage_point point);
void capture_trace_mark_stage(struct capture_trace *t,
			      struct capture_stage_point point, uint32_t unit);
bool capture_trace_write(FILE *f, const struct capture_trace *t);

#ifdef LIVE_SMALL_MEMORY
extern struct capture_trace small_capture_trace;
#endif

#endif
