#ifndef LIVE_GRAY_H
#define LIVE_GRAY_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LIVE_GRAY_TOP_BYTES (4u + 50u * 30u * 3u)
#define LIVE_GRAY_NATIVE_BYTES (4u + 100u * 60u * 3u)
#define LIVE_GRAY_NATIVE_SAMPLES_BYTES (400u * 240u / 2u)

/* LTG1 for 200x120 four-bit gray samples stored a byte per pixel in
 * native LCD column order (bottom to top). Each 4x4 tile has packed dark
 * and light nibbles followed by a 16-bit little-endian selector.
 * Tile (x,r) is at (x/4)*30+r/4, bit (r%4)*4+x%4, r=119-screen_y. */
size_t live_encode_gray_top(const uint8_t *sampled, uint8_t *out,
			    size_t capacity);
/* LTG2 keeps all 400x240 pixels. Input columns are 120 bytes each, with
 * the even LCD row in the low nibble and the odd row in the high nibble. */
size_t live_encode_gray_native(const uint8_t *packed, uint8_t *out,
			       size_t capacity);
/* LTG1 or LTG2 to RGB888, 400x240, screen orientation. */
int live_decode_gray_top(const uint8_t *src, size_t size, uint8_t *rgb,
			 size_t capacity);

#ifdef __cplusplus
}
#endif
#endif
