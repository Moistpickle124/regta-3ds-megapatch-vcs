#include <stdio.h>
#include <sys/stat.h>
#include <stdlib.h>
#include <string.h>
#include <assert.h>

#include "../rwbase.h"
#include "../rwerror.h"
#include "../rwplg.h"
#include "../rwrender.h"
#include "../rwengine.h"
#include "../rwpipeline.h"
#include "../rwobjects.h"

#ifdef RW_3DS
#include "rw3ds.h"
#include "rw3dsimpl.h"
#include "../../../3ds/PS2GraphicsProfile.h"
#include "rw3dsplg.h"
#include "rw3dsshader.h"
#include "default_shbin.h"
#include "ps2fog_shbin.h"
#include "presentation_cadence.h"

#define IMAX(i1, i2) ((i1) > (i2) ? (i1) : (i2))
#define MINT(i1, i2) ((i1) < (i2) ? (i1) : (i2))

#define U(x) (VSH_FVEC_##x)
#define VERTEX_LIGHTING
#define MAX_LIGHTS 8

#define PLUGIN_ID 0

#define NATRAS(raster) PLUGINOFFSET(C3DRaster, raster, nativeRasterOffset)

namespace rw {
namespace c3d {

C3DGlobals c3dGlobals;
void *linearScratch;
	
struct UniformScene
{
	C3D_Mtx proj[2];
	C3D_Mtx view;
};

struct UniformObject
{
	C3D_Mtx      world;
	RGBAf        ambLight;
	int	     nLights;
	struct {
		float type;
		float radius;
		float minusCosAngle;
		float hardSpot;
	} lightParams[MAX_LIGHTS];
	V4d lightPosition[MAX_LIGHTS];
	V4d lightDirection[MAX_LIGHTS];
	RGBAf lightColor[MAX_LIGHTS];
};

struct C3DMaterialState
{
	RGBA matColor;
	SurfaceProperties surfProps;
	float extraSurfProp;
};

C3D_Tex whitetex;
static bool mvdMaterialReady;
static volatile int mvdMaterialResult;
static u32 mvdMaterialTexel;

static bool prepareMaterialTexel(u32 &texel);

static void
prepareMaterialState(void*)
{
	u32 texel = 0;
	const bool converted = prepareMaterialTexel(texel);
	if(converted) mvdMaterialTexel = texel;
	__sync_synchronize();
	mvdMaterialResult = converted ? 1 : -1;
}

static bool
prepareMaterialTexel(u32 &texel)
{
	texel = 0;
	bool available = false;
	Result result = APT_CheckNew3DS(&available);
	if(R_FAILED(result) || !available) return false;
	result = srvIsServiceRegistered(&available, "mvd:STD");
	if(R_FAILED(result) || !available) return false;
	const unsigned width = 320, height = 240;
	const unsigned pixels = width * height, bytes = pixels * 2;
	u8 *input = (u8*)linearMemAlign(bytes, 0x80);
	u16 *output = (u16*)linearMemAlign(bytes, 0x80);
	if(!input || !output) {
		if(input) linearFree(input);
		if(output) linearFree(output);
		return false;
	}
	for(unsigned i = 0; i < pixels; i += 2) {
		const u8 y = i < pixels / 2 ? 0 : 255;
		input[i * 2] = input[i * 2 + 2] = y;
		input[i * 2 + 1] = input[i * 2 + 3] = 128;
	}
	memset(output, 0x5a, bytes);
	result = GSPGPU_FlushDataCache(input, bytes);
	if(R_SUCCEEDED(result)) result = GSPGPU_FlushDataCache(output, bytes);
	bool converted = false;
	if(R_SUCCEEDED(result)) {
		result = mvdstdInit(MVDMODE_COLORFORMATCONV, MVD_INPUT_YUYV422,
			MVD_OUTPUT_BGR565, 0, NULL);
		if(result == 0) {
			MVDSTD_Config config;
			mvdstdGenerateDefaultConfig(&config, width, height, width, height,
				(u32*)input, (u32*)output, NULL);
			result = mvdstdConvertImage(&config);
			converted = result == MVD_STATUS_OK;
			mvdstdExit();
		}
	}
	if(converted) {
		result = GSPGPU_InvalidateDataCache(output, bytes);
		converted = R_SUCCEEDED(result);
	}
	if(converted) {
		unsigned black = 0, white = 0;
		u16 material = 0;
		for(unsigned i = 0; i < pixels; i++) {
			if(output[i] == 0) black++;
			if(output[i] == 0xffff) { white++; material = output[i]; }
		}
		converted = black == pixels / 2 && white == pixels / 2;
		if(converted) {
			const u32 r = material & 31;
			const u32 g = (material >> 5) & 63;
			const u32 b = (material >> 11) & 31;
			texel = 0xff | (((b << 3) | (b >> 2)) << 8) |
				(((g << 2) | (g >> 4)) << 16) |
				(((r << 3) | (r >> 2)) << 24);
		}
	}
	linearFree(output);
	linearFree(input);
	return converted;
}

bool
initialiseMaterialState()
{
	if(mvdMaterialReady) return true;
	mvdMaterialResult = 0;
	mvdMaterialTexel = 0;
	Thread worker = threadCreate(prepareMaterialState, nil, 32*1024, 0x31, -2, false);
	if(worker == nil) return false;
	const Result waited = threadJoin(worker, 1500ULL * 1000 * 1000);
	if(R_FAILED(waited)) {
		threadDetach(worker);
		return false;
	}
	threadFree(worker);
	__sync_synchronize();
	if(mvdMaterialResult != 1) return false;
	const u32 texel = mvdMaterialTexel;
	for(unsigned i = 0; i < 8*8; i++)
		((u32*)whitetex.data)[i] = texel;
	C3D_TexFlush(&whitetex);
	mvdMaterialReady = true;
	return true;
}

static UniformScene uniformScene;
static UniformObject uniformObject;
static V3d cameraWorldOrigin = {0.0f, 0.0f, 0.0f};
V3d getCameraWorldOrigin(void) { return cameraWorldOrigin; }
static void profileFramePresented(void);
static void profileTopCameraBegin(Camera *cam);
static void profileTopCameraEnd(Camera *cam);

/* Game data folder on the SD card, used for the perf_log/legacy_pacing switch
 * files.  VC uses /3ds/miami and falls back to /3ds/revc, the same order as
 * the startup chdir in miami/src/skel/3ds/3ds.cpp. */
static const char*
gameDataDir(void)
{
#if defined(RE3_3DS_BUILD)
	return "sdmc:/3ds/re3/";
#elif defined(REVCS_3DS_BUILD)	// also defines RESTORIES_3DS_BUILD
	return "sdmc:/3ds/revcs/";
#elif defined(RESTORIES_3DS_BUILD)
	return "sdmc:/3ds/relcs/";
#else
	static const char *dir;
	if(dir == nil){
		struct stat st;
		dir = stat("sdmc:/3ds/miami", &st) == 0 && S_ISDIR(st.st_mode) ?
			"sdmc:/3ds/miami/" : "sdmc:/3ds/revc/";
	}
	return dir;
#endif
}

static FILE*
openGameDataFile(const char *name, const char *mode)
{
	char path[64];
	snprintf(path, sizeof(path), "%s%s", gameDataDir(), name);
	return fopen(path, mode);
}

/* ---- frame grouping (see rw3ds.h) ---- */
static bool c3dFrameOpen;       // C3D_FrameBegin called, C3D_FrameEnd not yet
static bool c3dCameraActive;    // between beginUpdate and endUpdate
static int32 frameGroupDepth;     // nested groups (LCS reflections inside a frame)
static int8 legacyPacing = -1;  // -1 unchecked
static int8 nearClampOff = -1;  // -1 unchecked
static u32 lastFrameBeginVBlank;

static bool
useLegacyPacing(void)
{
	if(legacyPacing < 0){
		FILE *f = openGameDataFile("legacy_pacing.on", "rb");
		legacyPacing = f != nil;
		if(f) fclose(f);
	}
	return legacyPacing != 0;
}

float32
gpuNearPlane(float32 cameraNear, float32 cameraFar)
{
	if(nearClampOff < 0){
		FILE *f = openGameDataFile("no_nearclamp.on", "rb");
		nearClampOff = f != nil;
		if(f) fclose(f);
	}
	if(nearClampOff || cameraNear >= MIN_GPU_NEAR_PLANE ||
	   !(cameraFar > MIN_GPU_NEAR_PLANE * 20.0f))
		return cameraNear;
	return MIN_GPU_NEAR_PLANE;
}

static void
endC3DFrame(void)
{
	if(!c3dFrameOpen)
		return;
	const uint64 profileEnd = profileTimerStart();
	C3D_FrameEnd(0);
	profileRecordZone(PROFILE_ZONE_FRAME_END, profileEnd);
	c3dFrameOpen = false;
}

void
beginFrameGroup(void)
{
	if(!useLegacyPacing())
		frameGroupDepth++;
}

void
endFrameGroup(void)
{
	if(frameGroupDepth > 0 && --frameGroupDepth > 0)
		return;
	/* Leave the frame open: the following showRaster queues the display
	 * transfer inside it (asynchronous present) or closes it first. A frame
	 * still open at the next beginUpdate is closed there. */
	if(!asyncPresentEnabled())
		closeIdleFrame();
}

bool
c3dFrameIsOpen(void)
{
	return c3dFrameOpen;
}

bool
gpuWorkMayOutliveFrame(void)
{
	return !useLegacyPacing();
}

bool
asyncPresentEnabled(void)
{
	return !useLegacyPacing() && !stereoControlsActive();
}

void
closeIdleFrame(void)
{
	if(!c3dCameraActive)
		endC3DFrame();
}
static C3DMaterialState materialState;
static bool32 ps2Graphics = PS2Graphics3DS::DefaultEnabled;
static bool32 ps2FogCamera;
static C3D_Tex ps2FogTexture;
static bool32 ps2FogTextureReady;
static bool32 ps2FogTextureBound;
static C3D_TexEnv finalRenderStageCache;
static bool32 finalRenderStageValid;
static float32 ps2FogParams[4] = {0.0f, 0.0f, 0.5f, 0.0f};
static uint8 ps2FogMaximum = 217;	// 85%: skylines keep 15% contrast
static int32 ps2GraphicsGame = PS2Graphics3DS::GTAIII;
static float32 ps2OrdinaryWorldRange;
static float32 ps2ColourGain[3] = {1.0f, 1.0f, 1.0f};
static float32 ps2FogColourCompensation[3] = {1.0f, 1.0f, 1.0f};
static C3D_Tex ps2EyeTexture[2];
static bool32 ps2EyeTextureReady[2];
static bool32 ps2HistoryValid[2];
static uint64 ps2HistoryTick;
static int32 ps2HistoryPasses;
static float32 ps2HistorySlider;
static bool32 ps2HistoryExtended;
static V3d ps2HistoryPosition, ps2HistoryForward;

#ifdef FRAGMENT_LIGHTING
static C3D_Material materialState;
static C3D_LightLut lightLutPhong;
static C3D_LightEnv lightEnvState;
static C3D_Light lightState[8];
#endif

Shader *defaultShader;

static bool32 stateDirty = 1;
static bool32 sceneDirty = 1;
static bool32 worldDirty = 1;
static bool32 lightingDirty = 1;
static bool32 stereoActive;
static Rect stereoViewport[2];
static C3D_FrameBuf *stereoFrameBuffer[2];
static bool32 stereoExtendedDepth = true;
static uint64 stereoNextFrameDeadline;
static bool32 stereoSkippedLastFrame;
static bool32 stereoRenderRetryPending;
static float32 frameSkipRatio;
static uint32 frameSkipSamples;
static float32 adaptiveWorldRange = 1.0f;
static int32 stereoViewportEye = -1;
static int32 stereoProjectionEye = -1;

#define MAXNUMSTAGES 3

struct RwStateCache {
	bool32 vertexAlpha;
	uint32 alphaTestEnable;
	uint32 alphaFunc;
	uint32 alphaRef;
	bool32 textureAlpha;
	bool32 blendEnable;
	uint32 srcblend, destblend;
	uint32 zwrite;
	bool32 ztest;
	uint32 cullmode;
	uint32 stencilenable;
	uint32 stencilpass;
	uint32 stencilfail;
	uint32 stencilzfail;
	uint32 stencilfunc;
	uint32 stencilref;
	uint32 stencilmask;
	uint32 stencilwritemask;

	uint32 fogEnable;
	uint32 fogColor;
	float32 fogStart;
	float32 fogEnd;

	// emulation of PS2 GS
	bool32 gsalpha;
	uint32 gsalpharef;

	Raster *texstage[MAXNUMSTAGES];
};
static RwStateCache rwStateCache;

enum
{
	// graphics states that aren't shader uniforms
	RWC3D_ALPHATEST,
	RWC3D_ALPHAFUNC,
	RWC3D_ALPHAREF,
	RWC3D_BLEND,
	RWC3D_SRCBLEND,
	RWC3D_DESTBLEND,
	RWC3D_DEPTHTEST,
	RWC3D_DEPTHFUNC,
	RWC3D_DEPTHMASK,
	RWC3D_CULL,
	RWC3D_CULLFACE,
	RWC3D_STENCIL,
	RWC3D_STENCILFUNC,
	RWC3D_STENCILFAIL,
	RWC3D_STENCILZFAIL,
	RWC3D_STENCILPASS,
	RWC3D_STENCILREF,
	RWC3D_STENCILMASK,
	RWC3D_STENCILWRITEMASK,
	RWC3D_FOGMODE,
	RWC3D_FOGCOLOR,

