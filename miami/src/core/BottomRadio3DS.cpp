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
#include "DMAudio.h"
#include "TxdStore.h"
#include "CdStream.h"
#include "Streaming.h"
#include "Timer.h"
#include "FileMgr.h"
#include "MusicManager.h"

namespace BottomRadio3DS
{
using BottomTouchMap::Box;

enum {
	NUM_STATIONS = 9, ID_PREV = NUM_STATIONS, ID_NEXT, ID_OFF, ID_CLOSE,
	NUM_BUTTONS, ID_OPEN = NUM_BUTTONS, ID_VOLUME, ID_NONE = -1
};

/* Bottom-left, below the camera touch pad (which ends at y 222). */
static const Box kOpenButton = { 4.0f, 222.0f, 64.0f, 239.0f };

/* Station values 0..8 are the nine music/talk stations. */
static const struct { const char *name; uint32 station; Box box; uint8 r, g, b; } kButtons[NUM_BUTTONS] = {
	{ "FLASH FM",  FLASH_FM,        {   6.0f,  98.0f, 106.0f, 132.0f }, 255, 170,  40 },
	{ "WAVE 103",  WAVE,            { 110.0f,  98.0f, 210.0f, 132.0f },  90, 220, 255 },
	{ "V-ROCK",    V_ROCK,          { 214.0f,  98.0f, 314.0f, 132.0f }, 255,  70,  70 },
	{ "EMOTION",   EMOTION,         {   6.0f, 136.0f, 106.0f, 170.0f }, 255, 140, 200 },
	{ "FEVER 105", FEVER,           { 110.0f, 136.0f, 210.0f, 170.0f }, 255,  90, 110 },
	{ "WILDSTYLE", WILDSTYLE,       { 214.0f, 136.0f, 314.0f, 170.0f }, 255, 215,  60 },
	{ "ESPANTOSO", RADIO_ESPANTOSO, {   6.0f, 174.0f, 106.0f, 208.0f }, 230,  80, 160 },
	{ "K-CHAT",    KCHAT,           { 110.0f, 174.0f, 210.0f, 208.0f }, 255, 255, 255 },
	{ "VCPR",      VCPR,            { 214.0f, 174.0f, 314.0f, 208.0f }, 110, 150, 255 },
	{ "<<",        0,               { 112.0f, 212.0f, 152.0f, 236.0f }, 255, 255, 255 },
	{ ">>",        0,               { 156.0f, 212.0f, 196.0f, 236.0f }, 255, 255, 255 },
	{ "OFF",       RADIO_OFF,       { 200.0f, 212.0f, 250.0f, 236.0f }, 255, 255, 255 },
	{ "BACK",      0,               { 254.0f, 212.0f, 314.0f, 236.0f }, 255, 255, 255 },
};

static const Box kVolume = { 6.0f, 212.0f, 108.0f, 236.0f };
static const float kSliderLeft = 30.0f, kSliderRight = 100.0f;
static const int kMaxVolume = 65;

/* Station logos come from the player's own copy of the game: the same
 * textures the pause menu's audio page uses.  They are only held while the
 * deck is open. */
static const char *const kLogoNames[NUM_STATIONS][2] = {
	{ "flash", "flashA" }, { "wave103", "wave103A" }, { "vrock", "vrockA" },
	{ "emotion", "emotionA" }, { "fever", "feverA" }, { "wildstyle", "wildstyleA" },
	{ "espantoso", "espantosoA" }, { "kchat", "kchatA" }, { "vcpr", "vcprA" },
};
static CSprite2d sLogos[NUM_STATIONS];
static bool sLogosLoaded;

static void
LoadLogos(void)
{
	if(sLogosLoaded)
		return;
	CTimer::Stop();
	CStreaming::MakeSpaceFor(692 * CDSTREAM_SECTOR_SIZE);
	CStreaming::ImGonnaUseStreamingMemory();
	CTxdStore::PushCurrentTxd();
	int slot = CTxdStore::FindTxdSlot("radiodeck");
	if(slot == -1)
		slot = CTxdStore::AddTxdSlot("radiodeck");
	CFileMgr::SetDir("");
	CTxdStore::LoadTxd(slot, "MODELS/FRONTEN2.TXD");
	CTxdStore::AddRef(slot);
	CTxdStore::SetCurrentTxd(slot);
	for(int i = 0; i < NUM_STATIONS; i++)
		sLogos[i].SetTexture(kLogoNames[i][0], kLogoNames[i][1]);
	CTxdStore::PopCurrentTxd();
	CStreaming::IHaveUsedStreamingMemory();
	CTimer::Update();
	sLogosLoaded = true;
}

static void
UnloadLogos(void)
{
	if(!sLogosLoaded)
		return;
	for(int i = 0; i < NUM_STATIONS; i++)
		sLogos[i].Delete();
	CTxdStore::RemoveTxd(CTxdStore::FindTxdSlot("radiodeck"));
	sLogosLoaded = false;
}

static void
SetVolume(int x)
{
	const float t = clamp((x - kSliderLeft) / (kSliderRight - kSliderLeft), 0.0f, 1.0f);
	FrontEndMenuManager.m_PrefsMusicVolume = (int)(t * kMaxVolume + 0.5f);
	DMAudio.SetMusicMasterVolume(FrontEndMenuManager.m_PrefsMusicVolume);
}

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
	if(kVolume.Contains(x, y))
		return ID_VOLUME;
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
		UnloadLogos();
		return false;
	}
	if(down & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		sLastX = t.px;
		sLastY = t.py;
		sPressed = ButtonAt(t.px, t.py);
		sTouching = sOpen || sPressed == ID_OPEN;
		if(sPressed == ID_VOLUME)
			SetVolume(sLastX);
		return sTouching;
	}
	if(!sTouching)
		return sOpen;
	if(held & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		sLastX = t.px;
		sLastY = t.py;
		if(sPressed == ID_VOLUME)
			SetVolume(sLastX);
	}else if(up & KEY_TOUCH){
		/* Act on release, only if the stylus is still on the same button. */
		if(sPressed != ID_NONE && sPressed != ID_VOLUME && ButtonAt(sLastX, sLastY) == sPressed){
			if(sPressed == ID_OPEN){
				sOpen = true;
				LoadLogos();
			}else if(sPressed == ID_CLOSE){
				sOpen = false;
				UnloadLogos();
			}
			else if(sPressed == ID_PREV || sPressed == ID_NEXT){
				const uint32 cur = MusicManager.GetRadioInCar();
				const int step = sPressed == ID_NEXT ? 1 : NUM_STATIONS - 1;
				MusicManager.TuneTo(cur < NUM_STATIONS ? (cur + step) % NUM_STATIONS :
					(sPressed == ID_NEXT ? 0 : NUM_STATIONS - 1));
			}else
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
Fill(float l, float t, float r, float b, const CRGBA &c)
{
	CSprite2d::DrawRect(CRect(l, t, r, b), c);
}

static void
Disc(float x, float y, float radius, const CRGBA &c)
{
	/* Built from thin strips; there is no circle primitive here. */
	for(float dy = -radius; dy < radius; dy += 2.0f){
		const float mid = dy + 1.0f;
		const float half = Sqrt(radius * radius - mid * mid);
		Fill(x - half, y + dy, x + half, y + dy + 2.0f, c);
	}
}

static void
Text(float x, float y, const char *text, const CRGBA &c)
{
	wchar wtext[32];
	AsciiToUnicode(text, wtext);
	CFont::SetColor(c);
	CFont::PrintString(x, y, wtext);
}

static void
DrawBox(const Box &b, const char *text, bool lit, const CRGBA &ink)
{
	Fill(b.left, b.top, b.right, b.bottom,
		lit ? CRGBA(255, 190, 235, 255) : CRGBA(200, 60, 150, 255));
	Fill(b.left + 2.0f, b.top + 2.0f, b.right - 2.0f, b.bottom - 2.0f,
		lit ? CRGBA(130, 30, 100, 255) : CRGBA(30, 18, 48, 255));
	Text((b.left + b.right) * 0.5f, (b.top + b.bottom) * 0.5f - 7.0f, text, ink);
}

static void
DrawSpeaker(float x)
{
	Fill(x - 14.0f, 9.0f, x + 14.0f, 18.0f, CRGBA(60, 40, 55, 255));
	Fill(x - 11.0f, 12.0f, x + 11.0f, 15.0f, CRGBA(190, 190, 200, 255));
	Disc(x, 55.0f, 24.0f, CRGBA(60, 20, 55, 255));
	Disc(x, 55.0f, 19.0f, CRGBA(25, 22, 32, 255));
	Disc(x, 55.0f, 8.0f, CRGBA(110, 110, 125, 255));
}

static void
DrawDeck(uint32 current)
{
	const bool on = current < NUM_STATIONS;
	Fill(4.0f, 4.0f, 316.0f, 94.0f, CRGBA(235, 80, 165, 255));
	Fill(4.0f, 4.0f, 316.0f, 7.0f, CRGBA(255, 160, 215, 255));
	DrawSpeaker(30.0f);
	DrawSpeaker(290.0f);
	/* Dark window holding the cassette, station name and equaliser. */
	Fill(58.0f, 10.0f, 262.0f, 90.0f, CRGBA(130, 200, 225, 255));
	Fill(60.0f, 12.0f, 260.0f, 88.0f, CRGBA(24, 26, 44, 255));
	Fill(66.0f, 18.0f, 160.0f, 82.0f, CRGBA(150, 150, 165, 255));
	Fill(72.0f, 22.0f, 154.0f, 38.0f, CRGBA(240, 232, 218, 255));
	Fill(72.0f, 34.0f, 154.0f, 38.0f, CRGBA(235, 80, 165, 255));
	Fill(80.0f, 45.0f, 146.0f, 68.0f, CRGBA(55, 55, 70, 255));
	Disc(94.0f, 56.0f, 9.0f, CRGBA(225, 225, 230, 255));
	Disc(132.0f, 56.0f, 9.0f, CRGBA(225, 225, 230, 255));
	Disc(94.0f, 56.0f, 3.0f, CRGBA(40, 40, 52, 255));
	Disc(132.0f, 56.0f, 3.0f, CRGBA(40, 40, 52, 255));
	Fill(104.0f, 52.0f, 122.0f, 61.0f, CRGBA(45, 30, 30, 255));
	Fill(84.0f, 72.0f, 142.0f, 82.0f, CRGBA(95, 95, 112, 255));
	/* Decorative bars: they move while a station is on, not to the music. */
	const float time = CTimer::GetTimeInMilliseconds() * 0.006f;
	for(int i = 0; i < 12; i++){
		const float height = on ? 8.0f + 30.0f * Abs(Sin(time * (1.0f + (i % 4) * 0.23f) + i * 1.7f)) : 3.0f;
		const float x = 168.0f + i * 7.4f;
		for(float y = 0.0f; y < height; y += 5.0f)
			Fill(x, 79.0f - y, x + 5.0f, 83.0f - y, CRGBA(80, 225, 245, 255));
	}
	CFont::SetDropShadowPosition(0);
	Text(113.0f, 22.0f, "VICE CITY", CRGBA(120, 20, 80, 255));
	CFont::SetDropShadowPosition(1);
	Text(212.0f, 18.0f, on ? kButtons[current].name : "RADIO OFF", CRGBA(255, 255, 255, 255));
}

static void
DrawVolume(void)
{
	const float t = clamp((float)FrontEndMenuManager.m_PrefsMusicVolume / kMaxVolume, 0.0f, 1.0f);
	const float knob = kSliderLeft + t * (kSliderRight - kSliderLeft);
	const CRGBA cyan(80, 225, 245, 255);
	/* Little loudspeaker icon. */
	Fill(8.0f, 220.0f, 13.0f, 228.0f, cyan);
	for(int i = 0; i < 6; i++)
		Fill(13.0f + i, 219.0f - i, 14.0f + i, 229.0f + i, cyan);
	Fill(kSliderLeft, 222.0f, kSliderRight, 226.0f, CRGBA(70, 55, 90, 255));
	Fill(kSliderLeft, 222.0f, knob, 226.0f, CRGBA(255, 105, 190, 255));
	Disc(knob, 224.0f, 7.0f, CRGBA(230, 230, 238, 255));
}

void
Draw(void)
{
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	RwRenderStateSet(rwRENDERSTATESRCBLEND, (void*)rwBLENDSRCALPHA);
	RwRenderStateSet(rwRENDERSTATEDESTBLEND, (void*)rwBLENDINVSRCALPHA);
	Fill(0.0f, 0.0f, 320.0f, 240.0f, CRGBA(12, 8, 24, 255));
	SetupFont();
	const uint32 current = MusicManager.GetRadioInCar();
	DrawDeck(current);
	DrawVolume();
	for(int i = 0; i < NUM_BUTTONS; i++){
		const Box &box = kButtons[i].box;
		const bool tuned = (i < NUM_STATIONS || i == ID_OFF) && kButtons[i].station == current;
		const bool logo = i < NUM_STATIONS && sLogosLoaded && sLogos[i].m_pTexture;
		DrawBox(box, logo ? "" : kButtons[i].name, tuned || i == sPressed,
			CRGBA(kButtons[i].r, kButtons[i].g, kButtons[i].b, 255));
		if(logo){
			const float x = (box.left + box.right) * 0.5f;
			sLogos[i].Draw(CRect(x - 24.0f, box.top + 2.0f, x + 24.0f, box.bottom - 2.0f),
				CRGBA(255, 255, 255, 255));
		}
	}
	CFont::DrawFonts();
}

void
DrawButton(void)
{
	if(!CanShow())
		return;
	RwRenderStateSet(rwRENDERSTATEVERTEXALPHAENABLE, (void*)TRUE);
	SetupFont();
	DrawBox(kOpenButton, "RADIO", sPressed == ID_OPEN, CRGBA(255, 255, 255, 255));
	CFont::DrawFonts();
}

}

#endif
