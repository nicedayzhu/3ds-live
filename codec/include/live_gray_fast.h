#ifndef LIVE_GRAY_FAST_H
#define LIVE_GRAY_FAST_H

#include "live_gray_mid.h"

#define LIVE_GRAY_FAST_Q_BYTES (4u + LIVE_GRAY_MID_RAW_BYTES * 2u / 3u)
#define LIVE_GRAY_FAST_WORK_BYTES (256u * sizeof(uint32_t))

/* 76 raw prefix bytes keep the first word aligned and make the previous
 * column (75 bytes earlier) available for every predicted word. The last
 * two bytes are raw. Each control byte describes four words, low bits first.
 * 0: previous column, 1: previous word, 2: dictionary index, 3: literal.
 * Dictionary slots start at zero and only literals update them. */
enum {
	LIVE_GRAY_FAST_PREFIX = 76,
	LIVE_GRAY_FAST_GROUPS =
	    (LIVE_GRAY_MID_RAW_BYTES - LIVE_GRAY_FAST_PREFIX) / 16,
	LIVE_GRAY_FAST_TAIL = LIVE_GRAY_MID_RAW_BYTES % 4
};

static inline uint32_t live_gray_fast_word(const uint8_t *p)
{
	return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
	       (uint32_t)p[3] << 24;
}

static inline unsigned live_gray_fast_hash(uint32_t word)
{
	return (word * 2654435761u) >> 24;
}

static inline unsigned live_gray_fast_symbol(const uint8_t *src,
					     uint32_t *dictionary,
					     uint8_t **payload)
{
	uint32_t word = live_gray_fast_word(src);
	if (word == live_gray_fast_word(src - 75))
		return 0;
	if (word == live_gray_fast_word(src - 4))
		return 1;
	unsigned index = live_gray_fast_hash(word);
	uint8_t *out = *payload;
	if (word == dictionary[index]) {
		*out = (uint8_t)index;
		*payload = out + 1;
		return 2;
	}
	dictionary[index] = word;
	memcpy(out, src, 4);
	*payload = out + 4;
	return 3;
}

/* Each 3 original nibbles map to one base-six byte. Reconstructed values
 * are 0,3,6,9,12,15, so the error never exceeds one input gray level. */
#define LIVE_GRAY_SIX_ROW(h)                                                   \
	6 * (h), 6 * (h), 6 * (h) + 1, 6 * (h) + 1, 6 * (h) + 1, 6 * (h) + 2,  \
	    6 * (h) + 2, 6 * (h) + 2, 6 * (h) + 3, 6 * (h) + 3, 6 * (h) + 3,   \
	    6 * (h) + 4, 6 * (h) + 4, 6 * (h) + 4, 6 * (h) + 5, 6 * (h) + 5

static inline void live_gray_fast_six(const uint8_t *src, uint8_t *out,
				      void (*progress)(unsigned))
{
	static const uint8_t pairs[256] = {
	    LIVE_GRAY_SIX_ROW(0), LIVE_GRAY_SIX_ROW(0), LIVE_GRAY_SIX_ROW(1),
	    LIVE_GRAY_SIX_ROW(1), LIVE_GRAY_SIX_ROW(1), LIVE_GRAY_SIX_ROW(2),
	    LIVE_GRAY_SIX_ROW(2), LIVE_GRAY_SIX_ROW(2), LIVE_GRAY_SIX_ROW(3),
	    LIVE_GRAY_SIX_ROW(3), LIVE_GRAY_SIX_ROW(3), LIVE_GRAY_SIX_ROW(4),
	    LIVE_GRAY_SIX_ROW(4), LIVE_GRAY_SIX_ROW(4), LIVE_GRAY_SIX_ROW(5),
	    LIVE_GRAY_SIX_ROW(5)};
	for (unsigned start = 0; start < LIVE_GRAY_MID_RAW_BYTES;) {
		unsigned end = start + 1152;
		if (end > LIVE_GRAY_MID_RAW_BYTES)
			end = LIVE_GRAY_MID_RAW_BYTES;
		for (; start < end; start += 3) {
			unsigned middle = src[start + 1];
			*out++ = (uint8_t)(pairs[src[start]] +
					   36 * pairs[middle & 15]);
			*out++ = (uint8_t)(pairs[middle >> 4] +
					   6 * pairs[src[start + 2]]);
		}
		if (progress)
			progress(LIVE_GRAY_MID_RAW_BYTES + end);
	}
}
#undef LIVE_GRAY_SIX_ROW

