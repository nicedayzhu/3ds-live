/* Adapter to the vendored Apache-2.0 JPEGENC sources. */
#define __LINUX__ 1
#include "../../third_party/JPEGENC/src/JPEGENC.h"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-but-set-variable"
#include "../../third_party/JPEGENC/src/jpegenc.inl"
#pragma GCC diagnostic pop
#include "live_jpeg.h"
#include "live_jpeg_source.h"
#include <stdlib.h>
#if defined(__ARM_FEATURE_SIMD32) && defined(__ARM_FEATURE_DSP) &&             \
    !defined(__thumb__)
#include <arm_acle.h>
#define LIVE_JPEG_DUAL_DCT 1
#endif
/* Upstream reserves 512 bytes ahead of each MCU. Separate physical headroom
 * from the network budget, otherwise a JPEG that fits can fail prematurely. */
typedef struct {
	JPEGE_IMAGE image;
#ifdef LIVE_SMALL_MEMORY
	_Alignas(32) uint8_t staging[LIVE_SMALL_JPEG_BYTES + 1024];
#else
	uint8_t staging[LIVE_JPEG_MAX_BYTES + 1024];
#endif
} LiveJpegState;
static LiveJpegState states[2];
/* Old 3DS encodes only one panel at a time, in either color or gray. */
static LiveJpegState sampled_state;
#ifdef LIVE_SMALL_MEMORY
uint8_t *live_jpeg_capture_scratch(void)
{
	return sampled_state.staging;
}
_Static_assert(LIVE_SMALL_JPEG_BYTES >= LIVE_GRAY_JPEG_MAX_BYTES + 512 &&
		   LIVE_SMALL_JPEG_BYTES % 32 == 0,
	       "DMA scratch must be whole cache lines; fused JPEG writes "
	       "directly to output");
#endif
typedef struct {
	unsigned width;
	/* Keep the framebuffer in its native column-major layout. This makes an
	 * unchanged frame one contiguous memcmp and avoids copying every MCU
	 * into a temporary tile before discovering that it is unchanged. */
	/* Allocated only by the legacy RGB565 entry point, never by live YCbCr.
	 */
	uint16_t *pixels;
	uint32_t source_id;
	uint64_t revisions[375];
	int16_t dct[375][6][64];
} LiveJpegCache;
static LiveJpegCache caches[2];
enum { JPEG_MCU_ROWS = 240 / 16 };
typedef struct {
	uint8_t jpeg[LIVE_JPEG_MAX_BYTES];
	uint32_t rowOffset[JPEG_MCU_ROWS + 1];
	unsigned size, width, quality, dirtyRows;
} LiveJpegEntropy;
/* Keep only the last successful render, independent of the caller's buffers.
 * 256160 bytes across both contexts; no allocation in prepare/render. */
static LiveJpegEntropy entropy[2];
_Static_assert(sizeof entropy <= 256u * 1024u,
	       "JPEG row cache exceeds memory budget");
static int scaled_tables(LiveJpegState *state, unsigned quality)
{
	JPEGE_IMAGE *image = &state->image;
	uint8_t *staging = image->pOutput;
	uint8_t tables[128];
	unsigned scale = quality < 50 ? 5000 / quality : 200 - 2 * quality;
	const unsigned count = image->ucNumComponents == 1 ? 1 : 2;
	for (unsigned i = 0; i < count * 64; i++) {
		unsigned value =
		    ((i < 64 ? quant_lum[i] : quant_color[i - 64]) * scale +
		     50) /
		    100;
		tables[i] = (uint8_t)(value < 1	    ? 1
				      : value > 255 ? 255
						    : value);
		image->sQuantTable[i] = tables[i];
	}
	/* Patch both on-wire DQT segments before entropy coding. The pinned
	 * library stores quant_lum/quant_color in zigzag order, as required by
	 * JPEG DQT. */
	size_t end = (size_t)(image->pc.pOut - staging), at = 2;
	unsigned found = 0;
	while (at + 4 <= end && staging[at] == 0xff) {
		unsigned marker = staging[at + 1],
			 len = (staging[at + 2] << 8) | staging[at + 3];
		if (len < 2 || at + 2 + len > end)
			return 0;
		if (marker == 0xda)
			break;
		if (marker == 0xdb) {
			if (len != 67 || staging[at + 4] > 1)
				return 0;
			memcpy(staging + at + 5, tables + 64 * staging[at + 4],
			       64);
			found++;
		}
		at += 2 + len;
	}
	if (found != count)
		return 0;
	JPEGFixQuantE(image);
	return 1;
}
static size_t encode(LiveJpegState *state, const uint16_t *src, unsigned w,
		     unsigned h, unsigned quality, unsigned scaled,
		     unsigned step, uint8_t *out, size_t cap,
		     bool (*keep_row)(uint32_t), uint32_t generation)
{
	const bool half = h == 120 && (w == 200 || w == 160) && step == 0;
	if (!src || !out || (!half && (h != 240 || (w != 400 && w != 320))) ||
	    cap < 1024 || cap > sizeof state->staging - 1024)
		return 0;
	JPEGE_IMAGE *image = &state->image;
	uint8_t *staging = state->staging;
	memset(image, 0, sizeof *image);
	image->pOutput = staging;
	image->iBufferSize = (int)cap + 1024;
	image->pHighWater = staging + cap + 512;
	JPEGENCODE enc;
	if (JPEGEncodeBegin(image, &enc, (int)w, (int)h, JPEGE_PIXEL_RGB565,
			    JPEGE_SUBSAMPLE_420, (uint8_t)quality))
		return 0;
	if (scaled && !scaled_tables(state, scaled))
		return 0;
	_Alignas(4) uint16_t tile[256] = {0};
	for (unsigned y = 0; y < h; y += 16) {
		if (keep_row && !keep_row(generation))
			return 0;
		for (unsigned x = 0; x < w; x += 16) {
			if (half) {
				/* JPEG rounds the last MCU up to 16 pixels.
				 * Replicate the right and bottom edges in the
				 * padded tile. */
				for (unsigned dx = 0; dx < 16; ++dx) {
					unsigned sx =
					    x + dx < w ? x + dx : w - 1;
					const uint16_t *col = src + sx * h;
					for (unsigned dy = 0; dy < 16; ++dy) {
						unsigned sy =
						    y + dy < h ? y + dy : h - 1;
						tile[dy * 16 + dx] =
						    col[h - 1 - sy];
					}
				}
			} else if (step == 2) {
				for (unsigned dy = 0; dy < 16; dy += 2) {
					uint16_t *row = tile + dy * 16;
					for (unsigned dx = 0; dx < 16; dx += 2)
						row[dx] = row[dx + 1] =
						    src[((x + dx) / 2) * 120 +
							(239 - y - dy) / 2];
					memcpy(row + 16, row, 16 * sizeof *row);
				}
			} else {
				for (unsigned dy = 0; dy < 16; dy++)
					for (unsigned dx = 0; dx < 16; dx++)
						tile[dy * 16 + dx] =
						    src[(x + dx) * h + h - 1 -
							y - dy];
			}
			if (JPEGAddMCU(image, &enc, (uint8_t *)tile, 32))
				return 0;
		}
	}
	int size = JPEGEncodeEnd(image);
	if (size <= 0 || (size_t)size > cap)
		return 0;
	memcpy(out, staging, (size_t)size);
	return (size_t)size;
}
size_t live_jpeg_encode_sampled(const uint16_t *src, unsigned width,
				unsigned quality, uint8_t *out, size_t cap,
				bool (*keep_row)(uint32_t), uint32_t generation)
{
	if (quality < 1 || quality > 95)
		return 0;
	const bool half = width == 200 || width == 160;
	return encode(&sampled_state, src, width, half ? 120 : 240, JPEGE_Q_MED,
		      quality, half ? 0 : 2, out, cap, keep_row, generation);
}

