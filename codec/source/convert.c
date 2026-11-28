#include "convert.h"

#include <stdbool.h>
#include <string.h>

static inline uint16_t pack565(uint32_t r, uint32_t g, uint32_t b)
{
	return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/* RGBA8: little-endian word 0xRRGGBBAA (bytes in memory: A, B, G, R). */
static void col_rgba8(uint16_t *d, const uint8_t *s, uint32_t rows,
		      uint32_t step)
{
	const uint32_t *p = (const uint32_t *)s;
	for (uint32_t r = 0; r < rows; r += step) {
		uint32_t v = p[r];
		*d++ = pack565(v >> 24, (v >> 16) & 0xFF, (v >> 8) & 0xFF);
	}
}

/* BGR8: bytes in memory B, G, R. */
static void col_bgr8(uint16_t *d, const uint8_t *s, uint32_t rows,
		     uint32_t step)
{
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	/* Four packed BGR pixels occupy three aligned words. In half sampling
	 * we need pixels 0 and 2. Read the group once rather than issuing six
	 * separate byte loads from the mapped framebuffer. */
	if (step == 2 && !(rows & 3u) && !((uintptr_t)s & 3u)) {
		for (uint32_t r = 0; r < rows; r += 4, s += 12) {
			uint32_t words[3];
			memcpy(words, __builtin_assume_aligned(s, 4),
			       sizeof words);
			uint32_t a = words[0];
			uint32_t b = words[1] >> 16 | words[2] << 16;
			*d++ = (uint16_t)((a >> 8 & 0xf800) | (a >> 5 & 0x7e0) |
					  (a >> 3 & 0x1f));
			*d++ = (uint16_t)((b >> 8 & 0xf800) | (b >> 5 & 0x7e0) |
					  (b >> 3 & 0x1f));
		}
		return;
	}
#endif
	for (uint32_t r = 0; r < rows; r += step) {
		const uint8_t *p = s + r * 3u;
		*d++ = pack565(p[2], p[1], p[0]);
	}
}

static void col_rgb565(uint16_t *d, const uint8_t *s, uint32_t rows,
		       uint32_t step)
{
	if (step == 1) {
		memcpy(d, s, rows * 2u);
		return;
	}
	const uint16_t *p = (const uint16_t *)s;
	for (uint32_t r = 0; r < rows; r += step) {
		*d++ = p[r];
	}
}

/* Mix the high four bits of each channel, with weights R:G:B = 2:5:1.
 * In packed BGR the multiplication puts the sum in the top byte. The
 * lower byte products are at most 105, so they cannot carry into it. */
static inline uint32_t gray_bgr_nibbles(uint32_t nibbles)
{
	uint32_t lanes = nibbles & 0x0f0f0fu;
	const uint32_t weights = 0x01050200u, rounding = 4u << 24;
	uint32_t sum;
#if defined(__arm__) && defined(__GNUC__) && !defined(__thumb__)
	/* GCC splits this constant multiply into shifts and adds on ARM11.
	 * Keep the entire rounded dot product in one multiply-accumulate. */
	__asm__("mla %0, %1, %2, %3"
		: "=r"(sum)
		: "r"(lanes), "r"(weights), "r"(rounding));
#else
	sum = lanes * weights + rounding;
#endif
	return sum >> 27;
}

static inline uint8_t gray_bgr(uint32_t bgr)
{
	return (uint8_t)gray_bgr_nibbles(bgr >> 4);
}

static inline uint8_t gray_mix(unsigned r, unsigned g, unsigned b)
{
	return (uint8_t)((2 * r + 5 * g + b + 4) >> 3);
}

#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
static inline uint32_t gray_bgr_four(const uint32_t w[3])
{
	uint32_t a = gray_bgr_nibbles(w[0] >> 4);
	uint32_t b = gray_bgr_nibbles((w[0] >> 28) | (w[1] << 4));
	uint32_t c = gray_bgr_nibbles((w[1] >> 20) | (w[2] << 12));
	uint32_t d = gray_bgr_nibbles(w[2] >> 12);
	return a | (b << 4) | (c << 8) | (d << 12);
}

/* Sample a few pairs per DMA band. In textured regions the predictable
 * straight-line loop costs less than testing every group for repeats. */
static bool gray_bgr_has_runs(const uint8_t *src, unsigned groups)
{
	if (groups < 24)
		return false;
	unsigned distance = (groups - 2) / 12, matches = 0;
	for (unsigned i = 0; i < 12; ++i, src += distance * 12) {
		uint32_t w[6];
		memcpy(w, __builtin_assume_aligned(src, 4), sizeof w);
		matches += !(((w[0] ^ w[3]) | (w[1] ^ w[4]) | (w[2] ^ w[5])) &
			     0xf0f0f0f0u);
	}
	return matches >= 7;
}

/* Four BGR pixels occupy three aligned words. Keep their packed result
 * while the same group repeats on this scanline. Compare only the bits
 * used by the luma mix, including all three colour channels. */
static void gray_bgr_native_run(uint8_t *dst, const uint8_t *src,
				unsigned groups)
{
	const uint32_t high = 0xf0f0f0f0u;
	while (groups) {
		uint32_t w[3];
		memcpy(w, __builtin_assume_aligned(src, 4), sizeof w);
		uint16_t packed = gray_bgr_four(w);
		for (;;) {
			memcpy(dst, &packed, sizeof packed);
			dst += sizeof packed;
			src += sizeof w;
			if (!--groups)
				return;
			uint32_t next[3];
			memcpy(next, __builtin_assume_aligned(src, 4),
			       sizeof next);
			if (((next[0] ^ w[0]) | (next[1] ^ w[1]) |
			     (next[2] ^ w[2])) &
			    high)
				break;
		}
	}
}
#endif

/* Fetch eight complete BGR pixels in one burst and convert the registers.
 * Each input word is read exactly once, including high-detail sources. */
static inline uint32_t gray_bgr_eight(const uint8_t *src)
{
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	uint32_t w[6];
#if defined(__arm__) && !defined(__thumb__)
	/* ARM LDM assigns words in ascending register order. Keeping the
	 * six outputs fixed also keeps GCC from splitting or reordering
	 * uncached framebuffer reads around the luma calculation. */
	register uint32_t a __asm__("r2"), b __asm__("r3"), c __asm__("r4"),
	    d __asm__("r5"), e __asm__("r6"), f __asm__("r7");
	__asm__("ldmia %[src], {%[a], %[b], %[c], %[d], %[e], %[f]}"
		: [a] "=&r"(a), [b] "=&r"(b), [c] "=&r"(c), [d] "=&r"(d),
		  [e] "=&r"(e), [f] "=&r"(f)
		: [src] "r"(src), "m"(*(const unsigned char (*)[24])src));
	w[0] = a;
	w[1] = b;
	w[2] = c;
	w[3] = d;
	w[4] = e;
	w[5] = f;
#else
	memcpy(w, __builtin_assume_aligned(src, 4), sizeof w);
#endif
	uint32_t lo = gray_bgr_four(w);
	uint32_t hi = gray_bgr_four(w + 3);
	return lo | (hi << 16);
#else
	uint32_t word = 0;
	for (unsigned i = 0; i < 8; ++i, src += 3)
		word |=
		    (uint32_t)gray_mix(src[2] >> 4, src[1] >> 4, src[0] >> 4)
		    << (4u * i);
	return word;
#endif
}

/* One four-bit luma sample of a single BGR8 pixel. */
static inline unsigned quarter_y(const uint8_t *p)
{
	return gray_mix(p[2] >> 4, p[1] >> 4, p[0] >> 4);
}

/*
 * Old 3DS quarter reader: every second pixel in both directions, one four-bit
 * luma sample each. dst receives 60 bytes per column, two rows per byte with
 * the smaller row in the low nibble, so 200 columns fill
 * LIVE_GRAY_QUARTER_BYTES. src points at the first source column and the
 * second column of the pair is skipped.
 *
 * No averaging on purpose. A 2x2 box needs four times the bytes, and a mapped
 * VRAM framebuffer serves the CPU at about 13 MB/s: 288 KB a frame cost 25 ms
 * of bus time and pinned the console at 18 FPS, while this reader touches
 * 72 KB. The player doubles the picture, so the box mostly bought softness.
 *
 * uncached says the source is mapped VRAM, where every byte load is its own
 * bus transaction (~70 cycles): pull each column in with 64-bit loads and
 * sample from the cache instead. FCRAM sources are already cached and are
 * read in place.
 */
void fb_bgr8_gray4_quarter(uint8_t *dst, const uint8_t *src, uint32_t pitch,
			   uint32_t cols, bool uncached)
{
	uint8_t column[240 * 3];

	for (unsigned c = 0; c < cols; ++c, dst += 60, src += 2 * pitch) {
		const uint8_t *pixels = src;

		if (uncached) {
			for (unsigned i = 0; i < sizeof column;
			     i += sizeof(uint64_t)) {
				uint64_t word;

				memcpy(&word, src + i, sizeof word);
				memcpy(column + i, &word, sizeof word);
			}
			pixels = column;
		}
		for (unsigned r = 0; r < 60; ++r) {
			const uint8_t *a = pixels + 12 * r;
			unsigned lo = quarter_y(a);
			unsigned hi = quarter_y(a + 6);

			dst[r] = (uint8_t)(lo | hi << 4);
		}
	}
}

void fb_bgr8_gray4_band(uint32_t *dst, const uint8_t *bottom, unsigned pitch,
			unsigned cols, unsigned count)
{
	/* Full and final bands have fixed store offsets and burst lengths. */
	if (count == 4) {
		for (unsigned x = 0; x < cols; ++x, bottom += pitch) {
			dst[1200 + x] = gray_bgr_eight(bottom);
			dst[800 + x] = gray_bgr_eight(bottom + 24);
			dst[400 + x] = gray_bgr_eight(bottom + 48);
			dst[x] = gray_bgr_eight(bottom + 72);
		}
		return;
	}
	if (count == 2) {
		for (unsigned x = 0; x < cols; ++x, bottom += pitch) {
			dst[400 + x] = gray_bgr_eight(bottom);
			dst[x] = gray_bgr_eight(bottom + 24);
		}
		return;
	}
	for (unsigned x = 0; x < cols; ++x, bottom += pitch) {
		const uint8_t *src = bottom;
		for (unsigned r = count; r > 0; --r, src += 24)
			dst[(r - 1) * 400 + x] = gray_bgr_eight(src);
	}
}

static inline void gray_bgr_column(uint8_t *d, const uint8_t *s, int native)
{
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	if (!((uintptr_t)s & 3u)) {
		for (unsigned r = 0; r < 120; r += 2, s += 12) {
			uint32_t w[3];
			memcpy(w, __builtin_assume_aligned(s, 4), sizeof w);
			unsigned a = gray_bgr(w[0]);
			unsigned b = gray_bgr((w[1] >> 16) | (w[2] << 16));
			if (native) {
				a |= gray_bgr((w[0] >> 24) | (w[1] << 8)) << 4;
				b |= gray_bgr(w[2] >> 8) << 4;
			}
			*d++ = (uint8_t)a;
			*d++ = (uint8_t)b;
		}
		return;
	}
#endif
	for (unsigned r = 0; r < 120; ++r, s += 6) {
		unsigned v = gray_mix(s[2] >> 4, s[1] >> 4, s[0] >> 4);
		if (native)
			v |= gray_mix(s[5] >> 4, s[4] >> 4, s[3] >> 4) << 4;
		*d++ = (uint8_t)v;
	}
}

/*
 * Full-resolution packed luma from a mapped VRAM framebuffer: stage each
 * column with 64-bit loads and convert it from the cache. Reading the frame
 * in place issues one bus transaction per byte (~70 cycles), which is what
 * held the console at 18 FPS.
 */
void fb_bgr8_gray4_native_staged(uint8_t *dst, const uint8_t *src,
				 uint32_t pitch, uint32_t cols)
{
	uint8_t column[240 * 3];

	for (unsigned c = 0; c < cols; ++c, dst += 120, src += pitch) {
		for (unsigned i = 0; i < sizeof column; i += sizeof(uint64_t)) {
			uint64_t word;

			memcpy(&word, src + i, sizeof word);
			memcpy(column + i, &word, sizeof word);
		}
		gray_bgr_column(dst, column, 1);
	}
}

/* Framebuffer storage is little endian. Byte loads also allow a padded
 * column stride whose first pixel is unaligned. */
static inline unsigned gray_word(const uint8_t *p)
{
	return p[0] | ((unsigned)p[1] << 8);
}

static inline unsigned gray_16bit(const uint8_t *p, unsigned green_shift,
				  unsigned blue_shift)
{
	unsigned v = gray_word(p);
	return gray_mix(v >> 12, (v >> green_shift) & 15,
			(v >> blue_shift) & 15);
}

/* The screen-space center map is floor((8*y+4)/5). Since the LCD
 * stores columns bottom-up this becomes floor((8*r+3)/5): five output
 * samples select pixels 0, 2, 3, 5, 7 from six aligned BGR8 words. */
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#if defined(__arm__) && !defined(__thumb__)
/* Each ordered 24-byte burst gives five selected pixels. Extract their
 * three high nibbles and apply the same rounded B + 5G + 2R dot product
 * as gray_bgr_nibbles. The outputs occupy bits 30..27 of r2/3/4/5/7.
 * Interleave independent loads/arithmetic to avoid multiply dependencies. */
#define MID_BGR_FIVE_GRAY                                                      \
	"ldmia %[p]!, {r2-r7}\n\t"                                             \
	"and r2, %[mask], r2, lsr #4\n\t"                                      \
	"mov r3, r3, lsr #20\n\t"                                              \
	"orr r3, r3, r4, lsl #12\n\t"                                          \
	"mla r2, r2, %[wt], %[rnd]\n\t"                                        \
	"and r3, r3, %[mask]\n\t"                                              \
	"and r4, %[mask], r4, lsr #12\n\t"                                     \
	"mov r5, r5, lsr #28\n\t"                                              \
	"mla r3, r3, %[wt], %[rnd]\n\t"                                        \
	"orr r5, r5, r6, lsl #4\n\t"                                           \
	"mla r4, r4, %[wt], %[rnd]\n\t"                                        \
	"and r5, r5, %[mask]\n\t"                                              \
	"and r7, %[mask], r7, lsr #12\n\t"                                     \
	"mla r5, r5, %[wt], %[rnd]\n\t"                                        \
	"mla r7, r7, %[wt], %[rnd]\n\t"

/* A column starts on a word boundary, but its 75-byte destination may
 * have any alignment. Store exactly five bytes per ten output pixels. */
#define MID_BGR_PAIR(lo, hi, off)                                              \
	"mov " lo ", " lo ", lsr #27\n\t"                                      \
	"and " hi ", " hi ", #0x78000000\n\t"                                  \
	"orr " lo ", " lo ", " hi ", lsr #23\n\t"                              \
	"strb " lo ", [%[d], #" off "]\n\t"

static void mid_bgr_column(uint8_t *d, const uint8_t *p)
{
	unsigned carry;
	const uint8_t *end = p + 720;
	__asm__ volatile(
	    "1:\n\t" MID_BGR_FIVE_GRAY MID_BGR_PAIR("r2", "r3", "0")
		MID_BGR_PAIR(
		    "r4", "r5",
		    "1") "mov %[carry], r7, lsr #27\n\t" MID_BGR_FIVE_GRAY
			 "and r2, r2, #0x78000000\n\t"
			 "orr %[carry], %[carry], r2, lsr #23\n\t"
			 "strb %[carry], [%[d], #2]\n\t" MID_BGR_PAIR("r3",
								      "r4", "3")
			     MID_BGR_PAIR("r5", "r7",
					  "4") "add %[d], %[d], #5\n\t"
					       "cmp %[p], %[end]\n\t"
					       "bne 1b"
	    : [p] "+&r"(p), [d] "+&r"(d), [carry] "=&r"(carry)
	    : [end] "r"(end), [mask] "r"(0x000f0f0fu), [wt] "r"(0x01050200u),
	      [rnd] "r"(4u << 24)
	    : "r2", "r3", "r4", "r5", "r6", "r7", "cc", "memory");
}
#undef MID_BGR_PAIR
#undef MID_BGR_FIVE_GRAY

#else
static inline uint32_t mid_bgr_five(const uint8_t *p)
{
	uint32_t w[6];
	memcpy(w, __builtin_assume_aligned(p, 4), sizeof w);
	return gray_bgr_nibbles(w[0] >> 4) |
	       (gray_bgr_nibbles((w[1] >> 20) | (w[2] << 12)) << 4) |
	       (gray_bgr_nibbles(w[2] >> 12) << 8) |
	       (gray_bgr_nibbles((w[3] >> 28) | (w[4] << 4)) << 12) |
	       (gray_bgr_nibbles(w[5] >> 12) << 16);
}

static void mid_bgr_column(uint8_t *d, const uint8_t *p)
{
	for (unsigned i = 0; i < 15; ++i, p += 48, d += 5) {
		uint32_t a = mid_bgr_five(p), b = mid_bgr_five(p + 24);
		d[0] = (uint8_t)a;
		d[1] = (uint8_t)(a >> 8);
		d[2] = (uint8_t)((a >> 16) | (b << 4));
		d[3] = (uint8_t)(b >> 4);
		d[4] = (uint8_t)(b >> 12);
	}
}

#endif

#endif

static uint8_t mid_gray_pixel(const uint8_t *p, unsigned format)
{
	if (format == FB_RGBA8)
		return gray_mix(p[3] >> 4, p[2] >> 4, p[1] >> 4);
	if (format == FB_BGR8)
		return gray_mix(p[2] >> 4, p[1] >> 4, p[0] >> 4);
	return gray_16bit(p, format == FB_RGBA4 ? 8 : 7,
			  format == FB_RGBA4	? 4
			  : format == FB_RGB5A1 ? 2
						: 1);
}

#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
/* Average adjacent rows before packing the two half-height samples. */
static inline void gray_bgr_half_column(uint8_t *dst, const uint8_t *s)
{
	for (unsigned r = 0; r < 60; ++r) {
		const uint8_t *a = s + 12 * r;
		uint32_t w[3];
		memcpy(w, a, sizeof w);
		uint32_t four = gray_bgr_four(w);
		unsigned pairs =
		    ((four & 0x0f0f) + ((four >> 4) & 0x0f0f) + 0x0101) >> 1;
		unsigned lo = pairs & 15, hi = (pairs >> 8) & 15;

		dst[r] = (uint8_t)(lo | hi << 4);
	}
}

#endif

/* Preserve single-row features when reducing the height by two. */
void fb_to_gray4_half(uint8_t *dst, const uint8_t *src, uint32_t format,
		      uint32_t pitch, uint32_t cols, bool uncached)
{
	const unsigned bpp = format == FB_RGBA8 ? 4 : format == FB_BGR8 ? 3 : 2;
	uint8_t column[240 * 3];

	format &= 7u;
	for (unsigned c = 0; c < cols; ++c, dst += 60, src += pitch) {
		const uint8_t *pixels = src;

#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
		if (format == FB_BGR8) {
			if (uncached) {
				for (unsigned i = 0; i < sizeof column;
				     i += sizeof(uint64_t)) {
					uint64_t word;

					memcpy(&word, src + i, sizeof word);
					memcpy(column + i, &word, sizeof word);
				}
				pixels = column;
			}
			gray_bgr_half_column(dst, pixels);
			continue;
		}
#else
		(void)uncached;
		(void)column;
#endif
		if (format > FB_RGBA4)
			continue;
		for (unsigned r = 0; r < 60; ++r) {
			const uint8_t *a = pixels + (4 * r) * bpp;
			unsigned lo = (mid_gray_pixel(a, format) +
				       mid_gray_pixel(a + bpp, format) + 1) /
				      2;
			unsigned hi =
			    (mid_gray_pixel(a + 2 * bpp, format) +
			     mid_gray_pixel(a + 3 * bpp, format) + 1) /
			    2;

			dst[r] = (uint8_t)(lo | hi << 4);
		}
	}
}

/*
 * Quarter reader for any framebuffer format: every second pixel, one four-bit
 * luma sample. BGR8 has its own loop above because every game reaches it;
 * this is the fallback for the formats a title may still pick.
 */
void fb_to_gray4_quarter(uint8_t *dst, const uint8_t *src, uint32_t format,
			 uint32_t pitch, uint32_t cols, bool uncached)
{
	const unsigned bpp = format == FB_RGBA8 ? 4 : format == FB_BGR8 ? 3 : 2;

	format &= 7u;
	if (format == FB_BGR8) {
		fb_bgr8_gray4_quarter(dst, src, pitch, cols, uncached);
		return;
	}
	if (format > FB_RGBA4)
		return;
	for (unsigned c = 0; c < cols; ++c, dst += 60, src += 2 * pitch) {
		for (unsigned r = 0; r < 60; ++r) {
			const uint8_t *a = src + 4 * r * bpp;
			unsigned lo = mid_gray_pixel(a, format);
			unsigned hi = mid_gray_pixel(a + 2 * bpp, format);

			dst[r] = (uint8_t)(lo | hi << 4);
		}
	}
}

void fb_to_gray4_mid_group(uint8_t *dst, const uint8_t *src, unsigned format,
			   unsigned first, unsigned cols, unsigned pitch)
{
	static const unsigned char offsets[] = {0, 2,  3,  5,  7,
						8, 10, 11, 13, 15};
	format &= 7u;
	if (first >= 400 || cols > 400 - first || format > FB_RGBA4)
		return;
	unsigned bpp = format == FB_RGBA8 ? 4 : format == FB_BGR8 ? 3 : 2;
	for (unsigned x = (5 * first + 3) / 8; x < 250; ++x) {
		unsigned sx = (8 * x + 4) / 5;
		if (sx >= first + cols)
			break;
		const uint8_t *p = src + (sx - first) * pitch;
		uint8_t *d = dst + 75 * x;
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
		if (format == FB_BGR8 && !((uintptr_t)p & 3u)) {
			mid_bgr_column(d, p);
			continue;
		}
#endif
		for (unsigned i = 0; i < 15; ++i, p += 16 * bpp) {
			for (unsigned j = 0; j < 10; j += 2) {
				unsigned a = mid_gray_pixel(
				    p + offsets[j] * bpp, format);
				unsigned b = mid_gray_pixel(
				    p + offsets[j + 1] * bpp, format);
				*d++ = (uint8_t)(a | b << 4);
			}
		}
	}
}

static inline uint32_t convert_gray4(uint8_t *dst, const uint8_t *src,
				     uint32_t format, uint32_t cols,
				     uint32_t stride, int native)
{
	unsigned step = native ? 1 : 2;
	for (unsigned x = 0; x + step <= cols; x += step, dst += 120) {
		const uint8_t *s = src + x * stride;
		switch (format & 7u) {
		case FB_BGR8:
			gray_bgr_column(dst, s, native);
			break;
		case FB_RGBA8:
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
			if (!((uintptr_t)s & 3u)) {
				for (unsigned r = 0; r < 120; ++r, s += 8) {
					uint32_t rgba;
					memcpy(&rgba,
					       __builtin_assume_aligned(s, 4),
					       sizeof rgba);
					unsigned v = gray_bgr(rgba >> 8);
					if (native) {
						memcpy(&rgba,
						       __builtin_assume_aligned(
							   s + 4, 4),
						       sizeof rgba);
						v |= gray_bgr(rgba >> 8) << 4;
					}
					dst[r] = (uint8_t)v;
				}
				break;
			}
#endif
			for (unsigned r = 0; r < 120; ++r, s += 8) {
				unsigned v =
				    gray_mix(s[3] >> 4, s[2] >> 4, s[1] >> 4);
				if (native)
					v |= gray_mix(s[7] >> 4, s[6] >> 4,
						      s[5] >> 4)
					     << 4;
				dst[r] = (uint8_t)v;
			}
			break;
		case FB_RGB565:
		case FB_RGB5A1:
		case FB_RGBA4: {
			unsigned f = format & 7u;
			unsigned g = f == FB_RGBA4 ? 8 : 7;
			unsigned b = f == FB_RGBA4 ? 4 : f == FB_RGB5A1 ? 2 : 1;
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
			if (native && !((uintptr_t)s & 3u)) {
				/* One word holds two pixels. The weighted sum
				 * fits in seven bits of each 16-bit lane. */
				const uint32_t mask = 0x000f000fu;
				for (unsigned r = 0; r < 120; ++r, s += 4) {
					uint32_t pair;
					memcpy(&pair,
					       __builtin_assume_aligned(s, 4),
					       sizeof pair);
					uint32_t red = (pair >> 12) & mask;
					uint32_t green = (pair >> g) & mask;
					uint32_t blue = (pair >> b) & mask;
					uint32_t sum = red * 2 + green * 5 +
						       blue + 0x00040004u;
					dst[r] =
					    (uint8_t)(((sum >> 3) & 15u) |
						      ((sum >> 15) & 0xf0u));
				}
				break;
			}
#endif
			for (unsigned r = 0; r < 120; ++r, s += 4) {
				unsigned v = gray_16bit(s, g, b);
				if (native)
					v |= gray_16bit(s + 2, g, b) << 4;
				dst[r] = (uint8_t)v;
			}
			break;
		}
		default:
			return 0;
		}
	}
	return (cols / step) * 120;
}

uint32_t fb_to_gray4(uint8_t *dst, const uint8_t *src, uint32_t format,
		     uint32_t cols, uint32_t stride)
{
	return convert_gray4(dst, src, format, cols, stride, 0);
}

uint32_t fb_to_gray4_native(uint8_t *dst, const uint8_t *src, uint32_t format,
			    uint32_t cols, uint32_t stride)
{
#if defined(__GNUC__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	if ((format & 7u) == FB_BGR8 && stride == 720 &&
	    !((uintptr_t)src & 3u)) {
		unsigned groups = cols * 60;
		if (gray_bgr_has_runs(src, groups)) {
			gray_bgr_native_run(dst, src, groups);
		} else {
#pragma GCC unroll 4
			for (; groups; --groups, src += 12, dst += 2) {
				uint32_t w[3];
				memcpy(w, __builtin_assume_aligned(src, 4),
				       sizeof w);
				uint16_t packed = gray_bgr_four(w);
				memcpy(dst, &packed, sizeof packed);
			}
		}
		return cols * 120;
	}
#endif
	return convert_gray4(dst, src, format, cols, stride, 1);
}

