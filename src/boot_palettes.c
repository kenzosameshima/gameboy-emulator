#include <stddef.h>
#include <stdint.h>

#include <emulator.h>

#include "boot_palettes.h"

/*
 * The tables with which the CGB's boot ROM colours a DMG game, as they are in
 * codeberg.org/ISSOtm/gb-bootroms, src/cgb.asm, a disassembly of that ROM.
 * The values agree with those of SameBoy's replacement boot ROM
 * (BootROMs/cgb_boot.asm), which also has palettes of its own, not here.
 * Pan Docs, "Power Up Sequence", describes the lookup.
 */

enum {
    /* The first 65 checksums stand for one entry each. The others are shared
     * by titles that the fourth letter tells apart. */
    UNIQUE_CHECKSUMS = 65,
    SHARED_CHECKSUMS = 14,

    TRIPLET_INDEX_BITS = 5,

    /* Which of a triplet's sources the sprite palettes use, in place of the
     * background's. The last one wins over the one before. */
    OBJ0_OWN = 1,       /* sprite palette 0 takes the first */
    OBJ1_FIRST = 2,     /* sprite palette 1 takes the first */
    OBJ1_OWN = 4        /* sprite palette 1 takes the second */
};

/* TitleChecksums. The first one, 0, is also the entry of any other sum. */
static const uint8_t checksums[UNIQUE_CHECKSUMS + SHARED_CHECKSUMS] = {
    0x00, 0x88, 0x16, 0x36, 0xD1, 0xDB, 0xF2, 0x3C,
    0x8C, 0x92, 0x3D, 0x5C, 0x58, 0xC9, 0x3E, 0x70,
    0x1D, 0x59, 0x69, 0x19, 0x35, 0xA8, 0x14, 0xAA,
    0x75, 0x95, 0x99, 0x34, 0x6F, 0x15, 0xFF, 0x97,
    0x4B, 0x90, 0x17, 0x10, 0x39, 0xF7, 0xF6, 0xA2,
    0x49, 0x4E, 0x43, 0x68, 0xE0, 0x8B, 0xF0, 0xCE,
    0x0C, 0x29, 0xE8, 0xB7, 0x86, 0x9A, 0x52, 0x01,
    0x9D, 0x71, 0x9C, 0xBD, 0x5D, 0x6D, 0x67, 0x3F,
    0x6B,
    /* Shared */
    0xB3, 0x46, 0x28, 0xA5, 0xC6, 0xD3, 0x27, 0x61,
    0x18, 0x66, 0x6A, 0xBF, 0x0D, 0xF4
};

/* TitleFourthLetters: rows as wide as the shared checksums, the last short. */
static const char fourth_letters[] =
    "BEFAARBEKEK R-"
    "URAR INAILICE "
    "R";

/*
 * PalTripletIDsAndFlags: the flags in the upper 3 bits, the triplet in the
 * lower 5. One for each unique checksum, then one for each fourth letter.
 */
static const uint8_t entries[UNIQUE_CHECKSUMS + sizeof(fourth_letters) - 1] = {
    0x7C, 0x08, 0x12, 0xA3, 0xA2, 0x07, 0x87, 0x4B,
    0x20, 0x12, 0x65, 0xA8, 0x16, 0xA9, 0x86, 0xB1,
    0x68, 0xA0, 0x87, 0x66, 0x12, 0xA1, 0x30, 0x3C,
    0x12, 0x85, 0x12, 0x64, 0x1B, 0x07, 0x06, 0x6F,
    0x6E, 0x6E, 0xAE, 0xAF, 0x6F, 0xB2, 0xAF, 0xB2,
    0xA8, 0xAB, 0x6F, 0xAF, 0x86, 0xAE, 0xA2, 0xA2,
    0x12, 0xAF, 0x13, 0x12, 0xA1, 0x6E, 0xAF, 0xAF,
    0xAD, 0x06, 0x4C, 0x6E, 0xAF, 0xAF, 0x12, 0x7C,
    0xAC,
    /* Shared */
    0xA8, 0x6A, 0x6E, 0x13, 0xA0, 0x2D, 0xA8, 0x2B,
    0xAC, 0x64, 0xAC, 0x6D, 0x87, 0xBC, 0x60, 0xB4,
    0x13, 0x72, 0x7C, 0xB5, 0xAE, 0xAE, 0x7C, 0x7C,
    0x65, 0xA2, 0x6C, 0x64, 0x85
};