size_t live_jpeg_encode(const uint16_t *src, unsigned w, unsigned h,
			unsigned quality, uint8_t *out, size_t cap)
{
	if (quality > 3)
		return 0;
	return encode(&states[0], src, w, h, quality, 0, 1, out, cap, NULL, 0);
}
size_t live_jpeg_encode_scaled(const uint16_t *src, unsigned w, unsigned h,
			       unsigned quality, uint8_t *out, size_t cap)
{
	if (quality < 1 || quality > 95)
		return 0;
	return encode(&states[0], src, w, h, JPEGE_Q_MED, quality, 1, out, cap,
		      NULL, 0);
}
size_t live_jpeg_encode_screen(unsigned screen, const uint16_t *src, unsigned w,
			       unsigned h, unsigned quality, uint8_t *out,
			       size_t cap)
{
	if (screen > 1 || quality < 1 || quality > 95)
		return 0;
	return encode(&states[screen], src, w, h, JPEGE_Q_MED, quality, 1, out,
		      cap, NULL, 0);
}

void live_jpeg_reset(unsigned screen)
{
	if (screen < 2) {
		free(caches[screen].pixels);
		caches[screen].pixels = NULL;
		caches[screen].source_id = 0;
		caches[screen].width = 0;
		entropy[screen].size = 0;
		entropy[screen].dirtyRows = (1u << JPEG_MCU_ROWS) - 1u;
	}
}
/* Exact RGB565 conversion for complete 16x16, 4:2:0 MCUs. Preserve the pinned
 * encoder's low-bit RGB expansion and its single signed chroma rounding step.
 * Chroma is linear before that step, so summing four pixels first reduces its
 * multiplications from 16 to 4 per 2x2 group (28 to 16 including unchanged Y).
 * Every intermediate fits signed 32 bits; no table or extra frame buffer. */
static inline signed char rgb565_luma_sum(uint16_t pixel, int *red, int *green,
					  int *blue)
{
	int r = ((pixel & 0xf800) >> 8) | ((pixel & 0x3800) >> 11);
	int g = ((pixel & 0x07e0) >> 3) | ((pixel & 0x0060) >> 5);
	int b = ((pixel & 0x001f) << 3) | (pixel & 7);
	*red += r;
	*green += g;
	*blue += b;
	return (signed char)(((r * 1225 + g * 2404 + b * 467) >> 12) - 128);
}
static void rgb565_mcu_420(const uint16_t *tile, signed char *mcu)
    __attribute__((unused));
