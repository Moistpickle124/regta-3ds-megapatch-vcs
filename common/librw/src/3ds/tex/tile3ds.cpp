/* 3DS texture tiling and ETC1 packing for librw's 3DS backend.
 *
 * Written for this project (MIT, like the rest of librw).  The layout follows
 * the PICA200 texture format as documented on 3dbrew ("GPU/Textures"):
 *  - textures are stored bottom row first, in 8x8 tiles, tiles left to right
 *    and then upwards;
 *  - texels inside a tile follow Z-order: bit 0 of x, bit 0 of y, bit 1 of x,
 *    bit 1 of y, bit 2 of x, bit 2 of y;
 *  - an ETC1 tile holds four 4x4 blocks in the same bottom-up order; each is
 *    a standard ETC1 block stored as a little-endian 64-bit word.  ETC1A4
 *    puts a 64-bit word of 4-bit alphas, column by column, before each.
 * The ETC1 encoder is rg_etc1 (zlib licence). */

#include <string.h>
#include <stdint.h>
#include "rw.h"
#include "rg_etc1.h"
#include "swizzle.h"

namespace rw {
namespace c3d {

static inline uint32
zorder8(uint32 x, uint32 y)
{
	return (x & 1) | (y & 1) << 1 | (x & 2) << 1 | (y & 2) << 2 | (x & 4) << 2 | (y & 4) << 3;
}

void
cpuSwizzle(uint8 *src, uint8 *dst, int width, int height, int bpp, bool reverse)
{
	const int tilesPerRow = width / 8;
	for(int row = 0; row < height; row++){
		const int y = height - 1 - row;	// bottom row first
		for(int x = 0; x < width; x++){
			const uint32 linear = (uint32)(row * width + x) * bpp;
			const uint32 tiled = ((uint32)((y >> 3) * tilesPerRow + (x >> 3)) * 64 + zorder8(x & 7, y & 7)) * bpp;
			if(reverse)
				memcpy(dst + linear, src + tiled, bpp);
			else
				memcpy(dst + tiled, src + linear, bpp);
		}
	}
}

void
etc1_common(uint8 *src, uint8 **dst, int stride, bool alpha)
{
	static bool ready;
	if(!ready){
		rg_etc1::pack_etc1_block_init();
		ready = true;
	}
	rg_etc1::etc1_pack_params params;
	params.m_quality = rg_etc1::cLowQuality;	// textures are packed at load time
	params.m_dithering = false;

	uint8 *out = *dst;
	for(int b = 0; b < 4; b++){
		// blocks bottom-up: the tile's lower half (image rows 4-7) first
		const int left = (b & 1) * 4;
		const int top = b < 2 ? 4 : 0;
		uint32 rgba[16];
		uint64_t alphas = 0;
		for(int y = 0; y < 4; y++){
			// block row y counts up from the bottom
			const uint8 *line = src + (top + 3 - y) * stride + left * 4;
			for(int x = 0; x < 4; x++){
				const uint8 *p = line + x * 4;
				uint8 *q = (uint8*)&rgba[y * 4 + x];
				q[0] = p[0];
				q[1] = p[1];
				q[2] = p[2];
				q[3] = 255;
				alphas |= (uint64_t)(p[3] >> 4) << ((x * 4 + y) * 4);
			}
		}
		if(alpha)
			for(int i = 0; i < 8; i++)
				*out++ = (uint8)(alphas >> (i * 8));
		uint8 block[8];
		rg_etc1::pack_etc1_block(block, rgba, params);
		for(int i = 0; i < 8; i++)
			*out++ = block[7 - i];	// ETC1 is big-endian, the GPU reads it as a little-endian word
	}
	*dst = out;
}

}
}
