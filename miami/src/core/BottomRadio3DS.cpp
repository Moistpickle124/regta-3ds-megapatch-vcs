#include "common.h"

#if defined(_3DS) && defined(ENABLE_3DS_BOTTOM_RADAR) && defined(MAP_ENHANCEMENTS)

#include "../../../common/3ds/BottomTouchMap.h"
#include "BottomRadio3DS.h"
#include "BottomMap3DS.h"
#include "Sprite2d.h"
#include "Font.h"
#include "Frontend.h"
#include "Lists.h"
#include "PlayerInfo.h"
#include "Camera.h"
#include "CutsceneMgr.h"
#include "Hud.h"
#include "audio_enums.h"
#include "MusicManager.h"

namespace BottomRadio3DS
{
using BottomTouchMap::Box;

enum { NUM_BUTTONS = 11, ID_CLOSE = NUM_BUTTONS - 1, ID_OPEN = NUM_BUTTONS, ID_NONE = -1 };

/* Bottom-left, below the camera touch pad (which ends at y 222). */
static const Box kOpenButton = { 4.0f, 222.0f, 64.0f, 239.0f };

static const struct { const char *name; uint32 station; Box box; } kButtons[NUM_BUTTONS] = {
	{ "FLASH FM",  FLASH_FM,        {   6.0f,  40.0f, 106.0f,  86.0f } },
	{ "WAVE 103",  WAVE,            { 110.0f,  40.0f, 210.0f,  86.0f } },
	{ "V-ROCK",    V_ROCK,          { 214.0f,  40.0f, 314.0f,  86.0f } },
	{ "EMOTION",   EMOTION,         {   6.0f,  90.0f, 106.0f, 136.0f } },
	{ "FEVER 105", FEVER,           { 110.0f,  90.0f, 210.0f, 136.0f } },
	{ "WILDSTYLE", WILDSTYLE,       { 214.0f,  90.0f, 314.0f, 136.0f } },
	{ "ESPANTOSO", RADIO_ESPANTOSO, {   6.0f, 140.0f, 106.0f, 186.0f } },
	{ "K-CHAT",    KCHAT,           { 110.0f, 140.0f, 210.0f, 186.0f } },
	{ "VCPR",      VCPR,            { 214.0f, 140.0f, 314.0f, 186.0f } },
	{ "RADIO OFF", RADIO_OFF,       {  80.0f, 196.0f, 240.0f, 232.0f } },
	{ "X",         0,               { 280.0f,   4.0f, 316.0f,  32.0f } },
};

static bool sOpen, sTouching;
static int sPressed = ID_NONE;
static int sLastX, sLastY;

static bool
CanShow(void)
{
	return !FrontEndMenuManager.m_bMenuActive && !FrontEndMenuManager.m_bGameNotLoaded &&
	       !TheCamera.m_WideScreenOn && !CCutsceneMgr::IsCutsceneProcessing() &&
	       CHud::m_Wants_To_Draw_Hud && FindPlayerPed() != nil &&
	       MusicManager.PlayerInCar();
}

bool
IsOpen(void)
{
	return sOpen && CanShow();
}

static int
ButtonAt(int x, int y)
{
	if(!sOpen)
		return kOpenButton.Contains(x, y) ? ID_OPEN : ID_NONE;
	for(int i = 0; i < NUM_BUTTONS; i++)
		if(kButtons[i].box.Contains(x, y))
			return i;
	return ID_NONE;
}

bool
HandleTouch(u32 held, u32 down, u32 up)
{
	if(!CanShow() || BottomMap3DS::IsOpen()){
		sOpen = sTouching = false;
		sPressed = ID_NONE;
		return false;
	}
	if(down & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		sLastX = t.px;
		sLastY = t.py;
		sPressed = ButtonAt(t.px, t.py);
		sTouching = sOpen || sPressed == ID_OPEN;
		return sTouching;
	}
	if(!sTouching)
		return sOpen;
	if(held & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		sLastX = t.px;
		sLastY = t.py;
	}else if(up & KEY_TOUCH){
		/* Act on release, only if the stylus is still on the same button. */
		if(sPressed != ID_NONE && ButtonAt(sLastX, sLastY) == sPressed){
			if(sPressed == ID_OPEN){
				sOpen = true;
			}else if(sPressed == ID_CLOSE)
				sOpen = false;
			else
				MusicManager.TuneTo(kButtons[sPressed].station);
		}
		sTouching = false;
		sPressed = ID_NONE;
	}
	return true;
}

static void
SetupFont(void)
{
	CFont::SetBackgroundOff();
	CFont::SetJustifyOff();
	CFont::SetRightJustifyOff();
	CFont::SetCentreOn();
	CFont::SetCentreSize(320.0f);
	CFont::SetPropOn();
	CFont::SetFontStyle(FONT_STANDARD);
	CFont::SetScale(0.40f, 0.60f);
	CFont::SetDropShadowPosition(1);
	CFont::SetDropColor(CRGBA(0, 0, 0, 255));
	CFont::SetColor(CRGBA(255, 255, 255, 255));
}

static void
DrawBox(const Box &b, const char *text, bool lit)
{
	CSprite2d::DrawRect(CRect(b.left, b.top, b.right, b.bottom), CRGBA(255, 105, 190, 230));
	CSprite2d::DrawRect(CRect(b.left + 2.0f, b.top + 2.0f, b.right - 2.0f, b.bottom - 2.0f),
		lit ? CRGBA(150, 40, 110, 255) : CRGBA(24, 16, 40, 255));
	wchar wtext[24];
	AsciiToUnicode(text, wtext);
	CFont::PrintString((b.left + b.right) * 0.5f, (b.top + b.bottom) * 0.5f - 7.0f, wtext);
}

void
Draw(void)
{
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	CSprite2d::DrawRect(CRect(0.0f, 0.0f, 320.0f, 240.0f), CRGBA(12, 8, 24, 255));
	SetupFont();
	wchar title[24];
	AsciiToUnicode("VICE CITY RADIO", title);
	CFont::PrintString(160.0f, 10.0f, title);
	/* Highlight what the car is tuned to. */
	const uint32 current = MusicManager.GetRadioInCar();
	for(int i = 0; i < NUM_BUTTONS; i++)
		DrawBox(kButtons[i].box, kButtons[i].name,
			i == sPressed || (i != ID_CLOSE && kButtons[i].station == current));
	CFont::DrawFonts();
}

void
DrawButton(void)
{
	if(!CanShow())
		return;
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	SetupFont();
	DrawBox(kOpenButton, "RADIO", sPressed == ID_OPEN);
	CFont::DrawFonts();
}

}

#endif
