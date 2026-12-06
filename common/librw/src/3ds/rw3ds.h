#ifdef RW_3DS
#include <3ds.h>
#include <citro3d.h>
#undef BIT

#define assert_break(x, fmt, ...) if(x){ printf(fmt, __ARGL__); svcBreak(USERBREAK_PANIC); }

#else

typedef uint32_t u32;
#define assert_break(x, fmt, ...) if(x){ printf(fmt, __ARGL__); exit(1); }
#define svcBreak(x) exit(1)

typedef enum
{
	GPU_RGBA8    = 0x0, ///< 8-bit Red + 8-bit Green + 8-bit Blue + 8-bit Alpha
	GPU_RGB8     = 0x1, ///< 8-bit Red + 8-bit Green + 8-bit Blue
	GPU_RGBA5551 = 0x2, ///< 5-bit Red + 5-bit Green + 5-bit Blue + 1-bit Alpha
	GPU_RGB565   = 0x3, ///< 5-bit Red + 6-bit Green + 5-bit Blue
	GPU_RGBA4    = 0x4, ///< 4-bit Red + 4-bit Green + 4-bit Blue + 4-bit Alpha
	GPU_LA8      = 0x5, ///< 8-bit Luminance + 8-bit Alpha
	GPU_HILO8    = 0x6, ///< 8-bit Hi + 8-bit Lo
	GPU_L8       = 0x7, ///< 8-bit Luminance
	GPU_A8       = 0x8, ///< 8-bit Alpha
	GPU_LA4      = 0x9, ///< 4-bit Luminance + 4-bit Alpha
	GPU_L4       = 0xA, ///< 4-bit Luminance
	GPU_A4       = 0xB, ///< 4-bit Alpha
	GPU_ETC1     = 0xC, ///< ETC1 texture compression
	GPU_ETC1A4   = 0xD, ///< ETC1 texture compression + 4-bit Alpha
} GPU_TEXCOLOR;

typedef enum
{
	GX_TRANSFER_FMT_RGBA8  = 0, ///< 8-bit Red + 8-bit Green + 8-bit Blue + 8-bit Alpha
	GX_TRANSFER_FMT_RGB8   = 1, ///< 8-bit Red + 8-bit Green + 8-bit Blue
	GX_TRANSFER_FMT_RGB565 = 2, ///< 5-bit Red + 6-bit Green + 5-bit Blue
	GX_TRANSFER_FMT_RGB5A1 = 3, ///< 5-bit Red + 5-bit Green + 5-bit Blue + 1-bit Alpha
	GX_TRANSFER_FMT_RGBA4  = 4  ///< 4-bit Red + 4-bit Green + 4-bit Blue + 4-bit Alpha
} GX_TRANSFER_FORMAT;

struct C3D_Tex
{
	uint8_t *data;
	size_t size;
	uint16_t width;
	uint16_t height;
	GPU_TEXCOLOR fmt;
	uint8_t maxLevel;
	uint8_t minLevel;
};


typedef void* C3D_FrameBuf;

#define vramFree
#define linearFree free

static inline int
C3D_TexCalcMaxLevel(uint32_t width, uint32_t height)
{
	return (31-__builtin_clz(width < height ? width : height)) - 3; // avoid sizes smaller than 8
}

static inline uint32_t
C3D_TexCalcLevelSize(uint32_t size, int level)
{
	return size >> (2*level);
}

static inline uint32_t
C3D_TexCalcTotalSize(uint32_t size, int maxLevel)
{
	return (size - C3D_TexCalcLevelSize(size,maxLevel+1)) * 4 / 3;
}

static inline
void* C3D_TexGetImagePtr(C3D_Tex* tex, void* data, int level, u32* size)
{
	if (size) *size = level >= 0 ? C3D_TexCalcLevelSize(tex->size, level) : C3D_TexCalcTotalSize(tex->size, tex->maxLevel);
	if (!level) return data;
	return (uint8_t*)data + (level > 0 ? C3D_TexCalcTotalSize(tex->size, level-1) : 0);
}

static inline
void* C3D_Tex2DGetImagePtr(C3D_Tex* tex, int level, u32* size)
{
	return C3D_TexGetImagePtr(tex, tex->data, level, size);
}

