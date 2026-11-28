/* The small-module sampler must rotate both LCDs exactly like a full
 * frame made from replicated pixels. Compare the complete JPEG bitstream. */
#include "live_jpeg.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t small[200 * 120], expanded[400 * 240];
static uint8_t result[LIVE_SMALL_JPEG_BYTES], reference[LIVE_SMALL_JPEG_BYTES];
static unsigned rows;

static bool cancel_on_third_row(uint32_t generation)
{
	assert(generation == 42);
	return ++rows < 3;
}

struct gray_source {
	uint8_t packed[48000];
	unsigned next_row, fail_at;
};

static bool read_band(void *context, unsigned first, unsigned count,
		      uint32_t *words)
{
	struct gray_source *src = context;
	assert(first == src->next_row && first < 30);
	assert(count == (first == 28 ? 2 : LIVE_GRAY_BAND_ROWS));
	if (first == src->fail_at)
		return false;
	src->next_row += count;
	for (unsigned r = 0; r < count; ++r) {
		for (unsigned x = 0; x < 400; ++x) {
			const uint8_t *p =
			    src->packed + x * 120 + (29 - first - r) * 4;
			words[r * 400 + x] =
			    (uint32_t)p[0] | (uint32_t)p[1] << 8 |
			    (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
		}
	}
	return true;
}

static void compare_bands(void)
{
	static struct gray_source src;
	static uint32_t scratch[LIVE_GRAY_BAND_WORDS + 1];
	static uint32_t cache[LIVE_GRAY_CACHE_BYTES / 4];
	uint32_t random = 1;
	scratch[LIVE_GRAY_BAND_WORDS] = 0xdeedcafe;
	live_jpeg_gray4_bind_cache(cache);
	for (unsigned pass = 0; pass < 9; ++pass) {
		unsigned quality = (unsigned[]){55, 12, 95}[pass % 3];
		for (unsigned i = 0; i < sizeof src.packed; ++i) {
			random = 1664525u * random + 1013904223u;
			src.packed[i] = pass < 3 ? 0xff
					: pass < 6
					    ? ((i / 120) & 1 ? 0xff : 0x00)
					    : random >> 24;
		}
		unsigned limited, other;
		size_t n =
		    live_jpeg_encode_gray4(src.packed, quality, reference,
					   sizeof reference, NULL, 0, &limited);
		assert(n);
		for (unsigned staged = 0; staged < 2; ++staged) {
			src.next_row = 0;
			src.fail_at = 30;
			size_t capacity =
			    LIVE_GRAY_JPEG_MAX_BYTES + (staged ? 0 : 512);
			memset(result, 0xc5, sizeof result);
			uint8_t *dma = live_jpeg_capture_scratch();
			assert(!((uintptr_t)dma & 31u));
			if (!staged)
				memset(dma, 0x7b, LIVE_SMALL_JPEG_BYTES);
			assert(live_jpeg_encode_gray4_bands(
				   scratch, read_band, &src, quality, result,
				   capacity, NULL, 0, &other) == n);
			if (!staged)
				for (size_t i = 0; i < LIVE_SMALL_JPEG_BYTES;
				     ++i)
					assert(dma[i] == 0x7b);
			assert(src.next_row == 30 && other == limited);
			assert(!memcmp(reference, result, n) &&
			       result[capacity] == 0xc5);
			assert(scratch[LIVE_GRAY_BAND_WORDS] == 0xdeedcafe);
			if (pass == 3 && staged)
				assert(live_jpeg_gray4_cached_blocks() == 1500);
		}
	}
	/* A detailed header above a solid background can spend more of the
	 * frame budget on that header than a sequential band source can. */
	memset(src.packed, 0, sizeof src.packed);
	for (unsigned x = 0; x < 400; ++x) {
		for (unsigned y = 96; y < 120; ++y) {
			random = 1664525u * random + 1013904223u;
			src.packed[x * 120 + y] = random >> 24;
		}
	}
	unsigned native_limited, band_limited;
	size_t limit = LIVE_GRAY_JPEG_MAX_BYTES;
	result[limit] = reference[limit] = 0xab;
	size_t native = live_jpeg_encode_gray4(src.packed, 75, reference, limit,
					       NULL, 0, &native_limited);
	src.next_row = 0;
	src.fail_at = 30;
	size_t band =
	    live_jpeg_encode_gray4_bands(scratch, read_band, &src, 75, result,
					 limit, NULL, 0, &band_limited);
	assert(native > band && band && native <= limit);
	assert(native_limited < band_limited);
	assert(result[limit] == 0xab && reference[limit] == 0xab);

	src.next_row = 0;
	src.fail_at = 8;
	unsigned limited;
	assert(!live_jpeg_encode_gray4_bands(scratch, read_band, &src, 55,
					     result, sizeof result, NULL, 0,
					     &limited));
	assert(src.next_row == 8);
	rows = src.next_row = 0;
	assert(!live_jpeg_encode_gray4_bands(
	    scratch, read_band, &src, 55, result, sizeof result,
	    cancel_on_third_row, 42, &limited));
	assert(rows == 3 && src.next_row == 4);
	live_jpeg_gray4_bind_cache(NULL);
}

static void native_gray(void)
{
	static uint8_t gray[400 * 120];
	unsigned limited = 0, seed = 7;
	size_t limit = LIVE_GRAY_JPEG_MAX_BYTES;
	rows = 0;
	memset(result, 0xa5, sizeof result);
	assert(!live_jpeg_encode_gray4(gray, 55, result, limit,
				       cancel_on_third_row, 42, &limited));
	assert(rows == 3 && result[0] == 0xa5);
	assert(!live_jpeg_encode_gray4(gray, 55, result, limit - 1, NULL, 0,
				       &limited));
	for (unsigned pass = 0; pass != 2; ++pass) {
		if (pass) {
			for (unsigned i = 0; i < sizeof gray; ++i) {
				seed = seed * 1664525u + 1013904223u;
				gray[i] = seed >> 24;
			}
		}
		size_t n = live_jpeg_encode_gray4(gray, 70, result, limit, NULL,
						  0, &limited);
		assert(n > 2 && n <= limit && result[n] == 0xa5);
		assert(result[n - 2] == 0xff && result[n - 1] == 0xd9);
		assert((limited != 0) == (pass != 0));
		unsigned flat, reused;
		live_jpeg_gray4_work(&flat, &reused);
		if (!pass)
			assert(flat == 1500 && !reused);
		assert(flat <= 1500 && reused <= (1500 - flat) * 8);
		bool sof = false;
		for (size_t i = 2; i + 10 < n && result[i] == 0xff;) {
			if (result[i + 1] == 0xc0) {
				sof =
				    result[i + 4] == 8 && result[i + 5] == 0 &&
				    result[i + 6] == 240 &&
				    result[i + 7] == 1 &&
				    result[i + 8] == 144 && result[i + 9] == 1;
				break;
			}
			i += 2 + (result[i + 2] << 8) + result[i + 3];
		}
		assert(sof);
	}
	/* Every block contains stripes; the horizontal DCT input repeats.
	 * Changing Q between identical frames must not change a cached row's
	 * unquantized coefficients, including an initial all-zero row. */
	for (unsigned x = 0; x < 400; ++x)
		for (unsigned pair = 0; pair < 120; ++pair)
			gray[x * 120 + pair] = x & 1 ? 0x0f : 0x01;
	size_t n =
	    live_jpeg_encode_gray4(gray, 55, result, limit, NULL, 0, &limited);
	assert(n);
	memcpy(reference, result, n);
	unsigned flat, reused;
	live_jpeg_gray4_work(&flat, &reused);
	assert(flat == 0 && reused >= 11990);
	assert(
	    live_jpeg_encode_gray4(gray, 9, result, limit, NULL, 0, &limited));
	rows = 0;
	assert(!live_jpeg_encode_gray4(gray, 70, result, limit,
				       cancel_on_third_row, 42, &limited));
	assert(live_jpeg_encode_gray4(gray, 55, result, limit, NULL, 0,
				      &limited) == n);
	assert(!memcmp(reference, result, n));
}

static void compare(unsigned width, unsigned q)
{
	for (unsigned x = 0; x < width / 2; x++)
		for (unsigned y = 0; y < 120; y++)
			small[x * 120 + y] =
			    (uint16_t)(((x / 5) << 10) ^ ((y / 7) << 5) ^
				       (x / 8));
	for (unsigned x = 0; x < width; x++)
		for (unsigned y = 0; y < 240; y++)
			expanded[x * 240 + y] = small[(x / 2) * 120 + y / 2];
	memset(result, 0xa5, sizeof result);
	rows = 0;
	assert(!live_jpeg_encode_sampled(small, width, q, result, sizeof result,
					 cancel_on_third_row, 42));
	assert(rows == 3);
	for (size_t i = 0; i < sizeof result; i++)
		assert(result[i] == 0xa5);
	size_t actual = live_jpeg_encode_sampled(small, width, q, result,
						 sizeof result, NULL, 0);
	size_t expected = live_jpeg_encode_scaled(expanded, width, 240, q,
						  reference, sizeof reference);
	assert(actual && actual == expected &&
	       !memcmp(result, reference, actual));
	size_t half = live_jpeg_encode_sampled(small, width / 2, q, result,
					       sizeof result, NULL, 0);
	assert(half > 629 && result[168] == 8);
	assert(result[169] == 0 && result[170] == 120);
	assert((result[171] * 256u + result[172]) == width / 2);
	assert(result[163] == (width / 2 + 15) / 16);
	assert(result[half - 2] == 0xff && result[half - 1] == 0xd9);
	assert(
	    !live_jpeg_encode_sampled(small, width, q, result, 1024, NULL, 0));
}

static void compare_cached_native(void)
{
	static uint8_t frame[LIVE_GRAY_FRAME_BYTES];
	static uint8_t expected[7][LIVE_SMALL_JPEG_BYTES];
	size_t sizes[7];
	unsigned limits[7];
	const unsigned qs[] = {54, 54, 54, 54, 75, 75, 75};
	void *work = malloc(live_jpeg_gray4_native_cache_size());
	assert(work);
	for (unsigned pass = 0; pass < 2; ++pass) {
		live_jpeg_gray4_bind_native_cache(pass ? work : NULL);
		for (unsigned x = 0; x < 400; ++x)
			for (unsigned y = 0; y < 120; ++y)
				frame[x * 120 + y] =
				    (uint8_t)((x / 6 + y / 4) * 17);
		for (unsigned i = 0; i < 7; ++i) {
			if (i == 2 || i == 5)
				for (unsigned x = 80; x < 176; ++x)
					memset(frame + x * 120 + 24,
					       (int)(53 * i), 16);
			unsigned limited;
			if (pass && i == 2) {
				rows = 0;
				assert(!live_jpeg_encode_gray4(
				    frame, qs[i], result, sizeof result,
				    cancel_on_third_row, 42, &limited));
				assert(rows == 3);
			}
			size_t n = live_jpeg_encode_gray4(frame, qs[i], result,
							  sizeof result, NULL,
							  0, &limited);
			assert(n);
			if (!pass) {
				memcpy(expected[i], result, n);
				sizes[i] = n;
				limits[i] = limited;
			} else {
				assert(n == sizes[i] && limited == limits[i]);
				assert(!memcmp(expected[i], result, n));
				if (i == 1)
					assert(live_jpeg_gray4_cached_blocks() >
					       0);
			}
		}
	}
	live_jpeg_gray4_bind_native_cache(NULL);
	free(work);
}

int main(void)
{
	compare_cached_native();
	native_gray();
	compare_bands();
	compare(400, 40);
	compare(320, 70);
	puts("Old 3DS sampled JPEG matches both native-sized references");
	return 0;
}
