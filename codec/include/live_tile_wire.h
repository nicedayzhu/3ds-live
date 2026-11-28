#ifndef LIVE_TILE_WIRE_H
#define LIVE_TILE_WIRE_H

#include "live_codec.h"
#include "live_pair.h"
#include "lz4.h"
#include <string.h>
#include "live_wire.h"

/* A block has one fixed, independently decodable LTC1 frame as its payload.
 * Require at least one fewer data datagram, including the four-byte tag. */
#define LIVE_TILE_PACK_LIMIT                                                   \
	(((LIVE_TOP_TILE_BYTES - 1u) / LIVE_CHUNK) * LIVE_CHUNK)
static inline size_t live_tile_pack(void *work, const uint8_t *tiles,
				    size_t size, uint8_t *dst, size_t capacity)
{
	if (size != LIVE_TOP_TILE_BYTES || capacity < 5)
		return 0;
	if (capacity > LIVE_TILE_PACK_LIMIT)
		capacity = LIVE_TILE_PACK_LIMIT;
	int n = LZ4_compress_fast_extState(work, (const char *)tiles,
					   (char *)dst + 4, (int)size,
					   (int)capacity - 4, 8);
	if (!n)
		return 0;
	memcpy(dst, LIVE_TAG_TILE_PACKED, 4);
	return 4u + (unsigned)n;
}

static inline int live_tile_unpack(const char *src, size_t size, char *tiles)
{
	return size > 4 && size <= LIVE_TILE_PACK_LIMIT &&
	       !memcmp(src, LIVE_TAG_TILE_PACKED, 4) &&
	       LZ4_decompress_safe(src + 4, tiles, (int)size - 4,
				   LIVE_TOP_TILE_BYTES) ==
		   LIVE_TOP_TILE_BYTES &&
	       !memcmp(tiles, LIVE_TAG_TILE_RAW, 4);
}

#endif
