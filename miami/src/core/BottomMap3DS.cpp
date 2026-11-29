#include "common.h"

#if defined(_3DS) && defined(ENABLE_3DS_BOTTOM_RADAR) && defined(MAP_ENHANCEMENTS)

#include <3ds.h>
#include "BottomMap3DS.h"
#include "Radar.h"
#include "Sprite2d.h"
#include "Font.h"
#include "Text.h"
#include "Frontend.h"
#include "PathFind.h"
#include "PlayerInfo.h"
#include "Pools.h"
#include "Camera.h"
#include "CutsceneMgr.h"
#include "Hud.h"
#include "Timer.h"

extern CVector2D vec2DRadarOrigin;

namespace BottomMap3DS
{

/* ---- layout (lower screen pixels, 320x240) ---- */
static const CRect kMapButton(246.0f, 220.0f, 314.0f, 238.0f);  // radar rail
static const CRect kCloseButton(282.0f, 4.0f, 316.0f, 30.0f);
static const CRect kZoomInButton(282.0f, 36.0f, 316.0f, 62.0f);
static const CRect kZoomOutButton(282.0f, 68.0f, 316.0f, 94.0f);
static const CRect kCentreButton(282.0f, 100.0f, 316.0f, 126.0f);
static const CRect kClearButton(282.0f, 132.0f, 316.0f, 158.0f);
static const float kPixelsPerUnit = 120.0f;  // one radar unit
static const float kMinRange = 60.0f, kMaxRange = 2000.0f, kDefaultRange = 450.0f;
static const int kTapSlop = 6;

enum Button { BUTTON_NONE, BUTTON_MAP, BUTTON_CLOSE, BUTTON_ZOOM_IN, BUTTON_ZOOM_OUT,
              BUTTON_CENTRE, BUTTON_CLEAR };

static bool sOpen;
static CVector2D sCentre;
static float sRange = kDefaultRange;
static bool sTouching, sDragging, sConsumingPress;
static Button sPressed = BUTTON_NONE;
static touchPosition sStart, sLast;

/* Label shown after tapping a blip. */
static wchar sLabel[64];
static uint32 sLabelUntil;

/* ---- GPS route ---- */
enum { MAX_ROUTE_NODES = 400 };
static CVector2D sRoute[MAX_ROUTE_NODES + 2];
static int sRouteCount;           // includes player start and waypoint end
static bool sRouteFailed;
static CVector sRouteTarget;
static CVector sRouteFrom;
static uint32 sRouteTime;
static uint32 sRouteFrame = ~0u;

static bool
Inside(const CRect &r, const touchPosition &t)
{
	return t.px >= r.left && t.px < r.right && t.py >= r.top && t.py < r.bottom;
}

static bool
CanShow(void)
{
	return !FrontEndMenuManager.m_bMenuActive && !FrontEndMenuManager.m_bGameNotLoaded &&
	       !TheCamera.m_WideScreenOn && !CCutsceneMgr::IsCutsceneProcessing() &&
	       CHud::m_Wants_To_Draw_Hud && FindPlayerPed() != nil;
}

bool
IsOpen(void)
{
	return sOpen && CanShow();
}

void
Close(void)
{
	sOpen = false;
	sTouching = sDragging = false;
	sPressed = BUTTON_NONE;
}

static bool
WaypointActive(void)
{
	if(CRadar::TargetMarkerId == -1)
		return false;
	// A loaded save or script may have removed the blip behind our back.
	if(CRadar::GetActualBlipArrayIndex(CRadar::TargetMarkerId) == -1){
		CRadar::TargetMarkerId = -1;
		return false;
	}
	return true;
}

static void
ClearWaypoint(void)
{
	if(WaypointActive())
		CRadar::ToggleTargetMarker(0.0f, 0.0f);	// clears when one exists
	sRouteCount = 0;
	sRouteFailed = false;
}

static void
SetWaypoint(float x, float y)
{
	ClearWaypoint();
	CRadar::ToggleTargetMarker(x, y);
	sRouteTime = 0;	// recompute now
}

/* ---- coordinate helpers for the open map (north up) ---- */
static CVector2D
ScreenToWorld(float sx, float sy)
{
	return CVector2D(sCentre.x + (sx - 160.0f) / kPixelsPerUnit * sRange,
	                 sCentre.y + (120.0f - sy) / kPixelsPerUnit * sRange);
}

static CVector2D
WorldToScreen(const CVector2D &w)
{
	return CVector2D(160.0f + (w.x - sCentre.x) / sRange * kPixelsPerUnit,
	                 120.0f - (w.y - sCentre.y) / sRange * kPixelsPerUnit);
}

static bool
BlipWorldPosition(int i, CVector2D &out)
{
	const sRadarTrace &t = CRadar::ms_RadarTrace[i];
	CEntity *e = nil;
	switch(t.m_eBlipType){
	case BLIP_CAR: e = CPools::GetVehiclePool()->GetAt(t.m_nEntityHandle); break;
	case BLIP_CHAR: e = CPools::GetPedPool()->GetAt(t.m_nEntityHandle); break;
	case BLIP_OBJECT: e = CPools::GetObjectPool()->GetAt(t.m_nEntityHandle); break;
	case BLIP_COORD:
	case BLIP_CONTACT_POINT:
		out = CVector2D(t.m_vec2DPos.x, t.m_vec2DPos.y);
		return true;
	default:
		return false;
	}
	if(e == nil)
		return false;
	out = CVector2D(e->GetPosition());
	return true;
}

static void
ShowLabel(const wchar *text, float distance)
{
	char ascii[24];
	int n = 0;
	if(text)
		for(; text[n] && n < 40; n++)
			sLabel[n] = text[n];
	if(distance >= 0.0f){
		sprintf(ascii, n ? "  %dm" : "%dm", (int)distance);
		for(int i = 0; ascii[i] && n < 62; i++)
			sLabel[n++] = ascii[i];
	}
	sLabel[n] = 0;
	sLabelUntil = CTimer::GetTimeInMilliseconds() + 3000;
}

static float
DistanceFromPlayer(const CVector2D &w)
{
	return (w - CVector2D(FindPlayerCoors())).Magnitude();
}

static void
HandleTap(float sx, float sy)
{
	// Nearest blip within 12 px.
	int best = -1;
	float bestDist = 12.0f * 12.0f;
	for(int i = 0; i < NUMRADARBLIPS; i++){
		const sRadarTrace &t = CRadar::ms_RadarTrace[i];
		if(!t.m_bInUse || t.m_eBlipDisplay == BLIP_DISPLAY_NEITHER ||
		   t.m_eBlipDisplay == BLIP_DISPLAY_MARKER_ONLY)
			continue;
		CVector2D w;
		if(!BlipWorldPosition(i, w))
			continue;
		CVector2D s = WorldToScreen(w);
		float d = (s.x - sx) * (s.x - sx) + (s.y - sy) * (s.y - sy);
		if(d < bestDist){
			bestDist = d;
			best = i;
		}
	}

	const int waypointIndex = WaypointActive() ?
		CRadar::GetActualBlipArrayIndex(CRadar::TargetMarkerId) : -1;
	if(best != -1 && best == waypointIndex){
		ClearWaypoint();	// tapping the waypoint removes it
		wchar t[24];
		AsciiToUnicode("Waypoint removed", t);
		ShowLabel(t, -1.0f);
		return;
	}
	if(best != -1){
		const sRadarTrace &t = CRadar::ms_RadarTrace[best];
		int sprite = t.m_eRadarSprite;
		if(sprite == RADAR_SPRITE_NONE)
			sprite = (t.m_eBlipType == BLIP_COORD || t.m_eBlipType == BLIP_CONTACT_POINT) ?
				RADAR_SPRITE_COORD_BLIP : RADAR_SPRITE_ENTITY_BLIP;
		CVector2D w;
		BlipWorldPosition(best, w);
		ShowLabel(CRadar::GetLegendText(sprite), DistanceFromPlayer(w));
		return;
	}

	CVector2D w = ScreenToWorld(sx, sy);
	if(w.x < -2400.0f || w.x > 1600.0f || w.y < -2000.0f || w.y > 2000.0f)
		return;	// outside the map
	SetWaypoint(w.x, w.y);
	wchar t[24];
	AsciiToUnicode("Waypoint", t);
	ShowLabel(t, DistanceFromPlayer(w));
}

static void
Press(Button b)
{
	switch(b){
	case BUTTON_MAP:
		sOpen = true;
		sCentre = CVector2D(FindPlayerCoors());
		break;
	case BUTTON_CLOSE: Close(); break;
	case BUTTON_ZOOM_IN: sRange = Max(kMinRange, sRange * 0.6f); break;
	case BUTTON_ZOOM_OUT: sRange = Min(kMaxRange, sRange / 0.6f); break;
	case BUTTON_CENTRE: sCentre = CVector2D(FindPlayerCoors()); break;
	case BUTTON_CLEAR: ClearWaypoint(); break;
	default: break;
	}
}

static Button
ButtonAt(const touchPosition &t)
{
	if(!sOpen)
		return Inside(kMapButton, t) ? BUTTON_MAP : BUTTON_NONE;
	if(Inside(kCloseButton, t)) return BUTTON_CLOSE;
	if(Inside(kZoomInButton, t)) return BUTTON_ZOOM_IN;
	if(Inside(kZoomOutButton, t)) return BUTTON_ZOOM_OUT;
	if(Inside(kCentreButton, t)) return BUTTON_CENTRE;
	if(WaypointActive() && Inside(kClearButton, t)) return BUTTON_CLEAR;
	return BUTTON_NONE;
}

bool
HandleTouch(u32 held, u32 down, u32 up)
{
	if(!CanShow()){
		sTouching = sDragging = sConsumingPress = false;
		return false;
	}

	if(down & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		Button b = ButtonAt(t);
		// Closed map: only a press on the MAP button belongs to us.
		if(!sOpen && b == BUTTON_NONE){
			sConsumingPress = false;
			return false;
		}
		sConsumingPress = true;
		sTouching = true;
		sDragging = false;
		sPressed = b;
		sStart = sLast = t;
		return true;
	}

	if(!sConsumingPress)
		return false;

	if(held & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		if(sOpen && sPressed == BUTTON_NONE){
			const int dx = t.px - sStart.px, dy = t.py - sStart.py;
			if(!sDragging && (dx * dx + dy * dy) > kTapSlop * kTapSlop)
				sDragging = true;
			if(sDragging){
				sCentre.x -= (float)(t.px - sLast.px) / kPixelsPerUnit * sRange;
				sCentre.y += (float)(t.py - sLast.py) / kPixelsPerUnit * sRange;
				sCentre.x = clamp(sCentre.x, -2400.0f, 1600.0f);
				sCentre.y = clamp(sCentre.y, -2000.0f, 2000.0f);
			}
		}
		sLast = t;
		return true;
	}

	if(up & KEY_TOUCH){
		// hidTouchRead is zero on release; use the last held position.
		if(sPressed != BUTTON_NONE){
			if(ButtonAt(sLast) == sPressed)
				Press(sPressed);
		}else if(sOpen && !sDragging){
			HandleTap(sStart.px, sStart.py);
		}
		sTouching = sDragging = false;
		sPressed = BUTTON_NONE;
		sConsumingPress = false;
		return true;
	}
	return sTouching;
}

/* ---- GPS ---- */
static void
UpdateRoute(void)
{
	const uint32 frame = CTimer::GetFrameCounter();
	if(frame == sRouteFrame)
		return;
	sRouteFrame = frame;

	if(!WaypointActive()){
		sRouteCount = 0;
		sRouteFailed = false;
		return;
	}
	const CVector player = FindPlayerCoors();
	const CVector target = CRadar::TargetMarkerPos;
	if((CVector2D(player) - CVector2D(target)).Magnitude() < 20.0f){
		ClearWaypoint();	// arrived
		return;
	}

	const uint32 now = CTimer::GetTimeInMilliseconds();
	const bool targetMoved = (target - sRouteTarget).MagnitudeSqr() > 1.0f;
	const bool playerMoved = (player - sRouteFrom).MagnitudeSqr() > 15.0f * 15.0f;
	if(!targetMoved && !(playerMoved && now - sRouteTime > 1000) && sRouteTime != 0)
		return;

	sRouteTime = now ? now : 1;
	sRouteTarget = target;
	sRouteFrom = player;
	sRouteCount = 0;
	sRouteFailed = true;
	/* DoPathSearch clears visited nodes through a 6525-entry list.  Car nodes
	 * only link to car nodes, so the search is bounded by their count. */
	if(ThePaths.m_numCarPathNodes <= 0 || ThePaths.m_numCarPathNodes > 6400)
		return;

	static CPathNode *nodes[MAX_ROUTE_NODES];
	int16 numNodes = 0;
	float dist = 0.0f;
	ThePaths.DoPathSearch(PATH_CAR, player, -1, target, nodes, &numNodes,
	                      MAX_ROUTE_NODES, nil, &dist, 999999.88f, -1);
	if(numNodes <= 0)
		return;
	sRoute[sRouteCount++] = CVector2D(player);
	for(int i = 0; i < numNodes; i++)
		sRoute[sRouteCount++] = CVector2D(nodes[i]->GetPosition());
	sRoute[sRouteCount++] = CVector2D(target);
	sRouteFailed = false;
}

/* Uses the radar transform currently set up (radar or open map). */
static void
DrawRoute(float width)
{
	UpdateRoute();
	if(sRouteCount < 2)
		return;
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	const CRGBA colour(255, 105, 190, 230);
	CVector2D prev;
	bool havePrev = false;
	for(int i = 0; i < sRouteCount; i++){
		CVector2D radar, screen;
		CRadar::TransformRealWorldPointToRadarSpace(radar, sRoute[i]);
		CRadar::TransformRadarPointToScreenSpace(screen, radar);
		if(havePrev){
			const bool offscreen =
				(prev.x < 0.0f && screen.x < 0.0f) || (prev.x > 320.0f && screen.x > 320.0f) ||
				(prev.y < 0.0f && screen.y < 0.0f) || (prev.y > 240.0f && screen.y > 240.0f);
			CVector2D d = screen - prev;
			const float len = d.Magnitude();
			if(!offscreen && len > 0.5f){
				const float nx = -d.y / len * width, ny = d.x / len * width;
				CSprite2d::Draw2DPolygon(prev.x + nx, prev.y + ny, prev.x - nx, prev.y - ny,
				                         screen.x + nx, screen.y + ny, screen.x - nx, screen.y - ny,
				                         colour);
			}
		}
		prev = screen;
		havePrev = true;
	}
}

void
DrawRouteOnRadar(void)
{
	DrawRoute(1.5f);
}

static void
SetupFont(float scale)
{
	CFont::SetBackgroundOff();
	CFont::SetJustifyOff();
	CFont::SetRightJustifyOff();
	CFont::SetCentreOn();
	CFont::SetCentreSize(320.0f);
	CFont::SetPropOn();
	CFont::SetFontStyle(FONT_STANDARD);
	CFont::SetScale(scale, scale * 1.5f);
	CFont::SetDropShadowPosition(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::SetColor(CRGBA(255, 255, 255, 255));
}

static void
DrawButton(const CRect &r, const char *text, bool pressed)
{
	CSprite2d::DrawRect(r, pressed ? CRGBA(255, 105, 190, 230) : CRGBA(8, 10, 16, 200));
	CSprite2d::DrawRect(CRect(r.left, r.bottom - 2.0f, r.right, r.bottom), CRGBA(255, 105, 190, 230));
	wchar wtext[16];
	AsciiToUnicode(text, wtext);
	CFont::PrintString((r.left + r.right) * 0.5f, r.top + (r.bottom - r.top) * 0.5f - 7.0f, wtext);
}

void
DrawMapButton(void)
{
	if(!CanShow())
		return;
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	SetupFont(0.42f);
	DrawButton(kMapButton, WaypointActive() ? "MAP*" : "MAP", sPressed == BUTTON_MAP);
	CFont::DrawFonts();
}

void
DrawFullMap(void)
{
	CSprite2d::DrawRect(CRect(0.0f, 0.0f, 320.0f, 240.0f), CRGBA(103, 164, 218, 255));

	// Draw with the game's pause-map behaviour (north up, every blip, "you are
	// here" marker), but through the lower-screen transform.
	const bool oldMenuMap = FrontEndMenuManager.m_bMenuMapActive;
	FrontEndMenuManager.m_bMenuMapActive = true;
	CRadar::m_bBottomTouchMap = true;
	CRadar::CalculateCachedSinCos();
	vec2DRadarOrigin = sCentre;
	CRadar::m_radarRange = sRange;

	CRadar::DrawBottomTouchMapTiles();
	DrawRoute(2.0f);
	CRadar::DrawBlips();
	{
		// Player arrow, north up (the radar's arrow formula with heading 0).
		CVector2D radar, screen;
		CRadar::TransformRealWorldPointToRadarSpace(radar, CVector2D(FindPlayerCoors()));
		CRadar::TransformRadarPointToScreenSpace(screen, radar);
		CRadar::DrawRotatingRadarSprite(&CRadar::CentreSprite, screen.x, screen.y,
			FindPlayerHeading() - PI, 255);
	}

	CRadar::m_bBottomTouchMap = false;
	FrontEndMenuManager.m_bMenuMapActive = oldMenuMap;

	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	SetupFont(0.42f);
	DrawButton(kCloseButton, "X", sPressed == BUTTON_CLOSE);
	DrawButton(kZoomInButton, "+", sPressed == BUTTON_ZOOM_IN);
	DrawButton(kZoomOutButton, "-", sPressed == BUTTON_ZOOM_OUT);
	DrawButton(kCentreButton, "ME", sPressed == BUTTON_CENTRE);
	if(WaypointActive())
		DrawButton(kClearButton, "CLR", sPressed == BUTTON_CLEAR);

	// Bottom strip: tapped blip, or route status.
	wchar status[64];
	const wchar *line = nil;
	if(CTimer::GetTimeInMilliseconds() < sLabelUntil)
		line = sLabel;
	else if(WaypointActive()){
		char ascii[48];
		if(sRouteFailed)
			sprintf(ascii, "No road route  %dm", (int)DistanceFromPlayer(CVector2D(CRadar::TargetMarkerPos)));
		else
			sprintf(ascii, "Waypoint  %dm", (int)DistanceFromPlayer(CVector2D(CRadar::TargetMarkerPos)));
		AsciiToUnicode(ascii, status);
		line = status;
	}else{
		AsciiToUnicode("Tap to set a waypoint, drag to move", status);
		line = status;
	}
	CSprite2d::DrawRect(CRect(0.0f, 218.0f, 320.0f, 240.0f), CRGBA(8, 10, 16, 190));
	SetupFont(0.40f);
	CFont::PrintString(160.0f, 221.0f, (wchar*)line);
	CFont::DrawFonts();
}

}

#endif
