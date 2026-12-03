#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "../rwbase.h"
#include "../rwerror.h"
#include "../rwplg.h"
#include "../rwpipeline.h"
#include "../rwobjects.h"
#include "../rwengine.h"
#include "rw3ds.h"
#include "rw3dsimpl.h"

namespace rw {
namespace c3d {

#ifdef RW_3DS
  
typedef
struct LListNode_t
{
	C3DRaster *natras;
	struct LListNode_t *cdr;
} LListNode;

static LListNode *gTexPool = NULL;
static uint32 gTextureUseSerial = 0;
static TextureMemoryPressureCallback gMemoryPressureCallback = NULL;

LListNode*
LListNode_cons(C3DRaster *natras)
{
	LListNode *node = malloc(sizeof(LListNode));
	node->natras = natras;
	node->cdr = NULL;
	return node;
}

LListNode*
TexPoolRemove(C3DRaster *natras)
{
	LListNode **prev = &gTexPool;
	LListNode *curNode = gTexPool;
	while(curNode){
		if(curNode->natras == natras){
			*prev = curNode->cdr;
			return curNode;
		}else{
			prev = &curNode->cdr;
			curNode = curNode->cdr;
		}
	}
	return NULL;
}

void
TexPoolDebug()
{
	size_t free = linearSpaceFree();
	size_t total = 0;
	LListNode *node = gTexPool;
	for(; node; node=node->cdr){
		C3D_Tex *tex = node->natras->tex;
		total += tex->size;
		printf("%x:\tsize:\t%x\tmaxLevel:\t%d\n",
		       node, tex->size, tex->maxLevel);
	}
	printf("total: %d Mb / %d Kb\n", total>>20, total>>10);
	printf("free: %d Mb / %d Kb\n", free>>20, free>>10);
}
	
void
TexPoolInsert(LListNode *node)
{
	node->cdr = gTexPool;
	gTexPool = node;
}

void
TexTouch(C3DRaster *natras)
{
	if(natras)
		natras->lastUsedSerial = ++gTextureUseSerial;
}

void
TexSetShrinkProtected(C3DRaster *natras)
{
	if(natras)
		natras->shrinkProtected = true;
}

void
TexSetMemoryPressureCallback(TextureMemoryPressureCallback callback)
{
	gMemoryPressureCallback = callback;
}

static size_t shrinkSomeTexture();

// reVCS boot.log (vcs/src/core/BootLog3DS.cpp); absent in the other games
extern "C" void BootLogText(const char *line) __attribute__((weak));

static uint32 gFrameStartSerial = 0;

void
TexFrameBegin(void)
{
	gFrameStartSerial = gTextureUseSerial;
}

/* ---- deferred GPU frees (see rw3ds.h) ----
 * With asynchronous presentation the GPU can still be drawing the previous
 * frame while game logic streams models out.  Freed vertex/index/texture
 * memory may be handed straight to a new allocation and overwritten under
 * the GPU, so frees wait until the next C3D_FrameBegin has seen the GPU idle.
 * Memory-pressure paths drain the list immediately (waiting for the GPU)
 * so eviction keeps returning memory as before. */
struct DeferredGpuFree { void *ptr; bool vram; };
enum { MAX_DEFERRED_GPU_FREES = 2048 };
static DeferredGpuFree deferredGpuFrees[MAX_DEFERRED_GPU_FREES];
static int32 numDeferredGpuFrees;

static void
gpuFreeNow(void *ptr, bool vram)
{
	if(vram) vramFree(ptr);
	else linearFree(ptr);
}

void
releaseDeferredGpuFrees(void)
{
	for(int32 i = 0; i < numDeferredGpuFrees; i++)
		gpuFreeNow(deferredGpuFrees[i].ptr, deferredGpuFrees[i].vram);
	numDeferredGpuFrees = 0;
}

bool
waitGpuAndReleaseFrees(void)
{
	if(c3dFrameIsOpen()){
		/* Memory pressure inside a frame: the previous frame finished at
		 * FrameBegin, so once this frame's queued work has run nothing
		 * reads the deferred memory. A stall, but only under pressure,
		 * and freeing it any earlier corrupts what is still queued. */
		if(numDeferredGpuFrees == 0 || !C3D_FrameFinishQueued(1000000000LL))
			return false;
		releaseDeferredGpuFrees();
		return true;
	}
	if(!waitGpuBetweenFrames())
		return false;
	releaseDeferredGpuFrees();
	return true;
}

/* Between frames, wait for the GPU and leave citro3d's GX queue running.
 * These waits used C3D_FrameWaitDone, which also stops the queue. Each frame
 * clears the top screen just before it begins (a GX memory fill), and in a
 * stopped queue that fill only collected until C3D_FrameBegin emptied the
 * queue: after a texture upload or a memory-pressure wait while new areas
 * streamed in, the next frame drew over the previous frame's depth, and
 * wherever the ground or the car sat slightly farther than the frame before,
 * the gray horizon fill and the fog band showed through, in polygons. */
static uint32 gpuWaitsBetweenFrames;

bool
waitGpuBetweenFrames(void)
{
	if(!C3D_FrameWaitIdle())
		return false;
	gpuWaitsBetweenFrames++;
	return true;
}

uint32
takeGpuWaitsBetweenFrames(void)
{
	const uint32 n = gpuWaitsBetweenFrames;
	gpuWaitsBetweenFrames = 0;
	return n;
}

void
gpuFree(void *ptr, bool vram)
{
	if(ptr == nil)
		return;
	if(!gpuWorkMayOutliveFrame()){
		gpuFreeNow(ptr, vram);
		return;
	}
	if(numDeferredGpuFrees >= MAX_DEFERRED_GPU_FREES &&
	   !waitGpuAndReleaseFrees()){
		gpuFreeNow(ptr, vram);	// list full inside a frame: previous behaviour
		return;
	}
	deferredGpuFrees[numDeferredGpuFrees].ptr = ptr;
	deferredGpuFrees[numDeferredGpuFrees].vram = vram;
	numDeferredGpuFrees++;
}

void
gpuSyncForCpuWrite(void)
{
	if(gpuWorkMayOutliveFrame() && !c3dFrameIsOpen())
		waitGpuBetweenFrames();
}

/* linearSpaceFree() that first returns deferred frees to the heap, when the
 * free space falls short of `wanted` (inside a frame that costs a GPU wait). */
static size_t
reclaimableLinearSpace(size_t wanted)
{
	size_t space = linearSpaceFree();
	if(space < wanted && numDeferredGpuFrees){
		waitGpuAndReleaseFrees();
		space = linearSpaceFree();
	}
	return space;
}
	
void*
safeLinearAlloc(size_t size)
{
	void *ptr;
	int attempts = 0;

	/* Vertex/index buffers share the same linear heap as textures. Reclaim a
	 * complete streamed asset first here as well, otherwise a geometry upload
	 * can still irreversibly downscale unrelated textures behind TexAlloc's
	 * improved policy. */
	while(reclaimableLinearSpace(size * 2) < size * 2 && gMemoryPressureCallback &&
	      attempts++ < 128 && gMemoryPressureCallback(size * 2)){}
	while(reclaimableLinearSpace(size * 2) < size * 2){
		if(!shrinkSomeTexture())
			break;
	}

	if(!(ptr = linearAlloc(size)) && waitGpuAndReleaseFrees())
		ptr = linearAlloc(size);
	if(!ptr){
		printf("fuck you\n");
		svcBreak(USERBREAK_PANIC);
	}

	return ptr;
}

static size_t
shrinkSomeTexture()
{
	// TexPoolDebug();
	
	/* Shrinking is destructive: the discarded top mip cannot be reconstructed.
	 * Pick the least recently used ordinary texture instead of the largest one.
	 * Vehicle textures are never candidates: vehicle geometry LOD, hardware mip
	 * selection and TXD streaming already provide reversible distance scaling. */
	const bool frameOpen = c3dFrameIsOpen();
	LListNode **bestPrev = NULL;
	LListNode *best = NULL;
	uint32 bestAge = 0;
	bool bestUsedNow = false;
	LListNode **prev = &gTexPool;
	for(LListNode *cur = gTexPool; cur; cur = cur->cdr){
		C3DRaster *natras = cur->natras;
		uint32 age = gTextureUseSerial - natras->lastUsedSerial;
		/* Prefer a texture this open frame has not drawn with yet: one it has
		 * is safe (its old data is freed deferred) but would change size
		 * between two of the frame's draws. */
		const bool usedNow = frameOpen && natras->lastUsedSerial > gFrameStartSerial;
		if(!natras->shrinkProtected &&
		   (best == NULL || (bestUsedNow && !usedNow) ||
		    (bestUsedNow == usedNow && age > bestAge) ||
		    (bestUsedNow == usedNow && age == bestAge &&
		     natras->tex->size > best->natras->tex->size))){
			best = cur;
			bestPrev = prev;
			bestAge = age;
			bestUsedNow = usedNow;
		}
		prev = &cur->cdr;
	}

	if(!best){
		return 0;
	}
	*bestPrev = best->cdr;
	best->cdr = NULL;
	
	C3DRaster *natras = best->natras;
	C3D_Tex *tex = natras->tex;
	assert(tex);
	assert(tex->maxLevel > 0);

	int newMaxLevel = tex->maxLevel - 1;
	int newWidth = tex->width / 2;
	int newHeight = tex->height / 2;

	u32 oldSizeBase = tex->size;
	u32 newSizeBase = newWidth * newHeight * fmtSize(tex->fmt) / 8;
	u32 newSizeTotal = C3D_TexCalcTotalSize(newSizeBase, newMaxLevel);
	void *srcData = C3D_TexGetImagePtr(tex, tex->data, 1, NULL);

	/* Draws queued earlier in this frame (the queue only runs at FrameEnd),
	 * and with async present the previous frame too, still sample the old
	 * buffer. Freeing it at once let the area streaming in reuse and
	 * overwrite it: those meshes drew garbage texels for a frame, gray
	 * patches with the fog band showing through. Build the smaller copy in
	 * new memory, flush it for the GPU, and free the old one deferred. */
	void *newData = linearAlloc(newSizeTotal);
	if(!newData && waitGpuAndReleaseFrees())
		newData = linearAlloc(newSizeTotal);
	if(!newData){
		// keep the texture as it was; it is out of the pool now, so no retry
		free(best);
		return 0;
	}
	memcpy(newData, srcData, newSizeTotal);
	GSPGPU_FlushDataCache(newData, newSizeTotal);
	void *oldData = tex->data;
	const int oldWidth = tex->width, oldHeight = tex->height;

	tex->data = newData;
	tex->size = newSizeBase;
	tex->width = newWidth;
	tex->height = newHeight;
	tex->maxLevel = newMaxLevel;
	natras->totalSize = newSizeTotal;
	natras->numLevels = newMaxLevel + 1;
	gpuFree(oldData, false);
	// a cached binding still holds the old address and size: rebind on next use
	forgetNativeRasterState(natras);

	if(BootLogText){
		static u64 windowStart;
		static int windowLines;
		const u64 now = osGetTime();
		if(now - windowStart >= 1000){ windowStart = now; windowLines = 0; }
		if(windowLines++ < 20){
			char line[96];
			snprintf(line, sizeof(line), "Texture shrink: %dx%d -> %dx%d (%s frame)",
				oldWidth, oldHeight, newWidth, newHeight,
				c3dFrameIsOpen() ? "inside a" : "outside the");
			BootLogText(line);
		}
	}

	if(tex->maxLevel > 0){
		TexPoolInsert(best);
	}else{
		free(best);
	}

	return oldSizeBase;
}

#endif  
	
size_t
fmtSize(GPU_TEXCOLOR fmt)
{
	switch (fmt)
	{
		case GPU_RGBA8:
			return 32;
		case GPU_RGB8:
			return 24;
		case GPU_RGBA5551:
		case GPU_RGB565:
		case GPU_RGBA4:
		case GPU_LA8:
		case GPU_HILO8:
			return 16;
		case GPU_L8:
		case GPU_A8:
		case GPU_LA4:
		case GPU_ETC1A4:
			return 8;
		case GPU_L4:
		case GPU_A4:
		case GPU_ETC1:
			return 4;
		default:
			return 0;
	}
}
  
int
TexAlloc(Raster *raster, int w, int h, GPU_TEXCOLOR fmt, int mipmap)
{
	C3DRaster     *natras = GETC3DRASTEREXT(raster);
	int          maxLevel = (!mipmap) ? 0 : C3D_TexCalcMaxLevel(w, h);
	bool           onVram = false; //(w * h) > (64 * 64);

#ifdef RW_3DS
	C3D_TexInitParams params =
		{ w, h, maxLevel, fmt, GPU_TEX_2D, false };

	/* vram */
	// I basically gave up on troubleshooting VRAM.
	// We could get an extra 4MB or so...
	// if(params.onVram){
	// 	if(!C3D_TexInitWithParams(natras->tex, nil, params)){
	// 		params.onVram = 0; /* lets try linear instead */
	// 	}
	// }

	/* linear */
	if(!params.onVram){
		const size_t textureSize = C3D_TexCalcTotalSize(
			(w * h * fmtSize(fmt)) / 8, maxLevel);
		const size_t emergencyReserve = 8 << 20;
		const size_t targetFree = textureSize + emergencyReserve;

		/* Prefer throwing away complete streamed resources. They can be read back
		 * at full quality, unlike shrinkSomeTexture(), which permanently discards
		 * the top mip level. The game callback removes one LRU model/TXD per call. */
		int attempts = 0;
		while(reclaimableLinearSpace(targetFree) < targetFree && gMemoryPressureCallback &&
		      attempts++ < 128 && gMemoryPressureCallback(targetFree)){}

		/* Keep destructive shrinking as a last-resort compatibility fallback for
		 * allocations that happen before streaming is ready or after all ordinary
		 * resources have genuinely been exhausted. */
		while(reclaimableLinearSpace(targetFree) < targetFree && shrinkSomeTexture()){}

		bool allocated = C3D_TexInitWithParams(natras->tex, nil, params);
		if(!allocated && waitGpuAndReleaseFrees())
			allocated = C3D_TexInitWithParams(natras->tex, nil, params);
		attempts = 0;
		while(!allocated && gMemoryPressureCallback && attempts++ < 128 &&
		      gMemoryPressureCallback(targetFree)){
			reclaimableLinearSpace(targetFree);
			allocated = C3D_TexInitWithParams(natras->tex, nil, params);
		}
		while(!allocated && shrinkSomeTexture())
			allocated = C3D_TexInitWithParams(natras->tex, nil, params);

		if(!allocated){
			printf("no more tricks up our sleeve.\n");
			svcBreak(USERBREAK_PANIC);
		}

		if(maxLevel){
			TexPoolInsert(LListNode_cons(natras));
			// TexPoolDebug();
		}
	}

#else
	natras->tex->width    = w;
	natras->tex->height   = h;
	natras->tex->fmt      = fmt;
	natras->tex->minLevel = 0;
	natras->tex->maxLevel = maxLevel;
	natras->tex->size = (w * h * fmtSize(fmt)) / 8;
	natras->tex->data = malloc(C3D_TexCalcTotalSize(natras->tex->size, maxLevel));
#endif
	natras->totalSize = C3D_TexCalcTotalSize(natras->tex->size, maxLevel);
	natras->numLevels = maxLevel + 1;
	natras->onVram    = onVram;

	return 1;
}

void
TexFree(C3DRaster *natras)
{
	C3D_Tex *tex = natras->tex;
	void *ptr = tex->data;

#ifdef RW_3DS	
	if(natras->onVram){
		gpuFree(ptr, true);
	}else{
		LListNode *node = TexPoolRemove(natras);
		free(node);
		gpuFree(ptr, false);
	}
#else
	free(ptr);
#endif	

	rwFree(tex);
}

}
}