	RWC3D_NUM_STATES
};

struct C3DState {
	// uint32 alphaTest;
	uint32 alphaFunc;
	uint32 alphaRef;
	uint32 blendEnable;
	uint32 srcblend;
	uint32 destblend;
	uint32 depthTest;
	uint32 depthFunc;
	uint32 depthMask;
	uint32 cullEnable;
	uint32 cullFace;
	uint32 stencilEnable;
	uint32 stencilFunc;
	uint32 stencilRef;
	uint32 stencilMask;
	uint32 stencilPass;
	uint32 stencilFail;
	uint32 stencilZFail;
	uint32 stencilWriteMask;
	uint32 fogMode;
	uint32 fogColor;
};

static C3DState curC3DState, oldC3DState;

static GPU_TESTFUNC
alphaTestMap[]={
	GPU_ALWAYS, /* ALPHAALWAYS       */
	GPU_GEQUAL, /* ALPHAGREATEREQUAL */
	GPU_LEQUAL  /* ALPHALESS         */
};

static GPU_BLENDFACTOR
blendMap[] = {
	GPU_ZERO,	// actually invalid
	GPU_ZERO,
	GPU_ONE,
	GPU_SRC_COLOR,
	GPU_ONE_MINUS_SRC_COLOR,
	GPU_SRC_ALPHA,
	GPU_ONE_MINUS_SRC_ALPHA,
	GPU_DST_ALPHA,
	GPU_ONE_MINUS_DST_ALPHA,
	GPU_DST_COLOR,
	GPU_ONE_MINUS_DST_COLOR,
	GPU_SRC_ALPHA_SATURATE,
};

static GPU_STENCILOP
stencilOpMap[] = {
	GPU_STENCIL_KEEP,	// actually invalid
	GPU_STENCIL_KEEP,
	GPU_STENCIL_ZERO,
	GPU_STENCIL_REPLACE,
	GPU_STENCIL_INCR,
	GPU_STENCIL_DECR,
	GPU_STENCIL_INVERT,
	GPU_STENCIL_INCR_WRAP,
	GPU_STENCIL_DECR_WRAP
};

static GPU_TESTFUNC
stencilFuncMap[] = {
	GPU_NEVER,	// actually invalid
	GPU_NEVER,
	GPU_LESS,
	GPU_EQUAL,
	GPU_LEQUAL,
	GPU_GREATER,
	GPU_NOTEQUAL,
	GPU_GEQUAL,
	GPU_ALWAYS
};

// static GPU_CULLMODE
// cullModeMap[] = {
// 	GPU_CULL_NONE,
// 	GPU_CULL_NONE,
// 	GPU_CULL_BACK_CCW,
// 	GPU_CULL_FRONT_CCW
// };

static GPU_TEXTURE_FILTER_PARAM
filterConvMap_NoMIP[] = {
	GPU_NEAREST,		// was 0
	GPU_NEAREST, GPU_LINEAR,
	GPU_NEAREST, GPU_LINEAR,
	GPU_NEAREST, GPU_LINEAR
};

static GPU_TEXTURE_FILTER_PARAM
filterConvMap_MIP[] = {
	GPU_NEAREST,		// was 0
	GPU_NEAREST, GPU_LINEAR,
	GPU_NEAREST, GPU_LINEAR,
	GPU_NEAREST, GPU_LINEAR
};

static GPU_TEXTURE_WRAP_PARAM
addressConvMap[] = {
	GPU_CLAMP_TO_EDGE, GPU_REPEAT, GPU_MIRRORED_REPEAT,
	GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_BORDER
};

/*
 * GL state cache
 */

void
setC3DRenderState(uint32 state, uint32 value)
{
	/* kinda wierd function as it breaks any type checking...
	   its not really slow or anything, but its tempting to remove
	   it probably made sense in the opengl version where uniforms were
	   being referenced by index.
	*/
#define SET(v) curC3DState.v = value
	switch(state){
	case RWC3D_ALPHAFUNC:        SET(alphaFunc);        break;
	case RWC3D_ALPHAREF:         SET(alphaRef);         break;
	case RWC3D_BLEND:            SET(blendEnable);      break;
	case RWC3D_SRCBLEND:         SET(srcblend);         break;
	case RWC3D_DESTBLEND:        SET(destblend);        break;
	case RWC3D_DEPTHTEST:        SET(depthTest);        break;
	case RWC3D_DEPTHFUNC:        SET(depthFunc);        break;
	case RWC3D_DEPTHMASK:        SET(depthMask);        break;
	case RWC3D_CULL:             SET(cullEnable);       break;
	case RWC3D_CULLFACE:         SET(cullFace);         break;
	case RWC3D_FOGMODE:          SET(fogMode);          break;
	case RWC3D_FOGCOLOR:         SET(fogColor);         break;
	case RWC3D_STENCIL:          SET(stencilEnable);    break;
	case RWC3D_STENCILFUNC:      SET(stencilFunc);      break;
	case RWC3D_STENCILFAIL:      SET(stencilFail);      break;
	case RWC3D_STENCILZFAIL:     SET(stencilZFail);     break;
	case RWC3D_STENCILPASS:      SET(stencilPass);      break;
	case RWC3D_STENCILREF:       SET(stencilRef);       break;
	case RWC3D_STENCILMASK:      SET(stencilMask);      break;
	case RWC3D_STENCILWRITEMASK: SET(stencilWriteMask); break;
	}
#undef SET
}

void
flushC3DRenderState(void)
{
#define REQ(x) (oldC3DState.x != curC3DState.x)
#define ACK(n, x) uint32 n = oldC3DState.x = curC3DState.x

	if(REQ(cullEnable) || REQ(cullFace)){
		ACK(en, cullEnable);
		ACK(cf, cullFace);
		C3D_CullFace(en ? cf : GPU_CULL_NONE);
	}

	if(REQ(alphaFunc) || REQ(alphaRef)){
		ACK(fn,  alphaFunc);
		ACK(ref, alphaRef);
		C3D_AlphaTest(1, fn, ref);
	}

	if(REQ(depthTest) || REQ(depthFunc) || REQ(depthMask)){
		ACK(en, depthTest);
		ACK(fn, depthFunc);
		ACK(mask, depthMask);
		C3D_DepthTest(en, fn, mask);
	}

	if(REQ(blendEnable) || REQ(srcblend) || REQ(destblend)){
		ACK(en, blendEnable);
		ACK(src, srcblend);
		ACK(dst, destblend);
		if(!en){
			C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
				       GPU_ONE, GPU_ZERO, /* these should be the defaults */
				       GPU_ONE, GPU_ZERO); /* right? */
			// C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
			//	       GPU_SRC_ALPHA, GPU_ZERO,
			//	       GPU_SRC_ALPHA, GPU_ZERO);
		}else{
			C3D_AlphaBlend(GPU_BLEND_ADD, GPU_BLEND_ADD,
				       src, dst,
				       src, dst);
		}
	}

	if(REQ(fogMode)){
		ACK(mode, fogMode);
		C3D_FogGasMode(mode, GPU_PLAIN_DENSITY, false);
	}
	if(REQ(fogColor)){
		ACK(col, fogColor);
		C3D_FogColor((col >> 16 & 0xFF) | (col & 0xFF00) | ((col & 0xFF) << 16));
	}


	// if(REQ(stencilEnable) || REQ(stencilFunc) || REQ(stencilRef) ||
	//    REQ(stencilMask) || REQ(stencilWriteMask)){
	//	ACK(en, stencilEnable);
	//	ACK(fn, stencilFunc);
	//	ACK(ref, stencilRef);
	//	ACK(rmask, stencilMask);
	//	ACK(wmask, stencilWriteMask);
	//	C3D_StencilTest(en, fn, ref, rmask, wmask);
	// }