/*
 * PaletteOffsets: for each triplet, the two sources of the sprite palettes
 * and the background's, as offsets in bytes into the colours below. Some
 * start in the middle of a palette.
 */
static const uint8_t triplets[][3] = {
    { 0x80, 0xB0, 0x40 }, { 0x88, 0x20, 0x68 }, { 0xDE, 0x00, 0x70 },
    { 0xDE, 0x20, 0x78 }, { 0x20, 0x20, 0x38 }, { 0x20, 0xB0, 0x90 },
    { 0x20, 0xB0, 0xA0 }, { 0xE0, 0xB0, 0xC0 }, { 0x98, 0xB6, 0x48 },
    { 0x80, 0xE0, 0x50 }, { 0x1E, 0x1E, 0x58 }, { 0x20, 0xB8, 0xE0 },
    { 0x88, 0xB0, 0x10 }, { 0x20, 0x00, 0x10 }, { 0x20, 0xE0, 0x18 },
    { 0xE0, 0x18, 0x00 }, { 0x18, 0xE0, 0x20 }, { 0xA8, 0xE0, 0x20 },
    { 0x18, 0xE0, 0x00 }, { 0x20, 0x18, 0xD8 }, { 0xC8, 0x18, 0xE0 },
    { 0x00, 0xE0, 0x40 }, { 0x28, 0x28, 0x28 }, { 0x18, 0xE0, 0x60 },
    { 0x20, 0x18, 0xE0 }, { 0x00, 0x00, 0x08 }, { 0xE0, 0x18, 0x30 },
    { 0xD0, 0xD0, 0xD0 }, { 0x20, 0xE0, 0xE8 }
};

/* Palettes: RGB555 with red lowest, four colours a line. */
static const uint16_t colors[] = {
    0x7FFF, 0x32BF, 0x00D0, 0x0000,
    0x639F, 0x4279, 0x15B0, 0x04CB,
    0x7FFF, 0x6E31, 0x454A, 0x0000,
    0x7FFF, 0x1BEF, 0x0200, 0x0000,
    0x7FFF, 0x421F, 0x1CF2, 0x0000,
    0x7FFF, 0x5294, 0x294A, 0x0000,
    0x7FFF, 0x03FF, 0x012F, 0x0000,
    0x7FFF, 0x03EF, 0x01D6, 0x0000,
    0x7FFF, 0x42B5, 0x3DC8, 0x0000,
    0x7E74, 0x03FF, 0x0180, 0x0000,
    0x67FF, 0x77AC, 0x1A13, 0x2D6B,
    0x7ED6, 0x4BFF, 0x2175, 0x0000,
    0x53FF, 0x4A5F, 0x7E52, 0x0000,
    0x4FFF, 0x7ED2, 0x3A4C, 0x1CE0,
    0x03ED, 0x7FFF, 0x255F, 0x0000,
    0x036A, 0x021F, 0x03FF, 0x7FFF,
    0x7FFF, 0x01DF, 0x0112, 0x0000,
    0x231F, 0x035F, 0x00F2, 0x0009,
    0x7FFF, 0x03EA, 0x011F, 0x0000,
    0x299F, 0x001A, 0x000C, 0x0000,
    0x7FFF, 0x027F, 0x001F, 0x0000,
    0x7FFF, 0x03E0, 0x0206, 0x0120,
    0x7FFF, 0x7EEB, 0x001F, 0x7C00,
    0x7FFF, 0x3FFF, 0x7E00, 0x001F,
    0x7FFF, 0x03FF, 0x001F, 0x0000,
    0x03FF, 0x001F, 0x000C, 0x0000,
    0x7FFF, 0x033F, 0x0193, 0x0000,
    0x0000, 0x4200, 0x037F, 0x7FFF,
    0x7FFF, 0x7E8C, 0x7C00, 0x0000,
    0x7FFF, 0x1BEF, 0x6180, 0x0000
};

