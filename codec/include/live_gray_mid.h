#ifndef LIVE_GRAY_MID_H
#define LIVE_GRAY_MID_H

#include "lz4.h"
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define LIVE_GRAY_MID_WIDTH 250u
#define LIVE_GRAY_MID_HEIGHT 150u
#define LIVE_GRAY_MID_RAW_BYTES                                                \
	(LIVE_GRAY_MID_WIDTH * LIVE_GRAY_MID_HEIGHT / 2u)
#define LIVE_GRAY_MID_MAX_BYTES 12848u
#define LIVE_GRAY_MID_BLOCK_BYTES                                              \
	(4u + (LIVE_GRAY_MID_RAW_BYTES + 7u) / 8u * 5u)

/* Independent top frames. Pixels are column-major from the bottom of the
 * LCD, two samples per byte, with the first sample in the low nibble.
 * LG4Z contains one LZ4 block. LG4B fits high-entropy frames by encoding
 * 16 consecutive samples as a min/max byte and four 2-bit selectors per
 * byte, least significant selector first. Only the final block is padded. */
/* Each word holds four 4-bit levels in independent byte lanes. USUB8
 * sets the GE flags consumed by SEL on the handheld's ARM11. */
static inline uint32_t live_gray_mid_min(uint32_t a, uint32_t b)
{
#if defined(__arm__) && defined(__GNUC__) && !defined(__thumb__)
	uint32_t r;
	__asm__("usub8 %0,%1,%2\n\tsel %0,%2,%1"
		: "=&r"(r)
		: "r"(a), "r"(b)
		: "cc");
	return r;
#else
	uint32_t bits = ((a | 0x10101010u) - b) & 0x10101010u;
	uint32_t mask = bits - (bits >> 4);
	return a ^ ((a ^ b) & mask);
#endif
}
static inline uint32_t live_gray_mid_max(uint32_t a, uint32_t b)
{
#if defined(__arm__) && defined(__GNUC__) && !defined(__thumb__)
	uint32_t r;
	__asm__("usub8 %0,%1,%2\n\tsel %0,%1,%2"
		: "=&r"(r)
		: "r"(a), "r"(b)
		: "cc");
	return r;
#else
	return a ^ b ^ live_gray_mid_min(a, b);
#endif
}
static inline uint32_t live_gray_mid_selectors(uint32_t lanes, uint32_t a,
					       uint32_t b, uint32_t c)
{
	const uint32_t ones = 0x01010101u;
	return (((lanes + a) >> 4) & ones) + (((lanes + b) >> 4) & ones) +
	       (((lanes + c) >> 4) & ones);
}
static inline void live_gray_mid_block(const uint8_t *src, uint8_t *block)
{
	uint32_t words[2];
#if defined(_WIN32) ||                                                         \
    (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
	memcpy(words, src, sizeof words);
#else
	for (unsigned i = 0; i < 2; i++, src += 4)
		words[i] = (uint32_t)src[0] | ((uint32_t)src[1] << 8) |
			   ((uint32_t)src[2] << 16) | ((uint32_t)src[3] << 24);
#endif
	const uint32_t nibbles = 0x0f0f0f0fu;
	uint32_t a = words[0] & nibbles, b = (words[0] >> 4) & nibbles;
	uint32_t c = words[1] & nibbles, d = (words[1] >> 4) & nibbles;
	uint32_t min =
	    live_gray_mid_min(live_gray_mid_min(a, b), live_gray_mid_min(c, d));
	uint32_t max =
	    live_gray_mid_max(live_gray_mid_max(a, b), live_gray_mid_max(c, d));
	min = live_gray_mid_min(min, min >> 16);
	max = live_gray_mid_max(max, max >> 16);
	unsigned lo = live_gray_mid_min(min, min >> 8) & 15,
		 hi = live_gray_mid_max(max, max >> 8) & 15;
	block[0] = (uint8_t)(lo | hi << 4);
	unsigned step = (hi - lo + 1) / 3;
	/* For a level v, bit four of v+15-threshold is its comparison result.
	 */
	uint32_t low = (15 - lo - step / 2) * 0x01010101u;
	uint32_t mid = (15 - (lo + hi) / 2) * 0x01010101u;
	uint32_t high = (15 - (2 * hi - step) / 2) * 0x01010101u;
	for (unsigned i = 0; i < 2; ++i) {
		uint32_t even =
		    live_gray_mid_selectors(words[i] & nibbles, low, mid, high);
		uint32_t odd = live_gray_mid_selectors(
		    (words[i] >> 4) & nibbles, low, mid, high);
		uint32_t pairs = even | (odd << 2);
		pairs |= pairs >> 4;
		block[1 + i * 2] = (uint8_t)pairs;
		block[2 + i * 2] = (uint8_t)(pairs >> 16);
	}
}

static inline size_t live_gray_mid_pack(void *work, const uint8_t *packed,
					uint8_t *out, size_t capacity)
{
	if (!work || !packed || !out || capacity < 5)
		return 0;
	if (capacity > LIVE_GRAY_MID_MAX_BYTES)
		capacity = LIVE_GRAY_MID_MAX_BYTES;
	int n = LZ4_compress_fast_extState(
	    work, (const char *)packed, (char *)out + 4,
	    LIVE_GRAY_MID_RAW_BYTES, (int)capacity - 4, 1);
	if (n > 0) {
		memcpy(out, "LG4Z", 4);
		return 4u + (unsigned)n;
	}
	if (capacity < LIVE_GRAY_MID_BLOCK_BYTES)
		return 0;
	memcpy(out, "LG4B", 4);
	uint8_t *block = out + 4;
	unsigned full = LIVE_GRAY_MID_RAW_BYTES / 8;
	for (unsigned i = 0; i < full; ++i, block += 5)
		live_gray_mid_block(packed + i * 8, block);
	/* Repeat the last byte so the final group never reads past the source.
	 */
	unsigned tail = LIVE_GRAY_MID_RAW_BYTES % 8;
	if (tail) {
		uint8_t last[8];
		memset(last, packed[LIVE_GRAY_MID_RAW_BYTES - 1], sizeof last);
		memcpy(last, packed + full * 8, tail);
		live_gray_mid_block(last, block);
	}
	return LIVE_GRAY_MID_BLOCK_BYTES;
}

/* Caller supplies exactly LIVE_GRAY_MID_RAW_BYTES writable bytes. */
static inline int live_gray_mid_unpack(const uint8_t *src, size_t n,
				       uint8_t *packed)
{
	if (!src || !packed || n < 5 || n > LIVE_GRAY_MID_MAX_BYTES)
		return 0;
	if (!memcmp(src, "LG4Z", 4))
		return LZ4_decompress_safe(
			   (const char *)src + 4, (char *)packed, (int)n - 4,
			   LIVE_GRAY_MID_RAW_BYTES) == LIVE_GRAY_MID_RAW_BYTES;
	if (n != LIVE_GRAY_MID_BLOCK_BYTES || memcmp(src, "LG4B", 4))
		return 0;
	const uint8_t *block = src + 4;
	for (unsigned i = 0; i < LIVE_GRAY_MID_RAW_BYTES; i += 8, block += 5) {
		unsigned lo = block[0] & 15, hi = block[0] >> 4;
		if (hi < lo)
			return 0;
		unsigned step = (hi - lo + 1) / 3;
		const unsigned levels[4] = {lo, lo + step, hi - step, hi};
		unsigned count = LIVE_GRAY_MID_RAW_BYTES - i;
		if (count > 8)
			count = 8;
		for (unsigned j = 0; j < count; ++j) {
			unsigned pair = block[1 + j / 2] >> (4 * (j & 1));
			packed[i + j] = (uint8_t)(levels[pair & 3] |
						  levels[(pair >> 2) & 3] << 4);
		}
	}
	return 1;
}

#endif
