#pragma once

/* Shared, game-independent part of the lower-screen touch map used by all
 * three ports (see <game>/src/core/BottomMap3DS.cpp): button layout, the
 * touch state machine (press / drag / tap) and the north-up screen<->world
 * mapping.  Each game supplies drawing, waypoint, labels and GPS. */

#include <3ds.h>

namespace BottomTouchMap
{

struct Box
{
	float left, top, right, bottom;
	bool Contains(int x, int y) const
	{
		return x >= left && x < right && y >= top && y < bottom;
	}
};

/* Lower-screen pixels (320x240).  The MAP button sits in the free strip under
 * the status rail's armour readout and outside every touch-overlay zone
 * (the camera pad ends at y 222). */
static const Box kMapButton     = { 246.0f, 222.0f, 316.0f, 239.0f };
static const Box kCloseButton   = { 282.0f,   4.0f, 316.0f,  30.0f };
static const Box kZoomInButton  = { 282.0f,  36.0f, 316.0f,  62.0f };
static const Box kZoomOutButton = { 282.0f,  68.0f, 316.0f,  94.0f };
static const Box kCentreButton  = { 282.0f, 100.0f, 316.0f, 126.0f };
static const Box kClearButton   = { 282.0f, 132.0f, 316.0f, 158.0f };
static const Box kStatusStrip   = {   0.0f, 218.0f, 320.0f, 240.0f };
/* Icon key (games that set State::legendButton): the button under CLR and the
 * panel it opens on the left; drags inside the panel scroll it. */
static const Box kLegendButton  = { 282.0f, 164.0f, 316.0f, 190.0f };
static const Box kLegendPanel   = {   0.0f,   0.0f, 150.0f, 218.0f };

static const float kPixelsPerUnit = 120.0f;  // one radar unit, as on the radar
static const float kCentreX = 160.0f, kCentreY = 120.0f;
static const float kMinRange = 60.0f, kMaxRange = 2000.0f, kDefaultRange = 450.0f;
static const int kTapSlop = 6;

enum Button
{
	BUTTON_NONE, BUTTON_MAP, BUTTON_CLOSE, BUTTON_ZOOM_IN, BUTTON_ZOOM_OUT,
	BUTTON_CENTRE, BUTTON_CLEAR, BUTTON_LEGEND
};

enum EventType { EVENT_NONE, EVENT_BUTTON, EVENT_TAP };

struct Event
{
	EventType type;
	Button button;
	int x, y;
};

struct State
{
	bool open;
	float centreX, centreY;   // world
	float range;              // world units per kPixelsPerUnit
	bool touching, dragging, consuming;
	Button pressed;
	int startX, startY, lastX, lastY;
	// pan limits (world)
	float minX, maxX, minY, maxY;
	// icon key: offered (set by the game after Init), open, scroll in pixels,
	// and whether the current touch started inside the panel
	bool legendButton, legendOpen, inLegend;
	float legendScroll;
};

inline void
Init(State &s, float minX, float maxX, float minY, float maxY)
{
	s.open = false;
	s.centreX = s.centreY = 0.0f;
	s.range = kDefaultRange;
	s.touching = s.dragging = s.consuming = false;
	s.pressed = BUTTON_NONE;
	s.startX = s.startY = s.lastX = s.lastY = 0;
	s.minX = minX; s.maxX = maxX; s.minY = minY; s.maxY = maxY;
	s.legendButton = s.legendOpen = s.inLegend = false;
	s.legendScroll = 0.0f;
}

inline void
Close(State &s)
{
	s.open = false;
	s.touching = s.dragging = s.consuming = false;
	s.pressed = BUTTON_NONE;
}

inline Button
ButtonAt(const State &s, int x, int y, bool clearVisible)
{
	if(!s.open)
		return kMapButton.Contains(x, y) ? BUTTON_MAP : BUTTON_NONE;
	if(kCloseButton.Contains(x, y)) return BUTTON_CLOSE;
	if(kZoomInButton.Contains(x, y)) return BUTTON_ZOOM_IN;
	if(kZoomOutButton.Contains(x, y)) return BUTTON_ZOOM_OUT;
	if(kCentreButton.Contains(x, y)) return BUTTON_CENTRE;
	if(clearVisible && kClearButton.Contains(x, y)) return BUTTON_CLEAR;
	if(s.legendButton && kLegendButton.Contains(x, y)) return BUTTON_LEGEND;
	return BUTTON_NONE;
}

inline float
ClampF(float v, float lo, float hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

/* Feed one frame of HID state.  Returns true when the map owns the touch (the
 * caller then keeps it from the touch overlay).  A completed button press or
 * tap is reported through `ev`; panning is applied to the state directly. */
inline bool
HandleTouch(State &s, u32 held, u32 down, u32 up, bool clearVisible, Event &ev)
{
	ev.type = EVENT_NONE;
	ev.button = BUTTON_NONE;
	ev.x = ev.y = 0;

	if(down & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		Button b = ButtonAt(s, t.px, t.py, clearVisible);
		if(!s.open && b == BUTTON_NONE){
			s.consuming = false;	// closed map: only the MAP button is ours
			return false;
		}
		s.consuming = s.touching = true;
		s.dragging = false;
		s.pressed = b;
		s.inLegend = s.open && s.legendButton && s.legendOpen && b == BUTTON_NONE &&
			kLegendPanel.Contains(t.px, t.py);
		s.startX = s.lastX = t.px;
		s.startY = s.lastY = t.py;
		return true;
	}
	if(!s.consuming)
		return false;

	if(held & KEY_TOUCH){
		touchPosition t;
		hidTouchRead(&t);
		if(s.inLegend){
			s.legendScroll -= (float)(t.py - s.lastY);
			if(s.legendScroll < 0.0f) s.legendScroll = 0.0f;	// the game clamps the top end
		}else if(s.open && s.pressed == BUTTON_NONE){
			const int dx = t.px - s.startX, dy = t.py - s.startY;
			if(!s.dragging && dx * dx + dy * dy > kTapSlop * kTapSlop)
				s.dragging = true;
			if(s.dragging){
				s.centreX -= (float)(t.px - s.lastX) / kPixelsPerUnit * s.range;
				s.centreY += (float)(t.py - s.lastY) / kPixelsPerUnit * s.range;
				s.centreX = ClampF(s.centreX, s.minX, s.maxX);
				s.centreY = ClampF(s.centreY, s.minY, s.maxY);
			}
		}
		s.lastX = t.px;
		s.lastY = t.py;
		return true;
	}

	if(up & KEY_TOUCH){
		// hidTouchRead reads zero on release; use the last held position.
		if(s.pressed != BUTTON_NONE){
			if(ButtonAt(s, s.lastX, s.lastY, clearVisible) == s.pressed){
				ev.type = EVENT_BUTTON;
				ev.button = s.pressed;
			}
		}else if(s.open && !s.dragging && !s.inLegend){
			ev.type = EVENT_TAP;
			ev.x = s.startX;
			ev.y = s.startY;
		}
		s.touching = s.dragging = s.consuming = s.inLegend = false;
		s.pressed = BUTTON_NONE;
		return true;
	}
	return s.touching;
}

/* Built-in button actions; the game handles BUTTON_CLEAR and taps itself. */
inline void
ApplyButton(State &s, Button b, float playerX, float playerY)
{
	switch(b){
	case BUTTON_MAP:
		s.open = true;
		s.centreX = playerX;
		s.centreY = playerY;
		break;
	case BUTTON_CLOSE: Close(s); break;
	case BUTTON_ZOOM_IN: s.range = s.range * 0.6f < kMinRange ? kMinRange : s.range * 0.6f; break;
	case BUTTON_ZOOM_OUT: s.range = s.range / 0.6f > kMaxRange ? kMaxRange : s.range / 0.6f; break;
	case BUTTON_CENTRE:
		s.centreX = playerX;
		s.centreY = playerY;
		break;
	case BUTTON_LEGEND:
		s.legendOpen = !s.legendOpen;	// kept across Close for the session
		s.legendScroll = 0.0f;
		break;
	default: break;
	}
}

inline void
ScreenToWorld(const State &s, float sx, float sy, float &wx, float &wy)
{
	wx = s.centreX + (sx - kCentreX) / kPixelsPerUnit * s.range;
	wy = s.centreY + (kCentreY - sy) / kPixelsPerUnit * s.range;
}

inline void
WorldToScreen(const State &s, float wx, float wy, float &sx, float &sy)
{
	sx = kCentreX + (wx - s.centreX) / s.range * kPixelsPerUnit;
	sy = kCentreY - (wy - s.centreY) / s.range * kPixelsPerUnit;
}

/* Route segment visibility test in lower-screen pixels. */
inline bool
SegmentOffscreen(float x0, float y0, float x1, float y1)
{
	return (x0 < 0.0f && x1 < 0.0f) || (x0 > 320.0f && x1 > 320.0f) ||
	       (y0 < 0.0f && y1 < 0.0f) || (y0 > 240.0f && y1 > 240.0f);
}

}
