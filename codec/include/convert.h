#ifndef CONVERT_H
#define CONVERT_H

/*
 * Framebuffer -> RGB565 conversion on the CPU (T4, capture method "CPU copy").
 *
 * 3DS framebuffers are stored rotated: memory holds `cols` columns (400 for the
 * top screen, 320 for the bottom), each `rows` (240) pixels long, `stride`
 * bytes apart. The output keeps that layout (plan O-3: no rotation on device),
 * packed with no padding: column c, pixel r -> dst[c * out_rows + r].
 */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Matches GSPGPU_FramebufferFormat. */
enum {
	FB_RGBA8 = 0,
	FB_BGR8 = 1,
	FB_RGB565 = 2,
	FB_RGB5A1 = 3,
	FB_RGBA4 = 4,
};

/*
 * Converts a framebuffer to RGB565. step = 1 copies every pixel, step = 2 takes
 * every 2nd pixel of every 2nd column (nearest-neighbour half resolution).
 * Returns the number of bytes written to dst (cols/step * rows/step * 2),
 * or 0 for an unknown format.
 */
uint32_t fb_to_rgb565(uint16_t *dst, const uint8_t *src, uint32_t format,
		      uint32_t cols, uint32_t rows, uint32_t stride,
		      uint32_t step);

/* Sample alternate columns and rows directly into one gray nibble per byte.
 * The caller supplies an even physical width and 240 pixels per column. */
uint32_t fb_to_gray4(uint8_t *dst, const uint8_t *src, uint32_t format,
		     uint32_t cols, uint32_t stride);
/* Keep every source pixel. Two vertical samples share one byte, even row
 * in the low nibble. One full column occupies the same 120 bytes as above. */
uint32_t fb_to_gray4_native(uint8_t *dst, const uint8_t *src, uint32_t format,
			    uint32_t cols, uint32_t stride);
/* Sample the 400x240 LCD to 250x150 using pixel centers. src starts at
 * physical column first, dst addresses the complete packed 18,750-byte
 * output. Calls on consecutive groups may have any group width. */
void fb_to_gray4_mid_group(uint8_t *dst, const uint8_t *src, unsigned format,
			   unsigned first, unsigned cols, unsigned pitch);

/* Convert a top-screen JPEG band from left to right. bottom starts at its
 * lowest pixel. bottom and pitch are four-byte aligned. Each of count
 * eight-line groups occupies one 400-word MCU
 * row in dst, top first, with the lowest pixel in the low nibble. */
void fb_bgr8_gray4_band(uint32_t *dst, const uint8_t *bottom, unsigned pitch,
			unsigned cols, unsigned count);

/* Old 3DS quarter reader: every second pixel of BGR8, one four-bit sample
 * each. dst receives 60 bytes per column (two rows per byte, smaller row in
 * the low nibble), so 200 columns fill LIVE_GRAY_QUARTER_BYTES. src starts at
 * the first source column and the second column of the pair is skipped. */
void fb_bgr8_gray4_quarter(uint8_t *dst, const uint8_t *src, uint32_t pitch,
			   uint32_t cols, bool uncached);
/* The same reader for any GSPGPU framebuffer format. RGBA8/RGB565/RGB5A1/
 * RGBA4 go through a byte-wise sampler; BGR8 keeps the fast loop. */
void fb_to_gray4_quarter(uint8_t *dst, const uint8_t *src, uint32_t format,
			 uint32_t pitch, uint32_t cols, bool uncached);
/* Full 400x240 packed luma for a mapped VRAM framebuffer: stage each 720-byte
 * column with 64-bit loads, then convert it from the cache. A byte load from
 * VRAM is its own bus transaction, so reading in place costs six times the
 * transactions per pixel. */
void fb_bgr8_gray4_native_staged(uint8_t *dst, const uint8_t *src,
				 uint32_t pitch, uint32_t cols);
/* Half-height panel: every column, every second row, two samples a byte. dst
 * receives 60 bytes a column, so 400 columns fill LIVE_GRAY_HALF_BYTES.
 * uncached stages each column with 64-bit loads for mapped VRAM. */
void fb_to_gray4_half(uint8_t *dst, const uint8_t *src, uint32_t format,
		      uint32_t pitch, uint32_t cols, bool uncached);

/* One column of `rows` pixels to RGB565 (step 1). Returns 0 for an unknown
 * format. */
int fb_column_to_rgb565(uint16_t *dst, const uint8_t *src, uint32_t format,
			uint32_t rows);

static inline uint32_t fb_out_bytes(uint32_t cols, uint32_t rows, uint32_t step)
{
	return (cols / step) * (rows / step) * 2u;
}

#ifdef __cplusplus
}
#endif

#endif /* CONVERT_H */
