#pragma once

/* Interactive lower-screen map for the 3DS port (Vice City).
 *
 * Closed: a MAP button sits at the bottom of the radar's status rail, and the
 * radar shows the GPS route when a waypoint is set.
 * Open: full-screen north-up map.  Drag to pan, +/- to zoom, ME recentres,
 * tap a blip to see its name, tap empty ground to set the waypoint (tap the
 * waypoint again or CLR to remove it).  A road route from the player to the
 * waypoint, or to the nearest mission blip when no waypoint is set, is drawn
 * on both the map and the radar. */
class CRGBA;
namespace BottomMap3DS
{
    void RoundBox(float l, float t, float r, float b, const CRGBA &fill, const CRGBA &edge);
	/* Called from the 3DS pad update with this frame's HID state.  Returns
	 * true when the map consumed the touch, so the touch overlay ignores it. */
	bool HandleTouch(u32 held, u32 down, u32 up);
	bool IsOpen(void);
	/* Lower camera is active, m_bDrawingBottomScreen is set. */
	void DrawFullMap(void);
	void DrawRouteOnRadar(void);
	void DrawMapButton(void);
	/* Always-on lower screen: follow map plus status HUD. */
	void DrawHud(void);
	/* True for the one frame after the weapon box is tapped. */
	bool CycleWeaponTapped(void);
	void Close(void);
}
