/*
 * The colours the CGB's boot ROM gives a DMG game by its title. The titles are
 * made up for the test, except for a few names, and the expected colours come
 * from the disassembly named in src/boot_palettes.c.
 *
 * boot_palettes.c is included to check its tables against each other.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "../src/boot_palettes.c"
#include "../src/emulator_internal.h"
#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,

    HEADER_TITLE = 0x0134,
    HEADER_CGB_FLAG = 0x0143,
    HEADER_NEW_LICENSEE = 0x0144,
    HEADER_OLD_LICENSEE = 0x014B,

    /* The title byte that makes up the sum of an invented title. */
    FILLER = 4
};

static const char *rom_path = "test_boot_palettes_rom.gb";

static uint8_t rom[ROM_SIZE];

static const uint16_t unknown_background[4] = {
    0x7FFF, 0x1BEF, 0x6180, 0x0000
};
static const uint16_t red[4] = { 0x7FFF, 0x421F, 0x1CF2, 0x0000 };

typedef struct Expected {
    const uint16_t *background;
    const uint16_t *obj0;
    const uint16_t *obj1;
} Expected;

static void clear_rom(void)
{
    memset(rom, 0, sizeof(rom));
    rom[HEADER_OLD_LICENSEE] = 0x01;
}

static void set_title(const char *title)
{
    memcpy(rom + HEADER_TITLE, title, strlen(title));
}

/* A title with this fourth letter whose bytes add up to `sum`. */
static void set_sum(uint8_t sum, char fourth_letter)
{
    rom[HEADER_TITLE + 3] = (uint8_t)fourth_letter;
    rom[HEADER_TITLE + FILLER] = (uint8_t)(sum - (uint8_t)fourth_letter);
}

static void assert_palette(const uint8_t *memory, size_t palette,
                           const uint16_t want[4])
{
    for (size_t i = 0; i < 4; i++) {
        size_t at = 2 * (palette * 4 + i);
        unsigned got = memory[at] | (unsigned)memory[at + 1] << 8;

        if (got != want[i]) {
            fprintf(stderr, "palette %zu, color %zu: got %04X, want %04X\n",
                    palette, i, got, want[i]);
        }

        assert(got == want[i]);
    }
}

/* Loads the ROM image on a CGB and checks the three palettes of the game. */
static void assert_game(Expected expected)
{
    static const uint16_t white[4] = { 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF };
    static const uint16_t unset[4] = { 0, 0, 0, 0 };
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_CGB);
    test_write_file(rom_path, rom, ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);

    assert_palette(emulator->ppu.bg_palettes, 0, expected.background);
    assert_palette(emulator->ppu.obj_palettes, 0, expected.obj0);
    assert_palette(emulator->ppu.obj_palettes, 1, expected.obj1);

    for (size_t i = 1; i < 8; i++) {
        assert_palette(emulator->ppu.bg_palettes, i, white);
    }

    for (size_t i = 2; i < 8; i++) {
        assert_palette(emulator->ppu.obj_palettes, i, unset);
    }

    emulator_destroy(emulator);
}

static void assert_unknown_game(void)
{
    assert_game((Expected){ unknown_background, red, red });
}

/* Checksums that stand for one entry each. */
static void test_unique_checksum(void)
{
    static const uint16_t green[4] = { 0x7FFF, 0x1BEF, 0x0200, 0x0000 };
    static const uint16_t yellow[4] = { 0x7FFF, 0x03FF, 0x001F, 0x0000 };

    clear_rom();
    set_title("TETRIS");            /* DB */
    assert_game((Expected){ yellow, yellow, yellow });

    clear_rom();
    set_title("POKEMON RED");       /* 14 */
    assert_game((Expected){ red, green, red });
}