static void rgb565_mcu_420(const uint16_t *tile, signed char *mcu)
{
	for (unsigned y = 0; y < 16; y += 2)
		for (unsigned x = 0; x < 16; x += 2) {
			unsigned source = y * 16 + x;
			unsigned luma = ((y >> 3) * 2 + (x >> 3)) * 64 +
					(y & 7) * 8 + (x & 7);
			unsigned chroma = (y >> 1) * 8 + (x >> 1);
			int r = 0, g = 0, b = 0;
			mcu[luma] = rgb565_luma_sum(tile[source], &r, &g, &b);
			mcu[luma + 1] =
			    rgb565_luma_sum(tile[source + 1], &r, &g, &b);
			mcu[luma + 8] =
			    rgb565_luma_sum(tile[source + 16], &r, &g, &b);
			mcu[luma + 9] =
			    rgb565_luma_sum(tile[source + 17], &r, &g, &b);
			mcu[256 + chroma] =
			    (signed char)(((b << 11) - r * 691 - g * 1357) >>
					  14);
			mcu[320 + chroma] =
			    (signed char)(((r << 11) - g * 1715 - b * 333) >>
					  14);
		}
}
static void rgb565_frame_mcu_420(const uint16_t *src, unsigned origin_x,
				 unsigned origin_y, signed char *mcu)
{
	for (unsigned y = 0; y < 16; y += 2)
		for (unsigned x = 0; x < 16; x += 2) {
			const uint16_t *column0 =
			    src + (origin_x + x) * 240 + 239 - origin_y - y;
			const uint16_t *column1 = column0 + 240;
			unsigned luma = ((y >> 3) * 2 + (x >> 3)) * 64 +
					(y & 7) * 8 + (x & 7);
			unsigned chroma = (y >> 1) * 8 + (x >> 1);
			int r = 0, g = 0, b = 0;
			mcu[luma] = rgb565_luma_sum(column0[0], &r, &g, &b);
			mcu[luma + 1] = rgb565_luma_sum(column1[0], &r, &g, &b);
			mcu[luma + 8] =
			    rgb565_luma_sum(column0[-1], &r, &g, &b);
			mcu[luma + 9] =
			    rgb565_luma_sum(column1[-1], &r, &g, &b);
			mcu[256 + chroma] =
			    (signed char)(((b << 11) - r * 691 - g * 1357) >>
					  14);
			mcu[320 + chroma] =
			    (signed char)(((r << 11) - g * 1715 - b * 333) >>
					  14);
		}
}
static int same_mcu(const uint16_t *left, const uint16_t *right, unsigned x,
		    unsigned y)
{
	size_t offset = x * 240u + 240u - 16u - y;
	for (unsigned column = 0; column < 16; column++, offset += 240u)
		if (memcmp(left + offset, right + offset, 16u * sizeof *left))
			return 0;
	return 1;
}
static void copy_mcu(uint16_t *dest, const uint16_t *src, unsigned x,
		     unsigned y)
{
	size_t offset = x * 240u + 240u - 16u - y;
	for (unsigned column = 0; column < 16; column++, offset += 240u)
		memcpy(dest + offset, src + offset, 16u * sizeof *dest);
}
int live_jpeg_prepare(unsigned screen, const uint16_t *src, unsigned w,
		      unsigned h)
{
	if (screen > 1 || !src || h != 240 || (w != 400 && w != 320))
		return -1;
	LiveJpegCache *cache = &caches[screen];
	if (!cache->pixels) {
		cache->pixels = malloc(400u * 240u * sizeof *cache->pixels);
		if (!cache->pixels)
			return -1;
		cache->width = 0;
	}
	if (cache->source_id) {
		cache->width = 0;
		cache->source_id = 0;
	}
	JPEGE_IMAGE *image = &states[screen].image;
	image->ucPixelType = JPEGE_PIXEL_RGB565;
	if (cache->width == w &&
	    !memcmp(cache->pixels, src, w * h * sizeof *src))
		return 0;
	unsigned index = 0;
	int changed = 0;
	for (unsigned y = 0; y < h; y += 16)
		for (unsigned x = 0; x < w; x += 16, index++) {
			if (cache->width == w &&
			    same_mcu(cache->pixels, src, x, y))
				continue;
			/* Dirty state is relative to the last successful JPEG,
			 * not the last prepare: failed renders and repeated
			 * prepares must not clear it. */
			entropy[screen].dirtyRows |= 1u << (y / 16);
			copy_mcu(cache->pixels, src, x, y);
			rgb565_frame_mcu_420(src, x, y, image->MCUc);
			for (unsigned block = 0; block < 6; block++)
				JPEGFDCT(image->MCUc + 64 * block,
					 cache->dct[index][block]);
			changed++;
		}
	cache->width = w;
	return changed;
}

int live_jpeg_prepare_yuv(unsigned screen, const LiveJpegFrame *frame,
			  size_t bytes)
{
	if (screen > 1 || !frame || bytes < sizeof *frame || !frame->source_id)
		return -1;
	size_t need = live_jpeg_frame_size(frame->width);
	if (!need || bytes < need)
		return -1;
	unsigned count = frame->width / 16 * 15;
	/* Validate before touching DCT state, including partially initialized
	 * input. */
	for (unsigned i = 0; i < count; i++)
		if (!frame->mcus[i].revision)
			return -1;
	LiveJpegCache *cache = &caches[screen];
	int reuse = cache->width == frame->width &&
		    cache->source_id == frame->source_id,
	    changed = 0;
	free(cache->pixels);
	cache->pixels = NULL;
	for (unsigned i = 0; i < count; i++) {
		if (reuse && cache->revisions[i] == frame->mcus[i].revision)
			continue;
		entropy[screen].dirtyRows |= 1u << (i / (frame->width / 16));
		for (unsigned block = 0; block < 6; block++)
			JPEGFDCT((signed char *)frame->mcus[i].samples +
				     block * 64,
				 cache->dct[i][block]);
		cache->revisions[i] = frame->mcus[i].revision;
		changed++;
	}
	cache->source_id = frame->source_id;
	cache->width = frame->width;
	return changed;
}

/* JPEGENC's quantizer branches on the sign of every coefficient.  The DCT
 * range is safely below INT_MIN, so an arithmetic sign mask produces the same
 * rounded magnitude and sign without an unpredictable branch. */
static int live_jpeg_quantize(JPEGE_IMAGE *image, int16_t *coefficients,
			      int chroma, unsigned first_checked)
{
	const int16_t *quant = image->sQuantTable + chroma * DCTSIZE;
	int nonzero = 0;
	for (unsigned i = 0; i < 64; i++) {
		int value = coefficients[i];
		int sign = value >> 31;
		int magnitude = (value ^ sign) - sign;
		int result =
		    (((quant[i] >> 1) + magnitude) * quant[i + 128]) >> 16;
		result = (result ^ sign) - sign;
		coefficients[i] = (int16_t)result;
		if (i >= first_checked)
			nonzero |= result;
	}
	return nonzero == 0;
}

static inline int gray_dc(const JPEGE_IMAGE *im, int value)
{
	int sign = value >> 31;
	int magnitude = (value ^ sign) - sign;
	int q =
	    ((magnitude + (im->sQuantTable[0] >> 1)) * im->sQuantTable[128]) >>
	    16;
	return (q ^ sign) - sign;
}

/* In native orientation, one word holds one column of eight gray4 pixels.
 * Transpose four-bit lanes in registers, then consume a complete horizontal
 * DCT row as one word. Rows are cached before quantization so a Q change,
 * cancellation or a switch between titles never invalidates a match. */
typedef struct {
	uint32_t samples;
	int16_t dct[8];
} GrayDctRow;
static GrayDctRow gray_rows[256];
static bool gray_rows_ready;
static unsigned gray_flat_blocks, gray_reused_rows;

void live_jpeg_gray4_work(unsigned *flat_blocks, unsigned *reused_dct_rows)
{
	*flat_blocks = gray_flat_blocks;
	*reused_dct_rows = gray_reused_rows;
}

static inline void gray_swap_lanes(uint32_t *a, uint32_t *b, unsigned shift,
				   uint32_t mask)
{
	uint32_t moved = ((*a >> shift) ^ *b) & mask;
	*a ^= moved << shift;
	*b ^= moved;
}

/* Same two integer AAN passes and rounding as JPEGFDCT. The constant
 * strides are inlined for the horizontal and vertical cases. */