#endif

namespace rw {

#ifdef RW_3DS
struct EngineOpenParams
{
	void **window;
	bool32 fullscreen;
	int width, height;
	const char *windowtitle;
};
#endif

namespace c3d {

void registerPlatformPlugins(void);
bool initialiseMaterialState(void);
/* During gameplay the D-pad selects the presentation preset instead of
 * controlling the player.  Left/right choose the independently saved 2D/3D
 * quality profile; up/down retain their 3D view-mode function only while the
 * stereoscopic slider is open. */
bool32 stereoControlsActive(void);
bool32 stereoExtendedDepthEnabled(void);
void setStereoExtendedDepth(bool32 extendedDepth);
bool32 ps2GraphicsEnabled(void);
void setPS2Graphics(bool32 enabled);
void preparePS2GraphicsColour(int32 game, float32 red, float32 green, float32 blue, float32 alpha = 30.0f);
void setPS2WorldRange(float32 range);
// Fog at the world range, 0..1 (default 0.85, so skylines keep some contrast).
void setPS2FogMaximum(float32 maximum);
// Leeds world lighting (reVCS): lit world buildings on the ambient-only path
// use prelight * (red, green, blue)/255 + ambient instead of prelight + ambient.
void setLeedsWorldLighting(bool32 enabled, float32 red, float32 green, float32 blue);
// The PS2's 2x vertex colour for those buildings (on by default): their light
// may reach twice the texture's brightness instead of stopping at once.
void setLeedsOverbright(bool32 enabled);
enum { PRELIT_DEFAULT, PRELIT_LEEDS, PRELIT_LEEDS_OVERBRIGHT };
// ambientOnly: the atomic takes the shader's ambient-only path (no directional
// lights), the only one that reads the prelight scale.
int32 selectPrelitScale(Atomic *atomic, bool32 ambientOnly);
void resetPrelitScale(void);
float32 ps2WorldRange(void);
void setPS2SilhouetteWeight(float32 weight);
float32 ps2SilhouetteWeight(Atomic *atomic);
// Flat "white model" silhouettes for buildings deep in the fog (on by default)
void setPS2SilhouettesEnabled(bool enabled);
// Current-frame softness, applied to each eye before HUD drawing.
void renderPS2Graphics(int32 game, float32 red, float32 green, float32 blue, float32 alpha = 30.0f);
// reVCS: VCS's radiosity for the PS2 Graphics pass (0..255; intensity 0: off)
void setPS2Radiosity(float32 intensity, float32 limit);
// Stereo only: D-pad Up = Normal View, Down = Extended Depth.
void handle3DSStereoDepthDPad(uint32 buttonsDown);
bool32 shouldSkipStereoFrame(void);
bool32 consumeStereoRenderRetry(float elapsedLogicMs);
// Normalised recent missed-frame frequency for both Flat and Stereo. Flat
// records the same skip decisions without dropping the presentation.
float32 frameSkipPressure(void);
void resetFrameSkipPressure(void);
void setAdaptiveWorldRangeScale(float32 scale);
float32 adaptiveWorldRangeScale(void);
// bring-up: submit and wait for the GPU, false if it does not finish in time
bool debugGpuFinish(int64 timeoutNs);

enum ProfileDrawClass
{
	PROFILE_DRAW_WORLD,
	PROFILE_DRAW_SKIN,
	PROFILE_DRAW_MATFX,
	PROFILE_DRAW_IM2D,
	PROFILE_DRAW_IM3D
};

/* Frame profiler.  Off unless <game data dir>/perf_log.on exists on the SD
 * card; then one line per second goes to <game data dir>/perf_log.txt.
 * Disabled cost is one predictable branch per hook. */
extern bool gFrameProfileOn;
extern uint32 gProfileDraws[5], gProfileVerts[5];
enum ProfileZone
{
	PROFILE_ZONE_LOGIC,       // whole game frame (ProfileLogicFrameScope)
	PROFILE_ZONE_GAMEPLAY,    // CGame::Process
	PROFILE_ZONE_AUDIO,       // DMAudio.Service
	PROFILE_ZONE_STREAMING,   // streaming update
	PROFILE_ZONE_BEGIN_WAIT,  // C3D_FrameBegin (vblank + GPU idle waits)
	PROFILE_ZONE_FRAME_END,   // C3D_FrameEnd (cache flush + GPU kick)
	PROFILE_ZONE_PPF_WAIT,    // display transfer waits
	PROFILE_ZONE_PACE_SLEEP,  // stereo cadence sleep
	PROFILE_ZONE_SKIN,        // CPU skinning
	PROFILE_ZONE_SCENE,       // building the render list (game side)
	PROFILE_ZONE_RENDER,      // drawing the 3D scene (game side)
	PROFILE_ZONE_COUNT
};
void profileAddZone(ProfileZone zone, uint64 startTick);
void profileCount(int which);  // 0 skin overflow skipped, 1 near plane clamped, 2 world-less top frame
inline uint64 profileTimerStart(void) { return gFrameProfileOn ? svcGetSystemTick() : 0; }
inline void profileRecordLogicFrame(uint64 t) { if(t) profileAddZone(PROFILE_ZONE_LOGIC, t); }
inline void profileRecordGameplay(uint64 t) { if(t) profileAddZone(PROFILE_ZONE_GAMEPLAY, t); }
inline void profileRecordAudio(uint64 t) { if(t) profileAddZone(PROFILE_ZONE_AUDIO, t); }
inline void profileRecordStreaming(uint64 t) { if(t) profileAddZone(PROFILE_ZONE_STREAMING, t); }
inline void profileRecordZone(ProfileZone z, uint64 t) { if(t) profileAddZone(z, t); }
void closeFrameProfileLog(void);

/* Frame grouping.  Each camera update used to be its own citro3d frame, and
 * every C3D_FRAME_SYNCDRAW waits for the *next* vblank, so top screen + lower
 * radar (+ LCS reflections) cost two or three refreshes per presented frame.
 * Camera updates between beginFrameGroup and endFrameGroup share one C3D
 * frame: one vblank wait and one GPU submission.  Disabled at runtime when
 * <game data dir>/legacy_pacing.on exists, for A/B testing. */
void beginFrameGroup(void);
void endFrameGroup(void);
/* Ends a frame left open by a group, unless a camera is mid-update.  Called
 * before anything that needs synchronous GPU work (transfers, read-back). */
void closeIdleFrame(void);
bool c3dFrameIsOpen(void);
/* True when presentation may leave the GPU busy after showRaster returns
 * (grouped, non-stereo frames).  GPU-visible memory must then be freed via
 * gpuFree and CPU writes into live textures preceded by gpuSyncForCpuWrite. */
bool asyncPresentEnabled(void);
/* True whenever an earlier frame may have been presented asynchronously, so
 * the GPU can be busy outside a frame (independent of the current slider). */
bool gpuWorkMayOutliveFrame(void);
void gpuFree(void *ptr, bool vram);
void releaseDeferredGpuFrees(void);
bool waitGpuAndReleaseFrees(void);  // false if a frame is open (cannot wait)
void gpuSyncForCpuWrite(void);
/* Between frames: wait for the GPU, leaving the GX queue running (never
 * C3D_FrameWaitDone, which stops it and so loses the next frame's clear).
 * False inside a frame. The count since the last take is for boot.log. */
bool waitGpuBetweenFrames(void);
uint32 takeGpuWaitsBetweenFrames(void);
struct ProfileLogicFrameScope
{
	uint64 startTick;
	ProfileLogicFrameScope() : startTick(profileTimerStart()) {}
	~ProfileLogicFrameScope() { profileRecordLogicFrame(startTick); }
};

extern Device renderdevice;
  
struct AttribDesc
{
	uint8 index;
	uint8 type;
	uint8 count;
	uint8 offset;
};
  
enum AttribIndices
{
	ATTRIB_POS = 0,		// v0
	ATTRIB_NORMAL,		// v1
	ATTRIB_COLOR,		// v2
	ATTRIB_TEXCOORDS0,	// v3
	MAX_ATTRIBS
	//ATTRIB_TEXCOORDS1,	// v4 (not actually used, matfx-env uses a uniform)
	//ATTRIB_TEXCOORDS2,	// v5 (not actually used)
	// ATTRIB_WEIGHTS,      // skinning done on cpu
	// ATTRIB_INDICES, 
	// ATTRIB_TEXCOORDS3,   // proctex, could be of some use
	// ATTRIB_TEXCOORDS4,
	// ATTRIB_TEXCOORDS5,
	// ATTRIB_TEXCOORDS6,
	// ATTRIB_TEXCOORDS7,
};

extern void *linearScratch;
  
// default uniform indices
//extern int32 u_matColor;
//extern int32 u_surfProps;

struct InstanceData
{
	uint32    numIndex;
	uint32    minVert;	// not used for rendering
	int32     numVertices;	//
	Material *material;
	bool32    vertexAlpha;
	uint8     maxVertexAlpha;
	bool32    decalTriangles;
	uint32    program;
	uint16   *indexBuffer;

};

#ifdef RW_3DS
	
struct InstanceDataHeader : rw::InstanceDataHeader
{
	uint32      serialNumber;
	uint32      numMeshes;
	GPU_Primitive_t primType;
	uint8      *vertexBuffer;
	int32       numAttribs;
	AttribDesc  attribDesc[MAX_ATTRIBS];
	uint32      totalNumIndex;
	uint32      totalNumVertex;