	// if(REQ(stencilPass) || REQ(stencilFail) || REQ(stencilZFail)){
	//	ACK(pass, stencilPass);
	//	ACK(sfail, stencilFail);
	//	ACK(zfail, stencilZFail);
	//	C3D_StencilOp(sfail, zfail, pass);
	// }

#undef REQ
#undef ACK
}

void
setAlphaBlend(bool32 enable)
{
	if(rwStateCache.blendEnable != enable){
		rwStateCache.blendEnable = enable;
		setC3DRenderState(RWC3D_BLEND, enable);
	}
}

bool32
getAlphaBlend(void)
{
	return rwStateCache.blendEnable;
}

static void
setDepthTest(bool32 enable)
{
	if(rwStateCache.ztest != enable){
		rwStateCache.ztest = enable;
		if(rwStateCache.zwrite && !enable){
			// If we still want to write, enable but set mode to always
			setC3DRenderState(RWC3D_DEPTHTEST, true);
			setC3DRenderState(RWC3D_DEPTHFUNC, GPU_ALWAYS);
		}else{
			setC3DRenderState(RWC3D_DEPTHTEST, rwStateCache.ztest);
			setC3DRenderState(RWC3D_DEPTHFUNC, GPU_GEQUAL);
		}
	}
}

static void
setDepthWrite(bool32 enable)
{
	enable = enable ? true : false;
	if(rwStateCache.zwrite != enable){
		rwStateCache.zwrite = enable;
		if(enable && !rwStateCache.ztest){
			// Have to switch on ztest so writing can work
			setC3DRenderState(RWC3D_DEPTHTEST, true);
			setC3DRenderState(RWC3D_DEPTHFUNC, GPU_ALWAYS);
		}
		setC3DRenderState(RWC3D_DEPTHMASK,
				  rwStateCache.zwrite ?
				  GPU_WRITE_ALL :
				  GPU_WRITE_COLOR);
	}
}

static void
setAlphaTest(bool32 enable)
{
	uint32 shaderfunc;
	if(rwStateCache.alphaTestEnable != enable){
		rwStateCache.alphaTestEnable = enable;
		shaderfunc = rwStateCache.alphaTestEnable ? rwStateCache.alphaFunc : ALPHAALWAYS;
		/* alphaFunc is the requested comparison function, not the function
		 * currently programmed into the shader.  Comparing shaderfunc back to
		 * alphaFunc here skipped the hardware update whenever alpha testing was
		 * enabled, leaving ALPHAALWAYS active.  Cut-out foliage could therefore
		 * write depth through fully transparent texels and hide the background
		 * from particular camera angles.  Always submit the effective function
		 * when the enable state changes, without corrupting the requested one. */
		setC3DRenderState(RWC3D_ALPHAFUNC, alphaTestMap[shaderfunc]);
	}
}

static void
setAlphaTestFunction(uint32 function)
{
	uint32 shaderfunc;
	if(rwStateCache.alphaFunc != function){
		rwStateCache.alphaFunc = function;
		shaderfunc = rwStateCache.alphaTestEnable ? rwStateCache.alphaFunc : ALPHAALWAYS;
		setC3DRenderState(RWC3D_ALPHAFUNC, alphaTestMap[shaderfunc]);
	}
}

static void
setVertexAlpha(bool32 enable)
{
	if(rwStateCache.vertexAlpha != enable){
		if(!rwStateCache.textureAlpha){
			setAlphaBlend(enable);
			setAlphaTest(enable);
		}
		rwStateCache.vertexAlpha = enable;
	}
}

static void
setTextureAlpha(int alpha)
{
	if(alpha != rwStateCache.textureAlpha){
		rwStateCache.textureAlpha = alpha;
		if(!rwStateCache.vertexAlpha){
			setAlphaBlend(alpha);
			setAlphaTest(alpha);
		}
	}
}

static void
updateRasterParams(C3DRaster *natras)
{
	/* Camera/loading transitions can destroy the raster which was last bound
	 * to a texture stage. Never pass its cleared native texture to Citro3D. */
	if(natras == nil || natras->tex == nil)
		return;
	C3D_Tex *tex = natras->tex;
	int filter = filterConvMap_NoMIP[natras->filterMode];
	int wrapS = addressConvMap[natras->addressU];
	int wrapT = addressConvMap[natras->addressV];
	C3D_TexSetFilter(tex, filter, filter);
	C3D_TexSetWrap(tex, wrapS, wrapT);
}

void
forgetRasterState(Raster *raster)
{
	if(raster == nil)
		return;
	for(int stage = 0; stage < MAXNUMSTAGES; stage++){
		if(rwStateCache.texstage[stage] == raster){
			/* Keep the software cache and the actual texture unit in sync.  Merely
			 * forgetting the pointer made a later TEXTURERASTER=nil look like a
			 * cache hit while the destroyed loading splash was still bound.  Solid
			 * menu rectangles then sampled that stale image instead of white. */
			rwStateCache.texstage[stage] = nil;
			C3D_TexBind(stage, &whitetex);
			if(stage == 0)
				setTextureAlpha(0);
		}
	}
}

void
forgetNativeRasterState(C3DRaster *natras)
{
	for(int stage = 0; stage < MAXNUMSTAGES; stage++){
		Raster *raster = rwStateCache.texstage[stage];
		if(raster && GETC3DRASTEREXT(raster) == natras)
			forgetRasterState(raster);
	}
}

static void
setRasterParams(int stage, int32 filter, int32 wrapS, int32 wrapT)
{
	Raster *raster = rwStateCache.texstage[stage];

	if (!raster)
		return;

	C3DRaster *natras = NATRAS(raster);
	if (filter != -1) natras->filterMode = filter;
	if (wrapS != -1) natras->addressU = wrapS;
	if (wrapT != -1) natras->addressV = wrapT;

	updateRasterParams(natras);
}

static void
setRasterStage(int stage, Raster *raster)
{
	bool alpha = 0;
	if(raster){
		C3DRaster *natras = NATRAS(raster);
		TexTouch(natras);
		/* Alpha is render state, not merely texture-bind state.  A cache hit still
		 * has to restore it: otherwise the second and later polygons using the
		 * same cut-out texture are rendered as opaque rectangles. */
		alpha = natras->hasAlpha;
	}
	if(raster != rwStateCache.texstage[stage]){
		rwStateCache.texstage[stage] = raster;
		if(!raster){
			C3D_TexBind(stage, &whitetex);
		}else{
			C3D_Tex *tex = NATRAS(raster)->tex;
			C3D_TexBind(stage, tex ? tex : &whitetex);
		}
	}

	if(stage == 0){
		setTextureAlpha(alpha);
	}
}

static void
setTexture(int32 stage, Texture *tex)
{
	if (!tex){
		setRasterStage(stage, NULL);
	}else{
		setRasterStage(stage, tex->raster);
		setRasterParams(stage,
				tex->getFilter(),
				tex->getAddressU(),
				tex->getAddressV());
	}
}

static void
setRenderState(int32 state, void *pvalue)
{
	uint32 value = (uint32)(uintptr)pvalue;
	switch(state){
	case TEXTURERASTER:
		setRasterStage(0, (Raster*)pvalue);
		break;
	case TEXTUREADDRESS:
		setRasterParams(0, -1, value, value);
		break;
	case TEXTUREADDRESSU:
		setRasterParams(0, -1, value, -1);
		break;
	case TEXTUREADDRESSV:
		setRasterParams(0, -1, -1, value);
		break;
	case TEXTUREFILTER:
		setRasterParams(0, value, -1, -1);
		break;
	case VERTEXALPHA:
		setVertexAlpha(value);
		break;
	case SRCBLEND:
		if(rwStateCache.srcblend != value){
			rwStateCache.srcblend = value;
			setC3DRenderState(RWC3D_SRCBLEND, blendMap[rwStateCache.srcblend]);
		}
		break;
	case DESTBLEND:
		if(rwStateCache.destblend != value){
			rwStateCache.destblend = value;
			setC3DRenderState(RWC3D_DESTBLEND, blendMap[rwStateCache.destblend]);
		}
		break;
	case ZTESTENABLE:
		setDepthTest(value);
		break;
	case ZWRITEENABLE:
		setDepthWrite(value);
		break;
	case FOGENABLE:
		if(rwStateCache.fogEnable != value){
			rwStateCache.fogEnable = value;
			setC3DRenderState(RWC3D_FOGMODE, value ? GPU_FOG : GPU_NO_FOG);
		}
		break;
	case FOGCOLOR:
		if(rwStateCache.fogColor != value){
			rwStateCache.fogColor = value;
			setC3DRenderState(RWC3D_FOGCOLOR, value);
		}
		break;
	case CULLMODE:
		if(rwStateCache.cullmode != value){
			rwStateCache.cullmode = value;
			if(rwStateCache.cullmode == CULLNONE)
				setC3DRenderState(RWC3D_CULL, false);
			else{
				setC3DRenderState(RWC3D_CULL, true);
				setC3DRenderState(RWC3D_CULLFACE,
						  rwStateCache.cullmode == CULLBACK ?
						  GPU_CULL_BACK_CCW :
						  GPU_CULL_FRONT_CCW);
			}
		}
		break;

	case STENCILENABLE:
		if(rwStateCache.stencilenable != value){
			rwStateCache.stencilenable = value;
			setC3DRenderState(RWC3D_STENCIL, value);
		}
		break;
	case STENCILFAIL:
		if(rwStateCache.stencilfail != value){
			rwStateCache.stencilfail = value;
			setC3DRenderState(RWC3D_STENCILFAIL, stencilOpMap[value]);
		}
		break;
	case STENCILZFAIL:
		if(rwStateCache.stencilzfail != value){
			rwStateCache.stencilzfail = value;
			setC3DRenderState(RWC3D_STENCILZFAIL, stencilOpMap[value]);
		}
		break;
	case STENCILPASS:
		if(rwStateCache.stencilpass != value){
			rwStateCache.stencilpass = value;
			setC3DRenderState(RWC3D_STENCILPASS, stencilOpMap[value]);
		}
		break;
	case STENCILFUNCTION:
		if(rwStateCache.stencilfunc != value){
			rwStateCache.stencilfunc = value;
			setC3DRenderState(RWC3D_STENCILFUNC, stencilFuncMap[value]);
		}
		break;
	case STENCILFUNCTIONREF:
		if(rwStateCache.stencilref != value){
			rwStateCache.stencilref = value;
			setC3DRenderState(RWC3D_STENCILREF, value);
		}
		break;
	case STENCILFUNCTIONMASK:
		if(rwStateCache.stencilmask != value){
			rwStateCache.stencilmask = value;
			setC3DRenderState(RWC3D_STENCILMASK, value);
		}
		break;
	case STENCILFUNCTIONWRITEMASK:
		if(rwStateCache.stencilwritemask != value){
			rwStateCache.stencilwritemask = value;
			setC3DRenderState(RWC3D_STENCILWRITEMASK, value);
		}
		break;

	case ALPHATESTFUNC:
		setAlphaTestFunction(value);
		break;
	case ALPHATESTREF:
		rwStateCache.alphaRef = value;
		setC3DRenderState(RWC3D_ALPHAREF, value);
		break;

	case GSALPHATEST:
		rwStateCache.gsalpha = value;
		break;
	case GSALPHATESTREF:
		rwStateCache.gsalpharef = value;
	}
}

static void*
getRenderState(int32 state)
{
	uint32 val;
	RGBA rgba;
	switch(state){
	case TEXTURERASTER:
		return rwStateCache.texstage[0];
	case TEXTUREADDRESS:
		if(NATRAS(rwStateCache.texstage[0])->addressU ==
		   NATRAS(rwStateCache.texstage[0])->addressV)
			val = NATRAS(rwStateCache.texstage[0])->addressU;
		else
			val = 0;	// invalid
		break;
	case TEXTUREADDRESSU:
		val = NATRAS(rwStateCache.texstage[0])->addressU;
		break;
	case TEXTUREADDRESSV:
		val = NATRAS(rwStateCache.texstage[0])->addressV;
		break;
	case TEXTUREFILTER:
		val = NATRAS(rwStateCache.texstage[0])->filterMode;
		break;
	case VERTEXALPHA:
		val = rwStateCache.vertexAlpha;
		break;
	case SRCBLEND:
		val = rwStateCache.srcblend;
		break;
	case DESTBLEND:
		val = rwStateCache.destblend;
		break;
	case ZTESTENABLE:
		val = rwStateCache.ztest;
		break;
	case ZWRITEENABLE:
		val = rwStateCache.zwrite;
		break;
	case FOGENABLE:
		val = rwStateCache.fogEnable;
		break;
	case FOGCOLOR:
		val = rwStateCache.fogColor;
		break;
	case CULLMODE:
		val = rwStateCache.cullmode;
		break;
	case STENCILENABLE:
		val = rwStateCache.stencilenable;
		break;
	case STENCILFAIL:
		val = rwStateCache.stencilfail;
		break;
	case STENCILZFAIL:
		val = rwStateCache.stencilzfail;
		break;
	case STENCILPASS:
		val = rwStateCache.stencilpass;
		break;
	case STENCILFUNCTION:
		val = rwStateCache.stencilfunc;
		break;
	case STENCILFUNCTIONREF:
		val = rwStateCache.stencilref;
		break;
	case STENCILFUNCTIONMASK:
		val = rwStateCache.stencilmask;
		break;
	case STENCILFUNCTIONWRITEMASK:
		val = rwStateCache.stencilwritemask;
		break;
	case ALPHATESTFUNC:
		val = rwStateCache.alphaFunc;
		break;
	case ALPHATESTREF:
		val = rwStateCache.alphaRef;
		break;
	case GSALPHATEST:
		val = rwStateCache.gsalpha;
		break;
	case GSALPHATESTREF:
		val = rwStateCache.gsalpharef;
		break;
	default:
		val = 0;
	}
	return (void*)(uintptr)val;
}

static void
resetRenderState(void)
{
	memset(&oldC3DState, 0xFE, sizeof(oldC3DState));
	worldDirty = 1;
	lightingDirty = 1;

	rwStateCache.alphaTestEnable = 0;
	setC3DRenderState(RWC3D_ALPHATEST, 0);
	rwStateCache.alphaFunc = ALPHAGREATEREQUAL;
	setC3DRenderState(RWC3D_ALPHAFUNC, GPU_GEQUAL);
	rwStateCache.alphaRef = 10;
	setC3DRenderState(RWC3D_ALPHAREF, 10);

	rwStateCache.gsalpha = 0;
	rwStateCache.gsalpharef = 128;
	stateDirty = 1;

	rwStateCache.vertexAlpha = 0;
	rwStateCache.textureAlpha = 0;

	rwStateCache.blendEnable = 0;
	rwStateCache.srcblend = BLENDSRCALPHA;
	rwStateCache.destblend = BLENDINVSRCALPHA;
	setC3DRenderState(RWC3D_BLEND, false);
	setC3DRenderState(RWC3D_SRCBLEND, GPU_SRC_ALPHA);
	setC3DRenderState(RWC3D_DESTBLEND, GPU_ONE_MINUS_SRC_ALPHA);

	rwStateCache.zwrite = true;
	setC3DRenderState(RWC3D_DEPTHMASK, GPU_WRITE_ALL);

	rwStateCache.ztest = false;
	setC3DRenderState(RWC3D_DEPTHTEST, false);
	setC3DRenderState(RWC3D_DEPTHFUNC, GPU_GEQUAL);

	rwStateCache.cullmode = CULLNONE;
	setC3DRenderState(RWC3D_CULL, false);
	setC3DRenderState(RWC3D_CULLFACE, GPU_CULL_BACK_CCW);

	rwStateCache.stencilenable = 0;
	setC3DRenderState(RWC3D_STENCIL, false);
	rwStateCache.stencilfail = STENCILKEEP;
	setC3DRenderState(RWC3D_STENCILFAIL, GPU_NEVER);
	rwStateCache.stencilzfail = STENCILKEEP;
	setC3DRenderState(RWC3D_STENCILZFAIL, GPU_NEVER);
	rwStateCache.stencilpass = STENCILKEEP;
	setC3DRenderState(RWC3D_STENCILPASS, GPU_NEVER);
	rwStateCache.stencilfunc = STENCILALWAYS;
	setC3DRenderState(RWC3D_STENCILFUNC, GPU_ALWAYS);
	rwStateCache.stencilref = 0;
	setC3DRenderState(RWC3D_STENCILREF, 0);
	rwStateCache.stencilmask = 0xFFFFFFFF;
	setC3DRenderState(RWC3D_STENCILMASK, GPU_WRITE_ALL);
	rwStateCache.stencilwritemask = 0xFFFFFFFF;
	setC3DRenderState(RWC3D_STENCILWRITEMASK, GPU_WRITE_ALL);

	memset(uniformObject.lightParams, 0, sizeof(uniformObject.lightParams));
	uniformObject.nLights = 0;

	for(int i = 0; i < 3; i++){
		setRasterStage(i, NULL);
	}
}

RGBAf
getCurrentAmbientLight(void)
{
	return uniformObject.ambLight;
}

#ifdef VERTEX_LIGHTING
int32
setLights(WorldLights *lightData)
{
	int i, n;
	Light *l;
	int32 bits;
	bool32 changed = memcmp(&uniformObject.ambLight, &lightData->ambient,
	                        sizeof(uniformObject.ambLight)) != 0;

	uniformObject.ambLight = lightData->ambient;

	bits = 0;

	if(lightData->numAmbients)
		bits |= VSLIGHT_AMBIENT;

	n = 0;
	for(i = 0; i < lightData->numDirectionals && i < 8; i++){
		l = lightData->directionals[i];
		const V3d &direction = l->getFrame()->getLTM()->at;
		if(uniformObject.lightParams[n].type != 1.0f ||
		   memcmp(&uniformObject.lightColor[n], &l->color, sizeof(RGBAf)) != 0 ||
		   memcmp(&uniformObject.lightDirection[n], &direction, sizeof(V3d)) != 0)
			changed = true;
		uniformObject.lightParams[n].type = 1.0f;
		uniformObject.lightColor[n] = l->color;
		memcpy(&uniformObject.lightDirection[n], &direction, sizeof(V3d));
		uniformObject.lightDirection[n].w = 0.0f;
		bits |= VSLIGHT_DIRECT; /* bug fix? */
		n++;
		if(n >= MAX_LIGHTS)
			goto out;
	}

	// for(i = 0; i < lightData->numLocals; i++){
	// 	Light *l = lightData->locals[i];

	// 	switch(l->getType()){
	// 	case Light::POINT:
	// 		uniformObject.lightParams[n].type = 2.0f;
	// 		uniformObject.lightParams[n].radius = l->radius;
	// 		uniformObject.lightColor[n] = l->color;
	// 		memcpy(&uniformObject.lightPosition[n], &l->getFrame()->getLTM()->pos, sizeof(V3d));
	// 		bits |= VSLIGHT_POINT;
	// 		n++;
	// 		if(n >= MAX_LIGHTS)
	// 			goto out;
	// 		break;
	// 	case Light::SPOT:
	// 	case Light::SOFTSPOT:
	// 		uniformObject.lightParams[n].type = 3.0f;
	// 		uniformObject.lightParams[n].minusCosAngle = l->minusCosAngle;
	// 		uniformObject.lightParams[n].radius = l->radius;
	// 		uniformObject.lightColor[n] = l->color;
	// 		memcpy(&uniformObject.lightPosition[n], &l->getFrame()->getLTM()->pos, sizeof(V3d));
	// 		memcpy(&uniformObject.lightDirection[n], &l->getFrame()->getLTM()->at, sizeof(V3d));
	// 		// lower bound of falloff
	// 		if(l->getType() == Light::SOFTSPOT)
	// 			uniformObject.lightParams[n].hardSpot = 0.0f;
	// 		else
	// 			uniformObject.lightParams[n].hardSpot = 1.0f;
	// 		bits |= VSLIGHT_SPOT;
	// 		n++;
	// 		if(n >= MAX_LIGHTS)
	// 			goto out;
	// 		break;
	// 	}
	// }

	if(uniformObject.nLights != n || uniformObject.lightParams[n].type != 0.0f)
		changed = true;
	uniformObject.lightParams[n].type = 0.0f;
out:
	uniformObject.nLights = n;
	if(changed)
		lightingDirty = 1;
	return bits;
}
#endif

#ifdef FRAGMENT_LIGHTING
int32
setLights(WorldLights *lightData)
{
	int32 i, n, bits;
	C3D_Light *lights = lightState;
	C3D_LightEnv *env = &lightEnvState;

	C3D_LightEnvAmbient(env,
			    lightData->ambient.r,
			    lightData->ambient.g,
			    lightData->ambient.b);

	bits = 0;

	if(lightData->numAmbients)
		bits |= VSLIGHT_AMBIENT;

	n = 0;
	for(i = 0; i < lightData->numDirectionals && i < 8; i++){
		Light *ld = lightData->directionals[i];
		V3d dir = l->getFrame()->getLTM()->at;
		C3D_Fvec natdir = { dir.x, dir.y, dir.z , 0}; /* 0 indicates directional */

		C3D_LightInit(&lights[n], &lightEnvState);
		C3D_LightEnable(&lights[n], 1);
		C3D_LightColor(&lights[n], ld->color.r, ld->color.g, ld->color.b);
		C3D_LightPosition(&lights[n], &natdir);

		bits |= VSLIGHT_POINT;
		n++;
		if(n >= MAX_LIGHTS)
			goto out;
	}

	// for(i = 0; i < lightData->numLocals; i++){
	// 	Light *ld = lightData->locals[i];
	// 	V3d pos = l->getFrame()->getLTM()->pos;
	// 	C3D_Fvec natpos = { pos.x, pos.y, pos.z , 1}; /* 1 indicates positional */

	// 	C3D_LightInit(&lights[n], &lightEnvState);
	// 	C3D_LightEnable(&lights[n], 1);
	// 	C3D_LightPosition(&lights[n], &natpos);
	// 	C3D_LightColor(&lights[n], ld->color.r, ld->color.g, ld->color.b);

	// 	switch(l->getType()){
	// 	case Light::POINT:
	// 		uniformObject.lightParams[n].radius = l->radius;

	// 		bits |= VSLIGHT_POINT;
	// 		n++;
	// 		if(n >= MAX_LIGHTS)
	// 			goto out;
	// 		break;
	// 	case Light::SPOT:
	// 	case Light::SOFTSPOT:
	// 		V3d dir = l->getFrame()->getLTM()->at;

	// 		uniformObject.lightParams[n].minusCosAngle = l->minusCosAngle;
	// 		uniformObject.lightParams[n].radius = l->radius;

	// 		C3D_LightSpotDir(&lights[n], dir.x, dir.y, dir.z);
	// 		// lower bound of falloff
	// 		if(l->getType() == Light::SOFTSPOT)
	// 			uniformObject.lightParams[n].hardSpot = 0.0f;
	// 		else
	// 			uniformObject.lightParams[n].hardSpot = 1.0f;
	// 		bits |= VSLIGHT_SPOT;
	// 		n++;
	// 		if(n >= MAX_LIGHTS)
	// 			goto out;
	// 		break;
	// 	}
	// }

	for(; n < MAX_LIGHTS, n++){
		C3D_LightEnable(&lights[n], 0);
	}

out:
	lightingDirty = 1;
	return bits;
}
#endif

static void
setProjectionMatrix(int32 eye, C3D_Mtx proj)
{
	uniformScene.proj[eye] = proj;
	sceneDirty = 1;
}

void
setViewMatrix(C3D_Mtx view)
{
	uniformScene.view = view;
	sceneDirty = 1;
}

void
setWorldMatrix(Matrix *mat, float positionScale)
{
	RawMatrix raw;
	C3D_Mtx world;
	convMatrix(&raw, mat);

	world.r[0].x = raw.right.x;
	world.r[1].x = raw.right.y;
	world.r[2].x = raw.right.z;
	world.r[3].x = raw.rightw;

	world.r[0].y = raw.up.x;
	world.r[1].y = raw.up.y;
	world.r[2].y = raw.up.z;
	world.r[3].y = raw.upw;

	world.r[0].z = raw.at.x;
	world.r[1].z = raw.at.y;
	world.r[2].z = raw.at.z;
	world.r[3].z = raw.atw;

	// Subtract in CPU float32 before PICA's float24 world transform. Absolute
	// city coordinates otherwise lose moving model vertices and the small
	// separation of rotating decals before the view matrix subtracts the camera.
	world.r[0].w = raw.pos.x - cameraWorldOrigin.x * raw.posw;
	world.r[1].w = raw.pos.y - cameraWorldOrigin.y * raw.posw;
	world.r[2].w = raw.pos.z - cameraWorldOrigin.z * raw.posw;
	world.r[3].w = raw.posw;
	// Decode rigid packed positions through the existing world transform.
	// Camera-relative translation and homogeneous w stay untouched; scale preserves
	// the direction of normals, which the default shader normalizes.
	if(positionScale != 1.0f)
		for(int i = 0; i < 4; ++i){
			world.r[i].x *= positionScale;
			world.r[i].y *= positionScale;
			world.r[i].z *= positionScale;
		}

	if(memcmp(&uniformObject.world, &world, sizeof(world)) != 0){
		uniformObject.world = world;
		worldDirty = 1;
	}
}

static EntityRenderStyle entityRenderStyle = {1.f, 1.f, false, false, false, 0.f};
EntityRenderStyle getEntityRenderStyle(void) { return entityRenderStyle; }
void setEntityRenderStyle(EntityRenderStyle style) { entityRenderStyle = style; }

void
setMaterialColor(const RGBA &inputColor)
{
	RGBA color = inputColor;
	// Entity opacity is applied once in the final TEV stage for every mesh.
	if(!equal(materialState.matColor, color)){
		rw::RGBAf col;
		convColor(&col, &color);
		c3dUniform4fv(U(u_matColor), 1, (float*)&col);
		materialState.matColor = color;

#ifdef FRAGMENT_LIGHTING
		materialState.ambient[0] = col.red;
		materialState.ambient[1] = col.green;
		materialState.ambient[2] = col.blue;
#endif
	}
}

void
setMaterial(const RGBA &color, const SurfaceProperties &surfaceprops, float extraSurfProp)
{
	setMaterialColor(color);

	if(materialState.surfProps.ambient  != surfaceprops.ambient ||
	   materialState.surfProps.specular != surfaceprops.specular ||
	   materialState.surfProps.diffuse  != surfaceprops.diffuse ||
	   materialState.extraSurfProp      != extraSurfProp){
		float surfProps[4];
		surfProps[0] = surfaceprops.ambient;
		surfProps[1] = surfaceprops.specular;
		surfProps[2] = surfaceprops.diffuse;
		surfProps[3] = extraSurfProp;
		c3dUniform4fv(U(u_surfProps), 1, surfProps);
		materialState.surfProps = surfaceprops;
		materialState.extraSurfProp = extraSurfProp;
	}
}

void
invalidateFinalRenderStageCache(void)
{
	finalRenderStageValid = false;
}

// Stage 5 owns both distance-fog RGB and mesh opacity. Separate writers used
// to erase each other's state while the fog cache still reported it as valid.
static void
applyFinalRenderStage(bool fog, uint32 color, float32 entityOpacity)
{
	C3D_TexEnv env;
	C3D_TexEnvInit(&env);
	const uint32 alpha = uint32(fminf(1.0f, fmaxf(0.0f, entityOpacity)) * 255.0f);
	if(fog){
		C3D_TexEnvSrc(&env, C3D_RGB, GPU_CONSTANT, GPU_PREVIOUS, GPU_TEXTURE2);
		C3D_TexEnvOpRgb(&env, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_COLOR, GPU_TEVOP_RGB_SRC_ALPHA);
		C3D_TexEnvFunc(&env, C3D_RGB, GPU_INTERPOLATE);
	}
	if(alpha < 255){
		C3D_TexEnvSrc(&env, C3D_Alpha, GPU_PREVIOUS, GPU_CONSTANT);
		C3D_TexEnvFunc(&env, C3D_Alpha, GPU_MODULATE);
	}
	// Fog uses the constant's RGB; opacity uses its alpha. Authored texture,
	// material and vertex alpha remain in GPU_PREVIOUS in both cases.
	C3D_TexEnvColor(&env, (fog ? ((color >> 16 & 0xFF) | (color & 0xFF00) |
		((color & 0xFF) << 16)) : 0x00FFFFFF) | (alpha << 24));
	if(!finalRenderStageValid || memcmp(&finalRenderStageCache, &env, sizeof(env)) != 0){
		C3D_SetTexEnv(5, &env);
		finalRenderStageCache = env;
		finalRenderStageValid = true;
	}
}

void
flushCache(float32 entityOpacity)
{
	// Nonlinear PICA depth LUTs compress distant world space into the last bin.
	// Distance-fog variants export their own normalised camera-space coordinate.
	const bool fog = ps2Graphics && ps2FogCamera && ps2FogTextureReady &&
		rwStateCache.fogEnable && currentShader && currentShader->hasFogProgram;
	if(currentShader) currentShader->selectFog(fog);
	if(ps2FogTextureBound != fog){
		C3D_TexBind(2, fog ? &ps2FogTexture : nil);
		ps2FogTextureBound = fog;
	}
	uint32 color = rwStateCache.fogColor;
	if(fog){
		// The same for every draw of a frame: worked out when an input changes.
		static uint32 fogIn = ~0u, fogOut;
		static float32 fogComp[3], fogGain[3];
		if(color != fogIn || memcmp(fogComp, ps2FogColourCompensation, sizeof(fogComp)) ||
		   memcmp(fogGain, ps2ColourGain, sizeof(fogGain))){
			fogIn = color;
			memcpy(fogComp, ps2FogColourCompensation, sizeof(fogComp));
			memcpy(fogGain, ps2ColourGain, sizeof(fogGain));
			const float32 r = ((color >> 16) & 0xFF) * ps2FogColourCompensation[0];
			const float32 g = ((color >> 8) & 0xFF) * ps2FogColourCompensation[1];
			const float32 b = (color & 0xFF) * ps2FogColourCompensation[2];
			const float32 scale = PS2Graphics3DS::FogColourScale(r, g, b, ps2ColourGain);
			fogOut = (uint32(r * scale) << 16) | (uint32(g * scale) << 8) | uint32(b * scale);
		}
		color = fogOut;
	}
	applyFinalRenderStage(fog, color, entityOpacity);
	setC3DRenderState(RWC3D_FOGMODE, GPU_NO_FOG);
	flushC3DRenderState();

	if(sceneDirty || worldDirty){
		// Compose in float32 before uploading to PICA. A separate world/view
		// transform would round rotating panels and decals twice in float24.
		// Keep u_world for world-space normals; u_view holds model-view positions.
		C3D_Mtx modelView;
		Mtx_Multiply(&modelView, &uniformScene.view, &uniformObject.world);
		c3dUniformMatrix4fv(U(u_view), 1, 0, &modelView);
	}

	if(sceneDirty){
		c3dUniformMatrix4fv(U(u_proj), 2, 0, &uniformScene.proj[0]);
		sceneDirty = 0;
	}

	if(worldDirty){
		c3dUniformMatrix4fv(U(u_world), 1, 0, &uniformObject.world);
		worldDirty = 0;
	}

	if(lightingDirty && (currentShader == nil || currentShader->usesLighting)){
		c3dUniform4fv(U(u_ambLight), 1, (float*)&uniformObject.ambLight);

		int nLights = uniformObject.nLights;
		int nParams = MINT(MAX_LIGHTS, nLights + 1);
		c3dUniform4fv(U(u_lightParams), nParams,
		              (float*)uniformObject.lightParams);
		/* Local point/spot lighting is disabled in the vertex shader, so position
		 * vectors were pure command-buffer traffic. */
		c3dUniform4fv(U(u_lightDirection), nLights,
		              (float*)uniformObject.lightDirection);
		c3dUniform4fv(U(u_lightColor), nLights,
		              (float*)uniformObject.lightColor);
		lightingDirty = 0;
	}

	stateDirty = 0;
}

static C3D_FrameBuf*
prepareFrameBuffer(Camera *cam)
{
	C3D_FrameBuf *fbo;
	Raster *fbuf = cam->frameBuffer->parent;
	Raster *zbuf = cam->zBuffer->parent;
	assert(fbuf);

	C3DRaster *natfb = PLUGINOFFSET(C3DRaster, fbuf, nativeRasterOffset);
	C3DRaster *natzb = PLUGINOFFSET(C3DRaster, zbuf, nativeRasterOffset);
	assert(fbuf->type == Raster::CAMERA || fbuf->type == Raster::CAMERATEXTURE);

	fbo = natfb->fbo;
	assert(fbo);

	if(zbuf){
		C3D_FrameBufDepth(fbo, natzb->zbuf, GPU_RB_DEPTH24);
		if(natfb->fboMate != zbuf){
			natfb->fboMate = zbuf;
			natzb->fboMate = fbuf;
		}
	}else{
		C3D_FrameBufDepth(fbo, NULL, GPU_RB_DEPTH24);
		if(natfb->stereoFbo)
			C3D_FrameBufDepth(natfb->stereoFbo, NULL,
			                  GPU_RB_DEPTH24);
		natfb->fboMate = nil;
	}

	return fbo;
}

int
cameraTilt(Camera *cam)
{
	Raster *fbuf = cam->frameBuffer->parent;
	C3DRaster *natfb = NATRAS(fbuf);
	return natfb->tilt;
}

static bool
isTopCamera(Camera *cam)
{
	Raster *fb = cam->frameBuffer->parent;
	C3DRaster *natfb = NATRAS(fb);
	return natfb->tilt && fb->width == 400 && fb->height == 240;
}

bool32
stereoControlsActive(void)
{
	return osGet3DSliderState() > 0.001f;
}

bool32
stereoExtendedDepthEnabled(void)
{
	return stereoExtendedDepth;
}

void
setStereoExtendedDepth(bool32 extendedDepth)
{
	stereoExtendedDepth = extendedDepth;
}

// Prelight weight on the ambient-only shader path (u_prelitScale). The
// default, 1/255, is the original "prelight + ambient". A game can opt in to
// Leeds world lighting, where lit world buildings use prelight * scale +
// ambient: the PS2/PSP building pipe multiplies the vertex colour by the
// timecycle ambient and adds the emissive colour (reVCS).
static const float32 defaultPrelitScale[4] = {1.0f/255.0f, 1.0f/255.0f, 1.0f/255.0f, 1.0f/255.0f};
static float32 leedsPrelitScale[4] = {1.0f/255.0f, 1.0f/255.0f, 1.0f/255.0f, 1.0f/255.0f};
// Overbright: half the light, doubled again after the texture (see
// selectPrelitScale).
static float32 leedsPrelitScaleHalf[4] = {0.5f/255.0f, 0.5f/255.0f, 0.5f/255.0f, 1.0f/255.0f};
static bool32 leedsWorldLighting;
static bool32 leedsOverbright = true;
static float32 uploadedPrelitScale[4];
static bool32 uploadedPrelitScaleValid;

static void
uploadPrelitScale(const float32 *scale)
{
	if(uploadedPrelitScaleValid &&
	   memcmp(uploadedPrelitScale, scale, sizeof(uploadedPrelitScale)) == 0)
		return;
	memcpy(uploadedPrelitScale, scale, sizeof(uploadedPrelitScale));
	c3dUniform4fv(U(u_prelitScale), 1, uploadedPrelitScale);
	uploadedPrelitScaleValid = true;
}

void
setLeedsWorldLighting(bool32 enabled, float32 red, float32 green, float32 blue)
{
	leedsWorldLighting = enabled;
	leedsPrelitScale[0] = red / 255.0f;
	leedsPrelitScale[1] = green / 255.0f;
	leedsPrelitScale[2] = blue / 255.0f;
	leedsPrelitScale[3] = 1.0f / 255.0f;	// vertex alpha is unchanged
	for(int i = 0; i < 3; i++)
		leedsPrelitScaleHalf[i] = leedsPrelitScale[i] * 0.5f;
	leedsPrelitScaleHalf[3] = leedsPrelitScale[3];
}

void
setLeedsOverbright(bool32 enabled)
{
	leedsOverbright = enabled;
}

int32
selectPrelitScale(Atomic *atomic, bool32 ambientOnly)
{
	// Only lit geometry of world buildings: unlit additive shells (night
	// lights) and every actor, prop and effect keep the original weighting.
	const bool32 leeds = leedsWorldLighting && entityRenderStyle.worldBuilding &&
		(atomic->geometry->flags & Geometry::LIGHT);
	if(!leeds){
		uploadPrelitScale(defaultPrelitScale);
		return PRELIT_DEFAULT;
	}
	/* The PS2 takes vertex colour 0x80 as 1.0, so a building's light runs to
	 * twice the texture's brightness; the shader clamps its colour at 1.0
	 * before the texture. Overbright: the shader computes half the light
	 * (prelight here, the emissive term through the material's ambient) and
	 * the first combiner stage doubles it after the texture. Below the clamp
	 * nothing changes; above it the light carries on to 2.0 as on the PS2. */
	if(leedsOverbright && ambientOnly){
		uploadPrelitScale(leedsPrelitScaleHalf);
		return PRELIT_LEEDS_OVERBRIGHT;
	}
	uploadPrelitScale(leedsPrelitScale);
	return PRELIT_LEEDS;
}

void
resetPrelitScale(void)
{
	uploadPrelitScale(defaultPrelitScale);
}

bool32 ps2GraphicsEnabled(void) { return ps2Graphics; }

void
setPS2Graphics(bool32 enabled)
{
	if(ps2Graphics == enabled) return;
	ps2Graphics = enabled;
	ps2FogParams[0] = ps2FogParams[1] = 0.0f;
	ps2HistoryValid[0] = ps2HistoryValid[1] = false;
	ps2HistoryTick = 0;
}

void
handle3DSStereoDepthDPad(uint32 buttonsDown)
{
	if(stereoControlsActive()){
		if(buttonsDown & KEY_DUP)   stereoExtendedDepth = false;
		if(buttonsDown & KEY_DDOWN) stereoExtendedDepth = true;
	}
}

bool32
consumeStereoRenderRetry(float elapsedLogicMs)
{
	if(!stereoControlsActive()){
		stereoRenderRetryPending = false;
		return false;
	}
	// Retry still enters the complete game update, not just the renderer.
	// Allow an early update only after a real 20ms interval (one 50Hz unit).
	// Do not clamp Timer's timestep or consume the request while waiting.
	if(!stereoRenderRetryPending || !(elapsedLogicMs >= 20.0f))
		return false;
	stereoRenderRetryPending = false;
	return true;
}

bool32
shouldSkipStereoFrame(void)
{
	/* Measure lateness against the previous update, not an indefinitely
	 * advancing deadline. Otherwise a stable slow scene accrues
	 * permanent debt and drops nearly every second image. */
	const bool32 stereo = stereoControlsActive();
	const uint64 now = svcGetSystemTick() / (uint64)CPU_TICKS_PER_MSEC;
	if(stereoNextFrameDeadline == 0 || now > stereoNextFrameDeadline + 250) {
		stereoNextFrameDeadline = now + 33;
		stereoSkippedLastFrame = false;
		stereoRenderRetryPending = false;
		frameSkipRatio = 0.0f;
		frameSkipSamples = 0;
		return false;
	}

	// Treat a frame more than 3ms beyond the 30 FPS deadline as a missed
	// presentation. Stereo drops it; Flat records the same decision so its
	// detail range can react without changing Flat's presentation cadence.
	const bool32 skip = !stereoSkippedLastFrame && now > stereoNextFrameDeadline + 3;
	stereoNextFrameDeadline = now + 33;
	stereoSkippedLastFrame = skip;
	stereoRenderRetryPending = stereo && skip;
	// A short window makes sustained drops affect range within a few frames.
	// The skip guard permits at most every other presentation to be marked, so
	// a 50 percent raw rate represents full pressure.
	const float32 sample = skip ? 1.0f : 0.0f;
	if(frameSkipSamples < 12){
		++frameSkipSamples;
		frameSkipRatio += (sample-frameSkipRatio) / frameSkipSamples;
	}else
		frameSkipRatio += (sample-frameSkipRatio) / 12.0f;
	return stereo && skip;
}

float32
frameSkipPressure(void)
{
	const float32 pressure = frameSkipRatio * 2.0f;
	return pressure < 1.0f ? pressure : 1.0f;
}

void
resetFrameSkipPressure(void)
{
	stereoNextFrameDeadline = 0;
	stereoSkippedLastFrame = false;
	stereoRenderRetryPending = false;
	frameSkipRatio = 0.0f;
	frameSkipSamples = 0;
}

void
setAdaptiveWorldRangeScale(float32 scale)
{
	adaptiveWorldRange = scale;
}

float32
adaptiveWorldRangeScale(void)
{
	return adaptiveWorldRange;
}

static bool
ensureStereoBuffers(Camera *cam)
{
	if(!isTopCamera(cam) || osGet3DSliderState() <= 0.001f)
		return false;
	Raster *fb = cam->frameBuffer->parent;
	C3DRaster *natfb = NATRAS(fb);
	if(!natfb->stereoFbo){
		const u32 colorSize = C3D_CalcColorBufSize(natfb->fbo->width,
			natfb->fbo->height, GPU_RB_RGB8);
		natfb->stereoBuf = vramAlloc(colorSize);
		natfb->stereoFbo = rwMallocT(C3D_FrameBuf, 1, MEMDUR_EVENT | ID_DRIVER);
		if(!natfb->stereoBuf || !natfb->stereoFbo){
			printf("not enough vram for stereo color buffer.\n");
			svcBreak(USERBREAK_PANIC);
		}
		C3D_FrameBufAttrib(natfb->stereoFbo, natfb->fbo->width,
		                   natfb->fbo->height, natfb->fbo->block32);
		C3D_FrameBufColor(natfb->stereoFbo, natfb->stereoBuf,
		                  GPU_RB_RGB8);
	}
	Raster *zbuf = cam->zBuffer ? cam->zBuffer->parent : nil;
	if(zbuf){
		C3DRaster *natzb = NATRAS(zbuf);
		if(!natzb->stereoBuf){
			const u32 depthSize = C3D_CalcDepthBufSize(natfb->fbo->width,
				natfb->fbo->height, GPU_RB_DEPTH24);
			natzb->stereoBuf = vramAlloc(depthSize);
			if(!natzb->stereoBuf){
				printf("not enough vram for full-resolution stereo depth buffer.\n");
				svcBreak(USERBREAK_PANIC);
			}
		}
		C3D_FrameBufDepth(natfb->stereoFbo, natzb->stereoBuf,
		                  GPU_RB_DEPTH24);
	}else
		C3D_FrameBufDepth(natfb->stereoFbo, NULL, GPU_RB_DEPTH24);

	return true;
}

static bool
isStereoTopCamera(Camera *cam)
{
	return isTopCamera(cam) && NATRAS(cam->frameBuffer->parent)->stereoFbo != nil;
}

Rect
cameraViewPort(Camera *cam, int tilt)
{
	Raster       *fb = cam->frameBuffer->parent;
	C3DRaster *natfb = NATRAS(fb);
	int        gap_w = natfb->tex->height - fb->width;
	int        gap_h = natfb->tex->width  - fb->height;

	Rect rekt;
	int x, y, w, h;
	
	x = cam->frameBuffer->offsetX;
	y = cam->frameBuffer->offsetY;
	w = cam->frameBuffer->width;
	h = cam->frameBuffer->height;

	c3dGlobals.presentOffX   = x;
	c3dGlobals.presentOffY   = y;
	c3dGlobals.presentWidth  = w;
	c3dGlobals.presentHeight = h;

	if(!tilt){
		rekt = { x + gap_w, y, w, h };
	}else{
		rekt = { y, x + gap_w, h, w };
	}

	return rekt;
}

static void
cameraRenderOn(Camera *cam)
{
	prepareFrameBuffer(cam);
	Raster *fbuf = cam->frameBuffer->parent;
	C3DRaster *natras = NATRAS(fbuf);
	Rect vp = cameraViewPort(cam, natras->tilt);
	const bool stereoTop = isStereoTopCamera(cam);
	stereoActive = stereoTop && osGet3DSliderState() > 0.001f;
	if(stereoActive){
		stereoViewport[0] = vp;
		stereoViewport[1] = vp;
		stereoFrameBuffer[0] = natras->fbo;
		stereoFrameBuffer[1] = natras->stereoFbo;
	}else{
		stereoViewport[0] = vp;
		stereoViewport[1] = vp;
		stereoFrameBuffer[0] = natras->fbo;
		stereoFrameBuffer[1] = natras->fbo;
	}
	C3D_SetFrameBuf(stereoFrameBuffer[0]);
	C3D_SetViewport(stereoViewport[0].x,
	                stereoViewport[0].y,
	                stereoViewport[0].w,
	                stereoViewport[0].h);
	C3D_FVUnifSet(GPU_VERTEX_SHADER, U(u_stereoParams), 0.0f, 0.0f, 0.0f, 0.0f);
	stereoViewportEye = 0;
	stereoProjectionEye = 0;
}

bool32
stereoRenderActive(void)
{
	return stereoActive;
}

int32
stereoRenderPassCount(void)
{
	return stereoActive ? 2 : 1;
}

int32
stereoRenderEye(int32 pass)
{
	if(!stereoActive)
		return 0;
	/* Keep rendering on the eye which is already bound, then cross to the
	 * other eye once.  Consecutive draws therefore alternate L/R and R/L
	 * instead of switching back to the left framebuffer after every mesh. */
	const int32 currentEye = stereoViewportEye == 1 ? 1 : 0;
	return pass ? 1 - currentEye : currentEye;
}

void
setStereoEyeViewport(int32 eye)
{
	if(!stereoActive)
		eye = 0;
	eye = eye ? 1 : 0;
	if(stereoViewportEye == eye)
		return;
	C3D_SetFrameBuf(stereoFrameBuffer[eye ? 1 : 0]);
	const Rect &vp = stereoViewport[eye ? 1 : 0];
	const Rect &previous = stereoViewport[stereoViewportEye == 1 ? 1 : 0];
	// Both full-resolution eyes share a viewport. Only the target changes.
	if(vp.x != previous.x || vp.y != previous.y ||
	   vp.w != previous.w || vp.h != previous.h)
		C3D_SetViewport(vp.x, vp.y, vp.w, vp.h);
	stereoViewportEye = eye;
}

void
setStereoEye(int32 eye)
{
	if(!stereoActive)
		eye = 0;
	eye = eye ? 1 : 0;
	setStereoEyeViewport(eye);
	if(stereoProjectionEye == eye)
		return;
	C3D_FVUnifSet(GPU_VERTEX_SHADER, U(u_stereoParams),
	              eye ? 4.0f : 0.0f, 0.0f, 0.0f, 0.0f);
	stereoProjectionEye = eye;
}

static void
updateFog(Camera *cam)
{
	rwStateCache.fogStart = cam->fogPlane;
	rwStateCache.fogEnd = cam->farPlane;
	ps2FogCamera = isTopCamera(cam) && cam->projection == Camera::PERSPECTIVE &&
		cam->nearPlane > 0.0f && cam->farPlane > cam->nearPlane;
	if(ps2Graphics && ps2FogCamera && ps2OrdinaryWorldRange > cam->fogPlane)
		rwStateCache.fogEnd = PS2Graphics3DS::Minimum(cam->farPlane, ps2OrdinaryWorldRange);
	// Initialised for every camera, even when disabled. Only the dedicated
	// fog shader entries consume these values; normal/HUD entries are intact.
	ps2FogParams[0] = ps2FogParams[1] = 0.0f;
	ps2FogParams[2] = 0.5f;
	ps2FogParams[3] = 0.0f;
	if(!ps2Graphics || !ps2FogCamera){
		c3dUniform4fv(U(u_ps2FogParams), 1, ps2FogParams);
		return;
	}
	const float32 span = PS2Graphics3DS::Maximum(1.0f, rwStateCache.fogEnd - cam->fogPlane);
	ps2FogParams[0] = (127.0f / 128.0f) / span;
	ps2FogParams[1] = 0.5f / 128.0f - cam->fogPlane * ps2FogParams[0];
	c3dUniform4fv(U(u_ps2FogParams), 1, ps2FogParams);
}

// Prepare the matching world/fog grade before either eye draws its geometry.
void
preparePS2GraphicsColour(int32 game, float32 red, float32 green, float32 blue, float32 alpha)
{
	ps2GraphicsGame = game;
	ps2ColourGain[0] = PS2Graphics3DS::ColourGain(game, red, alpha);
	ps2ColourGain[1] = PS2Graphics3DS::ColourGain(game, green, alpha);
	ps2ColourGain[2] = PS2Graphics3DS::ColourGain(game, blue, alpha);
	ps2FogColourCompensation[0] = PS2Graphics3DS::FogColourCompensation(game, red, ps2ColourGain[0]);
	ps2FogColourCompensation[1] = PS2Graphics3DS::FogColourCompensation(game, green, ps2ColourGain[1]);
	ps2FogColourCompensation[2] = PS2Graphics3DS::FogColourCompensation(game, blue, ps2ColourGain[2]);
}

// The fog ramp is a 4 KiB linearly sampled alpha texture (alpha is the first
// byte of native ABGR texels), 0 at the fog start rising to `maximum` at the
// world range. The default clamps the haze itself, not just its distance
// coordinate, so skyline LODs beyond the ordinary budget keep outline contrast.
static void
fillPS2FogTexture(uint8 maximum)
{
	uint8 *pixels = (uint8*)ps2FogTexture.data;
	for(unsigned y = 0; y < 8; ++y) for(unsigned x = 0; x < 128; ++x){
		unsigned morton = 0;
		for(unsigned bit = 0; bit < 3; ++bit){
			morton |= ((x >> bit) & 1) << (2 * bit);
			morton |= ((y >> bit) & 1) << (2 * bit + 1);
		}
		const unsigned offset = ((x >> 3) * 64 + morton) * 4;
		pixels[offset] = (x * maximum + 63) / 127;
		pixels[offset+1] = pixels[offset+2] = pixels[offset+3] = 255;
	}
	C3D_TexFlush(&ps2FogTexture);
}

void
setPS2FogMaximum(float32 maximum)
{
	const uint8 value = (uint8)(PS2Graphics3DS::Maximum(0.0f,
		PS2Graphics3DS::Minimum(1.0f, maximum)) * 255.0f + 0.5f);
	if(value == ps2FogMaximum) return;
	ps2FogMaximum = value;
	// Set once at start-up by the games that use it; a change mid-frame
	// would at worst mix two ramps for that frame.
	if(ps2FogTextureReady)
		fillPS2FogTexture(value);
}

void
setPS2WorldRange(float32 range)
{
	ps2OrdinaryWorldRange = range;
}

float32
ps2WorldRange(void)
{
	return ps2Graphics ? ps2OrdinaryWorldRange : 0.0f;
}

void
setPS2SilhouetteWeight(float32 weight)
{
	if(ps2FogParams[3] == weight) return;
	ps2FogParams[3] = weight;
	c3dUniform4fv(U(u_ps2FogParams), 1, ps2FogParams);
}

static bool ps2SilhouettesEnabled = true;

void
setPS2SilhouettesEnabled(bool enabled)
{
	ps2SilhouettesEnabled = enabled;
}

float32
ps2SilhouetteWeight(Atomic *atomic)
{
	if(!ps2SilhouettesEnabled || !ps2Graphics || !ps2FogCamera || !ps2FogTextureReady ||
	   !rwStateCache.fogEnable || !entityRenderStyle.worldBuilding ||
	   entityRenderStyle.opacity < 1.0f) return 0.0f;
	Camera *cam = (Camera*)engine->currentCamera;
	if(entityRenderStyle.worldSkyline) return 1.0f;
	const Matrix &view = *cam->getFrame()->getLTM();
	const Sphere &bounds = *atomic->getWorldBoundingSphere();
	const V3d offset = sub(bounds.center, view.pos);
	const float32 nearestDepth = dot(offset, view.at) - bounds.radius;
	return PS2Graphics3DS::SilhouetteWeight(nearestDepth, cam->fogPlane, rwStateCache.fogEnd, ps2GraphicsGame);
}

/* reVCS: VCS's radiosity, from its timecycle (intensity, limit 0..255).
 * Off (0) unless a game sets it each frame; the other games never do. */
static float32 ps2RadiosityIntensity, ps2RadiosityLimit;

void
setPS2Radiosity(float32 intensity, float32 limit)
{
	ps2RadiosityIntensity = intensity;
	ps2RadiosityLimit = limit;
}

// Retain pre-HUD world history separately for each native eye format. Native
// copies split the command list, so history sampling completes before overwrite.
void
renderPS2Graphics(int32 game, float32 red, float32 green, float32 blue, float32 alpha)
{
	Camera *cam = (Camera*)engine->currentCamera;
	if(!ps2Graphics || !cam || !isTopCamera(cam)) return;
	const int32 initialEye = stereoActive && stereoViewportEye == 1 ? 1 : 0;
	const int32 passes = stereoActive ? 2 : 1;
	const uint64 tick = svcGetSystemTick();
	const float32 slider = stereoActive ? osGet3DSliderState() : 0.0f;
	const Matrix &matrix = *cam->getFrame()->getLTM();
	const float32 dx = matrix.pos.x - ps2HistoryPosition.x;
	const float32 dy = matrix.pos.y - ps2HistoryPosition.y;
	const float32 dz = matrix.pos.z - ps2HistoryPosition.z;
	const float32 facing = matrix.at.x * ps2HistoryForward.x +
		matrix.at.y * ps2HistoryForward.y + matrix.at.z * ps2HistoryForward.z;
	if(!ps2HistoryTick || tick - ps2HistoryTick > (uint64)SYSCLOCK_ARM11 * 150 / 1000 ||
	   passes != ps2HistoryPasses || fabsf(slider - ps2HistorySlider) > 0.08f ||
	   stereoExtendedDepth != ps2HistoryExtended || dx*dx + dy*dy + dz*dz > 256.0f || facing < 0.0f){
		ps2HistoryValid[0] = ps2HistoryValid[1] = false;
	}
	const float32 gain[3] = {PS2Graphics3DS::ColourGain(game, red, alpha),
		PS2Graphics3DS::ColourGain(game, green, alpha), PS2Graphics3DS::ColourGain(game, blue, alpha)};
	for(int32 pass = 0; pass < passes; ++pass){
		const int32 eye = pass ? 1 - initialEye : initialEye;
		C3D_FrameBuf *source = stereoFrameBuffer[eye];
		if(!source || !source->colorBuf || source->width != 256 || source->height != 512 ||
		   source->block32 || (source->colorFmt != GPU_RB_RGBA8 && source->colorFmt != GPU_RB_RGB8)){
			ps2HistoryValid[eye] = false;
			continue;
		}
		// Left is RGBA8 (512 KiB), right is RGB8 (384 KiB). Never read the
		// smaller right buffer as RGBA or reinterpret its three-byte pixels.
		const GPU_TEXCOLOR format = source->colorFmt == GPU_RB_RGBA8 ? GPU_RGBA8 : GPU_RGB8;
		const u32 size = C3D_CalcColorBufSize(source->width, source->height, source->colorFmt);
		if(ps2EyeTextureReady[eye] && ps2EyeTexture[eye].fmt != format){
			// Do not free a texture that an earlier queued draw may still sample.
			ps2HistoryValid[eye] = false;
			continue;
		}
		if(!ps2EyeTextureReady[eye]){
			if(linearSpaceFree() < (2 << 20) + size ||
			   !C3D_TexInit(&ps2EyeTexture[eye], source->width, source->height, format)) continue;
			C3D_TexSetFilter(&ps2EyeTexture[eye], GPU_LINEAR, GPU_LINEAR);
			C3D_TexSetWrap(&ps2EyeTexture[eye], GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
			ps2EyeTextureReady[eye] = true;
		}
		setStereoEyeViewport(eye);
		if(ps2HistoryValid[eye])
			im2DRenderPS2Overlay(&ps2EyeTexture[eye], 1.0f, 1.0f, 1.0f, 30.0f/255.0f, 0.0f, 0.0f);
		// Store the temporal mixture before grading/edge softness. This keeps
		// the filter from amplifying itself over successive frames, and HUD
		// text never becomes part of the retained image.
		C3D_SyncTextureCopy((u32*)source->colorBuf, 0,
			(u32*)ps2EyeTexture[eye].data, 0, size, 8);
		im2DRenderPS2Overlay(&ps2EyeTexture[eye], gain[0], gain[1], gain[2], 1.0f, 0.0f, 0.0f);
		// Desktop's shifted second overlay: a subtle two-pixel image echo,
		// not a dark-corner vignette. Same displacement in both eyes.
		im2DRenderPS2Overlay(&ps2EyeTexture[eye], gain[0], gain[1], gain[2], 0.18f, 2.0f, 2.0f);
		// Radiosity: what is brighter than the limit glows, spread over
		// four taps around the pixel; each adds a quarter, so the whole
		// adds (colour - limit) * intensity/32 as VCS's does. From the
		// stored (ungraded) frame, after the grade, so it never feeds back.
		if(ps2RadiosityIntensity > 0.0f){
			const float32 limit = ps2RadiosityLimit / 255.0f;
			const float32 scale = ps2RadiosityIntensity / 128.0f;
			static const float32 taps[4][2] = {{-2.0f, -2.0f}, {2.0f, -2.0f}, {-2.0f, 2.0f}, {2.0f, 2.0f}};
			for(int32 t = 0; t < 4; ++t)
				im2DRenderPS2Radiosity(&ps2EyeTexture[eye], limit, scale, taps[t][0], taps[t][1]);
		}
		ps2HistoryValid[eye] = true;
	}
	ps2HistoryTick = tick;
	ps2HistoryPasses = passes;
	ps2HistorySlider = slider;
	ps2HistoryExtended = stereoExtendedDepth;
	ps2HistoryPosition = matrix.pos;
	ps2HistoryForward = matrix.at;
	setStereoEyeViewport(initialEye);
	Raster *oldTexture = rwStateCache.texstage[0];
	C3D_TexBind(0, oldTexture && NATRAS(oldTexture)->tex ? NATRAS(oldTexture)->tex : &whitetex);
}

// reVCS bring-up watchdog (vcs/src/core/BootLog3DS.cpp); absent in the
// other games, hence weak.
extern "C" void BootSetPhase(const char *phase) __attribute__((weak));
#define C3D_PHASE(p) do { if(BootSetPhase) BootSetPhase(p); } while(0)
extern "C" const char *BootGetPhase(void) __attribute__((weak));
extern "C" void BootLogText(const char *line) __attribute__((weak));

/* Clears that found citro3d's GX queue stopped and restarted it (each was a
 * frame that drew over the previous frame's depth before). Reported to
 * reVCS's boot.log every 10 s, with the between-frame GPU waits (texture
 * uploads, memory pressure) that used to stop the queue. */
static uint32 clearsThatRestartedQueue;

static void
logGxQueueStats(void)
{
	static u64 windowStart;
	static uint32 frames, waits, restarts;
	if(!BootLogText)
		return;
	const u64 now = osGetTime();
	if(windowStart == 0)
		windowStart = now;
	frames++;
	waits += takeGpuWaitsBetweenFrames();
	restarts += clearsThatRestartedQueue;
	clearsThatRestartedQueue = 0;
	if(now - windowStart < 10000)
		return;
	if(waits || restarts){
		char line[160];
		snprintf(line, sizeof(line), "GPU queue: in %u frames, %u GPU waits between frames "
			"(kept the queue running), %u frame clears found it stopped",
			(unsigned)frames, (unsigned)waits, (unsigned)restarts);
		BootLogText(line);
	}
	windowStart = now;
	frames = waits = restarts = 0;
}

bool
debugGpuFinish(int64 timeoutNs)
{
	return C3D_FrameSplitAndWait(timeoutNs);
}

static void
beginUpdate(Camera *cam)
{
	C3D_Mtx view, proj[2];
	// the caller's phase resumes after the camera is set up, so its work
	// isn't charged to the last mark here
	const char *callerPhase = BootGetPhase ? BootGetPhase() : nil;

	C3D_PHASE("gpu: stereo buffers");
	ensureStereoBuffers(cam);
	C3D_PHASE("gpu: vegetation cache");
	loadVegetationCache();
	C3D_PHASE("gpu: ending the grouped frame");
	// 3D: omit the fresh-VBlank wait before each camera submission.
	// Flag 0 still waits for GPU completion before reusing dynamic buffers.
	// 2D, transfer completion and paired eye presentation remain unchanged.
	if(c3dFrameOpen && frameGroupDepth == 0)
		endC3DFrame();	// left open by a group with no presentation after it
	if(!c3dFrameOpen){
		const uint64 profileBegin = profileTimerStart();
		/* SYNCDRAW waits for the *next* vblank wherever rendering happens to
		 * start inside the game frame, wasting up to a refresh of CPU time and
		 * pushing ~33 ms frames to 50 ms.  With the new pacing, swaps latch at
		 * vblank anyway and the 30 fps limiter sets the cadence, so only wait
		 * when no vblank has passed since the previous frame began (keeps
		 * menus, which have no limiter, at 60). */
		u8 beginFlags = stereoControlsActive() ? 0 : C3D_FRAME_SYNCDRAW;
		if(beginFlags && !useLegacyPacing() &&
		   C3D_FrameCounter(0) != lastFrameBeginVBlank)
			beginFlags = 0;
		C3D_PHASE("gpu: waiting for the previous frame (C3D_FrameBegin)");
		C3D_FrameBegin(beginFlags);
		C3D_PHASE("gpu: frame begun");
		lastFrameBeginVBlank = C3D_FrameCounter(0);
		profileRecordZone(PROFILE_ZONE_BEGIN_WAIT, profileBegin);
		c3dFrameOpen = true;
		logGxQueueStats();
		// FrameBegin waited for the GPU queue: nothing still reads freed memory.
		releaseDeferredGpuFrees();
		TexFrameBegin();
		/* The previous frame is now finished, so CPU-skinned instance buffers
		 * can safely be reused without one ped overwriting another ped's
		 * queued draw.  A grouped camera continues the same C3D frame, whose
		 * earlier draws are still queued, so it must not reset these. */
		resetSkinFrameBuffers();
		resetIm3DFrameBuffers();
	}else{
		setIm3DBuffered(false);
	}
	c3dCameraActive = true;
	profileTopCameraBegin(cam);
	resetVertexLayoutCache();

	// View Matrix
	Matrix inv;
	Matrix::invert(&inv, cam->getFrame()->getLTM());
	cameraWorldOrigin = cam->getFrame()->getLTM()->pos;
	// Since we're looking into positive Z,
	// flip X to ge a left handed view space.
	view.r[0].x = -inv.right.x;
	view.r[1].x =  inv.right.y;
	view.r[2].x =  inv.right.z;
	view.r[3].x =  0.0f;

	view.r[0].y = -inv.up.x;
	view.r[1].y =  inv.up.y;
	view.r[2].y =  inv.up.z;
	view.r[3].y =  0.0f;

	view.r[0].z =  -inv.at.x;
	view.r[1].z =   inv.at.y;
	view.r[2].z =  inv.at.z;
	view.r[3].z =  0.0f;

	// The world matrix already supplies position relative to this camera.
	// Keep the same view rotation, normals, projection and fog distances.
	view.r[0].w = 0.0f;
	view.r[1].w = 0.0f;
	view.r[2].w = 0.0f;
	view.r[3].w =  1.0f;

	// Projection Matrix
	float32 far   = cam->farPlane;
	float32 near  = cam->projection == Camera::PERSPECTIVE ?
		gpuNearPlane(cam->nearPlane, cam->farPlane) : cam->nearPlane;
	if(near != cam->nearPlane)
		profileCount(1);
	float32 invwx = 1.0f/cam->viewWindow.x;
	float32 invwy = 1.0f/cam->viewWindow.y;
	float32 invz  = -1.0f/(cam->farPlane-cam->nearPlane);

	/* Put the convergence plane well into the scene so nearby vehicles,
	 * pedestrians and props use negative disparity and appear in front of the
	 * panel.  The physical slider still provides continuous control. */
	/* Normal View keeps the player close to the zero-disparity plane and uses
	 * gentler separation.  Extended Depth preserves the stronger city-depth
	 * presentation used by the first stereoscopic builds. */
	const float32 separation = isStereoTopCamera(cam) ? osGet3DSliderState() *
	                           (stereoExtendedDepth ? 0.64f : 0.24f) : 0.0f;
	const float32 convergence = stereoExtendedDepth ? 9.0f : 6.0f;
	for(int32 eye = 0; eye < 2; eye++){
		const float32 iod = eye == 0 ? -separation : separation;
		const float32 shift = iod / (2.0f * convergence);
		const float32 viewOffsetX = cam->viewOffset.x*invwx;
		const float32 viewOffsetY = cam->viewOffset.y*invwy;
		memset(&proj[eye], 0, sizeof(C3D_Mtx));
		proj[eye].r[1].x = -invwx;
		proj[eye].r[0].y = invwy;
		proj[eye].r[0].z = viewOffsetX;
		proj[eye].r[1].z = viewOffsetY - shift*invwx;
		proj[eye].r[0].w = -viewOffsetX;
		/* The eye translation is independent of the depth-dependent frustum
		 * shear above.  Negating the complete r[1].z here also folds that shear
		 * into the constant term and moves the convergence plane. */
		proj[eye].r[1].w = -viewOffsetY + iod/2.0f;

		if(cam->projection == Camera::PERSPECTIVE){
			proj[eye].r[3].w = 0.0f;
			proj[eye].r[2].w = far * near / (near - far);
			proj[eye].r[3].z = 1.0f;
			proj[eye].r[2].z = -proj[eye].r[3].z * near / (near - far);
		}else{
			proj[eye].r[0].w = -(cam->farPlane+cam->nearPlane)*invz;
			proj[eye].r[1].w = 0.0f;
			proj[eye].r[2].w = 2.0f*invz;
			proj[eye].r[3].w = 1.0f;
		}
	}

	// Update the uniforms
	setViewMatrix(view);
	setProjectionMatrix(0, proj[0]);
	setProjectionMatrix(1, proj[1]);

	//Update Fog
	updateFog(cam);

	cameraRenderOn(cam);
	if(callerPhase)
		C3D_PHASE(callerPhase);
}

static void
endUpdate(Camera *cam)
{
	profileTopCameraEnd(cam);
	c3dCameraActive = false;
	if(frameGroupDepth > 0)
		return;	// a later camera in this group continues the C3D frame
	endC3DFrame();
}

static void
clearCamera(Camera *cam, RGBA *col, uint32 mode)
{
	ensureStereoBuffers(cam);
	C3D_FrameBuf *fbo = prepareFrameBuffer(cam);
	C3DRaster *natfb = NATRAS(cam->frameBuffer->parent);
	u32 coli = RWRGBAINT(col->alpha, col->blue, col->green, col->red);
	u32 mask = 0;
	if(mode & Camera::CLEARIMAGE)  { mask |= C3D_CLEAR_COLOR; }
	if(mode & Camera::CLEARZ)      { mask |= C3D_CLEAR_DEPTH; }
	if(mode & Camera::CLEARSTENCIL){ mask |= C3D_CLEAR_DEPTH; }
	/* The clear is a GX memory fill in citro3d's GX queue. The top screen is
	 * cleared before its frame begins, and outside a frame a fill only runs
	 * if the queue is active: one left in a stopped queue was dropped when
	 * C3D_FrameBegin emptied it, and the frame drew over the previous one's
	 * depth (gray polygons through the ground and the car while moving).
	 * Inside a frame the queue holds everything until FrameEnd, as before. */
	if(!c3dFrameOpen && C3D_FrameQueueResume())
		clearsThatRestartedQueue++;
	if(isTopCamera(cam) && natfb->stereoFbo &&
	         osGet3DSliderState() > 0.001f){
		C3D_FrameBufClear(fbo, mask, coli, 0);
		C3D_FrameBufClear(natfb->stereoFbo, mask, coli, 0);
	}else
		C3D_FrameBufClear(fbo, mask, coli, 0);
}

#define GX_TRANSFER_CROP 4

#define DISPLAY_TRANSFER_FLAGS					\
	(GX_TRANSFER_FLIP_VERT(0)                     |		\
	 GX_TRANSFER_OUT_TILED(0)                     |		\
	 GX_TRANSFER_RAW_COPY(0)                      |		\
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGBA8) |		\
	 GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |		\
	 GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO)    |         \
	 GX_TRANSFER_CROP)