static inline void gray_fdct8(int a, int b, int c, int d, int e, int f, int g,
			      int h, int16_t *out, unsigned stride)
{
	int s0 = a + h, s1 = b + g, s2 = c + f, s3 = d + e;
	int d0 = a - h, d1 = b - g, d2 = c - f, d3 = d - e;
	int sum0 = s0 + s3, sum1 = s1 + s2, delta = s0 - s3;
	int even = ((delta + s1 - s2) * 181) >> 8;
	out[0] = sum0 + sum1;
	out[4 * stride] = sum0 - sum1;
	out[2 * stride] = delta + even;
	out[6 * stride] = delta - even;
	int left = d3 + d2, right = d1 + d0;
	int mix = (left - right) * 98;
	int z2 = (mix + left * 139) >> 8, z4 = (mix + right * 334) >> 8;
	int z3 = ((d2 + d1) * 181) >> 8;
	out[5 * stride] = d0 - z3 + z2;
	out[3 * stride] = d0 - z3 - z2;
	out[1 * stride] = d0 + z3 + z4;
	out[7 * stride] = d0 + z3 - z4;
}

static inline int gray_sample(uint32_t row, unsigned shift)
{
	return (int)((row >> shift) & 15u) * 17 - 128;
}

#ifdef LIVE_JPEG_DUAL_DCT
/* Each halfword is a separate DCT column. All butterflies fit signed 16
 * bits for 8-bit luma. Widen the fixed-point products before shifting,
 * exactly as the scalar AAN transform does. */
static inline int32_t gray_lanes(int low, int high)
{
	return (int32_t)(((uint32_t)high << 8 & 0xffff0000u) |
			 ((uint32_t)(low >> 8) & 0xffffu));
}

static inline int32_t gray_scale_lanes(int32_t a, int ka)
{
	return gray_lanes((int16_t)a * ka, (a >> 16) * ka);
}

static inline int32_t gray_mix_lanes(int32_t a, int ka, int32_t b, int kb)
{
	return gray_lanes(__smlabb(a, ka, (int16_t)b * kb),
			  __smlatb(a, ka, (b >> 16) * kb));
}

static inline void gray_fdct_columns(int16_t *p)
{
	int32_t v[8];
	for (unsigned i = 0; i < 8; ++i)
		memcpy(&v[i], p + i * 8, sizeof v[i]);
	int32_t s0 = __sadd16(v[0], v[7]), s1 = __sadd16(v[1], v[6]);
	int32_t s2 = __sadd16(v[2], v[5]), s3 = __sadd16(v[3], v[4]);
	int32_t d0 = __ssub16(v[0], v[7]), d1 = __ssub16(v[1], v[6]);
	int32_t d2 = __ssub16(v[2], v[5]), d3 = __ssub16(v[3], v[4]);
	int32_t sum0 = __sadd16(s0, s3), sum1 = __sadd16(s1, s2);
	int32_t delta = __ssub16(s0, s3);
	int32_t even = gray_scale_lanes(__sadd16(delta, __ssub16(s1, s2)), 181);
	v[0] = __sadd16(sum0, sum1);
	v[4] = __ssub16(sum0, sum1);
	v[2] = __sadd16(delta, even);
	v[6] = __ssub16(delta, even);
	int32_t left = __sadd16(d3, d2), right = __sadd16(d1, d0);
	int32_t z2 = gray_mix_lanes(left, 237, right, -98);
	int32_t z4 = gray_mix_lanes(left, 98, right, 236);
	int32_t z3 = gray_scale_lanes(__sadd16(d2, d1), 181);
	int32_t neg = __ssub16(d0, z3), pos = __sadd16(d0, z3);
	v[5] = __sadd16(neg, z2);
	v[3] = __ssub16(neg, z2);
	v[1] = __sadd16(pos, z4);
	v[7] = __ssub16(pos, z4);
	for (unsigned i = 0; i < 8; ++i)
		memcpy(p + i * 8, &v[i], sizeof v[i]);
}
#endif

static inline unsigned gray_row_dct(uint32_t row, int16_t *dest)
{
	GrayDctRow *entry = &gray_rows[(row * 0x9e3779b9u) >> 24];
	unsigned reuse = entry->samples == row;
	if (!reuse) {
		gray_fdct8(gray_sample(row, 0), gray_sample(row, 4),
			   gray_sample(row, 8), gray_sample(row, 12),
			   gray_sample(row, 16), gray_sample(row, 20),
			   gray_sample(row, 24), gray_sample(row, 28),
			   entry->dct, 1);
		entry->samples = row;
	}
	memcpy(dest, entry->dct, sizeof entry->dct);
	return reuse;
}

typedef struct {
	uint16_t bias, zero_span;
	int16_t half, inverse;
} GrayQuant;
typedef struct {
	uint8_t zig;
	int16_t value;
} GrayAc;

/* Cache only sparse non-flat blocks; flat blocks already cost one DC.
 * Coefficients are independent of DC prediction and local byte limits.
 * Entropy and budget decisions must be made anew at the current location. */
enum { gray_cache_slots = 512, gray_cache_ac = 14 };
typedef struct {
	uint32_t words[8];
	GrayAc ac[gray_cache_ac];
	int16_t dc;
	uint8_t count, quality;
} GrayCachedBlock;
_Static_assert(sizeof(GrayCachedBlock) * gray_cache_slots <=
		   LIVE_GRAY_CACHE_BYTES,
	       "gray cache exceeds Old 3DS scratch");
/* A restart row has no predictor or bitstream dependency on the preceding
 * row. Keep the previous successful native frame plus sparse coefficients
 * for individual tiles within rows that did change. Encoder thread only. */
typedef struct {
	uint8_t packed[LIVE_GRAY_FRAME_BYTES], jpeg[LIVE_GRAY_JPEG_MAX_BYTES];
	GrayCachedBlock blocks[30 * 50];
	uint16_t offset[31];
	uint32_t full_rows;
	unsigned quality;
} GrayNativeCache;
static GrayNativeCache *native_cache;

size_t live_jpeg_gray4_native_cache_size(void)
{
	return sizeof(GrayNativeCache);
}

void live_jpeg_gray4_bind_native_cache(void *storage)
{
	native_cache = storage;
	if (native_cache)
		memset(native_cache, 0, sizeof *native_cache);
}

