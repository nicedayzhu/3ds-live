#ifndef LIVE_JPEG_H
#define LIVE_JPEG_H
#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>
#define LIVE_JPEG_MAX_BYTES 128000u
/* Old 3DS module buffers. The native frame pair needs 96 KB of capture
 * storage, so the JPEG staging area shrank from 16 KiB; it still covers the
 * 12848-byte output cap plus the 512-byte direct-output headroom. */
#define LIVE_SMALL_JPEG_BYTES 14336u
/* Old 3DS: one complete 200x120 single-component JPEG per frame.
 *
 * The console cannot encode the native 400x240 frame, read its framebuffer
 * and send it inside one 30 FPS period, so the capture reader averages each
 * 2x2 block: a quarter of the pixels, a quarter of the encoder work and half
 * of the VRAM traffic. The receiver doubles the picture back to 400x240.
 *
 * Two four-bit luma samples share a byte, so a quarter frame occupies
 * LIVE_GRAY_QUARTER_BYTES of source buffer. The 375 blocks leave room for a
 * higher quality than the native path: the 6144-byte target is 184 kB/s at
 * 30 FPS, well inside the 600000 B/s cap, and the 12848-byte cap (eleven data
 * fragments plus two parity fragments) is never approached in practice. */
/* Half-height panel: 400x120, every LCD column and every second row. A
 * 400x240 frame is 288 KB, more than the VRAM bridge can deliver inside one
 * 16.7 ms display field (about 234 KB at the measured 14 MB/s); half the rows
 * fit with room to spare, so a capture always stays inside one field. */
#define LIVE_GRAY_HALF_BYTES (400u * 120u / 2u)
#define LIVE_GRAY_QUARTER_BYTES (200u * 120u / 2u)
/* Full 400x240 packed frame: no longer streamed, kept for the offline probe
 * and the ring slots. */
#define LIVE_GRAY_FRAME_BYTES (400u * 240u / 2u)
#define LIVE_GRAY_JPEG_TARGET_BYTES 9344u
#define LIVE_GRAY_JPEG_MAX_BYTES 12848u
/* Automatic quality stops here. The four-bit source has 16 levels, so what
 * quality buys is the absence of a second quantization on top of them: at 55
 * flat areas show block edges, at 75 they stay clean. The half-height panel
 * leaves both the time (entropy about +2 ms) and the bandwidth (about 6 KB a
 * frame, 180 kB/s at 30 FPS) for it. */
#define LIVE_GRAY_QUALITY_MAX 75u
/* Native 400x240 LCD columns, low nibble first from the bottom of the LCD.
 * Writes a complete single-component JPEG. One Old 3DS capture worker owns
 * this encoder. Failed/cancelled output is not published. limited_blocks
 * counts MCUs whose AC detail was reduced to fit. */
size_t live_jpeg_encode_gray4(const uint8_t *packed, unsigned quality,
			      uint8_t *out, size_t capacity,
			      bool (*keep_row)(uint32_t), uint32_t generation,
			      unsigned *limited_blocks);
/* Old 3DS native top screen. Each callback supplies up to four MCU rows
 * starting at first_row from the top. words[r*400+x] holds eight gray4
 * samples in one LCD column, least significant nibble at the bottom.
 * Scratch and output must be disjoint. With at least 512 bytes of output
 * headroom the encoder streams directly into out, including on cancellation;
 * publish only after a successful return. */
#define LIVE_GRAY_BAND_ROWS 4u
#define LIVE_GRAY_BAND_WORDS (LIVE_GRAY_BAND_ROWS * 400u)
/* Optional four-byte-aligned workspace for the single gray encoder.
 * (Re)bind before first use and after the storage was repurposed. NULL
 * disables reuse. Rebinding invalidates prior entries. */
#define LIVE_GRAY_CACHE_BYTES 47104u
void live_jpeg_gray4_bind_cache(void *storage);
unsigned live_jpeg_gray4_cached_blocks(void);
#ifdef LIVE_SMALL_MEMORY
/* First LIVE_SMALL_JPEG_BYTES in the sampled JPEG staging area.
 * Aligned to 32 bytes. Return it to the codec before any staged encode;
 * only direct-output band encodes leave it available for concurrent DMA. */
