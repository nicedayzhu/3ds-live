#ifndef LIVE_CAPTURE_H
#define LIVE_CAPTURE_H

#include <3ds.h>

#define LIVE_CAPTURE_MAX_STRIDE (240u * 4u * 2u)
#define LIVE_CAPTURE_MAX_DMA_BYTES ((800u + 320u) * LIVE_CAPTURE_MAX_STRIDE)

bool capture_start(bool old_model);
void capture_poll(void);
#ifdef LIVE_SMALL_MEMORY
u64 capture_top_sleep_ns(void);
void capture_start_vram_worker(void);
void capture_note_status_update(void);
/* Reader for the native top screen: 400x240 four-bit luma, 120 bytes an LCD
 * column. FCRAM framebuffers are copied by DMA, mapped VRAM is read in
 * place. Both start right after a display flip so the read stays inside one
 * field. */
bool small_capture_gray_top(u8 *gray, u32 generation, bool (*current)(u32),
			    bool *vram);
void capture_trace_stage_progress(unsigned completed);
#endif
void capture_invalidate(void);
void capture_reset(void);
bool capture_stop(void);
u32 capture_application_pid(void);

#endif