static GrayCachedBlock *gray_cache;
static uint32_t gray_cache_valid[gray_cache_slots / 32];
static unsigned gray_cached_blocks;
/* Optional per-block diagnostics. The clock is bound by the Old 3DS module;
 * every other build leaves it NULL so the timers cost nothing. */
static uint32_t (*gray_clock)(void);
static uint32_t gray_dct_us, gray_entropy_us, gray_timed_blocks;
/* Fixed luma Huffman table. Most JPEG AC amplitudes fit four bits. */
static uint32_t gray_short_ac[16][32];
static int16_t gray_flat_dc[16];

void live_jpeg_gray4_bind_clock(uint32_t (*now_us)(void))
{
	gray_clock = now_us;
}

bool live_jpeg_gray4_timing(uint32_t *dct_us, uint32_t *entropy_us,
			    uint32_t *blocks)
{
	if (!dct_us || !entropy_us || !blocks || !gray_clock ||
	    !gray_timed_blocks)
		return false;
	*dct_us = gray_dct_us;
	*entropy_us = gray_entropy_us;
	*blocks = gray_timed_blocks;
	return true;
}

void live_jpeg_gray4_bind_cache(void *storage)
{
	gray_cache = storage;
	memset(gray_cache_valid, 0, sizeof gray_cache_valid);
}

unsigned live_jpeg_gray4_cached_blocks(void)
{
	return gray_cached_blocks;
}

static unsigned gray_block_hash(const uint32_t *w)
{
	uint32_t key = w[0] ^ ((w[2] >> 7) | (w[2] << 25)) ^ w[5] ^
		       ((w[7] >> 17) | (w[7] << 15));
	return (key * 0x9e3779b9u) >> 23;
}

static GrayQuant gray_quant[64];
static unsigned gray_quant_quality;

/* Keep the exact JPEGENC rounded quantizer. For the common case of a zero
 * result, a single magnitude test skips the multiply and entropy work. */
static void gray_prepare_quant(const JPEGE_IMAGE *im, unsigned quality)
{
	if (gray_quant_quality == quality)
		return;
	if (!gray_quant_quality) {
		const unsigned short *h =
		    (const unsigned short *)im->huffdc[0] + 512;
		for (unsigned run = 0; run < 16; ++run) {
			for (int v = -15; v <= 15; ++v) {
				uint32_t m = ulMagnitudeFix[1024 + v];
				unsigned category = m & 15,
					 symbol = run * 16 + category;
				gray_short_ac[run][v + 15] =
				    ((uint32_t)(h[256 + symbol] + category)
				     << 24) |
				    ((uint32_t)h[symbol] << category) |
				    (m >> 16);
			}
		}
	}
	for (int g = 0; g < 16; ++g)
		gray_flat_dc[g] = gray_dc(im, (17 * g - 128) * 64);
	for (unsigned i = 1; i < 64; ++i) {
		unsigned j = cZigZag2[i];
		int half = im->sQuantTable[j] >> 1;
		int inv = im->sQuantTable[128 + j];
		gray_quant[i].half = half;
		gray_quant[i].inverse = inv;
		unsigned threshold = inv > 0 ? (65535 / inv) - half : INT16_MAX;
		gray_quant[i].bias = threshold;
		/* A negative reciprocal in the pinned high-Q tables must
		 * take the full quantization path even for input zero. */
		gray_quant[i].zero_span = inv < 0 ? 0 : 2 * threshold;
	}
	gray_quant_quality = quality;
}

static inline void gray_load_columns(uint32_t words[8], const uint8_t *src,
				     unsigned column_bytes)
{
	for (unsigned x = 0; x < 8; x++) {
		const uint8_t *column = src + x * column_bytes;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
		words[x] = (uint32_t)column[3] << 24 |
			   (uint32_t)column[2] << 16 |
			   (uint32_t)column[1] << 8 | column[0];
#else
		memcpy(&words[x], column, sizeof words[x]);
#endif
	}
}

