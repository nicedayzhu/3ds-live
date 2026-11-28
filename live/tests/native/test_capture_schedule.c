#include <assert.h>
#include <stdio.h>
#include "capture_schedule.h"

static void test_fixed_vram(unsigned fps, uint32_t origin)
{
    LiveVramCadence clock = {0};
    uint32_t last = origin, captures = 0;
    const uint32_t period = 1000000u / fps;
    live_vram_captured(&clock, origin, fps);
    for (uint32_t elapsed = 2000; elapsed <= 10000000u; elapsed += 2000) {
        uint32_t now = origin + elapsed;
        if (!live_capture_due(now-last, fps, false, false, true, 200000, &clock, now)) continue;
        assert(now-last >= period-2000 && now-last <= period+2000);
        // A continuously running clock remains within one polling tick of its original phase.
        ++captures;
        assert(elapsed >= captures*period && elapsed-captures*period < 2000);
        live_vram_captured(&clock, now, fps);
        last = now;
    }
    assert(captures == 10u * fps);

    uint32_t late = clock.next_us + 3*period + 2000u;
    assert(live_capture_due(late-last, fps, false, false, true, 200000, &clock, late));
    live_vram_captured(&clock, late, fps);
    assert(clock.next_us == late+period);
    assert(!live_capture_due(2000, fps, false, false, true, 200000, &clock, late+2000));
    assert(live_capture_due(period, fps, false, false, true, 200000, &clock, late+period));
}

#include "capture_trace.h"
#include <string.h>

static void test_wake_trace(void)
{
    struct capture_trace t;
    capture_trace_reset(&t, 0x11223344, 8000);
    capture_trace_wake(&t, 20, 50, 100);
    capture_trace_note(&t, CT_QUEUED, 549, 88, 220, 50);
    t.queue_ready = 380;
    capture_trace_finish(&t, 400);
    capture_trace_signal(&t, 450);
    capture_trace_signal(&t, 600);  /* multiple kicks before a single wake */
    capture_trace_wake(&t, 410, capture_trace_take_signal(&t), 620);
    capture_trace_note(&t, CT_CAPTURE_FAILED, 0, 0, 1720, 0);
    capture_trace_finish(&t, 2620);
    capture_trace_wake(&t, 2625, 2600, 2725);  /* kick before waiting */
    capture_trace_note(&t, CT_ENCODE_FAILED, 0, 0, 40, 244);
    capture_trace_finish(&t, 3025);
    capture_trace_wake(&t, 3050, 905050, 1003050);
    capture_trace_note(&t, CT_QUEUED, 550, 1003038, 30, 20);
    t.queue_ready = 1003130;
    capture_trace_finish(&t, 1003150);
    const struct capture_gap_trace *g = &t.worst[0];
    assert(g->start_gap == 1002950 && g->previous.seq == 549 && g->next.seq == 550);
    assert(g->retries.no_signal == 902040 && g->retries.runnable == 98270);
    assert(g->retries.failed_work == 2300 && g->retries.worst_reason == CT_CAPTURE_FAILED);
    assert(g->retries.failed_capture == 1760 && g->retries.failed_encode == 244);
    assert(g->retries.first_retry == 620 && g->retries.last_retry_end == 3025);
    /* Shorter later gaps must not evict this stall. */
    for (unsigned i = 0; i < 30; i++) {
        uint32_t since = 1003150 + 1000*i;
        capture_trace_wake(&t, since, 0, since + 600);
        capture_trace_note(&t, CT_QUEUED, 551+i, since, 40, 20);
        capture_trace_finish(&t, since + 1000);
    }
    assert(t.kept == CAPTURE_TRACE_KEEP && t.observed_gaps == 31);
    assert(t.worst[0].next.seq == 550);
    capture_trace_wake(&t, 1033150, 1033160, 1033200);
    capture_trace_finish(&t, 1033210);  /* trailing ineligible wake */
    const char *path = "test-capture-trace.txt";
    FILE *file = fopen(path, "w+");
    assert(file && capture_trace_write(file, &t));
    rewind(file);
    char log[8192];
    size_t n = fread(log, 1, sizeof(log)-1, file);
    log[n] = 0;
    fclose(file);
    assert(remove(path) == 0);
    assert(strstr(log, "session=11223344\n"));
    assert(strstr(log, "gap_0=1002950,40,549,88,100,400,220,50,380,550,1003038,1003050,1003150,30,20,1003130,"));
    assert(strstr(log, "tail_after_seq=580\n"));
    capture_trace_reset(&t, 2, 100);
    assert(!t.kept && !t.open.failed_work && !capture_trace_take_signal(&t));
    capture_trace_wake(&t, UINT32_MAX-99, UINT32_MAX-49, 50);
    assert(t.open.no_signal == 50 && t.open.runnable == 100);
}

