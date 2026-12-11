#include "common.h"
#include "VCCoverArt3DS.h"

#ifdef EXPERIMENTAL_VC_COVER_ART_3DS
#include "Sprite2d.h"
#include "VCLogo3DS_data.h"
#include "VCCover3DS_data.h"
#include "VCTitle3DS_data.h"

namespace VCCoverArt3DS
{

/* Builds a texture from 24-bit RGB or 32-bit RGBA pixels. */
static RwTexture*
MakeTexture(const unsigned char *pixels, int w, int h, int bytes, const char *name)
{
	RwImage *image = RwImageCreate(w, h, 32);
	if(image == nil)
		return nil;
	RwImageAllocatePixels(image);
	for(int y = 0; y < h; y++){
		RwUInt8 *dst = RwImageGetPixels(image) + y * RwImageGetStride(image);
		const unsigned char *src = pixels + y * w * bytes;
		for(int x = 0; x < w; x++, dst += 4, src += bytes){
			dst[0] = src[0];
			dst[1] = src[1];
			dst[2] = src[2];
			dst[3] = bytes == 4 ? src[3] : 255;
		}
	}
	RwTexture *texture = nil;
	RwInt32 width, height, depth, format;
	RwImageFindRasterFormat(image, rwRASTERTYPETEXTURE, &width, &height, &depth, &format);
	RwRaster *raster = RwRasterCreate(width, height, depth, format);
	if(raster){
		RwRasterSetFromImage(raster, image);
		texture = RwTextureCreate(raster);
		if(texture){
			RwTextureSetName(texture, name);
			RwTextureSetFilterMode(texture, rwFILTERLINEAR);
		}else
			RwRasterDestroy(raster);
	}
	RwImageDestroy(image);
	return texture;
}

static void
Use(CSprite2d &sprite, RwTexture *&cache, const unsigned char *pixels,
	int w, int h, int bytes, const char *name)
{
	if(cache == nil)
		cache = MakeTexture(pixels, w, h, bytes, name);
	if(cache == nil || sprite.m_pTexture == cache)
		return;
	sprite.Delete();
	sprite.m_pTexture = cache;
	/* The sprite destroys it when unloaded; keep our own reference. */
	RwTextureAddRef(cache);
}

static RwTexture *gLogo, *gCover, *gTitle;

void
UseMenuBackground(CSprite2d &sprite)
{
	Use(sprite, gCover, kVCCover3DSPixels, kVCCover3DSWidth, kVCCover3DSHeight, 3, "vc_cover_3ds");
}

void
UseMenuLogo(CSprite2d &sprite)
{
	Use(sprite, gLogo, kVCLogo3DSPixels, kVCLogo3DSWidth, kVCLogo3DSHeight, 4, "vc_logo_3ds");
}

void
UseTitleScreen(CSprite2d &sprite)
{
	Use(sprite, gTitle, kVCTitle3DSPixels, kVCTitle3DSWidth, kVCTitle3DSHeight, 3, "vc_title_3ds");
}

}
#endif
