#ifndef PPU_INTERNAL_H
#define PPU_INTERNAL_H

#include <ppu.h>

/* The value of a logged register at `dot` of the line being drawn. */
uint8_t ppu_register_at(const Ppu *ppu, PpuLoggedRegister reg, unsigned dot);

/* A byte of OAM, or of the memory behind it from A0 up. */
uint8_t ppu_oam_byte(const Ppu *ppu, uint8_t low);

/*
 * Draws line `ppu->ly` into the framebuffer from the registers, VRAM and
 * OAM as they are now: background, window, then sprites (ppu_render.c).
 * Advances the window's own line counter once for every time the window
 * started on the line.
 */
void ppu_render_scanline(Ppu *ppu);

/*
 * How many dots mode 3 lasts on line `ppu->ly`, from running the fetcher, the
 * FIFO and the sprite fetches over the line with the registers logged so far:
 * until the dot after the last pixel. A later write can change it. With no
 * writes during the line that comes to 172, plus SCX mod 8, plus 6 when the
 * window starts (7 for WX 0 with SCX mod 8 above 0; none on a DMG for WX 166),
 * plus 6 per sprite reached and max(0, 5 - (X + SCX) mod 8) more for the first
 * sprite over each background tile (11 in all for a sprite at X 0). Over the
 * window the tiles are the window's: X minus the position the window starts at
 * takes the place of X + SCX.
 *
 * `interrupt` becomes the dots until the HBlank interrupt condition, which are
 * as many unless something holds the last pixel back: a sprite at X 167, or on a
 * CGB WX 166. The condition does not wait for that pixel, though mode 3 does
 * (gambatte's sprites/10spritesPrLine_10xposA7_* and
 * m0enable/enable_wxA6_2x_spxA7_*).
 */
unsigned ppu_drawing_dots(const Ppu *ppu, unsigned *interrupt);

#endif