	C3D_BufInfo  vbo;
	C3D_AttrInfo vao;
	ptrdiff_t    stride;


	InstanceData *inst;
	int32 vegetationProxy;
};

void loadVegetationCache(void);
void closeVegetationCache(void);
int32 findVegetationProxy(Geometry *geo);
void setVegetationLodDistance(float distance);
float vegetationBlend(Atomic *atomic, int32 proxy);
bool vegetationMaterial(Geometry *geo, int32 proxy, Material *material);
void renderVegetationProxy(Atomic *atomic, int32 proxy, float blend);

struct Shader;
extern Shader *defaultShader;
extern Shader *im2dOverrideShader;

struct Im3DVertex
{
	V3d     position;
	uint8   r, g, b, a;
	float32 u, v;

	void setX(float32 x) { this->position.x = x; }
	void setY(float32 y) { this->position.y = y; }
	void setZ(float32 z) { this->position.z = z; }
	void setColor(uint8 r, uint8 g, uint8 b, uint8 a){
		this->r = r; this->g = g; this->b = b; this->a = a;
	}
	void setU(float32 u) { this->u = u; }
	void setV(float32 v) { this->v = v; }

	float getX(void) { return this->position.x; }
	float getY(void) { return this->position.y; }
	float getZ(void) { return this->position.z; }
	RGBA getColor(void) { return makeRGBA(this->r, this->g, this->b, this->a); }
	float getU(void) { return this->u; }
	float getV(void) { return this->v; }
};

struct Im2DVertex
{
	float32 x, y, z, w;
	uint8   r, g, b, a;
	float32 u, v;

