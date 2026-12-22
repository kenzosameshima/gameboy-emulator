#ifndef PPU_INTERNAL_H
#define PPU_INTERNAL_H

#include <ppu.h>

/*
 * The framebuffer value that shows `shade` (0 lightest to 3 darkest): the
 * shade itself on a DMG. A CGB holds RGB555 colours, and until its palettes
 * give them it shows the four shades as grey.
 */
static inline uint16_t ppu_pixel(const Ppu *ppu, uint8_t shade)
{
    static const uint16_t grey[4] = { 0x7FFF, 0x56B5, 0x294A, 0x0000 };

    return hardware_is_cgb(*ppu->hardware) ? grey[shade] : shade;
}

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
 * until the dot after the last pixel. With no writes during the line that
 * comes to 172, plus SCX mod 8, plus 6 when the window starts (7 for WX 0 with
 * SCX mod 8 above 0), plus 6 per sprite reached and max(0, 5 - (X + SCX) mod
 * 8) more for the first sprite over each background tile (11 in all for a
 * sprite at X 0). Over the window the tiles are the window's: X minus the
 * position the window starts at takes the place of X + SCX.
 */
unsigned ppu_drawing_dots(const Ppu *ppu);

#endif
