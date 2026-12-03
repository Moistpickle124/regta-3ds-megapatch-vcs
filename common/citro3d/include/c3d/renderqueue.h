#pragma once
#include "framebuffer.h"

typedef struct C3D_RenderTarget_tag C3D_RenderTarget;

struct C3D_RenderTarget_tag
{
	C3D_RenderTarget *next, *prev;
	C3D_FrameBuf frameBuf;

	bool used;
	bool ownsColor, ownsDepth;

	bool linked;
	gfxScreen_t screen;
	gfx3dSide_t side;
	u32 transferFlags;
};

// Flags for C3D_FrameBegin
enum
{
	C3D_FRAME_SYNCDRAW = BIT(0), // Perform C3D_FrameSync before checking the GPU status
	C3D_FRAME_NONBLOCK = BIT(1), // Return false instead of waiting if the GPU is busy
};

float C3D_FrameRate(float fps);
void C3D_FrameSync(void);
// Between frames, drain submitted GPU work without waiting for a new VBlank.
// Safe after APT suspension (which disables the VBlank callbacks). Leaves the
// GX queue stopped: GX commands issued after it and before the next
// C3D_FrameBegin never run. For shutdown and suspension only.
void C3D_FrameWaitDone(void);
// REGTA: between frames, wait for the GPU to finish everything queued and
// leave the queue running, so later GX commands (the next frame's clear) run.
// False inside a frame.
bool C3D_FrameWaitIdle(void);
// REGTA: between frames, restart a stopped GX queue so the commands it holds
// and the ones queued next run. True if it was stopped. No-op in a frame.
bool C3D_FrameQueueResume(void);
u32 C3D_FrameCounter(int id);

bool C3D_FrameBegin(u8 flags);
bool C3D_FrameDrawOn(C3D_RenderTarget* target);
void C3D_FrameSplit(u8 flags);
// Bring-up diagnostics: submit the commands recorded so far (after flushing
// the CPU data cache over linear memory) and wait up to timeout ns for the
// GPU to finish them. False if it did not (a hung GPU). True outside a frame.
bool C3D_FrameSplitAndWait(s64 timeout);
// Inside a frame: run the work queued so far and wait for it. True only when
// it ran and finished, so memory it read may be reused.
bool C3D_FrameFinishQueued(s64 timeout);
void C3D_FrameEnd(u8 flags);

void C3D_FrameEndHook(void (* hook)(void*), void* param);
void C3D_FrameQueueSwap(bool top, bool bottom);
u32 C3D_LastSwapFrameCounter(void);

float C3D_GetDrawingTime(void);
float C3D_GetProcessingTime(void);

#if defined(__GNUC__) && !defined(__cplusplus)
typedef union __attribute__((__transparent_union__))
{
	int __i;
	GPU_DEPTHBUF __e;
} C3D_DEPTHTYPE;
#else
union C3D_DEPTHTYPE
{
private:
	int __i;
	GPU_DEPTHBUF __e;
public:
	C3D_DEPTHTYPE(GPU_DEPTHBUF e) : __e(e) {}
	C3D_DEPTHTYPE(int i) : __i(-1) { (void)i; }
};
#endif

#define C3D_DEPTHTYPE_OK(_x)  ((_x).__i >= 0)
#define C3D_DEPTHTYPE_VAL(_x) ((_x).__e)

C3D_RenderTarget* C3D_RenderTargetCreate(int width, int height, GPU_COLORBUF colorFmt, C3D_DEPTHTYPE depthFmt);
C3D_RenderTarget* C3D_RenderTargetCreateFromTex(C3D_Tex* tex, GPU_TEXFACE face, int level, C3D_DEPTHTYPE depthFmt);
void C3D_RenderTargetDelete(C3D_RenderTarget* target);
void C3D_RenderTargetSetOutput(C3D_RenderTarget* target, gfxScreen_t screen, gfx3dSide_t side, u32 transferFlags);

static inline void C3D_RenderTargetDetachOutput(C3D_RenderTarget* target)
{
	C3D_RenderTargetSetOutput(NULL, target->screen, target->side, 0);
}

static inline void C3D_RenderTargetClear(C3D_RenderTarget* target, C3D_ClearBits clearBits, u32 clearColor, u32 clearDepth)
{
	C3D_FrameBufClear(&target->frameBuf, clearBits, clearColor, clearDepth);
}

void C3D_SyncDisplayTransfer(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 flags);
void C3D_SyncTextureCopy(u32* inadr, u32 indim, u32* outadr, u32 outdim, u32 size, u32 flags);
void C3D_SyncMemoryFill(u32* buf0a, u32 buf0v, u32* buf0e, u16 control0, u32* buf1a, u32 buf1v, u32* buf1e, u16 control1);
