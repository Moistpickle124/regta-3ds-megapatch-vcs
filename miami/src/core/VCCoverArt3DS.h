#pragma once

/* EXPERIMENTAL: classic cover-art look for the 3DS -- the girl and a big
 * cover logo on the title screen and main menu -- built into the game so it
 * works with any game files.  Lives on the experimental/vc-cover branch;
 * delete the next line to get the original art back. */
#ifdef _3DS
#define EXPERIMENTAL_VC_COVER_ART_3DS
#endif

#ifdef EXPERIMENTAL_VC_COVER_ART_3DS
class CSprite2d;

namespace VCCoverArt3DS
{
	/* Swap a sprite's texture for the built-in art.  Each texture is made
	 * once and kept; if it can't be made the original art stays. */
	void UseMenuBackground(CSprite2d &sprite);
	void UseMenuLogo(CSprite2d &sprite);
	void UseTitleScreen(CSprite2d &sprite);
}
#endif
