#include "common.h"

#if defined(_3DS) && defined(ENABLE_3DS_BOTTOM_RADAR)

#include "../../../common/3ds/BottomTouchMap.h"
#include "BottomMap3DS.h"
#include "Radar.h"
#include "Sprite2d.h"
#include "Font.h"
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
using namespace BottomTouchMap;

/* Liberty City radar tiles cover -2000..2000 on both axes. */
static const float kWorldMinX = -2000.0f, kWorldMaxX = 2000.0f;
static const float kWorldMinY = -2000.0f, kWorldMaxY = 2000.0f;

static State sMap;
static bool sMapInit;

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
static bool sRouteToWaypoint;     // else to a mission blip
static CRGBA sRouteColour(255, 105, 190, 230);
static CVector sRouteGoal;        // current route target (for the status strip)

static State &
Map(void)
{
	if(!sMapInit){
		Init(sMap, kWorldMinX, kWorldMaxX, kWorldMinY, kWorldMaxY);
		sMap.legendButton = true;	// the KEY button: an icon legend
		sMapInit = true;
	}
	return sMap;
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
	return Map().open && CanShow();
}

void
Close(void)
{
	BottomTouchMap::Close(Map());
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

static bool
BlipWorldPosition3D(int i, CVector &out)
{
	const sRadarTrace &t = CRadar::ms_RadarTrace[i];
	CEntity *e = nil;
	switch(t.m_eBlipType){
	case BLIP_CAR: e = CPools::GetVehiclePool()->GetAt(t.m_nEntityHandle); break;
	case BLIP_CHAR: e = CPools::GetPedPool()->GetAt(t.m_nEntityHandle); break;
	case BLIP_OBJECT: e = CPools::GetObjectPool()->GetAt(t.m_nEntityHandle); break;
	case BLIP_COORD:
	case BLIP_CONTACT_POINT:
		out = t.m_vecPos;
		return true;
	default:
		return false;
	}
	if(e == nil)
		return false;
	out = e->GetPosition();
	return true;
}

static bool
BlipWorldPosition(int i, CVector2D &out)
{
	CVector p;
	if(!BlipWorldPosition3D(i, p))
		return false;
	out = CVector2D(p);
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

static void
ShowAsciiLabel(const char *text, float distance)
{
	wchar w[40];
	AsciiToUnicode(text, w);
	ShowLabel(w, distance);
}

/* GTA III's text has no map-legend entries; short English names instead. */
static const char *
BlipName(const sRadarTrace &t)
{
	switch(t.m_eRadarSprite){
	case RADAR_SPRITE_ASUKA: return "Asuka";
	case RADAR_SPRITE_BOMB: return "Bomb shop";
	case RADAR_SPRITE_CAT: return "Catalina";
	case RADAR_SPRITE_DON: return "Donald Love";
	case RADAR_SPRITE_EIGHT: return "8-Ball";
	case RADAR_SPRITE_EL: return "El Burro";
	case RADAR_SPRITE_JOEY: return "Joey";
	case RADAR_SPRITE_KENJI: return "Kenji";
	case RADAR_SPRITE_LUIGI: return "Luigi";
	case RADAR_SPRITE_RAY: return "Ray";
	case RADAR_SPRITE_SAL: return "Salvatore";
	case RADAR_SPRITE_SAVE: return "Safehouse";
	case RADAR_SPRITE_SPRAY: return "Pay 'n' Spray";
	case RADAR_SPRITE_TONY: return "Toni";
	case RADAR_SPRITE_WEAPON: return "Ammu-Nation";
	case RADAR_SPRITE_NONE:
		return (t.m_eBlipType == BLIP_COORD || t.m_eBlipType == BLIP_CONTACT_POINT) ?
			"Destination" : "Target";
	default: return "Contact";
	}
}

static float
DistanceFromPlayer(const CVector2D &w)
{
	return (w - CVector2D(FindPlayerCoors())).Magnitude();
}

static void
HandleTap(float sx, float sy)
{
	const State &m = Map();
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
		float bx, by;
		WorldToScreen(m, w.x, w.y, bx, by);
		const float d = (bx - sx) * (bx - sx) + (by - sy) * (by - sy);
		if(d < bestDist){
			bestDist = d;
			best = i;
		}
	}

	const int waypointIndex = WaypointActive() ?
		CRadar::GetActualBlipArrayIndex(CRadar::TargetMarkerId) : -1;
	if(best != -1 && best == waypointIndex){
		ClearWaypoint();	// tapping the waypoint removes it
		ShowAsciiLabel("Waypoint removed", -1.0f);
		return;
	}
	if(best != -1){
		CVector2D w;
		BlipWorldPosition(best, w);
		ShowAsciiLabel(BlipName(CRadar::ms_RadarTrace[best]), DistanceFromPlayer(w));
		return;
	}

	float wx, wy;
	ScreenToWorld(m, sx, sy, wx, wy);
	if(wx < kWorldMinX || wx > kWorldMaxX || wy < kWorldMinY || wy > kWorldMaxY)
		return;	// outside the map
	SetWaypoint(wx, wy);
	ShowAsciiLabel("Waypoint", DistanceFromPlayer(CVector2D(wx, wy)));
}

bool
HandleTouch(u32 held, u32 down, u32 up)
{
	State &m = Map();
	if(!CanShow()){
		m.touching = m.dragging = m.consuming = false;
		return false;
	}
	Event ev;
	const bool consumed = BottomTouchMap::HandleTouch(m, held, down, up, WaypointActive(), ev);
	if(ev.type == EVENT_BUTTON){
		if(ev.button == BUTTON_CLEAR)
			ClearWaypoint();
		else{
			const CVector p = FindPlayerCoors();
			ApplyButton(m, ev.button, p.x, p.y);
		}
	}else if(ev.type == EVENT_TAP)
		HandleTap((float)ev.x, (float)ev.y);
	return consumed;
}

/* ---- GPS ---- */

/* Route target: the player's waypoint, else the nearest mission blip (a
 * script blip without a sprite icon and not short-range: destinations,
 * target cars and people).  Mission blips use their own blip colour. */
static bool
FindRouteTarget(const CVector &player, CVector &target, CRGBA &colour, bool &toWaypoint)
{
	if(WaypointActive()){
		target = CRadar::TargetMarkerPos;
		colour = CRGBA(255, 105, 190, 230);
		toWaypoint = true;
		return true;
	}
	int best = -1;
	float bestDist = 1.0e12f;
	CVector bestPos;
	for(int i = 0; i < NUMRADARBLIPS; i++){
		const sRadarTrace &t = CRadar::ms_RadarTrace[i];
		if(!t.m_bInUse || t.m_eRadarSprite != RADAR_SPRITE_NONE ||
		   t.m_eBlipDisplay == BLIP_DISPLAY_NEITHER || t.m_eBlipDisplay == BLIP_DISPLAY_MARKER_ONLY)
			continue;
		CVector p;
		if(!BlipWorldPosition3D(i, p))
			continue;
		const float d = (CVector2D(p) - CVector2D(player)).MagnitudeSqr();
		if(d < 20.0f * 20.0f)
			continue;	// already there
		if(d < bestDist){
			bestDist = d;
			best = i;
			bestPos = p;
		}
	}
	if(best == -1)
		return false;
	// Same arguments the radar uses for the blip itself (it passes m_bDim).
	const uint32 c = CRadar::GetRadarTraceColour(CRadar::ms_RadarTrace[best].m_nColor,
		CRadar::ms_RadarTrace[best].m_bDim);
	colour = CRGBA((uint8)(c >> 24), (uint8)(c >> 16), (uint8)(c >> 8), 230);
	target = bestPos;
	toWaypoint = false;
	return true;
}

static void
UpdateRoute(void)
{
	const uint32 frame = CTimer::GetFrameCounter();
	if(frame == sRouteFrame)
		return;
	sRouteFrame = frame;

	const CVector player = FindPlayerCoors();
	if(WaypointActive() &&
	   (CVector2D(player) - CVector2D(CRadar::TargetMarkerPos)).Magnitude() < 20.0f)
		ClearWaypoint();	// arrived

	CVector target;
	CRGBA colour;
	bool toWaypoint;
	if(!FindRouteTarget(player, target, colour, toWaypoint)){
		sRouteCount = 0;
		sRouteFailed = false;
		return;
	}
	sRouteColour = colour;
	sRouteGoal = target;

	const uint32 now = CTimer::GetTimeInMilliseconds();
	// Mission targets can move (cars, people): treat >15 m like a new target,
	// but recompute at most once a second unless the target kind changed.
	const bool kindChanged = toWaypoint != sRouteToWaypoint;
	const bool targetJumped = (target - sRouteTarget).MagnitudeSqr() > 1.0f;
	const bool targetMoved = (target - sRouteTarget).MagnitudeSqr() > 15.0f * 15.0f;
	const bool playerMoved = (player - sRouteFrom).MagnitudeSqr() > 15.0f * 15.0f;
	const bool due = now - sRouteTime > 1000;
	const bool recompute = sRouteTime == 0 || kindChanged ||
		(toWaypoint && targetJumped) || (due && (playerMoved || targetMoved));
	if(!recompute)
		return;

	sRouteToWaypoint = toWaypoint;
	sRouteTime = now ? now : 1;
	sRouteTarget = target;
	sRouteFrom = player;
	sRouteCount = 0;
	sRouteFailed = true;
	/* DoPathSearch clears visited nodes through a 4995-entry list.  Car nodes
	 * only link to car nodes, so the search is bounded by their count. */
	if(ThePaths.m_numCarPathNodes <= 0 || ThePaths.m_numCarPathNodes > 4900)
		return;
	/* With no start node and no vehicle, III's DoPathSearch looks up a road
	 * object that can be nil and dereferences it; resolve the node here. */
	const int32 startNode = ThePaths.FindNodeClosestToCoors(player, PATH_CAR, 999999.88f);
	if(startNode < 0)
		return;

	static CPathNode *nodes[MAX_ROUTE_NODES];
	int16 numNodes = 0;
	float dist = 0.0f;
	ThePaths.DoPathSearch(PATH_CAR, player, startNode, target, nodes, &numNodes,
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
	const CRGBA colour = sRouteColour;
	CVector2D prev;
	for(int i = 0; i < sRouteCount; i++){
		CVector2D radar, screen;
		CRadar::TransformRealWorldPointToRadarSpace(radar, sRoute[i]);
		CRadar::TransformRadarPointToScreenSpace(screen, radar);
		if(i > 0 && !SegmentOffscreen(prev.x, prev.y, screen.x, screen.y)){
			CVector2D d = screen - prev;
			const float len = d.Magnitude();
			if(len > 0.5f){
				const float nx = -d.y / len * width, ny = d.x / len * width;
				CSprite2d::Draw2DPolygon(prev.x + nx, prev.y + ny, prev.x - nx, prev.y - ny,
				                         screen.x + nx, screen.y + ny, screen.x - nx, screen.y - ny,
				                         colour);
			}
		}
		prev = screen;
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
	CFont::SetFontStyle(FONT_BANK);
	CFont::SetScale(scale, scale * 1.5f);
	CFont::SetDropShadowPosition(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::SetColor(CRGBA(255, 255, 255, 255));
}

static void
DrawButton(const Box &b, const char *text, bool pressed)
{
	const CRect r(b.left, b.top, b.right, b.bottom);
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
	DrawButton(kMapButton, WaypointActive() ? "MAP*" : "MAP", Map().pressed == BUTTON_MAP);
	CFont::DrawFonts();
}

/* The icon key: one row per icon on the map now (sprite and its name),
 * dark panel on the left, scrolled by dragging inside it. */
static void
DrawLegendPanel(void)
{
	State &m = Map();
	const float rowH = 17.0f, top = kLegendPanel.top + 4.0f;
	int rows[RADAR_SPRITE_COUNT], n = 0;
	for(int i = 0; i < CRadar::BottomMapLegendCount; i++){
		const int sprite = CRadar::BottomMapLegend[i];
		if(sprite == RADAR_SPRITE_NONE || CRadar::BottomMapLegendName(sprite) == nil)
			continue;
		rows[n++] = sprite;
	}
	const float content = n * rowH + 8.0f;
	const float view = kLegendPanel.bottom - kLegendPanel.top;
	const float maxScroll = content > view ? content - view : 0.0f;
	if(m.legendScroll > maxScroll)
		m.legendScroll = maxScroll;

	CSprite2d::DrawRect(CRect(kLegendPanel.left, kLegendPanel.top, kLegendPanel.right, kLegendPanel.bottom),
		CRGBA(8, 10, 16, 205));
	CSprite2d::DrawRect(CRect(kLegendPanel.right - 2.0f, kLegendPanel.top, kLegendPanel.right,
		kLegendPanel.bottom), CRGBA(255, 105, 190, 230));
	if(maxScroll > 0.0f){
		// scroll bar
		const float barH = view * view / content;
		const float barY = kLegendPanel.top + (view - barH) * (m.legendScroll / maxScroll);
		CSprite2d::DrawRect(CRect(kLegendPanel.right - 6.0f, barY, kLegendPanel.right - 3.0f, barY + barH),
			CRGBA(255, 255, 255, 120));
	}

	CFont::SetBackgroundOff();
	CFont::SetCentreOff();
	CFont::SetRightJustifyOff();
	CFont::SetJustifyOff();
	CFont::SetPropOn();
	CFont::SetWrapx(kLegendPanel.right - 8.0f);
	CFont::SetFontStyle(FONT_BANK);
	CFont::SetScale(0.34f, 0.34f * 1.5f);
	CFont::SetDropShadowPosition(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::SetColor(CRGBA(255, 255, 255, 255));
	if(n == 0){
		wchar w[32];
		AsciiToUnicode("No icons on the map", w);
		CFont::PrintString(kLegendPanel.left + 6.0f, top + 2.0f, w);
	}
	for(int i = 0; i < n; i++){
		const float y = top + i * rowH - m.legendScroll;
		if(y < kLegendPanel.top || y + rowH > kLegendPanel.bottom)
			continue;	// rows are drawn whole or not at all
		const int sprite = rows[i];
		const float x = kLegendPanel.left + 5.0f, sz = 13.0f;
		CRadar::RadarSprites[sprite]->Draw(CRect(x, y + 1.0f, x + sz, y + 1.0f + sz), CRGBA(255, 255, 255, 255));
		wchar name[32];
		AsciiToUnicode(CRadar::BottomMapLegendName(sprite), name);
		CFont::PrintString(x + sz + 5.0f, y + 2.0f, name);
	}
	CFont::DrawFonts();
}

void
DrawFullMap(void)
{
	const State &m = Map();
	CSprite2d::DrawRect(CRect(0.0f, 0.0f, 320.0f, 240.0f), CRGBA(103, 164, 218, 255));

	// m_bBottomTouchMap makes the radar draw north up with every blip
	// unclamped, through the lower-screen transform.
	CRadar::m_bBottomTouchMap = true;
	CRadar::CalculateCachedSinCos();
	vec2DRadarOrigin = CVector2D(m.centreX, m.centreY);
	CRadar::m_radarRange = m.range;

	CRadar::DrawBottomTouchMapTiles();
	DrawRoute(2.0f);
	// the legend lists what this frame's map draws (DrawRadarSprite adds them)
	CRadar::BottomMapLegendCount = 0;
	CRadar::BottomMapLegend[CRadar::BottomMapLegendCount++] = RADAR_SPRITE_CENTRE;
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

	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	SetupFont(0.42f);
	DrawButton(kCloseButton, "X", m.pressed == BUTTON_CLOSE);
	DrawButton(kZoomInButton, "+", m.pressed == BUTTON_ZOOM_IN);
	DrawButton(kZoomOutButton, "-", m.pressed == BUTTON_ZOOM_OUT);
	DrawButton(kCentreButton, "ME", m.pressed == BUTTON_CENTRE);
	if(WaypointActive())
		DrawButton(kClearButton, "CLR", m.pressed == BUTTON_CLEAR);
	DrawButton(kLegendButton, "KEY", m.pressed == BUTTON_LEGEND || m.legendOpen);
	CFont::DrawFonts();
	if(m.legendOpen)
		DrawLegendPanel();

	// Bottom strip: tapped blip, or route status.
	wchar status[64];
	const wchar *line;
	if(CTimer::GetTimeInMilliseconds() < sLabelUntil)
		line = sLabel;
	else if(sRouteCount > 0 || sRouteFailed){
		char ascii[48];
		const int metres = (int)DistanceFromPlayer(CVector2D(sRouteGoal));
		sprintf(ascii, "%s%s  %dm", sRouteToWaypoint ? "Waypoint" : "Mission",
			sRouteFailed ? ": no road route" : "", metres);
		AsciiToUnicode(ascii, status);
		line = status;
	}else{
		AsciiToUnicode("Tap to set a waypoint, drag to move", status);
		line = status;
	}
	CSprite2d::DrawRect(CRect(kStatusStrip.left, kStatusStrip.top, kStatusStrip.right,
		kStatusStrip.bottom), CRGBA(8, 10, 16, 190));
	SetupFont(0.40f);
	CFont::PrintString(160.0f, 221.0f, (wchar*)line);
	CFont::DrawFonts();
}

}

#endif
