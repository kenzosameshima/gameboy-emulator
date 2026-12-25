/*
 * The colours the CGB's boot ROM gives a DMG game by its title, or by the
 * buttons held while it runs. The titles are made up for the test, except for
 * a few names, and the expected colours come from the disassembly named in
 * src/boot_palettes.c.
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
static const char *state_path = "test_boot_palettes.state";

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

/*
 * The colours of the 12 choices by buttons, as the disassembly's
 * JoypadCombosTripletIDsAndFlags gives them. SameBoy's boot ROM has the same.
 */
static const uint16_t brown[4] = { 0x7FFF, 0x32BF, 0x00D0, 0x0000 };
static const uint16_t green[4] = { 0x7FFF, 0x1BEF, 0x0200, 0x0000 };
static const uint16_t blue[4] = { 0x7FFF, 0x7E8C, 0x7C00, 0x0000 };
static const uint16_t pastel[4] = { 0x53FF, 0x4A5F, 0x7E52, 0x0000 };
static const uint16_t yellow_red[4] = { 0x7FFF, 0x03FF, 0x001F, 0x0000 };
static const uint16_t yellow_brown[4] = { 0x7FFF, 0x03FF, 0x012F, 0x0000 };
static const uint16_t bright_green[4] = { 0x7FFF, 0x03EA, 0x011F, 0x0000 };
static const uint16_t gray[4] = { 0x7FFF, 0x5294, 0x294A, 0x0000 };
static const uint16_t inverted[4] = { 0x0000, 0x4200, 0x037F, 0x7FFF };
static const uint16_t dark_brown[4] = { 0x639F, 0x4279, 0x15B0, 0x04CB };
static const uint16_t dark_blue[4] = { 0x7FFF, 0x6E31, 0x454A, 0x0000 };

static const struct {
    uint8_t buttons;
    Expected colors;
} choices[] = {
    { EMULATOR_BUTTON_UP, { brown, brown, brown } },
    { EMULATOR_BUTTON_UP | EMULATOR_BUTTON_A, { red, green, blue } },
    { EMULATOR_BUTTON_UP | EMULATOR_BUTTON_B, { dark_brown, brown, brown } },
    { EMULATOR_BUTTON_LEFT, { blue, red, green } },
    { EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_A, { dark_blue, red, brown } },
    { EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_B, { gray, gray, gray } },
    { EMULATOR_BUTTON_DOWN, { pastel, pastel, pastel } },
    { EMULATOR_BUTTON_DOWN | EMULATOR_BUTTON_A,
      { yellow_red, yellow_red, yellow_red } },
    { EMULATOR_BUTTON_DOWN | EMULATOR_BUTTON_B,
      { yellow_brown, blue, green } },
    { EMULATOR_BUTTON_RIGHT,
      { bright_green, bright_green, bright_green } },
    { EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_A,
      { unknown_background, red, red } },
    { EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_B,
      { inverted, inverted, inverted } }
};

enum { CHOICES = sizeof(choices) / sizeof(choices[0]) };

/* A CGB that has loaded the ROM image with these buttons held at boot. */
static Emulator *boot(EmulatorModel model, uint8_t buttons)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, model);
    emulator_set_boot_buttons(emulator, buttons);
    test_write_file(rom_path, rom, ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    return emulator;
}

static void assert_colors(const Emulator *emulator, Expected expected)
{
    assert_palette(emulator->ppu.bg_palettes, 0, expected.background);
    assert_palette(emulator->ppu.obj_palettes, 0, expected.obj0);
    assert_palette(emulator->ppu.obj_palettes, 1, expected.obj1);
}

/* The choice the buttons make, or -1. */
static int choice_of(unsigned buttons)
{
    for (int i = 0; i < CHOICES; i++) {
        if (choices[i].buttons == buttons) {
            return i;
        }
    }

    return -1;
}

/*
 * Every mask there is: the 12 pick their colours and every other one leaves
 * those of the title. Held buttons request the joypad interrupt, as the boot
 * ROM's reads of P1 would, and are not held in the machine that starts.
 */
