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
 * textures the pause menu's audio page uses.  We take our own reference to
 * them while the menu has them loaded, so opening the deck reads nothing from
 * the SD card.  Never freed, so deliberately not a static array of sprites. */
static const char *const kLogoNames[NUM_STATIONS][2] = {
	{ "flash", "flashA" }, { "wave103", "wave103A" }, { "vrock", "vrockA" },
	{ "emotion", "emotionA" }, { "fever", "feverA" }, { "wildstyle", "wildstyleA" },
	{ "espantoso", "espantosoA" }, { "kchat", "kchatA" }, { "vcpr", "vcprA" },
};
static CSprite2d *sLogos;
static bool sLogosLoaded;

void
KeepLogos(void)
{
	if(sLogosLoaded)
		return;
	sLogos = new CSprite2d[NUM_STATIONS];
	for(int i = 0; i < NUM_STATIONS; i++)
		sLogos[i].SetTexture(kLogoNames[i][0], kLogoNames[i][1]);
	sLogosLoaded = true;
}

/* Fallback for when the menu never loaded its textures: slow, but only once. */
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
	KeepLogos();
	CTxdStore::PopCurrentTxd();
	/* Our references keep the nine logos; the rest of the file is freed. */
	CTxdStore::RemoveTxd(slot);
	CStreaming::IHaveUsedStreamingMemory();
	CTimer::Update();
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

/* Prints a line shrunk just enough to stay within maxWidth pixels. */
static void
FitText(float x, float y, const char *text, float scaleX, float scaleY, float maxWidth, const CRGBA &c)
{
	wchar wtext[32];
	AsciiToUnicode(text, wtext);
	CFont::SetScale(scaleX, scaleY);
	const float width = CFont::GetStringWidth(wtext, true);
	if(width > maxWidth && width > 0.0f){
		const float shrink = maxWidth / width;
		CFont::SetScale(scaleX * shrink, scaleY * Max(shrink, 0.8f));
	}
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
	/* Tweeter slot above a ringed woofer. */
	Fill(x - 17.0f, 11.0f, x + 17.0f, 22.0f, CRGBA(40, 24, 40, 255));
	Fill(x - 15.0f, 13.0f, x + 15.0f, 20.0f, CRGBA(190, 190, 202, 255));
	Fill(x - 12.0f, 15.0f, x + 12.0f, 18.0f, CRGBA(55, 50, 65, 255));
	const float y = 59.0f;
	Disc(x, y, 26.0f, CRGBA(95, 30, 80, 255));
	Disc(x, y, 24.0f, CRGBA(200, 200, 212, 255));
	Disc(x, y, 22.0f, CRGBA(28, 26, 36, 255));
	Disc(x, y, 18.0f, CRGBA(75, 72, 86, 255));
	Disc(x, y, 16.0f, CRGBA(36, 34, 46, 255));
	Disc(x, y, 10.0f, CRGBA(20, 18, 26, 255));
	Disc(x, y, 7.0f, CRGBA(95, 95, 112, 255));
	Disc(x - 2.0f, y - 2.0f, 3.0f, CRGBA(215, 215, 228, 255));
}

static void
DrawReel(float x, float y)
{
	const CRGBA dark(30, 28, 40, 255);
	Disc(x, y, 9.0f, CRGBA(228, 228, 232, 255));
	Disc(x, y, 5.0f, dark);
	/* Four hub teeth. */
	Fill(x - 1.0f, y - 5.0f, x + 1.0f, y - 2.0f, CRGBA(228, 228, 232, 255));
	Fill(x - 1.0f, y + 2.0f, x + 1.0f, y + 5.0f, CRGBA(228, 228, 232, 255));
	Fill(x - 5.0f, y - 1.0f, x - 2.0f, y + 1.0f, CRGBA(228, 228, 232, 255));
	Fill(x + 2.0f, y - 1.0f, x + 5.0f, y + 1.0f, CRGBA(228, 228, 232, 255));
}

