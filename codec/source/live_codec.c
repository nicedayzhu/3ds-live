#include "live_codec.h"
#include "live_gray.h"
#include "live_wire.h"
#include <string.h>
#if defined(__ARM_FEATURE_SIMD32)
#include <arm_acle.h>
#endif

static uint16_t rd(const uint8_t *p)
{
	return (uint16_t)(p[0] | p[1] << 8);
}
static void wr(uint8_t *p, unsigned v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
}

/* Four gray nibbles, one per byte. Independent positive differences give
 * both the lane minima (a - diff) and maxima (b + diff) without branching. */
static inline uint32_t gray_difference(uint32_t a, uint32_t b)
{
#if defined(__ARM_FEATURE_SIMD32)
	return __uqsub8(a, b);
#else
	uint32_t d = (a | 0x10101010u) - b;
	uint32_t keep = ((d & 0x10101010u) >> 4) * 15u;
	return d & keep;
#endif
}

static inline uint32_t gray_column4(const uint8_t *src)
{
#if defined(_WIN32) ||                                                         \
    (defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__)
	uint32_t column;
	memcpy(&column, src, sizeof column);
	return column;
#else
	return src[0] | ((uint32_t)src[1] << 8) | ((uint32_t)src[2] << 16) |
	       ((uint32_t)src[3] << 24);
#endif
}

static inline void gray_tile(uint32_t a, uint32_t b, uint32_t c, uint32_t d,
			     uint8_t *dst)
{
	if (a == b && c == d && a == c && a == (a & 15u) * 0x01010101u) {
		dst[0] = (a & 15u) * 17u;
		wr(dst + 1, 0);
		return;
	}
	uint32_t ab = gray_difference(a, b), cd = gray_difference(c, d);
	uint32_t lo = a - ab, hi = b + ab;
	lo -= gray_difference(lo, c - cd);
	hi += gray_difference(d + cd, hi);
	lo -= gray_difference(lo, lo >> 16);
	hi += gray_difference(hi >> 16, hi);
	lo = (lo - gray_difference(lo, lo >> 8)) & 15u;
	hi = (hi + gray_difference(hi >> 8, hi)) & 15u;
	dst[0] = (uint8_t)((hi << 4) | lo);

	/* Adding 15-mid sets bit 4 in precisely the lanes above the midpoint.
	 */
	uint32_t bias = (15u - (hi + lo) / 2) * 0x01010101u;
	const uint32_t flag = 0x10101010u;
	uint32_t bits = (((a + bias) & flag) >> 4) |
			(((b + bias) & flag) >> 3) |
			(((c + bias) & flag) >> 2) | (((d + bias) & flag) >> 1);
	bits = (bits | (bits >> 4)) & 0x00ff00ffu;
	wr(dst + 1, bits | (bits >> 8));
}

size_t live_encode_gray_top(const uint8_t *sampled, uint8_t *out,
			    size_t capacity)
{
	if (!sampled || !out || capacity < LIVE_GRAY_TOP_BYTES)
		return 0;
	memcpy(out, LIVE_TAG_GRAY_TILE_SMOOTH, 4);
	uint8_t *tile = out + 4;
	for (unsigned x = 0; x < 200; x += 4)
		for (unsigned r = 0; r < 120; r += 4, tile += 3) {
			const uint8_t *p = sampled + x * 120 + r;
			gray_tile(gray_column4(p), gray_column4(p + 120),
				  gray_column4(p + 240), gray_column4(p + 360),
				  tile);
		}
	return LIVE_GRAY_TOP_BYTES;
}

static inline uint32_t gray_packed_column4(const uint8_t *p)
{
	uint32_t v = p[0] | ((uint32_t)p[1] << 16);
	return (v & 0x000f000fu) | ((v << 4) & 0x0f000f00u);
}

size_t live_encode_gray_native(const uint8_t *packed, uint8_t *out,
			       size_t capacity)
{
	if (!packed || !out || capacity < LIVE_GRAY_NATIVE_BYTES)
		return 0;
	memcpy(out, LIVE_TAG_GRAY_TILE_NATIVE, 4);
	uint8_t *tile = out + 4;
	for (unsigned x = 0; x < 400; x += 4)
		for (unsigned r = 0; r < 120; r += 2, tile += 3) {
			const uint8_t *p = packed + x * 120 + r;
			gray_tile(gray_packed_column4(p),
				  gray_packed_column4(p + 120),
				  gray_packed_column4(p + 240),
				  gray_packed_column4(p + 360), tile);
		}
	return LIVE_GRAY_NATIVE_BYTES;
}