static void test_buttons(void)
{
    clear_rom();
    set_title("TETRIS");

    for (unsigned buttons = 0; buttons <= 0xFF; buttons++) {
        int choice = choice_of(buttons);
        Emulator *emulator = boot(EMULATOR_MODEL_CGB, (uint8_t)buttons);

        assert_colors(emulator, choice >= 0
            ? choices[choice].colors
            : (Expected){ yellow_red, yellow_red, yellow_red });
        assert(emulator->interrupts.interrupt_flag ==
               (buttons == 0 ? 0x01 : 0x11));
        assert(emulator->joypad.pressed == 0);
        assert(emulator->ppu.bcps == 0x88 && emulator->ppu.ocps == 0x90);
        emulator_destroy(emulator);
    }
}

/* Unlike the choice by title, the one by buttons is for every DMG game. The
 * title still gives B and the logo on the map. */
static void test_buttons_any_publisher(void)
{
    clear_rom();
    set_title("TETRIS");
    rom[HEADER_OLD_LICENSEE] = 0x08;

    for (int i = 0; i < CHOICES; i++) {
        Emulator *emulator = boot(EMULATOR_MODEL_CGB, choices[i].buttons);

        assert_colors(emulator, choices[i].colors);
        assert(emulator->cpu.registers.b == 0);
        emulator_destroy(emulator);
    }

    clear_rom();
    set_sum(0x43, 'A');
    Emulator *emulator = boot(EMULATOR_MODEL_CGB, EMULATOR_BUTTON_UP);

    assert(emulator->cpu.registers.b == 0x43);
    assert(emulator->cpu.registers.h == 0x99 &&
           emulator->cpu.registers.l == 0x1A);
    emulator_destroy(emulator);
}

static size_t read_state(Emulator *emulator, uint8_t *out, size_t capacity)
{
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);

    FILE *file = fopen(state_path, "rb");

    assert(file != NULL);
    size_t size = fread(out, 1, capacity, file);
    assert(size < capacity);
    assert(fclose(file) == 0);
    return size;
}

/* A DMG has no such choice and a CGB game gets no palettes of the boot ROM:
 * the whole machine is the same with and without the buttons. */
static void assert_no_effect(EmulatorModel model)
{
    static uint8_t plain[0x40000];
    static uint8_t held[0x40000];

    for (int i = 0; i < CHOICES; i++) {
        Emulator *emulator = boot(model, 0);
        size_t size = read_state(emulator, plain, sizeof(plain));

        emulator_destroy(emulator);
        emulator = boot(model, choices[i].buttons);
        assert(read_state(emulator, held, sizeof(held)) == size);
        assert(memcmp(plain, held, size) == 0);
        emulator_destroy(emulator);
    }
}

static void test_buttons_left_alone(void)
{
    clear_rom();
    set_title("TETRIS");
    assert_no_effect(EMULATOR_MODEL_DMG);

    rom[HEADER_CGB_FLAG] = 0x80;
    assert_no_effect(EMULATOR_MODEL_CGB);
    rom[HEADER_CGB_FLAG] = 0xC0;
    assert_no_effect(EMULATOR_MODEL_AUTO);
}

/* The choice is made for the next load and stays, whatever is pressed in the
 * machine; a save state has its own colours and leaves it alone. */
static void test_buttons_setting(void)
{
    const Expected title = { yellow_red, yellow_red, yellow_red };
    const Expected up = { brown, brown, brown };
    const Expected down = { pastel, pastel, pastel };

    clear_rom();
    set_title("TETRIS");
    Emulator *emulator = boot(EMULATOR_MODEL_CGB, 0);

    /* Buttons pressed in the running machine are not held at the next boot. */
    emulator_set_buttons(emulator, EMULATOR_BUTTON_UP);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert_colors(emulator, title);

    emulator_set_boot_buttons(emulator, EMULATOR_BUTTON_UP);
    assert_colors(emulator, title);
    emulator_set_buttons(emulator, EMULATOR_BUTTON_DOWN);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert_colors(emulator, up);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert_colors(emulator, up);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);

    emulator_set_boot_buttons(emulator, EMULATOR_BUTTON_DOWN);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert_colors(emulator, down);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert_colors(emulator, up);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert_colors(emulator, down);

    emulator_set_boot_buttons(emulator, 0);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert_colors(emulator, title);
    emulator_destroy(emulator);

    emulator_set_boot_buttons(NULL, EMULATOR_BUTTON_UP);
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
    test_buttons();
    test_buttons_any_publisher();
    test_buttons_left_alone();
    test_buttons_setting();

    assert(remove(rom_path) == 0);
    assert(remove(state_path) == 0);
    printf("Boot palette tests passed!\n");

    return 0;
}