static void test_stage_stalls(void)
{
    struct capture_trace t;
    capture_trace_reset(&t, 42, 0);
    capture_trace_wake(&t, 0, 1, 10);
    capture_trace_begin_stage(&t, CTS_CAPTURE, (struct capture_stage_point){100, 0, 0, 0, 0, 0, 0});
    capture_trace_mark_stage(&t, (struct capture_stage_point){200, 0, 1, 0, 0, 0, 0}, 10);
    capture_trace_mark_stage(&t, (struct capture_stage_point){482200, 6, 8, 13, 13, 10, 11}, 20);
    capture_trace_mark_stage(&t, (struct capture_stage_point){482210, 8, 8, 13, 13, 11, 11}, UINT32_MAX);
    t.pending[CTS_CAPTURE].vram = 1;
    capture_trace_begin_stage(&t, CTS_PACK, (struct capture_stage_point){482220, 8, 8, 13, 13, 11, 11});
    capture_trace_mark_stage(&t, (struct capture_stage_point){1287220, 8, 8, 13, 13, 35, 35}, 1024);
    capture_trace_mark_stage(&t, (struct capture_stage_point){1287225, 8, 8, 13, 13, 35, 35}, UINT32_MAX);
    capture_trace_note(&t, CT_QUEUED, 9, 55, 482110, 805005);
    capture_trace_finish(&t, 1287230);
    /* Subsequent failed attempts are retained even if nothing is queued again. */
    for (unsigned i = 0; i < 6; i++) {
        capture_trace_wake(&t, 0, 0, UINT32_MAX-1);
        capture_trace_begin_stage(&t, CTS_CAPTURE,
                                  (struct capture_stage_point){UINT32_MAX-1, UINT32_MAX, UINT32_MAX, 0, 0, 0, 0});
        capture_trace_mark_stage(&t, (struct capture_stage_point){i+10, 1, 1, 0, 0, 0, 0}, UINT32_MAX);
        capture_trace_note(&t, CT_CAPTURE_FAILED, 0, 60+i, i+12, 0);
        capture_trace_finish(&t, i+11);
    }
    const struct capture_stage_record *cap = &t.slow[CTS_CAPTURE][0], *pack = &t.slow[CTS_PACK][0];
    assert(cap->seq == 9 && cap->pts == 55 && cap->wall == 482110 && cap->chunks == 3);
    assert(cap->peak.wall == 482000 && cap->peak.from == 10 && cap->peak.to == 20);
    assert(cap->peak.sends == 5 && cap->peak.kicks == 13 && cap->peak.turns == 10);
    assert(pack->peak.wall == 805000 && pack->peak.from == 0 && pack->peak.to == 1024);
    assert(pack->peak.sends == 0 && pack->peak.kicks == 0 && pack->peak.turns == 24);
    for (unsigned i = 1; i < CAPTURE_STAGE_KEEP; i++) {
        const struct capture_stage_record *r = &t.slow[CTS_CAPTURE][i];
        assert(r->outcome == CT_CAPTURE_FAILED && r->wall >= 15 && r->sends == 2);
    }
    const char *path = "test-stage-trace.txt";
    FILE *f = fopen(path, "w+");
    assert(f && capture_trace_write(f, &t));
    rewind(f);
    char line[512];
    bool capture_line = false, pack_line = false;
    while (fgets(line, sizeof line, f)) {
        capture_line |= strstr(line, "stage_0_0=9,55,0,1,100,482110,3,5,13,200,482000,10,20,5,13,10,10") != NULL;
        pack_line |= strstr(line, "stage_1_0=9,55,0,0,482220,805005,2,0,0,482220,805000,0,1024,0,0,24,24") != NULL;
    }
    fclose(f);
    assert(remove(path) == 0);
    assert(capture_line && pack_line);
    capture_trace_reset(&t, 43, 0);
    assert(!t.slow[CTS_CAPTURE][0].chunks && !t.slow[CTS_PACK][0].chunks);
}

