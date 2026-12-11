#include "common.h"

#if defined(_3DS) && defined(ENABLE_3DS_BOTTOM_RADAR) && defined(MAP_ENHANCEMENTS)

#include "../../../common/3ds/BottomTouchMap.h"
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
#include "Clock.h"
#include "World.h"
#include "PlayerPed.h"
#include "Weapon.h"
#include "WeaponInfo.h"
#include "Wanted.h"

extern CVector2D vec2DRadarOrigin;

namespace BottomMap3DS
{
using namespace BottomTouchMap;

/* Vice City spans roughly x -2400..1600, y -2000..2000. */
static const float kWorldMinX = -2400.0f, kWorldMaxX = 1600.0f;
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

/* ---- HUD screen (map closed) ---- */
enum { HUD_NONE = -1, HUD_MAP, HUD_ZOOM_IN, HUD_ZOOM_OUT, HUD_WEAPON, NUM_HUD_BUTTONS };
static const Box kHudButtons[NUM_HUD_BUTTONS] = {
	{   4.0f, 217.0f,  58.0f, 238.0f },	// MAP
	{   4.0f, 128.0f,  32.0f, 156.0f },	// +
	{   4.0f, 162.0f,  32.0f, 190.0f },	// -
	{ 258.0f, 176.0f, 318.0f, 236.0f },	// weapon
};
static int sHudPressed = HUD_NONE;
static int sHudX, sHudY;
static float sHudRange = 220.0f;
static bool sCycleWeapon;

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

	float wx, wy;
	ScreenToWorld(m, sx, sy, wx, wy);
	if(wx < kWorldMinX || wx > kWorldMaxX || wy < kWorldMinY || wy > kWorldMaxY)
		return;	// outside the map
	SetWaypoint(wx, wy);
	ShowAsciiLabel("Waypoint", DistanceFromPlayer(CVector2D(wx, wy)));
}

static int
HudButtonAt(int x, int y)
{
	for(int i = 0; i < NUM_HUD_BUTTONS; i++)
		if(kHudButtons[i].Contains(x, y))
			return i;
	return HUD_NONE;
}

static bool
HandleHudTouch(u32 held, u32 down, u32 up)
{
	if(down & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		sHudX = t.px;
		sHudY = t.py;
		sHudPressed = HudButtonAt(sHudX, sHudY);
		return sHudPressed != HUD_NONE;
	}
	if(sHudPressed == HUD_NONE)
		return false;
	if(held & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		sHudX = t.px;
		sHudY = t.py;
	}else{
		// Act on release, only if still on the same button.
		if((up & KEY_TOUCH) && HudButtonAt(sHudX, sHudY) == sHudPressed){
			if(sHudPressed == HUD_ZOOM_IN)
				sHudRange = Max(sHudRange * 0.75f, 150.0f);
			else if(sHudPressed == HUD_ZOOM_OUT)
				sHudRange = Min(sHudRange / 0.75f, 350.0f);
			else if(sHudPressed == HUD_WEAPON)
				sCycleWeapon = true;
			else{
				State &m = Map();
				const CVector p = FindPlayerCoors();
				ApplyButton(m, BUTTON_MAP, p.x, p.y);
				if(!m.open){
					m.open = true;
					m.centreX = p.x;
					m.centreY = p.y;
				}
			}
		}
		sHudPressed = HUD_NONE;
	}
	return true;
}

bool
CycleWeaponTapped(void)
{
	return sCycleWeapon;
}