int live_decode_gray_top(const uint8_t *src, size_t size, uint8_t *rgb,
			 size_t capacity)
{
	if (!src || !rgb || capacity < 400u * 240u * 3u)
		return -1;
	unsigned scale;
	if (size == LIVE_GRAY_TOP_BYTES &&
	    !memcmp(src, LIVE_TAG_GRAY_TILE_SMOOTH, 4))
		scale = 2;
	else if (size == LIVE_GRAY_NATIVE_BYTES &&
		 !memcmp(src, LIVE_TAG_GRAY_TILE_NATIVE, 4))
		scale = 1;
	else
		return -1;
	unsigned width = 400 / scale, height = 240 / scale;
	const uint8_t *tile = src + 4;
	for (unsigned x = 0; x < width; x += 4)
		for (unsigned r = 0; r < height; r += 4, tile += 3) {
			const uint8_t gray[2] = {(tile[0] & 15u) * 17u,
						 (tile[0] >> 4) * 17u};
			unsigned mask = rd(tile + 1);
			for (unsigned row = 0; row < 4; ++row) {
				uint8_t *dest =
				    rgb + ((height - 1 - r - row) * 400 + x) *
					      scale * 3;
				for (unsigned col = 0; col < 4;
				     ++col, mask >>= 1)
					memset(dest + 3 * scale * col,
					       gray[mask & 1], 3 * scale);
				if (scale == 2)
					memcpy(dest + 400 * 3, dest, 24);
			}
		}
	return 400 * 240 * 3;
}
static unsigned r(uint16_t p)
{
	return (p >> 11) * 255 / 31;
}
static unsigned g(uint16_t p)
{
	return ((p >> 5) & 63) * 255 / 63;
}
static unsigned b(uint16_t p)
{
	return (p & 31) * 255 / 31;
}
static uint16_t pack(unsigned rr, unsigned gg, unsigned bb)
{
	return (uint16_t)(((rr >> 3) << 11) | ((gg >> 2) << 5) | (bb >> 3));
}
static unsigned dist(uint16_t a, uint16_t c)
{
	int dr = (int)r(a) - (int)r(c), dg = (int)g(a) - (int)g(c),
	    db = (int)b(a) - (int)b(c);
	return (unsigned)(dr * dr + dg * dg + db * db);
}
/* Two centroid colors partitioned by luma; one selector bit per pixel. */
static void btc(const uint16_t *p, unsigned n, uint8_t *out)
{
	unsigned mean = 0, sums[2][3] = {{0}}, count[2] = {0};
	for (unsigned i = 0; i < n; i++)
		mean += r(p[i]) + 2 * g(p[i]) + b(p[i]);
	mean /= n;
	memset(out, 0, 4 + n / 8);
	for (unsigned i = 0; i < n; i++) {
		unsigned k = (r(p[i]) + 2 * g(p[i]) + b(p[i]) > mean);
		sums[k][0] += r(p[i]);
		sums[k][1] += g(p[i]);
		sums[k][2] += b(p[i]);
		count[k]++;
		out[4 + i / 8] |= (uint8_t)(k << (i % 8));
	}
	for (unsigned k = 0; k < 2; k++) {
		unsigned c = count[k] ? count[k] : 1;
		wr(out + 2 * k,
		   pack(sums[k][0] / c, sums[k][1] / c, sums[k][2] / c));
	}
}
static uint16_t pick(const uint8_t *p, unsigned i)
{
	return rd(p + 2 * ((p[4 + i / 8] >> (i % 8)) & 1));
}
static void sift(LiveScratch *s, unsigned n, unsigned root)
{
	for (;;) {
		unsigned child = root * 2 + 1;
		if (child >= n)
			return;
		if (child + 1 < n &&
		    s->gain[s->order[child + 1]] > s->gain[s->order[child]])
			child++;
		if (s->gain[s->order[root]] >= s->gain[s->order[child]])
			return;
		uint16_t t = s->order[root];
		s->order[root] = s->order[child];
		s->order[child] = t;
		root = child;
	}
}
size_t live_encode(LiveScratch *s, const uint16_t *src, unsigned w, unsigned h,
		   size_t budget, uint8_t *out, size_t cap)
{
	if (!s || !src || !out || h != 240 || (w != 400 && w != 320))
		return 0;
	unsigned tiles = w * h / 64;
	size_t used = 12 + tiles * 7;
	if (budget > cap)
		budget = cap;
	if (budget < used)
		return 0;
	for (unsigned t = 0; t < tiles; t++) {
		unsigned tx = (t % (w / 8)) * 8, ty = (t / (w / 8)) * 8;
		uint16_t pix[64], half[16];
		for (unsigned y = 0; y < 8; y++)
			for (unsigned x = 0; x < 8; x++)
				pix[y * 8 + x] =
				    src[(tx + x) * h + (h - 1 - (ty + y))];
		for (unsigned y = 0; y < 4; y++)
			for (unsigned x = 0; x < 4; x++) {
				unsigned rr = 0, gg = 0, bb = 0;
				for (unsigned dy = 0; dy < 2; dy++)
					for (unsigned dx = 0; dx < 2; dx++) {
						uint16_t p =
						    pix[(2 * y + dy) * 8 +
							2 * x + dx];
						rr += r(p);
						gg += g(p);
						bb += b(p);
					}
				half[y * 4 + x] = pack(rr / 4, gg / 4, bb / 4);
			}
		s->base[t][0] = 0;
		btc(half, 16, s->base[t] + 1);
		uint8_t full[13], fine[25];
		full[0] = 1;
		fine[0] = 2;
		btc(pix, 64, full + 1);
		for (unsigned q = 0; q < 4; q++) {
			uint16_t block[16];
			for (unsigned y = 0; y < 4; y++)
				for (unsigned x = 0; x < 4; x++)
					block[y * 4 + x] =
					    pix[(y + (q / 2) * 4) * 8 + x +
						(q % 2) * 4];
			btc(block, 16, fine + 1 + q * 6);
		}
		unsigned e0 = 0, e1 = 0, e2 = 0;
		for (unsigned y = 0; y < 8; y++)
			for (unsigned x = 0; x < 8; x++) {
				uint16_t p = pix[y * 8 + x];
				e0 += dist(p, pick(s->base[t] + 1,
						   (y / 2) * 4 + x / 2));
				e1 += dist(p, pick(full + 1, y * 8 + x));
				e2 += dist(
				    p, pick(fine + 1 + (y / 4 * 2 + x / 4) * 6,
					    (y % 4) * 4 + x % 4));
			}
		unsigned gain1 = e0 > e1 ? (e0 - e1) / 6 : 0,
			 gain2 = e0 > e2 ? (e0 - e2) / 18 : 0;
		memcpy(s->data[t], gain1 >= gain2 ? full : fine,
		       gain1 >= gain2 ? 13 : 25);
		s->gain[t] = gain1 >= gain2 ? gain1 : gain2;
		s->order[t] = (uint16_t)t;
	}
	for (unsigned i = tiles / 2; i > 0; i--)
		sift(s, tiles, i - 1);
	/* A max heap ranks distortion reduction per additional byte. */
	for (unsigned n = tiles; n > 0; n--) {
		unsigned t = s->order[0], extra = s->data[t][0] == 1 ? 6 : 18;
		if (!s->gain[t] || used + extra > budget)
			s->data[t][0] = 0;
		else
			used += extra;
		s->order[0] = s->order[n - 1];
		sift(s, n - 1, 0);
	}
	memcpy(out, LIVE_TAG_TILE_RAW, 4);
	wr(out + 4, w);
	wr(out + 6, h);
	wr(out + 8, tiles);
	wr(out + 10, 0);
	size_t at = 12;
	for (unsigned t = 0; t < tiles; t++) {
		const uint8_t *p = s->data[t][0] ? s->data[t] : s->base[t];
		unsigned len = p[0] == 0 ? 7 : p[0] == 1 ? 13 : 25;
		memcpy(out + at, p, len);
		at += len;
	}
	return at;
}
/* Two endpoints per 4x4 sampled tile. The selector is row-major in the
 * existing LTC1 mode-zero layout. RGB565 breaks equal-luma ties. */