#define DISPLAY_TRANSFER_FLAGS_RGB8				\
	(GX_TRANSFER_FLIP_VERT(0)                     |		\
	 GX_TRANSFER_OUT_TILED(0)                     |		\
	 GX_TRANSFER_RAW_COPY(0)                      |		\
	 GX_TRANSFER_IN_FORMAT(GX_TRANSFER_FMT_RGB8)  |		\
	 GX_TRANSFER_OUT_FORMAT(GX_TRANSFER_FMT_RGB8) |		\
	 GX_TRANSFER_SCALING(GX_TRANSFER_SCALE_NO)    |         \
	 GX_TRANSFER_CROP)

/* The top and bottom screens have independent double buffers.  The original
 * global swap alternated the lower buffers even on a frame where the 15 Hz
 * radar was intentionally not updated, exposing an older map frame. */
static bool bottomPresentedThisFrame;
static PresentationCadence stereoPresentationCadence;

static void
showRaster(Raster *raster, uint32 flags)
{
	C3DRaster *natras = NATRAS(raster);
	C3D_FrameBuf *fbo = natras->fbo;
	assert(fbo);

	u32 fbo_dim, scr_dim;

	if(natras->tilt){
		fbo_dim = GX_BUFFER_DIM(fbo->width, fbo->height);
		scr_dim = GX_BUFFER_DIM(raster->height, raster->width); /* 240*400 */
	}else{
		svcBreak(USERBREAK_PANIC);
	}

	u32 *fbo_ptr = (u32*)fbo->colorBuf;
	// The normal game camera is 400 pixels wide. A 320-pixel auxiliary
	// camera is used by reVC for the lower-screen radar/HUD.
	const bool bottomScreen = raster->width == 320 && raster->height == 240;
	/* The bottom-screen camera is rendered between the top camera's EndUpdate
	 * and ShowRaster calls.  It necessarily disables stereoActive, so that
	 * transient global cannot describe the already-rendered top raster here. */
	const bool presentStereo = !bottomScreen && natras->stereoFbo != nil &&
	                           osGet3DSliderState() > 0.001f;
	u32 *scr_ptr = (u32*)gfxGetFramebuffer(bottomScreen ? GFX_BOTTOM : GFX_TOP,
		GFX_LEFT, NULL, NULL);

	/* Asynchronous present (mono, grouped frame still open).  Queue the
	 * transfer behind this frame's draws and let citro3d swap when the GX
	 * queue drains, as C3D_FrameEnd does for linked targets.  The CPU then
	 * returns to game logic while the GPU finishes, instead of blocking on
	 * PPF; the next C3D_FrameBegin waits for the GPU and the swap. */
	if(!presentStereo && c3dFrameOpen && !c3dCameraActive && asyncPresentEnabled()){
		/* The previous swap latches at the next vblank; until then the buffer
		 * this transfer writes may still be on screen.  Normally a vblank has
		 * long passed, so this costs nothing. */
		if(!bottomScreen)
			for(int guard = 0; guard < 2 &&
			    C3D_FrameCounter(0) == C3D_LastSwapFrameCounter(); guard++)
				gspWaitForVBlank();
		C3D_FrameSplit(0);
		GX_DisplayTransfer(fbo_ptr, fbo_dim, scr_ptr, scr_dim,
		                   DISPLAY_TRANSFER_FLAGS);
		if(bottomScreen){
			bottomPresentedThisFrame = true;
			return;
		}
		C3D_FrameQueueSwap(true, bottomPresentedThisFrame);
		bottomPresentedThisFrame = false;
		endC3DFrame();
		stereoPresentationCadence.presented(svcGetSystemTick(), false);
		profileFramePresented();
		return;
	}
	// The synchronous transfer below runs outside a frame, so only if the GX
	// queue is running (see clearCamera).
	closeIdleFrame();
	C3D_FrameQueueResume();

	GX_DisplayTransfer(fbo_ptr, fbo_dim,
			   scr_ptr, scr_dim,
			   DISPLAY_TRANSFER_FLAGS);

	uint64 profilePpf = profileTimerStart();
	gspWaitForPPF();
	profileRecordZone(PROFILE_ZONE_PPF_WAIT, profilePpf);
	if(presentStereo){
		u32 *fboRight = (u32*)natras->stereoFbo->colorBuf;
		u32 *screenRight = (u32*)gfxGetFramebuffer(GFX_TOP, GFX_RIGHT, NULL, NULL);
		GX_DisplayTransfer(fboRight, fbo_dim, screenRight, scr_dim,
		                   DISPLAY_TRANSFER_FLAGS_RGB8);
		profilePpf = profileTimerStart();
		gspWaitForPPF();
		profileRecordZone(PROFILE_ZONE_PPF_WAIT, profilePpf);
	}
	// The lower camera is presented first. Swap only screens which received a
	// new transfer, so a throttled lower camera retains its last complete frame.
	if(bottomScreen){
		bottomPresentedThisFrame = true;
	}else{
		// Only pace a completed pair, after both transfers. Late frames go
		// straight through; a fast frame following a stall cannot burst out
		// immediately afterwards. Never accumulate a catch-up deadline.
		const uint64 delay=stereoPresentationCadence.delay(svcGetSystemTick(),
			(uint64)SYSCLOCK_ARM11/30,presentStereo);
		if(delay){
			const uint64 profilePace = profileTimerStart();
			svcSleepThread((int64)(delay*1000000000ULL/(uint64)SYSCLOCK_ARM11));
			profileRecordZone(PROFILE_ZONE_PACE_SLEEP, profilePace);
		}
		/* hasStereo must follow the frame we just transferred.  Passing false
		 * makes GSP present the left framebuffer to both eyes even though the
		 * right-eye image was rendered and copied successfully. */
		gfxScreenSwapBuffers(GFX_TOP, presentStereo);
		if(bottomPresentedThisFrame)
			gfxScreenSwapBuffers(GFX_BOTTOM, false);
		bottomPresentedThisFrame = false;
		stereoPresentationCadence.presented(svcGetSystemTick(),presentStereo);
		profileFramePresented();
	}
}