/* B3 is shared by three titles, with B, U or R as their fourth letter. */
static void test_shared_checksum(void)
{
    static const uint16_t blue[4] = { 0x7FFF, 0x7E8C, 0x7C00, 0x0000 };

    /* B: sources in the middle of a palette, three different ones. */
    static const uint16_t b_background[4] = { 0x7E74, 0x03FF, 0x0180, 0x0000 };
    static const uint16_t b_obj0[4] = { 0x299F, 0x001A, 0x000C, 0x0000 };
    static const uint16_t b_obj1[4] = { 0x7C00, 0x7FFF, 0x3FFF, 0x7E00 };

    static const uint16_t u_background[4] = { 0x7FFF, 0x42B5, 0x3DC8, 0x0000 };
    static const uint16_t u_sprites[4] = { 0x7FFF, 0x01DF, 0x0112, 0x0000 };

    static const uint16_t r_background[4] = { 0x7FFF, 0x03EA, 0x011F, 0x0000 };
    static const uint16_t r_obj1[4] = { 0x7FFF, 0x7EEB, 0x001F, 0x7C00 };

    clear_rom();
    set_sum(0xB3, 'B');
    assert_game((Expected){ b_background, b_obj0, b_obj1 });

    clear_rom();
    set_sum(0xB3, 'U');
    assert_game((Expected){ u_background, u_sprites, u_sprites });

    clear_rom();
    set_sum(0xB3, 'R');
    assert_game((Expected){ r_background, r_background, r_obj1 });

    clear_rom();
    set_title("POKEMON BLUE");      /* 61, E */
    assert_game((Expected){ blue, red, blue });
}

static void test_unknown_games(void)
{
    /* A fourth letter of none of the titles, one of another checksum's, and
     * a checksum with fewer than three rows. */
    clear_rom();
    set_sum(0xB3, 'X');
    assert_unknown_game();
    clear_rom();
    set_sum(0xB3, 'E');
    assert_unknown_game();
    clear_rom();
    set_sum(0x46, 'X');
    assert_unknown_game();

    /* Nintendo's, but not in the table. */
    clear_rom();
    set_sum(0x02, 'A');
    assert_unknown_game();
}

static void test_licensee(void)
{
    static const uint16_t yellow[4] = { 0x7FFF, 0x03FF, 0x001F, 0x0000 };

    clear_rom();
    set_title("TETRIS");
    rom[HEADER_OLD_LICENSEE] = 0x08;
    assert_unknown_game();

    rom[HEADER_OLD_LICENSEE] = 0x33;
    memcpy(rom + HEADER_NEW_LICENSEE, "08", 2);
    assert_unknown_game();

    memcpy(rom + HEADER_NEW_LICENSEE, "01", 2);
    assert_game((Expected){ yellow, yellow, yellow });
}

/* A game for the CGB sets its own colours, whatever its title. */
static void test_cgb_game(void)
{
    static const uint16_t white[4] = { 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF };
    static const uint16_t unset[4] = { 0, 0, 0, 0 };

    clear_rom();
    set_title("TETRIS");
    rom[HEADER_CGB_FLAG] = 0x80;
    assert_game((Expected){ white, unset, unset });
}

/* Every entry names a triplet, and every offset four colours. */
static void test_tables(void)
{
    size_t color_count = sizeof(colors) / sizeof(colors[0]);
    size_t triplet_count = sizeof(triplets) / sizeof(triplets[0]);

    assert(color_count == 30 * 4);
    assert(triplet_count == 29);
    assert(sizeof(fourth_letters) - 1 == 29);

    for (size_t i = 0; i < sizeof(entries); i++) {
        assert((entries[i] & 0x1FU) < triplet_count);
    }

    for (size_t i = 0; i < triplet_count; i++) {
        for (size_t j = 0; j < 3; j++) {
            assert(triplets[i][j] % 2 == 0);
            assert(triplets[i][j] / 2U + 4U <= color_count);
        }
    }

    for (size_t i = 0; i < sizeof(checksums); i++) {
        for (size_t j = 0; j < i; j++) {
            assert(checksums[i] != checksums[j]);
        }
    }

    for (unsigned checksum = 0; checksum < 256; checksum++) {
        for (unsigned letter = 0; letter < 256; letter++) {
            assert(find_entry((uint8_t)checksum, (uint8_t)letter) <
                   sizeof(entries));
        }
    }
}

int main(void)
{
    test_tables();
    test_unique_checksum();
    test_shared_checksum();
    test_unknown_games();
    test_licensee();
    test_cgb_game();

    assert(remove(rom_path) == 0);
    printf("Boot palette tests passed!\n");

    return 0;
}