static void sampled_tile(const uint16_t *src, uint8_t *out)
{
	/* Check the first two samples before testing the rest of a flat tile.
	 * Two adjacent RGB565 samples fit one packed comparison. */
	uint16_t first = src[0];
	if (first == src[-1]) {
		const uint32_t both = first * 0x10001u;
		unsigned x = 0;
		for (; x < 4; ++x) {
			const uint16_t *p = src + x * 120;
			if ((p[-3] | (uint32_t)p[-2] << 16) != both ||
			    (p[-1] | (uint32_t)p[0] << 16) != both)
				break;
		}
		if (x == 4) {
			out[0] = 0;
			wr(out + 1, first);
			wr(out + 3, first);
			wr(out + 5, 0);
			return;
		}
	}
	uint32_t keys[16], low = UINT32_MAX, high = 0;
	for (unsigned x = 0; x < 4; x++) {
		for (unsigned y = 0; y < 4; y++) {
			uint16_t c = src[(int)x * 120 - (int)y];
			unsigned light = (c >> 11) + ((c >> 5) & 63) + (c & 31);
			uint32_t key = (light << 16) | c;
			keys[y * 4 + x] = key;
			if (key < low)
				low = key;
			if (key > high)
				high = key;
		}
	}
	unsigned mask = 0;
	uint32_t mid = (high + low) / 2;
	for (unsigned i = 0; i < 16; ++i)
		if (keys[i] > mid)
			mask |= 1u << i;
	out[0] = 0;
	wr(out + 1, low);
	wr(out + 3, high);
	wr(out + 5, mask);
}