/* The place in `entries` of a game, 0 for one the boot ROM does not know. */
static size_t find_entry(uint8_t checksum, uint8_t fourth_letter)
{
    for (size_t i = 0; i < sizeof(checksums); i++) {
        if (checksums[i] != checksum) {
            continue;
        }

        if (i < UNIQUE_CHECKSUMS) {
            return i;
        }

        /* Down the letter's column, a row at a time. */
        for (size_t letter = i - UNIQUE_CHECKSUMS;
             letter < sizeof(fourth_letters) - 1;
             letter += SHARED_CHECKSUMS) {
            if ((uint8_t)fourth_letters[letter] == fourth_letter) {
                return UNIQUE_CHECKSUMS + letter;
            }
        }

        break;
    }

    return 0;
}

/*
 * JoypadCombos and JoypadCombosTripletIDsAndFlags: the 12 choices by buttons,
 * each with an entry as in `entries`. SameBoy's table gives the same colours.
 * The ROM compares every held button with these, so Start, Select, a second
 * direction or A with B match none. (SameBoy differs there: it ignores Start
 * and Select, takes one of two directions and has palettes of its own for A
 * with B.)
 */
static const struct {
    uint8_t buttons;
    uint8_t entry;
} combinations[] = {
    { EMULATOR_BUTTON_UP, 0x12 },
    { EMULATOR_BUTTON_UP | EMULATOR_BUTTON_A, 0xB0 },
    { EMULATOR_BUTTON_UP | EMULATOR_BUTTON_B, 0x79 },
    { EMULATOR_BUTTON_LEFT, 0xB8 },
    { EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_A, 0xAD },
    { EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_B, 0x16 },
    { EMULATOR_BUTTON_DOWN, 0x17 },
    { EMULATOR_BUTTON_DOWN | EMULATOR_BUTTON_A, 0x07 },
    { EMULATOR_BUTTON_DOWN | EMULATOR_BUTTON_B, 0xBA },
    { EMULATOR_BUTTON_RIGHT, 0x05 },
    { EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_A, 0x7C },
    { EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_B, 0x13 }
};

static const uint16_t *palette_at(uint8_t byte_offset)
{
    return &colors[byte_offset / sizeof(colors[0])];
}

/* The palettes of an entry: a triplet and which of it the sprites use. */
static BootPalettes palettes_of(uint8_t entry)
{
    const uint8_t *triplet = triplets[entry & ((1U << TRIPLET_INDEX_BITS) - 1)];
    unsigned flags = entry >> TRIPLET_INDEX_BITS;
    uint8_t background = triplet[2];
    uint8_t obj0 = flags & OBJ0_OWN ? triplet[0] : background;
    uint8_t obj1 = flags & OBJ1_OWN ? triplet[1]
                   : flags & OBJ1_FIRST ? triplet[0] : background;

    return (BootPalettes){
        .background = palette_at(background),
        .sprites = { palette_at(obj0), palette_at(obj1) }
    };
}

BootPalettes boot_palettes_pick(uint8_t checksum, uint8_t fourth_letter)
{
    return palettes_of(entries[find_entry(checksum, fourth_letter)]);
}

bool boot_palettes_pick_by_buttons(uint8_t buttons, BootPalettes *palettes)
{
    for (size_t i = 0;
         i < sizeof(combinations) / sizeof(combinations[0]); i++) {
        if (combinations[i].buttons == buttons) {
            *palettes = palettes_of(combinations[i].entry);
            return true;
        }
    }

    return false;
}