/* RGB5A1: rrrrrgggggbbbbba. */
static void col_rgb5a1(uint16_t *d, const uint8_t *s, uint32_t rows,
		       uint32_t step)
{
	const uint16_t *p = (const uint16_t *)s;
	for (uint32_t r = 0; r < rows; r += step) {
		uint32_t v = p[r];
		uint32_t g5 = (v >> 6) & 0x1F;
		*d++ =
		    (uint16_t)((v & 0xF800) | (((g5 << 1) | (g5 >> 4)) << 5) |
			       ((v >> 1) & 0x1F));
	}
}

/* RGBA4: rrrrggggbbbbaaaa. */
static void col_rgba4(uint16_t *d, const uint8_t *s, uint32_t rows,
		      uint32_t step)
{
	const uint16_t *p = (const uint16_t *)s;
	for (uint32_t r = 0; r < rows; r += step) {
		uint32_t v = p[r];
		uint32_t r4 = v >> 12, g4 = (v >> 8) & 0xF, b4 = (v >> 4) & 0xF;
		*d++ = (uint16_t)((((r4 << 1) | (r4 >> 3)) << 11) |
				  (((g4 << 2) | (g4 >> 2)) << 5) |
				  ((b4 << 1) | (b4 >> 3)));
	}
}

int fb_column_to_rgb565(uint16_t *dst, const uint8_t *src, uint32_t format,
			uint32_t rows)
{
	switch (format & 7u) {
	case FB_RGBA8:
		col_rgba8(dst, src, rows, 1);
		return 1;
	case FB_BGR8:
		col_bgr8(dst, src, rows, 1);
		return 1;
	case FB_RGB565:
		col_rgb565(dst, src, rows, 1);
		return 1;
	case FB_RGB5A1:
		col_rgb5a1(dst, src, rows, 1);
		return 1;
	case FB_RGBA4:
		col_rgba4(dst, src, rows, 1);
		return 1;
	default:
		return 0;
	}
}