uint8_t *live_jpeg_capture_scratch(void);
#endif
typedef bool (*LiveGrayReadBand)(void *context, unsigned first_row,
				 unsigned count, uint32_t *words);
size_t live_jpeg_encode_gray4_bands(uint32_t scratch[LIVE_GRAY_BAND_WORDS],
				    LiveGrayReadBand read_band, void *context,
				    unsigned quality, uint8_t *out, size_t cap,
				    bool (*keep_row)(uint32_t),
				    uint32_t generation,
				    unsigned *limited_blocks);
/* Last successful gray frame, single producer. Counts whole flat 8x8
 * blocks and reused 8-pixel DCT rows within the other blocks. */
void live_jpeg_gray4_work(unsigned *flat_blocks, unsigned *reused_dct_rows);

/*
 * Quarter-scale 200x120 panel from the same four-bit packing, one sample per
 * 2x2 block. The Old 3DS cannot read the native framebuffer, encode it and
 * send it inside one 30 FPS period, so this is the format the console
 * streams; the receiver doubles it back to 400x240.
 */
size_t live_jpeg_encode_gray4_quarter(const uint8_t *packed, unsigned quality,
				      uint8_t *out, size_t cap,
				      bool (*keep_row)(uint32_t),
				      uint32_t generation,
				      unsigned *limited_blocks);
/* Half-height 400x120 panel from the same packing: 50 columns of 15 block
 * rows, 60 bytes a column. */
size_t live_jpeg_encode_gray4_half(const uint8_t *packed, unsigned quality,
				   uint8_t *out, size_t cap,
				   bool (*keep_row)(uint32_t),
				   uint32_t generation,
				   unsigned *limited_blocks);

/*
 * Optional microsecond clock for the per-block diagnostics. NULL disables the
 * timers, which keeps the host build and the New 3DS path free of them.
 * Measured per frame: time inside the transform/quantize/cache step, time in
 * the entropy step, and how many blocks were timed.
 */
void live_jpeg_gray4_bind_clock(uint32_t (*now_us)(void));
bool live_jpeg_gray4_timing(uint32_t *dct_us, uint32_t *entropy_us,
			    uint32_t *blocks);
/* Column-major 2x2 samples. Width selects the JPEG dimensions: 200/160
 * emits a 120-line panel, 400/320 emits a 240-line replica for older peers. */
size_t live_jpeg_encode_sampled(const uint16_t *src, unsigned width,
				unsigned quality, uint8_t *out, size_t cap,
				bool (*keep_row)(uint32_t),
				uint32_t generation);
/* Legacy entry points use screen/context 0. quality 0=best .. 3=low. */
size_t live_jpeg_encode(const uint16_t *column_rgb565, unsigned width,
			unsigned height, unsigned quality, uint8_t *out,
			size_t capacity);
/* Fine-grained JPEG quality 1..95. Same rotation and strict output capacity. */
size_t live_jpeg_encode_scaled(const uint16_t *column_rgb565, unsigned width,
			       unsigned height, unsigned quality, uint8_t *out,
			       size_t capacity);
/* Two independent states; one producer per screen. 0 on overflow/failure.
 * Calls for different screens may run concurrently. */
size_t live_jpeg_encode_screen(unsigned screen, const uint16_t *column_rgb565,
			       unsigned width, unsigned height,
			       unsigned quality, uint8_t *out, size_t capacity);
/* Retain exact RGB tiles, unquantized DCT and the last successful JPEG's
 * restart rows. Unchanged rows at the same quality reuse identical entropy
 * bytes; dirty rows accumulate across prepares and failed renders. No wire
 * reference dependency: every render is a complete, independently decodable
 * JPEG. One caller per context; prepare returns changed MCUs, or -1 on invalid
 * input. Output buffers need not persist. The legacy RGB reference allocates on
 * first prepare; reset frees it and invalidates DCT/JPEG caches. Live streaming
 * uses the native YCbCr snapshot interface in live_jpeg_source.h instead. */
void live_jpeg_reset(unsigned screen);
int live_jpeg_prepare(unsigned screen, const uint16_t *column_rgb565,
		      unsigned width, unsigned height);
size_t live_jpeg_render(unsigned screen, unsigned quality, uint8_t *out,
			size_t capacity);
#endif