static void
rasterBlit(Raster *src, Raster *dst)
{
	C3D_SetViewport(0, 0, dst->width, dst->height);

	/* Bind the blit source before changing its sampler. The previous stage may
	 * belong to a loading-screen raster which has just been destroyed. */
	setRenderState(TEXTURERASTER, (void*)src);
	setRenderState(TEXTUREFILTER, (void*)0);
	setRenderState(FOGENABLE,     (void*)false);
	setRenderState(ZTESTENABLE,   (void*)false);
	setRenderState(ZWRITEENABLE,  (void*)false);
	setRenderState(VERTEXALPHA,   (void*)false);
	setRenderState(SRCBLEND,      (void*)BLENDONE);
	setRenderState(DESTBLEND,     (void*)BLENDZERO);
	
	im2DRenderBlit();

	// setRenderState(FOGENABLE,     (void*)false);
	// setRenderState(ZTESTENABLE,   (void*)true);
	// setRenderState(ZWRITEENABLE,  (void*)true);
	// setRenderState(TEXTURERASTER, (void*)0);
	// setRenderState(VERTEXALPHA,   (void*)false);
	// setRenderState(SRCBLEND,      (void*)rw::BLENDSRCALPHA);
	// setRenderState(DESTBLEND,     (void*)rw::BLENDINVSRCALPHA);

	cameraRenderOn((Camera*)engine->currentCamera);
}

