#ifndef LIVE_CAPTURE_H
#define LIVE_CAPTURE_H

#include <3ds.h>

#define LIVE_CAPTURE_MAX_STRIDE (240u * 4u * 2u)
#define LIVE_CAPTURE_MAX_DMA_BYTES ((800u + 320u) * LIVE_CAPTURE_MAX_STRIDE)

bool capture_start(bool old_model);
void capture_poll(void);
#ifdef LIVE_SMALL_MEMORY
u64 capture_top_sleep_ns(void);
/* Reader for the native top screen: 200x120 four-bit luma, 60 bytes per LCD
 * column, every second column with each 2x2 block averaged. */
bool small_capture_gray_top(u8 *gray, u32 generation, bool (*current)(u32),
			    bool *vram);
void capture_trace_stage_progress(unsigned completed);
#endif
void capture_invalidate(void);
void capture_reset(void);
bool capture_stop(void);
u32 capture_application_pid(void);

#endif
