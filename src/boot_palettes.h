#ifndef BOOT_PALETTES_H
#define BOOT_PALETTES_H

#include <stdbool.h>
#include <stdint.h>

/* Four RGB555 colours each, red lowest. */
typedef struct BootPalettes {
    const uint16_t *background;     /* background palette 0 */
    const uint16_t *sprites[2];     /* sprite palettes 0 and 1 */
} BootPalettes;

/*
 * The palettes the CGB's boot ROM gives a DMG game. `checksum` is the sum of
 * the title's bytes, or 0 for a game that is not Nintendo's, and
 * `fourth_letter` the title's fourth byte. Every value of both is accepted.
 */
BootPalettes boot_palettes_pick(uint8_t checksum, uint8_t fourth_letter);

/*
 * The palettes a player picks for a DMG game by holding `buttons`, a mask of
 * EMULATOR_BUTTON_* bits, while the logo shows: a direction, alone or with A
 * or B. For any other mask returns false and leaves `palettes` alone.
 */
bool boot_palettes_pick_by_buttons(uint8_t buttons, BootPalettes *palettes);

#endif