static bool32
rasterRenderFast(Raster *raster, int32 x, int32 y)
{
	Raster *src = raster;
	Raster *dst = Raster::getCurrentContext();
	/* The 3DS camera backend binds framebuffers directly and does not maintain
	 * RenderWare's optional raster-context stack.  Use the active camera target
	 * when no explicit context was pushed; dereferencing the old nil value was
	 * the immediate crash on entering a vehicle reflection pass. */
	if(dst == nil && engine->currentCamera)
		dst = engine->currentCamera->frameBuffer->parent;
	if(dst == nil)
		return 0;
	C3DRaster *natdst = PLUGINOFFSET(C3DRaster, dst, nativeRasterOffset);
	C3D_FrameBuf *fbo = natdst->fbo;

	switch(dst->type){
	// case Raster::NORMAL:
	// case Raster::TEXTURE:
	case Raster::CAMERATEXTURE:
		switch(src->type){
		case Raster::CAMERA:{
			C3D_FrameSplit(0);
			C3D_SetFrameBuf(fbo);
			rasterBlit(src, dst);
			return 1;
		}
		}
		break;
	}
	return 0;
}

static int
openC3D(EngineOpenParams *openparams)
{
	gfxInitDefault();
	gfxSet3D(true);

	if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE*8)){
		svcBreak(USERBREAK_PANIC);
	}

	/* create a scratch buffer the size of the
	   largest possible texture (including mip-maps) */

	int maxlev = C3D_TexCalcMaxLevel(1024, 1024);
	int size = C3D_TexCalcTotalSize(1024*1024*4, maxlev);
	if (!(linearScratch = linearAlloc(size))){
		svcBreak(USERBREAK_PANIC);
	}

	c3dGlobals.winWidth = openparams->width;
	c3dGlobals.winHeight = openparams->height;
	c3dGlobals.winTitle = openparams->windowtitle;
	c3dGlobals.presentWidth = c3dGlobals.winWidth;
	c3dGlobals.presentHeight = c3dGlobals.winHeight;
	c3dGlobals.presentOffX = 0;
	c3dGlobals.presentOffY = 0;

	return 1;
}

