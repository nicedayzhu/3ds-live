#ifndef LIVE_SMALL_VIDEO_H
#define LIVE_SMALL_VIDEO_H
#include <3ds.h>

#include "live_jpeg.h"

/* Separate cache lines for DMA, capture and in-flight encoder input. */
enum { SMALL_DMA_BANK_BYTES = 12 * 1024 };
struct small_capture_storage {
	_Alignas(32) u8 frames[2][LIVE_GRAY_FRAME_BYTES];
	_Alignas(32) u8 dma[2][SMALL_DMA_BANK_BYTES];
};
extern struct small_capture_storage small_capture_storage;

void small_video_frame(u32 pts, u32 generation);
bool small_video_encoder_start(void);
void small_video_encoder_stop(void);
bool small_capture_current(u32 generation);
void small_capture_reset_app(void);

#endif