	void setScreenX(float32 x) { this->x = x; }
	void setScreenY(float32 y) { this->y = y; }
	void setScreenZ(float32 z) { this->z = z; }
	void setCameraZ(float32 z) { this->w = z; }
	void setRecipCameraZ(float32 recipz) { this->w = 1.0f/recipz; }
	void setColor(uint8 r, uint8 g, uint8 b, uint8 a) {
		this->r = r; this->g = g; this->b = b; this->a = a;
	}
	void setU(float32 u, float recipz) { this->u = u; }
	void setV(float32 v, float recipz) { this->v = v; }

	float getScreenX(void) { return this->x; }
	float getScreenY(void) { return this->y; }
	float getScreenZ(void) { return this->z; }
	float getCameraZ(void) { return this->w; }
	float getRecipCameraZ(void) { return 1.0f/this->w; }
	RGBA getColor(void) { return makeRGBA(this->r, this->g, this->b, this->a); }
	float getU(void) { return this->u; }
	float getV(void) { return this->v; }
};

void genAttribPointers(InstanceDataHeader *header);
void setAttribPointers(InstanceDataHeader *header);
void setVertexLayout(C3D_AttrInfo *layout);
void setVertexBuffer(C3D_BufInfo *buffer);
void resetVertexLayoutCache(void);
void setAttribsFixed(void);
  
// Render state

// Vertex shader bits
enum
{
	// These should be low so they could be used as indices
	VSLIGHT_DIRECT	= 1,
	VSLIGHT_POINT	= 2,
	VSLIGHT_SPOT	= 4,
	VSLIGHT_MASK	= 7,	// all the above
	// less critical
	VSLIGHT_AMBIENT = 8,
};

// per Scene
// void setProjectionMatrix(float32*);
// void setViewMatrix(float32*);

// per Object
void setWorldMatrix(Matrix*, float positionScale = 1.0f);
// World position of the current camera; the GPU sees everything relative to it.
V3d getCameraWorldOrigin(void);
/* Near plane actually used for the GPU projection.  Game cameras drop to 0.05
 * (collision cams) and presets to 0.01; with a 24-bit depth buffer resolution
 * falls off as depth^2 / near, so those values make distant coplanar faces
 * z-fight.  Game-side culling keeps the camera's own value. */
static const float32 MIN_GPU_NEAR_PLANE = 0.1f;
/* Off when <game data dir>/no_nearclamp.on exists (A/B testing).  Never
 * clamps a camera whose far plane is not well beyond the clamp. */
float32 gpuNearPlane(float32 cameraNear, float32 cameraFar);
int32 setLights(WorldLights *lightData);
RGBAf getCurrentAmbientLight(void);

// per Mesh
void setTexture(int32 n, Texture *tex);
void setMaterialColor(const RGBA &color);
struct EntityRenderStyle {
	float opacity, reflection;
	bool untexturedBlackDecal;
	bool worldBuilding;
	bool worldSkyline;
	// reVCS far (lod, superlod) buildings: drawn this many world units
	// further away in depth, so the near buildings in the same place always
	// win over the stand-in (0: as placed)
	float depthPush;
};
EntityRenderStyle getEntityRenderStyle(void);
void setEntityRenderStyle(EntityRenderStyle style);
// Select the five contiguous Shoreside Vale tower-light index ranges.  The
// default mask leaves every ordinary mesh untouched.
void setWorldLightClusterMask(uint32 mask);
inline void setMaterialColor(uint32 flags, const RGBA &color)
{
	static RGBA white = { 255, 255, 255, 255 };
	setMaterialColor(flags & Geometry::MODULATE ? color : white);
}
void setMaterial(const RGBA &color, const SurfaceProperties &surfaceprops, float extraSurfProp = 0.0f);
inline void setMaterial(uint32 flags, const RGBA &color, const SurfaceProperties &surfaceprops, float extraSurfProp = 0.0f)
{
	static RGBA white = { 255, 255, 255, 255 };
	if(flags & Geometry::MODULATE)
		setMaterial(color, surfaceprops, extraSurfProp);
	else
		setMaterial(white, surfaceprops, extraSurfProp);
}

void setAlphaBlend(bool32 enable);
bool32 getAlphaBlend(void);

void bindFramebuffer(uint32 fbo);
void bindTexture(C3D_Tex *tex);

// Mesh fades share the final combiner with fog. Immediate draws already carry
// their opacity in vertex alpha and leave this multiplier at one.
void flushCache(float32 entityOpacity = 1.0f);
void invalidateFinalRenderStageCache(void);
void setIm3DBuffered(bool32 enable);
void resetIm3DFrameBuffers(void);
#ifdef RESTORIES_3DS_BUILD
void setPlayerVehicleClump(Clump *clump);
void setPlayerVehicleReflection(Texture *texture, Frame *captureFrame);
void setPlayerVehicleReflectionStrength(float strength);
void setTrafficVehicleReflection(Texture *texture, Frame *captureFrame);
void setTransitionVehicleReflection(Clump *clump, Texture *texture,
	Frame *captureFrame, float strength);
#endif

int cameraTilt(Camera *cam);
  
#endif

class ObjPipeline : public rw::ObjPipeline
{
public:
	void init(void);
	static ObjPipeline *create(void);