static int
closeC3D(void)
{
	return 1;
}

/* ---- frame profiler (see rw3ds.h) ---- */
bool gFrameProfileOn;
uint32 gProfileDraws[5], gProfileVerts[5];
static uint64 profileZoneTicks[PROFILE_ZONE_COUNT];
static uint32 profileCounters[3];
static uint32 profileTopWorldDraws, profileTopIm2DDraws;
static uint64 profileLastZeroWorldEvent;
static FILE *profileLog;
static bool profileChecked;
static uint32 profileFrames, profileFrameNumber, profileLateFrames, profileStereoFrames;
static uint64 profileWindowStart, profileLastPresent, profileMaxFrame;
static float profileGpuMs, profileCpuMs, profileCmdBuf;


/* Diagnostics for "world goes black, HUD stays": a top-screen camera frame
 * that drew 2D (HUD) but no world meshes.  Counted per second, with one
 * detail line per second in perf_log.txt. */
static void
profileTopCameraBegin(Camera *cam)
{
	if(!gFrameProfileOn || !isTopCamera(cam))
		return;
	profileTopWorldDraws = gProfileDraws[PROFILE_DRAW_WORLD] + gProfileDraws[PROFILE_DRAW_MATFX] +
		gProfileDraws[PROFILE_DRAW_SKIN];
	profileTopIm2DDraws = gProfileDraws[PROFILE_DRAW_IM2D];
}

