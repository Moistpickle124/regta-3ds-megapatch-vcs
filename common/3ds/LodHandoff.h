#pragma once

#include <algorithm>
#include <stdint.h>

/* HD -> LOD hand-off for the 3DS world renderer (III and VC).
 *
 * Stock GTA hides a LOD building below its near distance whenever its HD model
 * is *loaded* and fully faded in (nonLOD->GetRwObject() && m_alpha == 255).
 * That was safe because both sides compared the same distance against the
 * same threshold.  On 3DS each entity divides its distance by its own
 * GetNew3DSWorldLodScale(): the HD and LOD instances have different names,
 * bound radii (surface vs origin distance), camera-facing weights, adaptive
 * DetailFactor (HD only, driven by frame-time pressure) and PS2 range scale
 * (HD only).  So there is a band where the LOD hides itself while the HD
 * instance has already declined to draw, leaving an empty block for a frame
 * or more.  The band sweeps across the city as the camera moves and turns, so
 * buildings flash while driving.
 *
 * Instead, the LOD asks whether its HD instance was actually accepted by
 * SetupEntityVisibility this scan (sector lists are scanned before the big
 * building lists).  reLCS has the same mechanism in its own renderer. */
namespace LodHandoff3DS {

enum { MAX_ACCEPTED = 1536 };

struct Accepted {
	CEntity *entity;
	int16_t next;
};

static uint32_t scanStamp = 1;
static bool overflowed;
static int32_t numAccepted;
static Accepted accepted[MAX_ACCEPTED];
static uint32_t acceptedStamp[MODELINFOSIZE];
static int16_t acceptedHead[MODELINFOSIZE];
/* Built once after the IDEs are loaded: the HD model id of each LOD model
 * (-1 if none), and whether a model is some LOD's HD partner. */
static bool tablesBuilt;
static int16_t hdOfLod[MODELINFOSIZE];
static bool isHdOfLod[MODELINFOSIZE];

inline bool
IsSimpleType(CBaseModelInfo *mi)
{
	return mi && (mi->GetModelType() == MITYPE_SIMPLE || mi->GetModelType() == MITYPE_TIME);
}

inline void
BuildTables(void)
{
	struct PtrId { CBaseModelInfo *mi; int16_t id; };
	static PtrId ids[MODELINFOSIZE];
	int n = 0;
	for(int i = 0; i < MODELINFOSIZE; i++){
		hdOfLod[i] = -1;
		isHdOfLod[i] = false;
		CBaseModelInfo *mi = CModelInfo::GetModelInfo(i);
		if(mi){
			ids[n].mi = mi;
			ids[n].id = (int16_t)i;
			n++;
		}
	}
	std::sort(ids, ids + n, [](const PtrId &a, const PtrId &b){ return a.mi < b.mi; });
	for(int i = 0; i < MODELINFOSIZE; i++){
		CBaseModelInfo *mi = CModelInfo::GetModelInfo(i);
		if(!IsSimpleType(mi))
			continue;
		CBaseModelInfo *hd = ((CSimpleModelInfo*)mi)->GetRelatedModel();
		if(hd == nil)
			continue;
		PtrId key = { hd, 0 };
		PtrId *it = std::lower_bound(ids, ids + n, key,
			[](const PtrId &a, const PtrId &b){ return a.mi < b.mi; });
		if(it != ids + n && it->mi == hd){
			hdOfLod[i] = it->id;
			isHdOfLod[it->id] = true;
		}
	}
	tablesBuilt = true;
}

/* Call once at the start of CRenderer::ScanWorld. */
inline void
BeginScan(void)
{
	if(!tablesBuilt)
		BuildTables();
	if(++scanStamp == 0){
		// Wrapped: invalidate every stale stamp.
		for(int i = 0; i < MODELINFOSIZE; i++)
			acceptedStamp[i] = 0;
		scanStamp = 1;
	}
	numAccepted = 0;
	overflowed = false;
}

/* SetupEntityVisibility: this HD instance is in its (scaled) HD range and its
 * model is fully faded in, i.e. the stock rule would let it replace its LOD. */
inline void
NoteHdAccepted(CEntity *ent)
{
	const int id = ent->GetModelIndex();
	if(!tablesBuilt || id < 0 || id >= MODELINFOSIZE || !isHdOfLod[id])
		return;
	if(numAccepted >= MAX_ACCEPTED){
		overflowed = true;
		return;
	}
	if(acceptedStamp[id] != scanStamp){
		acceptedStamp[id] = scanStamp;
		acceptedHead[id] = -1;
	}
	Accepted &a = accepted[numAccepted];
	a.entity = ent;
	a.next = acceptedHead[id];
	acceptedHead[id] = (int16_t)numAccepted++;
}

enum Result { NO_PARTNER = -1, HD_NOT_DRAWN = 0, HD_DRAWN = 1 };

/* SetupBigBuildingVisibility: did this LOD's own HD instance get accepted?
 * NO_PARTNER means "use the stock rule" (no HD model, time objects, or the
 * accepted list overflowed this scan). */
inline Result
HdStateForLod(CEntity *lod)
{
	const int lodId = lod->GetModelIndex();
	if(!tablesBuilt || overflowed || lodId < 0 || lodId >= MODELINFOSIZE)
		return NO_PARTNER;
	const int hdId = hdOfLod[lodId];
	if(hdId < 0)
		return NO_PARTNER;
	/* Time objects swap with their other-time model, which is not tracked
	 * here; keep the stock rule for them. */
	if(CModelInfo::GetModelInfo(hdId)->GetModelType() == MITYPE_TIME)
		return NO_PARTNER;
	if(acceptedStamp[hdId] != scanStamp)
		return HD_NOT_DRAWN;
	const CVector lodPos = lod->GetPosition();
	for(int i = acceptedHead[hdId]; i >= 0; i = accepted[i].next){
		CEntity *hd = accepted[i].entity;
		/* LOD and HD pivots can differ; compare world bounds, with a tight
		 * XY fallback for assets whose bounds do not cover the shell. */
		const CVector delta = hd->GetPosition() - lodPos;
		if(delta.x*delta.x + delta.y*delta.y < 4.0f ||
		   lod->GetIsTouching(hd->GetBoundCentre(), hd->GetBoundRadius()))
			return HD_DRAWN;
	}
	return HD_NOT_DRAWN;
}

} // namespace LodHandoff3DS
