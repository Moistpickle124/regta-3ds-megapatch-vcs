#pragma once

/* Lower-screen radio deck (Vice City, 3DS).  The HUD's RADIO tab opens it
 * while in a vehicle: a full-screen panel of station buttons. */
namespace BottomRadio3DS
{
	/* Returns true when the radio deck consumed the touch. */
	bool HandleTouch(u32 held, u32 down, u32 up);
	bool IsOpen(void);
	/* Opens the deck from the HUD's RADIO tab.  False when there is no radio
	 * to tune (not in a vehicle). */
	bool Open(void);
	/* Lower camera must be active for both draw calls. */
	void Draw(void);
	void DrawButton(void);
	/* Call while the menu's FRONTEN2 textures are the current TXD. */
	void KeepLogos(void);
}