bool
HandleTouch(u32 held, u32 down, u32 up)
{
	State &m = Map();
	sCycleWeapon = false;
	if(!CanShow()){
		m.touching = m.dragging = m.consuming = false;
		sHudPressed = HUD_NONE;
		return false;
	}
	if(!m.open)
		return HandleHudTouch(held, down, up);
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
		if(!t.m_bInUse || t.m_bShortRange || t.m_eRadarSprite != RADAR_SPRITE_NONE ||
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
	CFont::SetFontStyle(FONT_STANDARD);
	CFont::SetScale(scale, scale * 1.5f);
	CFont::SetDropShadowPosition(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::SetColor(CRGBA(255, 255, 255, 255));
}

static void
RoundShape(float l, float t, float r, float b, const CRGBA &colour)
{
    static const float inset[5] = { 5.0f, 3.0f, 2.0f, 1.0f, 1.0f };
    for(int i = 0; i < 5; i++){
        CSprite2d::DrawRect(CRect(l + inset[i], t + i, r - inset[i], t + i + 1), colour);
        CSprite2d::DrawRect(CRect(l + inset[i], b - i - 1, r - inset[i], b - i), colour);
    }
    CSprite2d::DrawRect(CRect(l, t + 5.0f, r, b - 5.0f), colour);
}

void
RoundBox(float l, float t, float r, float b, const CRGBA &fill, const CRGBA &edge)
{
    RoundShape(l, t, r, b, edge);
    RoundShape(l + 2.0f, t + 2.0f, r - 2.0f, b - 2.0f, fill);
}

static void
DrawButton(const Box &b, const char *text, bool pressed)
{
	const CRect r(b.left, b.top, b.right, b.bottom);
	RoundBox(r.left, r.top, r.right, r.bottom,
        pressed ? CRGBA(255, 105, 190, 255) : CRGBA(8, 10, 16, 255), CRGBA(255, 105, 190, 255));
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

/* The icon key: one row per icon on the map now (sprite and the game's legend
 * text), dark panel on the left, scrolled by dragging inside it. */
static void
DrawLegendPanel(void)
{
	State &m = Map();
	const float rowH = 17.0f, top = kLegendPanel.top + 4.0f;
	int rows[NUM_MAP_LEGENDS], n = 0;
	for(int i = 0; i < CRadar::MapLegendCounter && i < NUM_MAP_LEGENDS; i++){
		const int sprite = CRadar::MapLegendList[i];
		if(sprite == RADAR_SPRITE_NONE || CRadar::GetLegendText(sprite) == nil)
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
	CFont::SetFontStyle(FONT_STANDARD);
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
		if(sprite > RADAR_SPRITE_NONE){
			CRadar::RadarSprites[sprite]->Draw(CRect(x, y + 1.0f, x + sz, y + 1.0f + sz),
				CRGBA(255, 255, 255, 255));
		}else{
			const CRGBA c = sprite == RADAR_SPRITE_COORD_BLIP ? CRadar::ArrowBlipColour1 :
				CRadar::ArrowBlipColour2;
			CSprite2d::DrawRect(CRect(x + 2.0f, y + 3.0f, x + sz - 2.0f, y + sz - 1.0f), CRGBA(0, 0, 0, 255));
			CSprite2d::DrawRect(CRect(x + 3.0f, y + 4.0f, x + sz - 3.0f, y + sz - 2.0f),
				CRGBA(c.red, c.green, c.blue, 255));
		}
		CFont::PrintString(x + sz + 5.0f, y + 2.0f, CRadar::GetLegendText(sprite));
	}
	CFont::DrawFonts();
}

void
DrawFullMap(void)
{
	const State &m = Map();
	CSprite2d::DrawRect(CRect(0.0f, 0.0f, 320.0f, 240.0f), CRGBA(103, 164, 218, 255));

	// Draw with the game's pause-map behaviour (north up, every blip, "you are
	// here" marker), but through the lower-screen transform.
	const bool oldMenuMap = FrontEndMenuManager.m_bMenuMapActive;
	FrontEndMenuManager.m_bMenuMapActive = true;
	CRadar::m_bBottomTouchMap = true;
	CRadar::CalculateCachedSinCos();
	vec2DRadarOrigin = CVector2D(m.centreX, m.centreY);
	CRadar::m_radarRange = m.range;

	CRadar::DrawBottomTouchMapTiles();
	DrawRoute(2.0f);
	// The legend lists what this frame's map draws: DrawRadarSprite and
	// DrawBlips add each icon while m_bMenuMapActive is set.
	for(int i = 0; i < NUM_MAP_LEGENDS; i++)
		CRadar::MapLegendList[i] = RADAR_SPRITE_NONE;
	CRadar::MapLegendCounter = 0;
	CRadar::MapLegendList[CRadar::MapLegendCounter++] = RADAR_SPRITE_MAP_HERE;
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

static void
HudText(float x, float y, float scale, int16 style, const CRGBA &colour, const char *ascii)
{
	wchar text[40];
	AsciiToUnicode(ascii, text);
	SetupFont(scale);
	CFont::SetFontStyle(style);
	CFont::SetColor(colour);
	CFont::PrintString(x, y, text);
}

static const char *kWeaponNames[] = {
	"UNARMED", "BRASS KNUCKLES", "SCREWDRIVER", "GOLF CLUB", "NIGHTSTICK", "KNIFE",
	"BASEBALL BAT", "HAMMER", "CLEAVER", "MACHETE", "KATANA", "CHAINSAW", "GRENADE",
	"REMOTE GRENADE", "TEAR GAS", "MOLOTOV", "ROCKET", "PISTOL", "PYTHON", "SHOTGUN",
	"SPAS 12", "STUBBY", "TEC 9", "UZI", "INGRAM", "MP5", "M4", "RUGER", "SNIPER",
	"LASER SCOPE", "ROCKET LAUNCHER", "FLAMETHROWER", "M60", "MINIGUN", "DETONATOR",
	"HELI CANNON", "CAMERA",
};

void
DrawHud(void)
{
	if(!CanShow())
		return;
	CPlayerPed *player = FindPlayerPed();
	const CVector pos = FindPlayerCoors();
	const CRGBA pink(255, 105, 190, 230), panel(8, 10, 16, 190), white(255, 255, 255, 255);

	CSprite2d::DrawRect(CRect(0.0f, 0.0f, 320.0f, 240.0f), CRGBA(103, 164, 218, 255));

	// North-up map that follows the player.
	const bool oldMenuMap = FrontEndMenuManager.m_bMenuMapActive;
	FrontEndMenuManager.m_bMenuMapActive = true;
	CRadar::m_bBottomTouchMap = true;
	CRadar::CalculateCachedSinCos();
	vec2DRadarOrigin = CVector2D(pos);
	CRadar::m_radarRange = sHudRange;
	CRadar::StreamRadarSections(pos);	// also frees far tiles
	CRadar::DrawBottomTouchMapTiles();
	DrawRoute(2.0f);
	for(int i = 0; i < NUM_MAP_LEGENDS; i++)
		CRadar::MapLegendList[i] = RADAR_SPRITE_NONE;
	CRadar::MapLegendCounter = 0;
	CRadar::DrawBlips();
	{
		CVector2D radar, screen;
		CRadar::TransformRealWorldPointToRadarSpace(radar, CVector2D(pos));
		CRadar::TransformRadarPointToScreenSpace(screen, radar);
		CRadar::DrawRotatingRadarSprite(&CRadar::CentreSprite, screen.x, screen.y,
			FindPlayerHeading() - PI, 255);
	}
	CRadar::m_bBottomTouchMap = false;
	FrontEndMenuManager.m_bMenuMapActive = oldMenuMap;

	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);

	// Panels and buttons.
	RoundBox(220.0f, 2.0f, 318.0f, 60.0f, CRGBA(8, 10, 16, 255), pink);
	RoundBox(62.0f, 215.0f, 256.0f, 239.0f, CRGBA(8, 10, 16, 255), pink);
	SetupFont(0.42f);
	DrawButton(kHudButtons[HUD_MAP], WaypointActive() ? "MAP*" : "MAP", sHudPressed == HUD_MAP);
	DrawButton(kHudButtons[HUD_ZOOM_IN], "+", sHudPressed == HUD_ZOOM_IN);
	DrawButton(kHudButtons[HUD_ZOOM_OUT], "-", sHudPressed == HUD_ZOOM_OUT);
	RoundBox(4.0f, 4.0f, 26.0f, 26.0f, CRGBA(8, 10, 16, 255), pink);
	HudText(15.0f, 7.0f, 0.52f, FONT_STANDARD, white, "N");

	char ascii[40];
	sprintf(ascii, "$%07d", CWorld::Players[CWorld::PlayerInFocus].m_nVisibleMoney);
	HudText(269.0f, 5.0f, 0.48f, FONT_HEADING, CRGBA(0, 207, 133, 255), ascii);
	const int wanted = player->m_pWanted->GetWantedLevel();
	for(int i = 0; i < 6; i++)
		HudText(232.0f + 15.0f * i, 23.0f, 0.50f, FONT_STANDARD,
			i < wanted ? pink : CRGBA(90, 90, 100, 255), ">");
	sprintf(ascii, "%02d:%02d", CClock::GetHours(), CClock::GetMinutes());
	HudText(269.0f, 40.0f, 0.46f, FONT_HEADING, white, ascii);

	HudText(74.0f, 219.0f, 0.46f, FONT_HEADING, CRGBA(125, 195, 255, 255), "<");
	sprintf(ascii, "%d", (int)(player->m_fArmour + 0.5f));
	HudText(96.0f, 219.0f, 0.46f, FONT_HEADING, white, ascii);
	HudText(124.0f, 219.0f, 0.46f, FONT_HEADING, pink, "{");
	sprintf(ascii, "%d", (int)(player->m_fHealth + 0.5f));
	HudText(147.0f, 219.0f, 0.46f, FONT_HEADING, white, ascii);

	CWeapon *weapon = player->GetWeapon();
	const int type = weapon->m_eWeaponType;
	const char *name = type >= 0 && type < (int)ARRAY_SIZE(kWeaponNames) ? kWeaponNames[type] : "";
	HudText(210.0f, 220.0f, 0.34f, FONT_STANDARD, white, name);
	// Slots 0 and 1 (unarmed, melee) have no meaningful ammo.
	if(CWeaponInfo::GetWeaponInfo(weapon->m_eWeaponType)->m_nWeaponSlot > 1 &&
	   weapon->m_eWeaponType != WEAPONTYPE_DETONATOR){
		sprintf(ascii, "%d / %d", weapon->m_nAmmoInClip,
			weapon->m_nAmmoTotal - weapon->m_nAmmoInClip);
		HudText(210.0f, 202.0f, 0.38f, FONT_STANDARD, pink, ascii);
	}
	CFont::DrawFonts();
}

}

#endif