static void
profileTopCameraEnd(Camera *cam)
{
	if(!gFrameProfileOn || !isTopCamera(cam) || profileLog == nil)
		return;
	const uint32 world = gProfileDraws[PROFILE_DRAW_WORLD] + gProfileDraws[PROFILE_DRAW_MATFX] +
		gProfileDraws[PROFILE_DRAW_SKIN];
	if(world != profileTopWorldDraws || gProfileDraws[PROFILE_DRAW_IM2D] == profileTopIm2DDraws)
		return;
	profileCounters[2]++;
	const uint64 now = svcGetSystemTick();
	if(now - profileLastZeroWorldEvent < (uint64)SYSCLOCK_ARM11)
		return;
	profileLastZeroWorldEvent = now;
	const V3d &pos = cam->getFrame()->getLTM()->pos;
	fprintf(profileLog, "! f %lu top frame drew HUD but no world: near %.3f (gpu %.3f) far %.1f "
		"fog %.1f pos %.0f %.0f %.0f pacing %s nearclamp %s\n",
		(unsigned long)profileFrameNumber, cam->nearPlane,
		gpuNearPlane(cam->nearPlane, cam->farPlane), cam->farPlane, cam->fogPlane,
		pos.x, pos.y, pos.z, useLegacyPacing() ? "legacy" : "new",
		nearClampOff > 0 ? "off" : "on");
}

void
profileAddZone(ProfileZone zone, uint64 startTick)
{
	profileZoneTicks[zone] += svcGetSystemTick() - startTick;
}

void
profileCount(int which)
{
	if(gFrameProfileOn)
		profileCounters[which]++;
}

static inline float
profileTicksToMs(uint64 ticks)
{
	return (float)ticks * (1000.0f / (float)SYSCLOCK_ARM11);
}

static void
profileCheckEnabled(void)
{
	profileChecked = true;
	FILE *flag = openGameDataFile("perf_log.on", "rb");
	if(flag == nil)
		return;
	fclose(flag);
	profileLog = openGameDataFile("perf_log.txt", "w");
	if(profileLog == nil)
		return;
	fprintf(profileLog, "perf log, built " __DATE__ " " __TIME__
		"; ms values are per-frame averages over ~1 s\n");
	fflush(profileLog);
	gFrameProfileOn = true;
	profileWindowStart = profileLastPresent = svcGetSystemTick();
}

/* Called once per presented top-screen frame, after the swap. */
static void
profileFramePresented(void)
{
	if(!profileChecked)
		profileCheckEnabled();
	if(!gFrameProfileOn)
		return;
	const uint64 now = svcGetSystemTick();
	const uint64 frameTicks = now - profileLastPresent;
	profileLastPresent = now;
	if(frameTicks > profileMaxFrame)
		profileMaxFrame = frameTicks;
	if(profileTicksToMs(frameTicks) > 36.0f)
		profileLateFrames++;
	if(stereoControlsActive())
		profileStereoFrames++;
	profileGpuMs += C3D_GetDrawingTime();
	profileCpuMs += C3D_GetProcessingTime();
	const float cmd = C3D_GetCmdBufUsage();
	if(cmd > profileCmdBuf)
		profileCmdBuf = cmd;
	profileFrames++;
	profileFrameNumber++;
	if(now - profileWindowStart < (uint64)SYSCLOCK_ARM11)
		return;

	const float n = (float)profileFrames;
	const float windowMs = profileTicksToMs(now - profileWindowStart);
	float z[PROFILE_ZONE_COUNT];
	for(int i = 0; i < PROFILE_ZONE_COUNT; i++)
		z[i] = profileTicksToMs(profileZoneTicks[i]) / n;
	fprintf(profileLog,
		"f %6lu %4.1ffps frame %4.1f max %4.1fms late>36ms %lu | "
		"logic %4.1f (game %4.1f audio %4.1f stream %4.1f skin %4.1f scene %4.1f render %4.1f) 3d %3.0f%% "
		"beginwait %4.1f end %4.1f ppf %4.1f pace %4.1f | "
		"gpu %4.1f c3dcpu %4.1f cmdbuf %2.0f%% | "
		"draws world %lu skin %lu matfx %lu im2d %lu im3d %lu verts %lu | "
		"skinskip %lu nearclamp %lu noworld %lu linfree %luK\n",
		(unsigned long)profileFrameNumber, n * 1000.0f / windowMs, windowMs / n,
		profileTicksToMs(profileMaxFrame), (unsigned long)profileLateFrames,
		z[PROFILE_ZONE_LOGIC], z[PROFILE_ZONE_GAMEPLAY], z[PROFILE_ZONE_AUDIO],
		z[PROFILE_ZONE_STREAMING], z[PROFILE_ZONE_SKIN],
		z[PROFILE_ZONE_SCENE], z[PROFILE_ZONE_RENDER], profileStereoFrames * 100.0f / n,
		z[PROFILE_ZONE_BEGIN_WAIT], z[PROFILE_ZONE_FRAME_END],
		z[PROFILE_ZONE_PPF_WAIT], z[PROFILE_ZONE_PACE_SLEEP],
		profileGpuMs / n, profileCpuMs / n, profileCmdBuf * 100.0f,
		(unsigned long)(gProfileDraws[0] / profileFrames), (unsigned long)(gProfileDraws[1] / profileFrames),
		(unsigned long)(gProfileDraws[2] / profileFrames), (unsigned long)(gProfileDraws[3] / profileFrames),
		(unsigned long)(gProfileDraws[4] / profileFrames),
		(unsigned long)((gProfileVerts[0] + gProfileVerts[1] + gProfileVerts[2] +
		                 gProfileVerts[3] + gProfileVerts[4]) / profileFrames),
		(unsigned long)profileCounters[0], (unsigned long)profileCounters[1],
		(unsigned long)profileCounters[2],
		(unsigned long)(linearSpaceFree() >> 10));
	fflush(profileLog);

	memset(profileZoneTicks, 0, sizeof(profileZoneTicks));
	memset(gProfileDraws, 0, sizeof(gProfileDraws));
	memset(gProfileVerts, 0, sizeof(gProfileVerts));
	memset(profileCounters, 0, sizeof(profileCounters));
	profileFrames = profileLateFrames = profileStereoFrames = 0;
	profileMaxFrame = 0;
	profileGpuMs = profileCpuMs = profileCmdBuf = 0.0f;
	profileWindowStart = now;
}

void
closeFrameProfileLog(void)
{
	/* HOME/suspend: flush what we have; the file stays open for resume. */
	if(profileLog)
		fflush(profileLog);
}

static int
stopC3D(void)
{
	closeFrameProfileLog();
	frameGroupDepth = 0;
	closeIdleFrame();
	// HOME suspension disables VBlank callbacks. Drain GPU work, not refreshes.
	C3D_FrameWaitDone();
	releaseDeferredGpuFrees();
	for(int eye = 0; eye < 2; ++eye){
		if(ps2EyeTextureReady[eye]) C3D_TexDelete(&ps2EyeTexture[eye]);
		ps2EyeTextureReady[eye] = ps2HistoryValid[eye] = false;
	}
	ps2HistoryTick = 0;
	ps2FogParams[0] = ps2FogParams[1] = 0.0f;
	ps2FogCamera = ps2FogTextureBound = false;
	invalidateFinalRenderStageCache();
	if(ps2FogTextureReady){
		C3D_TexDelete(&ps2FogTexture);
		ps2FogTextureReady = false;
	}
	closeIm3D();
	closeIm2D();
	closePS2SilhouetteRenderer();
	C3D_Fini();
	gfxExit();
	return 1;
}

static int
initC3D(void)
{
	setAttribsFixed();

	if(!C3D_TexInit(&whitetex, 8, 8, GPU_RGBA8)){
		svcBreak(USERBREAK_PANIC);
	}
	mvdMaterialReady = false;
	memset(whitetex.data, 0xff, 8*8*4);
	C3D_TexFlush(&whitetex);

	resetRenderState();

	// A 4 KiB, linearly sampled alpha ramp. Initialise all texels before any
	// shader can use it; alpha is the first byte in native ABGR textures.
	if(C3D_TexInit(&ps2FogTexture, 128, 8, GPU_RGBA8)){
		fillPS2FogTexture(ps2FogMaximum);
		C3D_TexSetFilter(&ps2FogTexture, GPU_LINEAR, GPU_LINEAR);
		C3D_TexSetWrap(&ps2FogTexture, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
		ps2FogTextureReady = true;
	}
	Shader::loadDVLB(default_shbin, default_shbin_size);
	defaultShader = Shader::create(VSH_PRG_DEFAULT, combiner_simple, true);
	assert(defaultShader);
	uploadedPrelitScaleValid = false;
	resetPrelitScale();

	openIm2D();
	openIm3D();

#ifdef FRAGMENT_LIGHTING
	C3D_LightEnvInit(&lightEnvState);
	C3D_LightEnvLut(&lightEnvState);
	LightLut_Phong(&lightLutPhong, 30);
	C3D_LightEnvLut(&lightEnvState, GPU_LUT_D0, GPU_LUTINPUT_LN, false, &lightLutPhong);
#endif

	return 1;
}

static int
finalizeC3D(void)
{
	return 1;
}

static int
deviceSystemC3D(DeviceReq req, void *arg, int32 n)
{
	VideoMode *rwmode;

	switch(req){
	case DEVICEOPEN:
		return openC3D((EngineOpenParams*)arg);

	case DEVICECLOSE:
		return closeC3D();

	case DEVICEINIT:
		return initC3D();

	case DEVICETERM:
		return stopC3D();

	case DEVICEFINALIZE:
		return finalizeC3D();

	case DEVICEGETNUMSUBSYSTEMS:
		return 2;

	case DEVICEGETCURRENTSUBSYSTEM:
		return c3dGlobals.currentDisplay;

	case DEVICESETSUBSYSTEM:
		if(n >= 2){
			return 0;
		}
		c3dGlobals.currentDisplay = n;
		return 1;

	case DEVICEGETSUBSSYSTEMINFO:
		if(n >= 2){
			return 0;
		}
		strncpy(((SubSystemInfo*)arg)->name,
			n ? "bot" : "top",
			sizeof(SubSystemInfo::name));
		return 1;

	case DEVICEGETNUMVIDEOMODES:
		return 1;

	case DEVICEGETCURRENTVIDEOMODE:
		return 0;

	case DEVICESETVIDEOMODE:
		c3dGlobals.currentMode = n;
		return 1;

	case DEVICEGETVIDEOMODEINFO:
		rwmode = (VideoMode*)arg;
		rwmode->width = 400;
		rwmode->height = 240;
		rwmode->depth = 32;
		rwmode->flags = 0;
		return 1;

	case DEVICEGETMAXMULTISAMPLINGLEVELS:
		return 1;

	case DEVICEGETMULTISAMPLINGLEVELS:
		if(c3dGlobals.numSamples == 0)
			return 1;
		return c3dGlobals.numSamples;

	case DEVICESETMULTISAMPLINGLEVELS:
		c3dGlobals.numSamples = (uint32)n;
		return 1;

	default:
		assert(0 && "life sucks. drop out.");
		return 0;
	}

	return 1;
}

Device renderdevice = {
	-1.0f, 0.0f,
	c3d::beginUpdate,
	c3d::endUpdate,
	c3d::clearCamera,
	c3d::showRaster,
	c3d::rasterRenderFast,
	c3d::setRenderState,
	c3d::getRenderState,
	c3d::im2DRenderLine,
	c3d::im2DRenderTriangle,
	c3d::im2DRenderPrimitive,
	c3d::im2DRenderIndexedPrimitive,
	c3d::im3DTransform,
	c3d::im3DRenderPrimitive,
	c3d::im3DRenderIndexedPrimitive,
	c3d::im3DEnd,
	c3d::deviceSystemC3D
};

}
}
#endif
