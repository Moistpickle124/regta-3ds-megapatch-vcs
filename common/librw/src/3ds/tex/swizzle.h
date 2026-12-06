/* 3DS texture tiling and ETC1 packing (tile3ds.cpp).  MIT, like librw. */
#pragma once

namespace rw {
namespace c3d {
/* Linear top-down image <-> PICA200 tiled layout; bpp is bytes per texel.
 * reverse = tiled to linear. */
void cpuSwizzle(uint8 *src, uint8 *dst, int width, int height, int bpp, bool reverse);
/* Packs the 8x8 RGBA tile at src (rows `stride` bytes apart) as ETC1, or
 * ETC1A4 when alpha is set, at *dst, and advances *dst past it. */
void etc1_common(uint8 *src, uint8 **dst, int stride, bool alpha);
}
}