	void (*instanceCB)(Geometry *geo, InstanceDataHeader *header, bool32 reinstance);
	void (*uninstanceCB)(Geometry *geo, InstanceDataHeader *header);
	void (*renderCB)(Atomic *atomic, InstanceDataHeader *header);
};

void defaultInstanceCB(Geometry *geo, InstanceDataHeader *header, bool32 reinstance);
void defaultUninstanceCB(Geometry *geo, InstanceDataHeader *header);
void defaultRenderCB(Atomic *atomic, InstanceDataHeader *header);
int32 lightingCB(Atomic *atomic);
RGBAf getAtomicAmbientLight(Atomic *atomic);

void drawInst_simple(InstanceDataHeader *header, InstanceData *inst, ProfileDrawClass drawClass);
// Emulate PS2 GS alpha test FB_ONLY case: failed alpha writes to frame- but not to depth buffer
void drawInst_GSemu(InstanceDataHeader *header, InstanceData *inst, ProfileDrawClass drawClass);
// This one switches between the above two depending on render state;
void drawInst(InstanceDataHeader *header, InstanceData *inst, ProfileDrawClass drawClass);
bool isVehicleDecalMaterial(Material *material);
void drawVehicleMesh(InstanceDataHeader *header, InstanceData *inst,
	ProfileDrawClass drawClass, Atomic *atomic, float &decalDepthOffset);


void *destroyNativeData(void *object, int32, int32);

ObjPipeline *makeDefaultPipeline(void);

// Native Texture and Raster

struct C3DRaster
{
	int32 totalSize;