int main(void)
{
    test_wake_trace();
    test_stage_stalls();
    const LiveVramCadence initial = {0};
    assert(!live_capture_due(16500, 30, true, true, true, 0, NULL, 16500));
    assert(live_capture_due(33500, 30, true, true, true, 0, NULL, 33500));
    assert(!live_capture_due(34000, 30, false, true, true, 16000, NULL, 34000));
    assert(!live_capture_due(34000, 30, false, true, false, 6000, NULL, 34000));
    assert(live_capture_due(34000, 30, false, true, true, 6000, NULL, 34000));
    assert(!live_capture_due(100000, 30, false, false, true, 100000, NULL, 100000));
    assert(live_capture_due(100000, 30, false, false, true, 100000, &initial, 100000));
    // Even with a continuously swapping, unreadable source, an LCD poll every
    // 2 ms must not turn a failed capture into hundreds of DMA attempts a second.
    const unsigned rates[] = {15, 20, 24, 30};
    for (unsigned i = 0; i < sizeof rates / sizeof rates[0]; ++i) {
        uint32_t retry_at = 0, delay = 0;
        uint32_t period = 1000000u / rates[i];
        /* A single VRAM buffer can be redrawn without a buffer swap. */
        assert(!live_capture_due(period-1, rates[i], false, false, true, 200000, &initial, period-1));
        assert(live_capture_due(period, rates[i], false, false, true, 200000, &initial, period));
        assert(!live_capture_due(period, rates[i], false, false, true, 99000, &initial, period));
        assert(!live_capture_due(period, rates[i], false, false, true, 200000, NULL, period));
        test_fixed_vram(rates[i],0);
        test_fixed_vram(rates[i],UINT32_MAX-65000u);
        unsigned attempts = 0;
        for (uint32_t now = 0; now < 1000000u; now += 2000u) {
            if (now < retry_at) continue;
            delay = live_capture_retry_us(delay, rates[i]);
            if (!attempts) assert(delay == 1000000u / rates[i]);
            retry_at = now + delay;
            ++attempts;
        }
        assert(attempts <= 7 && delay == 250000u);
    }
    // The game swaps at 59.8 Hz. Every second sampled frame can have the same address as the previous one.
    for (unsigned fps = 15; fps <= 30; fps += 15) {
        unsigned samples = 0, previous = 0, last_swap = 0, last_capture = 0;
        bool pending = false;
        for (unsigned t = 2000; t <= 4000000; t += 2000) {
            unsigned selection = (t / 16713u) & 1u;
            bool changed = selection != previous;
            if (changed) { pending = true; last_swap = t; }
            previous = selection;
            if (live_capture_due(t-last_capture, fps, changed, pending, true, t-last_swap, NULL, t)) {
                last_capture = t;
                pending = false;
                ++samples;
            }
        }
        assert(samples >= 4 * fps - 2 && samples <= 4 * fps + 1);
    }
    // A slower rate takes effect from the real last copy; switching out of stable VRAM restores swap gating.
    LiveVramCadence clock = {0};
    live_vram_captured(&clock, 200000, 30);
    assert(!live_capture_due(38000, 24, false, false, true, 200000, &clock, 238000));
    assert(live_capture_due(42000, 24, false, false, true, 200000, &clock, 242000));
    live_vram_captured(&clock, 242000, 24);
    assert(clock.next_us == 242000u+1000000u/24);
    assert(!live_capture_due(43000, 24, false, false, true, 2000, &clock, 285000));
    assert(live_capture_due(35000, 24, true, true, true, 0, &clock, 277000));
    puts("LCD capture cadence OK");
    return 0;
}