static unsigned gray_block(JPEGE_IMAGE *im, const uint32_t *input, GrayAc *ac,
			   GrayCachedBlock *position, bool use_cache,
			   unsigned *flat, unsigned *reused, unsigned *hits)
{
	unsigned gray = input[0] & 15;
	uint32_t same = gray * 0x11111111u;
	uint32_t diff = 0;
	for (unsigned x = 0; x < 8; ++x)
		diff |= input[x] ^ same;
	if (!diff) {
		++*flat;
		im->MCUs[0] = gray_flat_dc[gray];
		return 0;
	}
	unsigned slot = 0;
	GrayCachedBlock *entry = position;
	if (use_cache) {
		slot = gray_block_hash(input);
		entry = &gray_cache[slot];
	}
	if (entry) {
		if ((position ||
		     (gray_cache_valid[slot / 32] & (1u << (slot % 32)))) &&
		    entry->quality == gray_quant_quality &&
		    !memcmp(entry->words, input, sizeof entry->words)) {
			im->MCUs[0] = entry->dc;
			memcpy(ac, entry->ac, entry->count * sizeof *ac);
			++*hits;
			return entry->count;
		}
	}
	uint32_t cols[8];
	memcpy(cols, input, sizeof cols);
	for (unsigned i = 0; i < 8; i += 2)
		gray_swap_lanes(&cols[i], &cols[i + 1], 4, 0x0f0f0f0f);
	for (unsigned i = 0; i < 8; i += 4) {
		gray_swap_lanes(&cols[i], &cols[i + 2], 8, 0x00ff00ff);
		gray_swap_lanes(&cols[i + 1], &cols[i + 3], 8, 0x00ff00ff);
	}
	for (unsigned i = 0; i < 4; ++i) {
		gray_swap_lanes(&cols[i], &cols[i + 4], 16, 0x0000ffff);
		*reused += gray_row_dct(cols[i], im->MCUs + (7 - i) * 8);
		*reused += gray_row_dct(cols[i + 4], im->MCUs + (3 - i) * 8);
	}
#ifdef LIVE_JPEG_DUAL_DCT
	for (unsigned x = 0; x < 8; x += 2)
		gray_fdct_columns(im->MCUs + x);
#else
	for (unsigned x = 0; x < 8; ++x) {
		int16_t *d = im->MCUs + x;
		gray_fdct8(d[0], d[8], d[16], d[24], d[32], d[40], d[48], d[56],
			   d, 8);
	}
#endif
	im->MCUs[0] = gray_dc(im, im->MCUs[0]);
	unsigned count = 0;
	/* Keep the fallback transform's instruction footprint small enough to
	 * share the ARM11 instruction cache with the entropy writer. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC unroll 7
#endif
	for (unsigned i = 1; i < 64; ++i) {
		int v = im->MCUs[cZigZag2[i]];
		if ((unsigned)(v + gray_quant[i].bias) <=
		    gray_quant[i].zero_span)
			continue;
		int q =
		    ((abs(v) + gray_quant[i].half) * gray_quant[i].inverse) >>
		    16;
		ac[count].zig = i;
		ac[count++].value = v < 0 ? -q : q;
	}
	if (entry && count <= gray_cache_ac) {
		memcpy(entry->words, input, sizeof entry->words);
		memcpy(entry->ac, ac, count * sizeof *ac);
		entry->dc = im->MCUs[0];
		entry->count = count;
		entry->quality = gray_quant_quality;
		if (!position)
			gray_cache_valid[slot / 32] |= 1u << (slot % 32);
	}
	return count;
}

/* Nonzero coefficients are already in scan order. Preserve the exact
 * Huffman codes, including ZRL and the no-EOB case at zigzag slot 63. */
static void gray_ac_entropy(JPEGE_IMAGE *im, int predictor, const GrayAc *ac,
			    unsigned count)
{
	unsigned char *pOut = im->pc.pOut;
	BIGUINT iLen = im->pc.iLen, ulAcc = im->pc.ulAcc;
	const unsigned short *huff = (const unsigned short *)im->huffdc[0];
	const uint32_t *magnitude = ulMagnitudeFix + 1024;
	uint32_t bits = magnitude[im->MCUs[0] - predictor];
	unsigned category = bits & 15;
	BIGUINT ulCode = ((BIGUINT)huff[category] << category) | (bits >> 16);
	BIGUINT iNewLen = huff[category + 256] + category;
	STORECODE(pOut, iLen, ulCode, ulAcc, iNewLen)
	huff += 512;
	unsigned next = 1;
	for (unsigned i = 0; i < count; ++i) {
		unsigned zeros = ac[i].zig - next;
		while (zeros >= 16) {
			ulCode = huff[0xf0];
			iNewLen = huff[256 + 0xf0];
			STORECODE(pOut, iLen, ulCode, ulAcc, iNewLen)
			zeros -= 16;
		}
		unsigned amplitude = (unsigned)(ac[i].value + 15);
		if (amplitude <= 30) {
			uint32_t token = gray_short_ac[zeros][amplitude];
			ulCode = token & 0xffffffu;
			iNewLen = token >> 24;
		} else {
			bits = magnitude[ac[i].value];
			category = bits & 15;
			unsigned symbol = (zeros << 4) | category;
			ulCode =
			    ((BIGUINT)huff[symbol] << category) | (bits >> 16);
			iNewLen = huff[256 + symbol] + category;
		}
		STORECODE(pOut, iLen, ulCode, ulAcc, iNewLen)
		next = ac[i].zig + 1;
	}
	if (next < 64) {
		ulCode = huff[0];
		iNewLen = huff[256];
		STORECODE(pOut, iLen, ulCode, ulAcc, iNewLen)
	}
	im->pc.pOut = pOut;
	im->pc.iLen = iLen;
	im->pc.ulAcc = ulAcc;
}

/* Charged bytes include a conservative upper bound on byte stuffing when
 * the current Huffman accumulator is flushed. */
static size_t gray_entropy_bytes(const JPEGE_IMAGE *im)
{
	return (size_t)(im->pc.pOut - im->pOutput) +
	       2u * (((unsigned)im->pc.iLen + 7u) / 8u);
}

/* A uniform MCU row needs a full DC difference only in its first block.
 * Each subsequent zero difference and EOB uses six bits (two bytes even
 * with worst-case stuffing). Look ahead only in an owned native frame. */
static bool native_row_uniform(const uint8_t *packed, unsigned row)
{
	const uint8_t *p = packed + (29 - row) * 4;
	uint32_t solid = (uint32_t)(p[0] & 15) * 0x11111111u;
	for (unsigned x = 0; x < 400; x++) {
		uint32_t word;
		memcpy(&word, p + x * 120, sizeof word);
		if (word != solid)
			return false;
	}
	return true;
}

static bool native_row_matches(const uint8_t *a, const uint8_t *b, unsigned row)
{
	unsigned offset = (29 - row) * 4;
	for (unsigned x = 0; x < 400; ++x, offset += 120) {
		if (memcmp(a + offset, b + offset, 4))
			return false;
	}
	return true;
}

/* rows and columns count 8x8 blocks. The packed layout stores four bytes per
 * block row of a column, so eight columns of one block row span 32 * rows
 * bytes; 400x240 is 30 rows and 50 columns, 200x120 is 15 and 25. */
static size_t encode_gray4(const uint8_t *packed, uint32_t *scratch,
			   LiveGrayReadBand read_band, void *context,
			   unsigned quality, uint8_t *out, size_t cap,
			   bool (*keep_row)(uint32_t), uint32_t generation,
			   unsigned *limited_blocks, unsigned rows,
			   unsigned columns)
{
	const unsigned blocks = rows * columns;
	/* One MCU column holds 32 bytes per block row. */
	const unsigned column_bytes = 32 * rows;
	const unsigned packed_column = 4 * rows;
	/* Even the highest baseline luma DC category plus EOB uses <=24
	 * bits. Six bytes per remaining block covers worst-case stuffing. */
	if ((!packed && (!scratch || !read_band)) || !out || !limited_blocks ||
	    cap < LIVE_GRAY_JPEG_MAX_BYTES || !quality || quality > 95)
		return 0;
	gray_dct_us = gray_entropy_us = 0;
	gray_timed_blocks = 0;
	LiveJpegState *state = &sampled_state;
	JPEGE_IMAGE *im = &state->image;
	memset(im, 0, sizeof *im);
	/* One trial block can output at most 64 * (16 + 11) bits, plus
	 * byte stuffing, the pending register and a restart (< 512 bytes).
	 * The existing packed API keeps its failure-atomic output contract. */
	bool direct = read_band && cap >= LIVE_GRAY_JPEG_MAX_BYTES + 512;
	im->pOutput = direct ? out : state->staging;
	im->iBufferSize =
	    direct ? LIVE_GRAY_JPEG_MAX_BYTES + 512 : sizeof state->staging;
	im->pHighWater = im->pOutput + im->iBufferSize - 512;
	cap = LIVE_GRAY_JPEG_MAX_BYTES;
	JPEGENCODE enc;
	if (JPEGEncodeBegin(im, &enc, (int)(columns * 8), (int)(rows * 8),
			    JPEGE_PIXEL_GRAYSCALE, JPEGE_SUBSAMPLE_444,
			    JPEGE_Q_MED) ||
	    !scaled_tables(state, quality))
		return 0;
	/* A short burst allowance preserves detailed headers/HUDs. Spread the
	 * remaining budget across the picture so a busy top cannot consume
	 * the bottom's detail budget. There is no whole-frame retry. */
	if (!gray_rows_ready) {
		gray_rows[0].dct[0] = -1024; /* eight black pixels */
		gray_rows_ready = true;
	}
	gray_prepare_quant(im, quality);
	unsigned uniform_ahead[31] = {0};
	if (packed && rows == 30 && columns == 50) {
		for (unsigned i = rows; i > 0; --i)
			uniform_ahead[i - 1] =
			    uniform_ahead[i] +
			    native_row_uniform(packed, i - 1);
	}
	size_t initial = gray_entropy_bytes(im) + (rows == 30 ? 4096 : 768);
	size_t distributable = cap - initial - 2;
	GrayNativeCache *cache =
	    packed && rows == 30 && columns == 50 ? native_cache : NULL;
	uint16_t offsets[31];
	uint32_t full_rows = 0;
	unsigned limited = 0, index = 0, flat = 0, reused = 0, hits = 0;
	for (unsigned row = 0; row < rows; row++) {
		if (keep_row && !keep_row(generation))
			return 0;
		unsigned saved = 4 * (columns - 1) * uniform_ahead[row + 1];
		unsigned limited_before = limited;
		if (cache) {
			size_t start = im->pc.pOut - im->pOutput;
			offsets[row] = (uint16_t)start;
			if (cache->quality == quality &&
			    (cache->full_rows & (1u << row))) {
				size_t bytes =
				    cache->offset[row + 1] - cache->offset[row];
				/* The ceiling only rises within a row. Even the
				 * most conservative pending-bit charge must fit
				 * at its first MCU. */
				size_t fair = initial + distributable *
							    (index + 1) /
							    blocks;
				size_t hard = cap - 2 -
					      6 * (blocks - index - 1) -
					      2 * (rows - row);
				if (start + bytes + 2 * sizeof(BIGUINT) <=
					(fair < hard ? fair : hard) + saved &&
				    native_row_matches(packed, cache->packed,
						       row)) {
					memcpy(im->pc.pOut,
					       cache->jpeg + cache->offset[row],
					       bytes);
					im->pc.pOut += bytes;
					index += columns;
					hits += columns;
					full_rows |= 1u << row;
					continue;
				}
			}
		}
		unsigned local_row = row % LIVE_GRAY_BAND_ROWS;
		if (read_band && !local_row) {
			unsigned count = rows - row < LIVE_GRAY_BAND_ROWS
					     ? rows - row
					     : LIVE_GRAY_BAND_ROWS;
			if (!read_band(context, row, count, scratch))
				return 0;
		}
		for (unsigned x = 0; x < columns; x++) {
			GrayAc ac[63];
			uint32_t legacy[8];
			const uint32_t *words;
			if (read_band)
				words = scratch + local_row * 400 + x * 8;
			else {
				gray_load_columns(legacy,
						  packed + x * column_bytes +
						      (rows - row - 1) * 4,
						  packed_column);
				words = legacy;
			}
			const uint32_t t0 = gray_clock ? gray_clock() : 0;
			unsigned count = gray_block(
			    im, words, ac, cache ? &cache->blocks[index] : NULL,
			    read_band && gray_cache, &flat, &reused, &hits);
			const uint32_t t1 = gray_clock ? gray_clock() : 0;
			PIL_CODE before = im->pc;
			int predictor = im->iDCPred0;
			if (count)
				gray_ac_entropy(im, predictor, ac, count);
			else
				gray_ac_entropy(im, predictor, ac, 0);
			im->iDCPred0 = im->MCUs[0];
			size_t fair =
			    initial + distributable * ++index / blocks;
			size_t hard =
			    cap - 2 - 6 * (blocks - index) - 2 * (rows - row);
			size_t ceiling = (fair < hard ? fair : hard) + saved;
			if (count && gray_entropy_bytes(im) > ceiling) {
				++limited;
				/* Reuse this MCU's quantized coefficients.
				 * First retain its low frequencies, then its
				 * mean if the local budget is still exhausted.
				 */
				im->pc = before;
				unsigned low = 0;
				while (low < count && ac[low].zig < 10)
					++low;
				gray_ac_entropy(im, predictor, ac, low);
				if (gray_entropy_bytes(im) > ceiling) {
					im->pc = before;
					gray_ac_entropy(im, predictor, ac, 0);
				}
			}
			if (gray_clock) {
				const uint32_t t2 = gray_clock();
				gray_dct_us += t1 - t0;
				gray_entropy_us += t2 - t1;
				++gray_timed_blocks;
			}
		}
		FlushCode(&im->pc);
		*im->pc.pOut++ = 0xff;
		*im->pc.pOut++ = (uint8_t)(0xd0 + (row & 7));
		im->iDCPred0 = 0;
		if (limited == limited_before)
			full_rows |= 1u << row;
	}
	im->iDataSize = (int)(im->pc.pOut - im->pOutput);
	int n = JPEGEncodeEnd(im);
	if (n <= 0 || (size_t)n > cap)
		return 0;
	if (cache) {
		offsets[30] = (uint16_t)(n - 2);
		memcpy(cache->jpeg, im->pOutput, (size_t)n);
		memcpy(cache->packed, packed, LIVE_GRAY_FRAME_BYTES);
		memcpy(cache->offset, offsets, sizeof offsets);
		cache->full_rows = full_rows;
		cache->quality = quality;
	}
	if (!direct)
		memcpy(out, state->staging, (size_t)n);
	*limited_blocks = limited;
	gray_flat_blocks = flat;
	gray_reused_rows = reused;
	gray_cached_blocks = hits;
	return (size_t)n;
}

size_t live_jpeg_encode_gray4(const uint8_t *packed, unsigned quality,
			      uint8_t *out, size_t cap,
			      bool (*keep_row)(uint32_t), uint32_t generation,
			      unsigned *limited_blocks)
{
	return encode_gray4(packed, NULL, NULL, NULL, quality, out, cap,
			    keep_row, generation, limited_blocks, 30, 50);
}

/* Legacy 200x120 panel from box-filtered four-bit samples. */
size_t live_jpeg_encode_gray4_quarter(const uint8_t *packed, unsigned quality,
				      uint8_t *out, size_t cap,
				      bool (*keep_row)(uint32_t),
				      uint32_t generation,
				      unsigned *limited_blocks)
{
	return encode_gray4(packed, NULL, NULL, NULL, quality, out, cap,
			    keep_row, generation, limited_blocks, 15, 25);
}

/* Half-height panel: every LCD column, every second row. */
size_t live_jpeg_encode_gray4_half(const uint8_t *packed, unsigned quality,
				   uint8_t *out, size_t cap,
				   bool (*keep_row)(uint32_t),
				   uint32_t generation,
				   unsigned *limited_blocks)
{
	return encode_gray4(packed, NULL, NULL, NULL, quality, out, cap,
			    keep_row, generation, limited_blocks, 15, 50);
}

size_t live_jpeg_encode_gray4_bands(uint32_t scratch[LIVE_GRAY_BAND_WORDS],
				    LiveGrayReadBand read_band, void *context,
				    unsigned quality, uint8_t *out, size_t cap,
				    bool (*keep_row)(uint32_t),
				    uint32_t generation,
				    unsigned *limited_blocks)
{
	return encode_gray4(NULL, scratch, read_band, context, quality, out,
			    cap, keep_row, generation, limited_blocks, 30, 50);
}

size_t live_jpeg_render(unsigned screen, unsigned quality, uint8_t *out,
			size_t cap)
{
	if (screen > 1 || quality < 1 || quality > 95 || !out || cap < 1024 ||
	    cap > LIVE_JPEG_MAX_BYTES)
		return 0;
	LiveJpegCache *cache = &caches[screen];
	unsigned w = cache->width;
	if (!w)
		return 0;
	LiveJpegEntropy *previous = &entropy[screen];
	const int reuse = previous->size && previous->width == w &&
			  previous->quality == quality;
	if (reuse && !previous->dirtyRows) {
		if (previous->size > cap)
			return 0;
		memcpy(out, previous->jpeg, previous->size);
		return previous->size;
	}
	LiveJpegState *state = &states[screen];
	JPEGE_IMAGE *im = &state->image;
	memset(im, 0, sizeof *im);
	im->pOutput = state->staging;
	im->iBufferSize = (int)cap + 1024;
	im->pHighWater = state->staging + cap + 512;
	JPEGENCODE enc;
	if (JPEGEncodeBegin(im, &enc, w, 240, JPEGE_PIXEL_RGB565,
			    JPEGE_SUBSAMPLE_420, JPEGE_Q_MED) ||
	    !scaled_tables(state, quality))
		return 0;
	uint32_t rowOffset[JPEG_MCU_ROWS + 1];
	unsigned index = 0;
	for (unsigned row = 0; row < JPEG_MCU_ROWS; row++) {
		rowOffset[row] = (uint32_t)(im->pc.pOut - state->staging);
		if (reuse && !(previous->dirtyRows & (1u << row))) {
			size_t length = previous->rowOffset[row + 1] -
					previous->rowOffset[row];
			if (length >= (size_t)(im->pHighWater - im->pc.pOut))
				return 0;
			memcpy(im->pc.pOut,
			       previous->jpeg + previous->rowOffset[row],
			       length);
			im->pc.pOut += length;
			index += w / 16;
			/* Cached bytes include this row's flush padding and RST
			 * marker. FlushCode empties the accumulator; each row
			 * starts with zero DC. */
			im->pc.iLen = 0;
			im->pc.ulAcc = 0;
			im->iRestart++;
		} else {
			for (unsigned x = 0; x < w; x += 16, index++) {
				for (unsigned block = 0; block < 6; block++) {
					memcpy(im->MCUs,
					       cache->dct[index][block],
					       sizeof cache->dct[index][block]);
					int chroma = block >= 4;
					int sparse = live_jpeg_quantize(
					    im, im->MCUs, chroma, 33);
					if (block < 4)
						im->iDCPred0 = JPEGEncodeMCU(
						    0, im, im->MCUs,
						    im->iDCPred0, sparse);
					else if (block == 4)
						im->iDCPred1 = JPEGEncodeMCU(
						    1, im, im->MCUs,
						    im->iDCPred1, sparse);
					else
						im->iDCPred2 = JPEGEncodeMCU(
						    1, im, im->MCUs,
						    im->iDCPred2, sparse);
				}
				if (im->pc.pOut >= im->pHighWater)
					return 0;
			}
			/* Match the pinned encoder's restart interval and bytes
			 * exactly. */
			FlushCode(&im->pc);
			*im->pc.pOut++ = 0xff;
			*im->pc.pOut++ = (uint8_t)(0xd0 + (im->iRestart++ & 7));
		}
		im->iDCPred0 = im->iDCPred1 = im->iDCPred2 = 0;
		if (im->pc.pOut >= im->pHighWater)
			return 0;
	}
	rowOffset[JPEG_MCU_ROWS] = (uint32_t)(im->pc.pOut - state->staging);
	im->iDataSize = (int)(im->pc.pOut - state->staging);
	int n = JPEGEncodeEnd(im);
	if (n <= 0 || (size_t)n > cap)
		return 0;
	/* Commit only after all bounds checks. An overflow retry can still
	 * reuse clean rows from the earlier successful frame at the earlier
	 * quality. */
	memcpy(previous->jpeg, state->staging, (size_t)n);
	memcpy(previous->rowOffset, rowOffset, sizeof rowOffset);
	previous->size = (unsigned)n;
	previous->width = w;
	previous->quality = quality;
	previous->dirtyRows = 0;
	memcpy(out, state->staging, (size_t)n);
	return (size_t)n;
}
