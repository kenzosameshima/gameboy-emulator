#ifndef PPU_INTERNAL_H
#define PPU_INTERNAL_H

#include <ppu.h>

/* The value of a logged register at `dot` of the line being drawn. */
uint8_t ppu_register_at(const Ppu *ppu, PpuLoggedRegister reg, unsigned dot);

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
 * until the dot after the last pixel, less two fitted terms (see
 * ppu_render.c). With no writes during the line that comes to 172, plus
 * SCX mod 8, plus 3 when the window starts (4 for WX 0 with SCX mod 8
 * above 0), minus 3 with the OBJ layer on, plus 6 per sprite reached and
 * max(0, 5 - (X + SCX) mod 8) more for the first sprite over each
 * background tile (11 in all for a sprite at X 0).
 */
unsigned ppu_drawing_dots(const Ppu *ppu);

#endif
