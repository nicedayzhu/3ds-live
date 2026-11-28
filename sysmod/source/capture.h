#ifndef LIVE_CAPTURE_H
#define LIVE_CAPTURE_H

#include <3ds.h>

#define LIVE_CAPTURE_MAX_STRIDE (240u * 4u * 2u)
#define LIVE_CAPTURE_MAX_DMA_BYTES ((800u + 320u) * LIVE_CAPTURE_MAX_STRIDE)

bool capture_start(bool old_model);
void capture_poll(void);
#ifdef LIVE_SMALL_MEMORY
u64 capture_top_sleep_ns(void);
/* Reader for the top screen. native says the frame is the full 400x240
 * panel (120 bytes an LCD column); otherwise it is the 200x120 quarter panel
 * (60 bytes a column). FCRAM framebuffers are copied by DMA and keep the
 * native panel; a mapped VRAM framebuffer is read in place and falls back to
 * the quarter panel because the VRAM bridge serves the CPU at about
 * 14 MB/s, too little for 288 KB inside one frame period. */
bool small_capture_gray_top(u8 *gray, u32 generation, bool (*current)(u32),
			    bool *vram, bool *native);
void capture_trace_stage_progress(unsigned completed);
#endif
void capture_invalidate(void);
void capture_reset(void);
bool capture_stop(void);
u32 capture_application_pid(void);

#endif