uint32_t fb_to_rgb565(uint16_t *dst, const uint8_t *src, uint32_t format,
		      uint32_t cols, uint32_t rows, uint32_t stride,
		      uint32_t step)
{
	void (*col)(uint16_t *, const uint8_t *, uint32_t, uint32_t);
	/* The framebuffer format register carries flags above bit 2 (e.g. 0x20
	   on the top screen when stereo 3D is on); only bits 0-2 are the pixel
	   format. */
	switch (format & 7u) {
	case FB_RGBA8:
		col = col_rgba8;
		break;
	case FB_BGR8:
		col = col_bgr8;
		break;
	case FB_RGB565:
		col = col_rgb565;
		break;
	case FB_RGB5A1:
		col = col_rgb5a1;
		break;
	case FB_RGBA4:
		col = col_rgba4;
		break;
	default:
		return 0;
	}

	/* A packed RGB565 framebuffer already has exactly the output layout. */
	if ((format & 7u) == FB_RGB565 && step == 1 && stride == rows * 2u) {
		const uint32_t bytes = fb_out_bytes(cols, rows, step);
		if (bytes)
			memcpy(dst, src, bytes);
		return bytes;
	}

	const uint32_t out_rows = rows / step;
	for (uint32_t c = 0; c + step <= cols; c += step) {
		col(dst, src + c * stride, rows, step);
		dst += out_rows;
	}
	return fb_out_bytes(cols, rows, step);
}
