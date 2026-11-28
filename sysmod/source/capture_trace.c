#include "capture_trace.h"
#include <string.h>

void capture_trace_reset(struct capture_trace *t, uint32_t session,
			 uint32_t epoch_us)
{
	memset(t, 0, sizeof(*t));
	t->session = session;
	t->epoch_us = epoch_us;
}

void capture_trace_signal(struct capture_trace *t, uint32_t us)
{
	uint32_t empty = 0;
	/* The notification loop is the sole writer. */
	uint32_t n = __atomic_load_n(&t->kick_count, __ATOMIC_RELAXED);
	__atomic_store_n(&t->kick_count, n + 1, __ATOMIC_RELAXED);
	/* RESET_ONESHOT coalesces kicks while work is running. Keep the first,
	 * so later kicks cannot hide a worker which was runnable for 900 ms. */
	__atomic_compare_exchange_n(&t->first_signal, &empty, us ? us : 1,
				    false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
}

uint32_t capture_trace_take_signal(struct capture_trace *t)
{
	return __atomic_exchange_n(&t->first_signal, 0, __ATOMIC_ACQUIRE);
}

static void collect(uint32_t us, uint32_t *sum, uint32_t *peak)
{
	*sum += us;
	if (us > *peak)
		*peak = us;
}

void capture_trace_wake(struct capture_trace *t, uint32_t wait_start,
			uint32_t first_signal, uint32_t woke)
{
	uint32_t wait = woke - wait_start;
	if (first_signal) {
		uint32_t before = first_signal - wait_start;
		if ((int32_t)before < 0)
			before =
			    0; /* A kick was pending when the worker waited. */
		if (before > wait)
			before = wait;
		collect(before, &t->open.no_signal, &t->max_no_signal);
		collect(wait - before, &t->open.runnable, &t->max_runnable);
	} else {
		collect(wait, &t->open.unknown_wait, &t->max_unknown_wait);
	}
	t->start = woke;
	memset(t->pending, 0, sizeof(t->pending));
	t->queue_ready = 0;
	t->attempts++;
	capture_trace_note(t, CT_INACTIVE, 0, 0, 0, 0);
}

void capture_trace_begin_stage(struct capture_trace *t,
			       enum capture_stage stage,
			       struct capture_stage_point point)
{
	t->stage = stage;
	t->last_point = point;
	t->last_unit = 0;
	t->pending[stage].start = point.us;
}

void capture_trace_mark_stage(struct capture_trace *t,
			      struct capture_stage_point point, uint32_t unit)
{
	struct capture_stage_record *r = &t->pending[t->stage];
	uint32_t wall = point.us - t->last_point.us;
	uint32_t sends = point.send_before - t->last_point.send_after;
	uint32_t kicks = point.kick_before - t->last_point.kick_after;
	uint32_t turns = point.turn_before - t->last_point.turn_after;
	if (!r->chunks || wall > r->peak.wall)
		r->peak = (struct capture_stage_peak){t->last_point.us,
						      wall,
						      t->last_unit,
						      unit,
						      sends,
						      kicks,
						      turns};
	r->chunks++;
	r->wall = point.us - r->start;
	r->sends += sends;
	r->kicks += kicks;
	r->turns += turns;
	t->last_point = point;
	t->last_unit = unit;
}

static void retain_slow_stages(struct capture_trace *t)
{
	for (unsigned stage = 0; stage < CTS_COUNT; stage++) {
		struct capture_stage_record *r = &t->pending[stage];
		if (!r->chunks)
			continue;
		struct capture_stage_record *slot = t->slow[stage];
		for (unsigned i = 1; i < CAPTURE_STAGE_KEEP; i++)
			if (t->slow[stage][i].wall < slot->wall)
				slot = &t->slow[stage][i];
		if (r->wall <= slot->wall)
			continue;
		r->seq = t->seq;
		r->pts = t->pts;
		r->outcome = t->outcome;
		*slot = *r;
	}
}

void capture_trace_note(struct capture_trace *t, enum capture_outcome result,
			uint32_t seq, uint32_t pts, uint32_t capture,
			uint32_t encode)
{
	t->outcome = result;
	t->seq = seq;
	t->pts = pts;
	t->capture = capture;
	t->encode = encode;
}

void capture_trace_finish(struct capture_trace *t, uint32_t end)
{
	uint32_t work = end - t->start;
	enum capture_outcome r = t->outcome;
	t->totals[r]++;
	retain_slow_stages(t);
	if (r != CT_QUEUED) {
		if (!t->open.first_retry)
			t->open.first_retry = t->start;
		t->open.failures[r]++;
		t->open.last_retry_end = end;
		t->open.failed_work += work;
		t->open.failed_capture += t->capture;
		t->open.failed_encode += t->encode;
		if (work >= t->open.worst_work) {
			t->open.worst_work = work;
			t->open.worst_reason = r;
		}
		return;
	}
	struct capture_frame_trace next = {.seq = t->seq,
					   .pts = t->pts,
					   .start = t->start,
					   .end = end,
					   .capture = t->capture,
					   .encode = t->encode,
					   .queue_ready = t->queue_ready};
	uint32_t gap = next.start - t->previous.start;
	if (t->previous.seq) {
		t->observed_gaps++;
		unsigned slot = t->kept;
		if (slot == CAPTURE_TRACE_KEEP) {
			slot = 0;
			for (unsigned i = 1; i < CAPTURE_TRACE_KEEP; ++i)
				if (t->worst[i].start_gap <
				    t->worst[slot].start_gap)
					slot = i;
		}
		if (t->kept < CAPTURE_TRACE_KEEP ||
		    gap > t->worst[slot].start_gap) {
			t->worst[slot] = (struct capture_gap_trace){
			    t->previous, next, t->open, gap};
			if (t->kept < CAPTURE_TRACE_KEEP)
				t->kept++;
		}
	}
	t->previous = next;
	memset(&t->open, 0, sizeof(t->open));
}

#define U(x) ((unsigned long)(x))
static void print_retries(FILE *f, const struct capture_retry_trace *r)
{
	fprintf(f, "%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu", U(r->no_signal),
		U(r->runnable), U(r->unknown_wait), U(r->first_retry),
		U(r->last_retry_end), U(r->failed_work), U(r->worst_work),
		U(r->worst_reason), U(r->failed_capture), U(r->failed_encode));
	for (unsigned i = 1; i < CT_OUTCOMES; i++)
		fprintf(f, ",%lu", U(r->failures[i]));
}

static void print_frame(FILE *f, const struct capture_frame_trace *p)
{
	fprintf(f, "%lu,%lu,%lu,%lu,%lu,%lu,%lu,", U(p->seq), U(p->pts),
		U(p->start), U(p->end), U(p->capture), U(p->encode),
		U(p->queue_ready));
}

static void print_stages(FILE *f, const struct capture_trace *t)
{
	fputs("stage_version=r32-v1\nstage_kind=capture,pack\n"
	      "stage_unit=capture_output_columns,pack_source_bytes;4294967295"
	      "=phase_exit\nstage_evidence=sender_core1_video_sendto_returns,"
	      "main_kicks,sender_core1_loop_entries\n"
	      "stage_fields=seq,pts,outcome,vram,start_us,wall_us,intervals,"
	      "sends,kicks,peak_start_us,peak_us,unit_from,unit_to,peak_sends,"
	      "peak_kicks,sender_turns,peak_sender_turns\n",
	      f);
	for (unsigned stage = 0; stage < CTS_COUNT; stage++)
		for (unsigned i = 0; i < CAPTURE_STAGE_KEEP; i++) {
			const struct capture_stage_record *r =
			    &t->slow[stage][i];
			if (!r->chunks)
				continue;
			const struct capture_stage_peak *p = &r->peak;
			fprintf(f,
				"stage_%u_%u=%lu,%lu,%lu,%lu,%lu,%lu,%lu,"
				"%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu,%lu\n",
				stage, i, U(r->seq), U(r->pts), U(r->outcome),
				U(r->vram), U(r->start), U(r->wall),
				U(r->chunks), U(r->sends), U(r->kicks),
				U(p->begin), U(p->wall), U(p->from), U(p->to),
				U(p->sends), U(p->kicks), U(r->turns),
				U(p->turns));
		}
}

bool capture_trace_write(FILE *f, const struct capture_trace *t)
{
	if (!f || !t)
		return false;
	fprintf(
	    f,
	    "version=r31-capture-trace-v1\nsession=%08lx\nclock=session_us_"
	    "u32\n"
	    "capture_epoch_us=%lu\nattempts=%lu\nobserved_gaps=%lu\nkept=%lu\n"
	    "max_before_kick_us=%lu\nmax_ready_to_run_us=%lu\nmax_unattributed_"
	    "wait_us=%lu\n",
	    U(t->session), U(t->epoch_us), U(t->attempts), U(t->observed_gaps),
	    U(t->kept), U(t->max_no_signal), U(t->max_runnable),
	    U(t->max_unknown_wait));
	fputs("outcome_order=queued,inactive,negotiating,capture_failed,encode_"
	      "failed,invalidated,budget\ntotals=",
	      f);
	for (unsigned i = 0; i < CT_OUTCOMES; i++)
		fprintf(f, "%s%lu", i ? "," : "", U(t->totals[i]));
	fputs("\nframe_fields=seq,wire_pts_us,wake_us,work_end_us,capture_us,"
	      "encode_us,queue_ready_us\n"
	      "retry_fields=before_kick_us,ready_to_run_us,unknown_wait_us,"
	      "first_failed_wake_us,last_failed_end_us,failed_work_us,worst_"
	      "failed_work_us,worst_failure_reason,failed_capture_us,failed_"
	      "encode_us,inactive,negotiating,capture_failed,encode_failed,"
	      "invalidated,budget\n"
	      "gap_fields=wake_gap_us,between_uninstrumented_us,previous_frame["
	      "7],next_frame[7],between_attempts[16]\n",
	      f);
	for (unsigned i = 0; i < t->kept; i++) {
		const struct capture_gap_trace *g = &t->worst[i];
		uint32_t between = g->next.start - g->previous.end;
		uint32_t known = g->retries.no_signal + g->retries.runnable +
				 g->retries.unknown_wait +
				 g->retries.failed_work;
		fprintf(f, "gap_%u=%lu,%lu,", i, U(g->start_gap),
			U(between - known));
		print_frame(f, &g->previous);
		print_frame(f, &g->next);
		print_retries(f, &g->retries);
		fputc('\n', f);
	}
	fprintf(f, "tail_after_seq=%lu\ntail=", U(t->previous.seq));
	print_retries(f, &t->open);
	fputc('\n', f);
	print_stages(f, t);
	return !ferror(f);
}
