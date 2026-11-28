#ifndef LIVE_SMALL_VIDEO_H
#define LIVE_SMALL_VIDEO_H
#include <3ds.h>

/* Two captured 200x120 four-bit luma frames: the encoder reads one while the
 * capture worker fills the other. The exact-block cache and LZ4 scratch also
 * fit here, and the owners never run at the same time. */
enum { SMALL_TOP_SLOTS = 2 * (400 * 240 / 2) };
extern u8 small_pixels[SMALL_TOP_SLOTS];

void small_video_frame(u32 pts, u32 generation);
bool small_video_encoder_start(void);
void small_video_encoder_stop(void);
bool small_capture_current(u32 generation);
void small_capture_reset_app(void);

#endif