size_t live_encode_top_tiles(const uint16_t *sampled, uint8_t *out,
			     size_t capacity)
{
	if (!sampled || !out || capacity < LIVE_TOP_TILE_BYTES)
		return 0;
	memcpy(out, LIVE_TAG_TILE_RAW, 4);
	wr(out + 4, 400);
	wr(out + 6, 240);
	wr(out + 8, 1500);
	wr(out + 10, 0);
	uint8_t *tile = out + 12;
	for (unsigned y = 0; y < 120; y += 4)
		for (unsigned x = 0; x < 200; x += 4, tile += 7)
			sampled_tile(sampled + x * 120 + 119 - y, tile);
	return LIVE_TOP_TILE_BYTES;
}

int live_decode(const uint8_t *src, size_t size, uint8_t *rgb, size_t cap)
{
	if (!src || !rgb || size < 12 || memcmp(src, LIVE_TAG_TILE_RAW, 4))
		return -1;
	unsigned w = rd(src + 4), h = rd(src + 6), tiles = rd(src + 8);
	if ((w != 400 && w != 320) || h != 240 || tiles != w * h / 64 ||
	    rd(src + 10) || cap < (size_t)w * h * 3)
		return -1;
	size_t at = 12;
	for (unsigned t = 0; t < tiles; t++) {
		if (at >= size || src[at] > 2)
			return -1;
		at += src[at] == 0 ? 7 : src[at] == 1 ? 13 : 25;
		if (at > size)
			return -1;
	}
	if (at != size)
		return -1;
	at = 12;
	for (unsigned t = 0; t < tiles; t++) {
		unsigned mode = src[at], tx = t % (w / 8) * 8,
			 ty = t / (w / 8) * 8;
		const uint8_t *p = src + at + 1;
		for (unsigned y = 0; y < 8; y++)
			for (unsigned x = 0; x < 8; x++) {
				uint16_t c =
				    mode == 0 ? pick(p, y / 2 * 4 + x / 2)
				    : mode == 1
					? pick(p, y * 8 + x)
					: pick(p + (y / 4 * 2 + x / 4) * 6,
					       y % 4 * 4 + x % 4);
				uint8_t *d = rgb + ((ty + y) * w + tx + x) * 3;
				d[0] = (uint8_t)r(c);
				d[1] = (uint8_t)g(c);
				d[2] = (uint8_t)b(c);
			}
		at += mode == 0 ? 7 : mode == 1 ? 13 : 25;
	}
	return (int)(w * h * 3);
}