	union
	{
		C3D_Tex *tex;
		void *zbuf;
	};
	
	GPU_TEXCOLOR format;
	GX_TRANSFER_FORMAT transfer;
	C3D_FrameBuf *fbo;
	/* The main upper-screen raster remains the proven single-eye target.  The
	 * right eye uses a separate raw render buffer instead of a 1024-high
	 * combined target, which the physical PICA/display-transfer path corrupts. */
	void *stereoBuf;
	C3D_FrameBuf *stereoFbo;

	// texture object
	bool  tilt;
	bool  onVram;
	bool  isCompressed;
	bool  hasAlpha;
	/* Distinguish real translucency from binary cut-outs so glass keeps its
	 * blended pass without making foliage pay for it. */
	bool  hasTranslucentAlpha;
	bool  autogenMipmap;
	int8  numLevels;
	int8  bpp;
	
	// cached filtermode and addressing
	uint8 filterMode;
	uint8 addressU;
	uint8 addressV;
	uint32 lastUsedSerial;
	bool shrinkProtected;
	/* Cached results of per-draw texture-name checks (3dsrender.cpp):
	 * bit0 valid, bit1 vehicle decal, bit2 glass name. */
	uint8 nameFlags;
	
	Raster *fboMate;	// color or zbuffer raster mate of this one
};

// void allocateETC(Raster *raster, bool hasAlpha);
Raster *allocateETC(Raster *raster);
void rasterFromImage_etc1(rw::Raster *ras, rw::Image *img);

Texture *readNativeTexture(Stream *stream);
void writeNativeTexture(Texture *tex, Stream *stream);
uint32 getSizeNativeTexture(Texture *tex);
  
extern int32 nativeRasterOffset;
void registerNativeRaster(void);
#define GETC3DRASTEREXT(raster) PLUGINOFFSET(rw::c3d::C3DRaster, raster, rw::c3d::nativeRasterOffset)

#ifdef RW_3DS
typedef bool (*TextureMemoryPressureCallback)(size_t requiredFreeBytes);

void *safeLinearAlloc(size_t size);
void TexTouch(C3DRaster *natras);
void TexSetShrinkProtected(C3DRaster *natras);
void TexSetMemoryPressureCallback(TextureMemoryPressureCallback callback);
#endif

void TexFree(C3DRaster *natras);
int TexAlloc(Raster *raster, int w, int h, GPU_TEXCOLOR fmt, int mipmap);
size_t fmtSize(GPU_TEXCOLOR fmt);
void texGenerateMipmap(C3D_Tex* tex);
void forgetRasterState(Raster *raster);
// forget a binding by native raster (its C3D_Tex changed in place)
void forgetNativeRasterState(C3DRaster *natras);
// textures used after this may not be shrunk until the frame ends
void TexFrameBegin(void);

}
}
