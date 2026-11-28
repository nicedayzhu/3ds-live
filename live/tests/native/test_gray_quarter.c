/*
 * The Old 3DS streams a quarter panel. The reader must keep every second
 * column and average each 2x2 block; the encoder must turn that packing into
 * a 200x120 single-component JPEG that the receiver can double.
 */
#include "convert.h"
#include "live_jpeg.h"

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define COLUMNS 400u
#define ROWS 240u
#define PITCH (ROWS * 3u)

static uint8_t frame[COLUMNS * PITCH];
static uint8_t packed[LIVE_GRAY_QUARTER_BYTES];
static uint8_t out[LIVE_GRAY_JPEG_MAX_BYTES];

static void put(unsigned x, unsigned y, unsigned r, unsigned g, unsigned b)
{
	uint8_t *p = frame + x * PITCH + 3 * y;

	p[0] = (uint8_t)b;
	p[1] = (uint8_t)g;
	p[2] = (uint8_t)r;
}

static void test_uniform_screen(void)
{
	memset(frame, 128, sizeof frame);
	memset(packed, 0xa5, sizeof packed);
	fb_bgr8_gray4_quarter(packed, frame, PITCH, 200, false);
	/* gray_mix(8, 8, 8) = 8, two rows per byte. */
	for (unsigned i = 0; i < sizeof packed; ++i)
		assert(packed[i] == 0x88);
}

/* The reader keeps every second pixel: a column checkerboard must come out
 * as the even columns' value, never as their average with the odd ones. */
static void test_samples_every_second_pixel(void)
{
	for (unsigned x = 0; x < COLUMNS; ++x)
		for (unsigned y = 0; y < ROWS; ++y)
			put(x, y, (x & 1) ? 0 : 255, (x & 1) ? 0 : 255,
			    (x & 1) ? 0 : 255);
	memset(packed, 0xa5, sizeof packed);
	fb_bgr8_gray4_quarter(packed, frame, PITCH, 200, false);
	for (unsigned i = 0; i < sizeof packed; ++i)
		assert(packed[i] == 0xff);

	/* Same vertically: only the even rows are read. */
	for (unsigned x = 0; x < COLUMNS; ++x)
		for (unsigned y = 0; y < ROWS; ++y)
			put(x, y, (y & 1) ? 0 : 255, (y & 1) ? 0 : 255,
			    (y & 1) ? 0 : 255);
	memset(packed, 0xa5, sizeof packed);
	fb_bgr8_gray4_quarter(packed, frame, PITCH, 200, false);
	for (unsigned i = 0; i < sizeof packed; ++i)
		assert(packed[i] == 0xff);
}

static void test_keeps_the_picture(void)
{
	/* Left half white, right half black: the panel edge must survive. */
	for (unsigned x = 0; x < COLUMNS; ++x)
		for (unsigned y = 0; y < ROWS; ++y)
			put(x, y, x < 200 ? 240 : 0, x < 200 ? 240 : 0,
			    x < 200 ? 240 : 0);
	memset(packed, 0xa5, sizeof packed);
	fb_bgr8_gray4_quarter(packed, frame, PITCH, 200, false);
	for (unsigned x = 0; x < 200; ++x)
		for (unsigned i = 0; i < 60; ++i) {
			unsigned byte = packed[x * 60 + i];

			assert((x < 100 ? 0xff : 0x00) == byte);
		}
}

static void test_quarter_encoder(void)
{
	unsigned limited = 0;
	size_t size;

	/* A flat panel is the cheapest frame; a gradient is representative. */
	memset(packed, 0x00, sizeof packed);
	for (unsigned x = 0; x < 200; ++x)
		for (unsigned i = 0; i < 60; ++i) {
			unsigned a = (x * 15 / 199);
			unsigned b = ((x + 1) * 15 / 199);

			packed[x * 60 + i] = (uint8_t)(a | b << 4);
		}
	size = live_jpeg_encode_gray4_quarter(packed, LIVE_GRAY_QUALITY_MAX,
					      out, sizeof out, NULL, 0,
					      &limited);
	assert(size > 0 && size <= LIVE_GRAY_JPEG_MAX_BYTES);
	assert(out[0] == 0xff && out[1] == 0xd8);
	assert(out[size - 2] == 0xff && out[size - 1] == 0xd9);
	/* SOF0 carries height, width and the component count. Parsing stops
	 * there: the entropy-coded scan that follows is not a segment list. */
	unsigned found = 0;
	for (size_t i = 2; i + 9 < size;) {
		assert(out[i] == 0xff);
		unsigned len = (unsigned)out[i + 2] << 8 | out[i + 3];

		assert(len >= 2 && i + 2 + len <= size);
		if (out[i + 1] == 0xc0) {
			assert(((unsigned)out[i + 5] << 8 | out[i + 6]) == 120);
			assert(((unsigned)out[i + 7] << 8 | out[i + 8]) == 200);
			assert(out[i + 9] == 1);
			found = 1;
			break;
		}
		i += 2 + len;
	}
	assert(found);
	/* The encoder refuses a buffer it cannot guarantee to fill. */
	assert(!live_jpeg_encode_gray4_quarter(packed, 50, out,
					       LIVE_GRAY_JPEG_MAX_BYTES - 1,
					       NULL, 0, &limited));
}

static void test_half_height_lines(void)
{
	static uint8_t half[LIVE_GRAY_HALF_BYTES];

	for (unsigned y = 0; y < ROWS; ++y) {
		put(0, y, y & 1 ? 255 : 0, y & 1 ? 255 : 0, y & 1 ? 255 : 0);
		put(1, y, 0, 0, 0);
	}
	for (unsigned uncached = 0; uncached < 2; ++uncached) {
		memset(half, 0xab, sizeof half);
		fb_to_gray4_half(half, frame, FB_BGR8, PITCH, 2, uncached);
		for (unsigned i = 0; i < 60; ++i) {
			assert(half[i] == 0x88);
			assert(half[i + 60] == 0);
		}
		assert(half[120] == 0xab);
	}
}

int main(void)
{
	test_uniform_screen();
	test_samples_every_second_pixel();
	test_keeps_the_picture();
	test_quarter_encoder();
	test_half_height_lines();
	puts("test_gray_quarter: ok");
	return 0;
}