static void
DrawCassette(const char *station)
{
	/* Shell and corner screws. */
	Fill(61.0f, 15.0f, 173.0f, 85.0f, CRGBA(205, 205, 215, 255));
	Fill(63.0f, 17.0f, 171.0f, 83.0f, CRGBA(95, 95, 110, 255));
	for(int i = 0; i < 4; i++)
		Disc((i & 1) ? 167.0f : 67.0f, (i & 2) ? 79.0f : 21.0f, 2.0f, CRGBA(210, 210, 220, 255));
	/* Paper label with its stripes. */
	Fill(71.0f, 19.0f, 163.0f, 66.0f, CRGBA(240, 232, 220, 255));
	Fill(71.0f, 33.0f, 163.0f, 37.0f, CRGBA(235, 80, 165, 255));
	Fill(71.0f, 39.0f, 163.0f, 41.0f, CRGBA(245, 150, 200, 255));
	Fill(71.0f, 61.0f, 163.0f, 64.0f, CRGBA(235, 80, 165, 255));
	/* Reel window with tape between the spools. */
	Fill(80.0f, 43.0f, 154.0f, 60.0f, CRGBA(55, 52, 68, 255));
	Fill(106.0f, 46.0f, 128.0f, 57.0f, CRGBA(150, 175, 190, 255));
	Fill(106.0f, 52.0f, 128.0f, 57.0f, CRGBA(70, 40, 32, 255));
	DrawReel(94.0f, 51.5f);
	DrawReel(140.0f, 51.5f);
	/* Raised lip along the bottom, with the head openings. */
	for(int i = 0; i < 13; i++)
		Fill(86.0f - i * 0.5f, 70.0f + i, 148.0f + i * 0.5f, 71.0f + i, CRGBA(135, 135, 150, 255));
	Disc(94.0f, 77.0f, 3.0f, CRGBA(35, 32, 45, 255));
	Disc(140.0f, 77.0f, 3.0f, CRGBA(35, 32, 45, 255));
	Fill(108.0f, 74.0f, 126.0f, 79.0f, CRGBA(35, 32, 45, 255));

	CFont::SetDropShadowPosition(0);
	CFont::SetScale(0.24f, 0.42f);
	const CRGBA ink(70, 20, 60, 255);
	Text(117.0f, 20.0f, "VICE CITY MIXTAPE", ink);
	Text(117.0f, 27.0f, station, ink);
	CFont::SetScale(0.40f, 0.60f);
	CFont::SetDropShadowPosition(1);
}

static void
DrawNote(float x, float y)
{
	const CRGBA pink(255, 105, 190, 255);
	Disc(x, y + 14.0f, 4.0f, pink);
	Disc(x + 10.0f, y + 12.0f, 4.0f, pink);
	Fill(x + 2.0f, y + 1.0f, x + 4.0f, y + 14.0f, pink);
	Fill(x + 12.0f, y - 1.0f, x + 14.0f, y + 12.0f, pink);
	for(int i = 0; i < 12; i++)
		Fill(x + 2.0f + i, y + 1.0f - i / 6, x + 3.0f + i, y + 5.0f - i / 6, pink);
}

static const char*
StationName(uint32 station)
{
	for(int i = 0; i < NUM_STATIONS; i++)
		if(kButtons[i].station == station)
			return kButtons[i].name;
	return "RADIO OFF";
}

static void
DrawArrows(const Box &box, int dir)
{
	/* The game font has no usable < >, so draw two triangles. */
	const float cx = (box.left + box.right) * 0.5f;
	const float cy = (box.top + box.bottom) * 0.5f;
	for(int n = 0; n < 2; n++)
		for(int i = 0; i < 8; i++){
			const float x = cx + (n * 10 - 9 + i) * (float)dir;
			const float half = 8.0f - i;
			Fill(dir > 0 ? x : x - 1.0f, cy - half, dir > 0 ? x + 1.0f : x, cy + half,
				CRGBA(255, 255, 255, 255));
		}
}

static void
DrawDeck(uint32 current)
{
	const bool on = current < NUM_STATIONS;
	/* Pink boombox body. */
	Fill(4.0f, 4.0f, 316.0f, 94.0f, CRGBA(150, 40, 110, 255));
	Fill(6.0f, 6.0f, 314.0f, 92.0f, CRGBA(232, 76, 160, 255));
	Fill(6.0f, 6.0f, 314.0f, 9.0f, CRGBA(255, 165, 218, 255));
	DrawSpeaker(30.0f);
	DrawSpeaker(290.0f);
	/* Framed dark window. */
	Fill(57.0f, 11.0f, 263.0f, 89.0f, CRGBA(120, 210, 235, 255));
	Fill(59.0f, 13.0f, 261.0f, 87.0f, CRGBA(20, 22, 40, 255));
	DrawCassette(StationName(current));

	/* The screen between the cassette (ends x173) and the window edge
	 * (x261): both lines are shrunk to fit, the second one leaving room
	 * for the music note on its right. */
	FitText(217.0f, 17.0f, StationName(current), 0.32f, 0.52f, 80.0f, CRGBA(255, 255, 255, 255));
	FitText(206.0f, 31.0f, "VICE CITY RADIO", 0.24f, 0.42f, 58.0f, CRGBA(190, 195, 220, 255));
	CFont::SetScale(0.40f, 0.60f);
	DrawNote(244.0f, 29.0f);

	/* Decorative equaliser: it does not follow the music. */
	const float time = CTimer::GetTimeInMilliseconds() * 0.006f;
	for(int i = 0; i < 13; i++){
		const float height = on ? 6.0f + 22.0f * Abs(Sin(time * (1.0f + (i % 4) * 0.23f) + i * 1.7f)) : 3.0f;
		const float x = 177.0f + i * 6.3f;
		for(float y = 0.0f; y < height; y += 4.0f)
			Fill(x, 80.0f - y, x + 5.0f, 83.0f - y,
				y > 20.0f ? CRGBA(255, 120, 200, 255) : CRGBA(80, 225, 245, 255));
	}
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
		const bool arrow = i == ID_PREV || i == ID_NEXT;
		DrawBox(box, logo || arrow ? "" : kButtons[i].name, tuned || i == sPressed,
			CRGBA(kButtons[i].r, kButtons[i].g, kButtons[i].b, 255));
		if(arrow)
			DrawArrows(box, i == ID_NEXT ? 1 : -1);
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