static inline size_t live_gray_fast_pack(void *work, const uint8_t *src,
					 uint8_t *out, size_t capacity,
					 void (*progress)(unsigned))
{
	if (!src || !out || !work || capacity < LIVE_GRAY_FAST_Q_BYTES)
		return 0;
	if (capacity > LIVE_GRAY_MID_MAX_BYTES)
		capacity = LIVE_GRAY_MID_MAX_BYTES;
	uint32_t *dictionary = (uint32_t *)work;
	memset(dictionary, 0, LIVE_GRAY_FAST_WORK_BYTES);
	memcpy(out, "LG4D", 4);
	memcpy(out + 4, src, LIVE_GRAY_FAST_PREFIX);
	uint8_t *control = out + 4 + LIVE_GRAY_FAST_PREFIX;
	uint8_t *payload = control + LIVE_GRAY_FAST_GROUPS;
	const uint8_t *limit = out + capacity - LIVE_GRAY_FAST_TAIL;
	const uint8_t *p = src + LIVE_GRAY_FAST_PREFIX;
	for (unsigned group = 0; group < LIVE_GRAY_FAST_GROUPS;
	     ++group, p += 16) {
		if (limit - payload < 16) {
			memcpy(out, "LG6Q", 4);
			live_gray_fast_six(src, out + 4, progress);
			return LIVE_GRAY_FAST_Q_BYTES;
		}
		unsigned flags = live_gray_fast_symbol(p, dictionary, &payload);
		flags |= live_gray_fast_symbol(p + 4, dictionary, &payload)
			 << 2;
		flags |= live_gray_fast_symbol(p + 8, dictionary, &payload)
			 << 4;
		flags |= live_gray_fast_symbol(p + 12, dictionary, &payload)
			 << 6;
		*control++ = (uint8_t)flags;
		if (progress && (group & 63) == 63)
			progress(LIVE_GRAY_FAST_PREFIX + 16 * (group + 1));
	}
	memcpy(payload, p, LIVE_GRAY_FAST_TAIL);
	if (progress)
		progress(LIVE_GRAY_MID_RAW_BYTES);
	return (size_t)(payload - out) + LIVE_GRAY_FAST_TAIL;
}

static inline int live_gray_fast_unpack(const uint8_t *src, size_t n,
					uint8_t *out)
{
	if (!src || !out || n < 4 || n > LIVE_GRAY_MID_MAX_BYTES)
		return 0;
	if (n == LIVE_GRAY_FAST_Q_BYTES && !memcmp(src, "LG6Q", 4)) {
		src += 4;
		for (unsigned i = 0; i < LIVE_GRAY_MID_RAW_BYTES;
		     i += 3, src += 2) {
			unsigned a = src[0], b = src[1];
			if (a >= 216 || b >= 216)
				return 0;
			out[i] = (uint8_t)(3 * (a % 6) | 3 * (a / 6 % 6) << 4);
			out[i + 1] = (uint8_t)(3 * (a / 36) | 3 * (b % 6) << 4);
			out[i + 2] =
			    (uint8_t)(3 * (b / 6 % 6) | 3 * (b / 36) << 4);
		}
		return 1;
	}
	if (memcmp(src, "LG4D", 4) || n < 4 + LIVE_GRAY_FAST_PREFIX +
					      LIVE_GRAY_FAST_GROUPS +
					      LIVE_GRAY_FAST_TAIL)
		return 0;
	uint32_t dictionary[256] = {0};
	memcpy(out, src + 4, LIVE_GRAY_FAST_PREFIX);
	const uint8_t *controls = src + 4 + LIVE_GRAY_FAST_PREFIX;
	const uint8_t *data = controls + LIVE_GRAY_FAST_GROUPS,
		      *end = src + n - LIVE_GRAY_FAST_TAIL;
	uint8_t *p = out + LIVE_GRAY_FAST_PREFIX;
	for (unsigned i = 0; i < LIVE_GRAY_FAST_GROUPS; ++i) {
		unsigned flags = *controls++;
		for (unsigned j = 0; j < 4; ++j, flags >>= 2, p += 4) {
			switch (flags & 3) {
			case 0:
				memcpy(p, p - 75, 4);
				break;
			case 1:
				memcpy(p, p - 4, 4);
				break;
			case 2: {
				if (data == end)
					return 0;
				uint32_t v = dictionary[*data++];
				p[0] = (uint8_t)v;
				p[1] = (uint8_t)(v >> 8);
				p[2] = (uint8_t)(v >> 16);
				p[3] = (uint8_t)(v >> 24);
				break;
			}
			default:
				if (end - data < 4)
					return 0;
				memcpy(p, data, 4);
				dictionary[live_gray_fast_hash(
				    live_gray_fast_word(data))] =
				    live_gray_fast_word(data);
				data += 4;
				break;
			}
		}
	}
	if (data != end)
		return 0;
	memcpy(p, end, LIVE_GRAY_FAST_TAIL);
	return 1;
}
#endif
