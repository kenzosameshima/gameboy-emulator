/*
 * The CGB's colours, through the Bus and the picture, on the three machines of
 * hardware.h: palette memory and its registers, tile attributes, the sprites'
 * palettes and banks, and what is drawn over what. src/ppu.c and
 * src/ppu_render.c say where each rule comes from.
 *
 * Expected pixels are worked out by hand from the tile bytes below. Every
 * colour in palette memory is a different number, so a pixel tells the palette
 * and the colour it came from: see BG() and OBJ().
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "test_util.h"

enum {
    MACHINES = 3,
    MAP_LOW = 0x9800,
    MAP_HIGH = 0x9C00,

    /* LCDC: the LCD on with the tiles at 8000, and what a test adds. */
    LCD = PPU_LCDC_LCD_ENABLE | PPU_LCDC_TILE_DATA_UNSIGNED,
    BG_ON = PPU_LCDC_BG_ENABLE,
    OBJ_ON = PPU_LCDC_OBJ_ENABLE,
    TALL = PPU_LCDC_OBJ_TALL,
    WINDOW_ON = PPU_LCDC_WINDOW_ENABLE | PPU_LCDC_WINDOW_MAP_HIGH,

    IDENTITY = 0xE4,

    /* Tiles, the same number in both banks where both are set. */
    SHAPE = 1,
    HALF = 2,           /* color 0 on the left, 1 on the right */
    SOLID_3 = 3,
    SOLID_2 = 4,
    SOLID_1 = 5
};

/* The colour that fill_palettes() puts in each place. */
#define BG(palette, color) ((uint16_t)(0x0100 + (palette) * 4 + (color)))
#define OBJ(palette, color) ((uint16_t)(0x0200 + (palette) * 4 + (color)))

static const HardwareMode machines[MACHINES] = {
    HARDWARE_DMG, HARDWARE_CGB_COMPATIBILITY, HARDWARE_CGB
};

static uint8_t read(TestMachine *m, uint16_t address)
{
    return bus_read(&m->bus, address);
}

static void write(TestMachine *m, uint16_t address, uint8_t value)
{
    bus_write(&m->bus, address, value);
}

/* Straight into the memory, which compatibility mode does not open. */
static void put_vram(TestMachine *m, unsigned bank, unsigned address,
                     uint8_t value)
{
    m->ppu.vram[bank * PPU_VRAM_SIZE + (address - PPU_VRAM_START)] = value;
}

static void put_row(TestMachine *m, unsigned bank, unsigned tile, unsigned row,
                    uint8_t low, uint8_t high)
{
    put_vram(m, bank, 0x8000 + tile * 16 + row * 2, low);
    put_vram(m, bank, 0x8000 + tile * 16 + row * 2 + 1, high);
}

static void put_solid(TestMachine *m, unsigned tile, unsigned color)
{
    for (unsigned row = 0; row < 8; row++) {
        put_row(m, 0, tile, row, (color & 1) != 0 ? 0xFF : 0x00,
                (color & 2) != 0 ? 0xFF : 0x00);
    }
}

static void put_map(TestMachine *m, unsigned address, uint8_t tile,
                    uint8_t attributes)
{
    put_vram(m, 0, address, tile);
    put_vram(m, 1, address, attributes);
}

/* A sprite whose top left pixel is (x, y). */
static void put_sprite(TestMachine *m, unsigned index, unsigned x, unsigned y,
                       uint8_t tile, uint8_t flags)
{
    uint8_t *entry = &m->ppu.oam[index * 4];

    entry[0] = (uint8_t)(y + 16);
    entry[1] = (uint8_t)(x + 8);
    entry[2] = tile;
    entry[3] = flags;
}

static void fill_palettes(TestMachine *m)
{
    for (unsigned i = 0; i < 32; i++) {
        uint16_t bg = BG(0, i);
        uint16_t obj = OBJ(0, i);

        m->ppu.bg_palettes[i * 2] = (uint8_t)bg;
        m->ppu.bg_palettes[i * 2 + 1] = (uint8_t)(bg >> 8);
        m->ppu.obj_palettes[i * 2] = (uint8_t)obj;
        m->ppu.obj_palettes[i * 2 + 1] = (uint8_t)(obj >> 8);
    }
}

/*
 * The LCD off, distinct colours, and the tiles. SHAPE in bank 0 is
 *   row 0: 1 2 3 0 0 0 0 2     row 7: 3 0 0 0 0 0 0 0
 * and in bank 1
 *   row 0: 0 0 0 0 1 1 1 1     row 7: 2 2 2 2 0 0 0 0
 * with color 0 in the rows between.
 */
static void begin(TestMachine *m, HardwareMode hardware)
{
    test_machine_init(m);
    m->hardware = hardware;
    write(m, PPU_LCDC_ADDRESS, 0x00);
    ppu_reset(&m->ppu);
    write(m, PPU_LCDC_ADDRESS, 0x00);
    write(m, PPU_BGP_ADDRESS, IDENTITY);
    write(m, PPU_OBP0_ADDRESS, IDENTITY);
    write(m, PPU_OBP1_ADDRESS, IDENTITY);
    fill_palettes(m);

    put_row(m, 0, SHAPE, 0, 0xA0, 0x61);
    put_row(m, 0, SHAPE, 7, 0x80, 0x80);
    put_row(m, 1, SHAPE, 0, 0x0F, 0x00);
    put_row(m, 1, SHAPE, 7, 0x00, 0xF0);

    for (unsigned row = 0; row < 8; row++) {
        put_row(m, 0, HALF, row, 0x0F, 0x00);
    }

    put_solid(m, SOLID_3, 3);
    put_solid(m, SOLID_2, 2);
    put_solid(m, SOLID_1, 1);
}

static void run_to(TestMachine *m, unsigned ly, PpuMode mode)
{
    while (m->ppu.ly != ly || m->ppu.mode != mode) {
        ppu_step(&m->ppu, 4);
    }
}

/* Switches the LCD on and runs until the second picture is drawn: line 0 of the
 * first has no sprites. */
static void draw(TestMachine *m, uint8_t lcdc)
{
    write(m, PPU_LCDC_ADDRESS, lcdc);
    run_to(m, PPU_SCREEN_HEIGHT, PPU_MODE_VBLANK);
    run_to(m, 0, PPU_MODE_DRAWING);
    run_to(m, PPU_SCREEN_HEIGHT, PPU_MODE_VBLANK);
}

static void expect_pixel(const TestMachine *m, unsigned x, unsigned y,
                         uint16_t want)
{
    uint16_t got = m->ppu.framebuffer[y * PPU_SCREEN_WIDTH + x];

    if (got != want) {
        fprintf(stderr, "machine %d, pixel (%u,%u): got %04X, want %04X\n",
                (int)m->hardware, x, y, got, want);
    }

    assert(got == want);
}

/* The 8 pixels from (x, y) are colors of a palette that starts at `base`. */
static void expect_row(const TestMachine *m, unsigned x, unsigned y,
                       uint16_t base, const uint8_t colors[8])
{
    for (unsigned i = 0; i < 8; i++) {
        expect_pixel(m, x + i, y, (uint16_t)(base + colors[i]));
    }
}

static void expect_span(const TestMachine *m, unsigned from, unsigned to,
                        unsigned y, uint16_t want)
{
    for (unsigned x = from; x < to; x++) {
        expect_pixel(m, x, y, want);
    }
}

/* ---- The registers ---- */

/*
 * Each register on each machine: what it reads after the reset, then after
 * each of three writes, with the LCD off.
 */
static void test_register_reads(void)
{
    static const uint8_t written[3] = { 0x00, 0xFF, 0x1A };
    static const struct {
        uint16_t address;
        uint8_t reads[MACHINES][4];
    } registers[] = {
        { PPU_BCPS_ADDRESS, { { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0x40, 0x40, 0xFF, 0x5A },
                              { 0x40, 0x40, 0xFF, 0x5A } } },
        /* The index stays 0, so each write replaces the first byte. */
        { PPU_BCPD_ADDRESS, { { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0x00, 0x00, 0xFF, 0x1A } } },
        { PPU_OCPS_ADDRESS, { { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0x40, 0x40, 0xFF, 0x5A },
                              { 0x40, 0x40, 0xFF, 0x5A } } },
        { PPU_OCPD_ADDRESS, { { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0x00, 0x00, 0xFF, 0x1A } } },
        { PPU_OPRI_ADDRESS, { { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0xFF, 0xFF, 0xFF, 0xFF },
                              { 0xFE, 0xFE, 0xFF, 0xFE } } },
        /* The neighbours stay unmapped. */
        { 0xFF67, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF } } },
        { 0xFF6D, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF } } }
    };

    for (size_t r = 0; r < sizeof(registers) / sizeof(registers[0]); r++) {
        for (size_t i = 0; i < MACHINES; i++) {
            TestMachine m;
            uint16_t address = registers[r].address;

            test_machine_init(&m);
            m.hardware = machines[i];
            write(&m, PPU_LCDC_ADDRESS, 0x00);

            for (size_t step = 0; step < 4; step++) {
                if (step > 0) {
                    write(&m, address, written[step - 1]);
                }

                uint8_t got = read(&m, address);
                uint8_t want = registers[r].reads[i][step];

                if (got != want) {
                    fprintf(stderr, "%04X, machine %zu, step %zu: got %02X, "
                            "want %02X\n", (unsigned)address, i, step, got,
                            want);
                }

                assert(got == want);
            }

            test_machine_destroy(&m);
        }
    }
}

typedef struct PaletteRegisters {
    uint16_t index;
    uint16_t data;
} PaletteRegisters;

static const PaletteRegisters palette_registers[2] = {
    { PPU_BCPS_ADDRESS, PPU_BCPD_ADDRESS },
    { PPU_OCPS_ADDRESS, PPU_OCPD_ADDRESS }
};

/* All 64 bytes of each memory, written with the index moving on by itself. */
static void test_palette_memory_is_written_through_the_index(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);

    for (unsigned k = 0; k < 2; k++) {
        write(&m, palette_registers[k].index, 0x80);

        for (unsigned i = 0; i < 64; i++) {
            write(&m, palette_registers[k].data, (uint8_t)(0x40 + 64 * k + i));
        }

        /* From 63 the index goes back to 0, and bit 7 stays. */
        assert(read(&m, palette_registers[k].index) == 0xC0);
    }

    for (unsigned k = 0; k < 2; k++) {
        for (uint8_t i = 0; i < 64; i++) {
            /* A read does not move the index, with bit 7 set either. */
            write(&m, palette_registers[k].index, (uint8_t)(0x80 | i));
            assert(read(&m, palette_registers[k].data) == 0x40 + 64 * k + i);
            assert(read(&m, palette_registers[k].data) == 0x40 + 64 * k + i);
            assert(read(&m, palette_registers[k].index) == (0xC0 | i));
        }

        /* Without bit 7 a write does not move it. */
        write(&m, palette_registers[k].index, 0x3F);
        write(&m, palette_registers[k].data, 0x11);
        write(&m, palette_registers[k].data, 0x22);
        assert(read(&m, palette_registers[k].index) == 0x7F);
        assert(read(&m, palette_registers[k].data) == 0x22);
    }

    assert(m.ppu.bg_palettes[62] == 0x40 + 62);
    assert(m.ppu.bg_palettes[63] == 0x22);
    assert(m.ppu.obj_palettes[0] == 0x80);
    assert(m.ppu.obj_palettes[63] == 0x22);

    test_machine_destroy(&m);
}

/* While the PPU draws, the data registers are closed, but a write still moves
 * the index. The index registers are always open. */
static void test_palette_memory_is_closed_while_drawing(void)
{
    static const struct {
        unsigned ly;
        PpuMode mode;
        bool open;
    } moments[] = {
        { 1, PPU_MODE_OAM_SCAN, true },
        { 1, PPU_MODE_DRAWING, false },
        { 1, PPU_MODE_HBLANK, true },
        { 144, PPU_MODE_VBLANK, true }
    };

    for (unsigned k = 0; k < 2; k++) {
        const PaletteRegisters *at = &palette_registers[k];
        TestMachine m;

        begin(&m, HARDWARE_CGB);
        write(&m, PPU_LCDC_ADDRESS, LCD | BG_ON);

        for (size_t i = 0; i < sizeof(moments) / sizeof(moments[0]); i++) {
            uint8_t *memory = k == 0 ? m.ppu.bg_palettes : m.ppu.obj_palettes;
            bool open = moments[i].open;

            memory[5] = 0x12;
            run_to(&m, moments[i].ly, moments[i].mode);

            /* It closes and opens a few dots after the mode changes (see
             * test_cgb_timing). */
            ppu_step(&m.ppu, 4);

            write(&m, at->index, 0x05);
            assert(read(&m, at->index) == 0x45);
            assert(read(&m, at->data) == (open ? 0x12 : 0xFF));
            write(&m, at->data, 0x34);
            assert(read(&m, at->index) == 0x45);
            assert(memory[5] == (open ? 0x34 : 0x12));

            write(&m, at->index, 0x85);
            write(&m, at->data, 0x56);
            assert(read(&m, at->index) == 0xC6);
            assert(memory[5] == (open ? 0x56 : 0x12));
        }

        test_machine_destroy(&m);
    }
}

/* A DMG has no such registers. Compatibility mode has the index ones, but a
 * write to a data register does nothing, not even move the index. */
static void test_palette_memory_is_locked_outside_cgb_mode(void)
{
    static const uint8_t index_reads[2] = { 0xFF, 0xC5 };

    for (size_t i = 0; i < MACHINES - 1; i++) {
        for (unsigned k = 0; k < 2; k++) {
            TestMachine m;

            begin(&m, machines[i]);
            write(&m, palette_registers[k].index, 0x85);
            write(&m, palette_registers[k].data, 0x34);
            assert(read(&m, palette_registers[k].index) == index_reads[i]);
            assert(read(&m, palette_registers[k].data) == 0xFF);
            assert(m.ppu.bg_palettes[5] == 0x01);       /* as filled */
            assert(m.ppu.obj_palettes[5] == 0x02);

            test_machine_destroy(&m);
        }
    }
}

/* Bit 15 is kept in palette memory but is no part of the colour. */
static void test_bit_15_is_not_shown(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    write(&m, PPU_BCPS_ADDRESS, 0x81);
    write(&m, PPU_BCPD_ADDRESS, 0xD2);
    write(&m, PPU_BCPS_ADDRESS, 0x01);
    assert(read(&m, PPU_BCPD_ADDRESS) == 0xD2);

    /* The low byte is still 00, from BG(0, 0). */
    draw(&m, LCD | BG_ON);
    expect_pixel(&m, 0, 0, 0x5200);

    test_machine_destroy(&m);
}

static void test_reset_clears_the_palettes(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    write(&m, PPU_BCPS_ADDRESS, 0x85);
    write(&m, PPU_OCPS_ADDRESS, 0x86);
    write(&m, PPU_OPRI_ADDRESS, 0x01);
    ppu_reset(&m.ppu);

    assert(read(&m, PPU_BCPS_ADDRESS) == 0x40);
    assert(read(&m, PPU_OCPS_ADDRESS) == 0x40);
    assert(read(&m, PPU_OPRI_ADDRESS) == 0xFE);

    for (unsigned i = 0; i < PPU_PALETTE_MEMORY_SIZE; i++) {
        assert(m.ppu.bg_palettes[i] == 0);
        assert(m.ppu.obj_palettes[i] == 0);
    }

    test_machine_destroy(&m);
}

/* ---- Tile attributes ---- */

/* The rows of SHAPE, plain and mirrored: bank, row, then _X for the mirror. */
static const uint8_t BANK0_ROW0[8] = { 1, 2, 3, 0, 0, 0, 0, 2 };
static const uint8_t BANK0_ROW0_X[8] = { 2, 0, 0, 0, 0, 3, 2, 1 };
static const uint8_t BANK0_ROW7[8] = { 3, 0, 0, 0, 0, 0, 0, 0 };
static const uint8_t BANK0_ROW7_X[8] = { 0, 0, 0, 0, 0, 0, 0, 3 };
static const uint8_t BANK1_ROW0[8] = { 0, 0, 0, 0, 1, 1, 1, 1 };
static const uint8_t BANK1_ROW0_X[8] = { 1, 1, 1, 1, 0, 0, 0, 0 };
static const uint8_t BANK1_ROW7[8] = { 2, 2, 2, 2, 0, 0, 0, 0 };
static const uint8_t BANK1_ROW7_X[8] = { 0, 0, 0, 0, 2, 2, 2, 2 };

/* The same tile with each attribute, side by side. */
static const struct {
    uint8_t attributes;
    uint8_t palette;
    const uint8_t *top;         /* what screen lines 0 and 7 show */
    const uint8_t *bottom;
} attribute_cases[] = {
    { 0x00, 0, BANK0_ROW0, BANK0_ROW7 },
    { 0x05, 5, BANK0_ROW0, BANK0_ROW7 },
    { 0x07, 7, BANK0_ROW0, BANK0_ROW7 },
    { 0x20, 0, BANK0_ROW0_X, BANK0_ROW7_X },
    { 0x40, 0, BANK0_ROW7, BANK0_ROW0 },
    { 0x60, 0, BANK0_ROW7_X, BANK0_ROW0_X },
    { 0x08, 0, BANK1_ROW0, BANK1_ROW7 },
    { 0x2B, 3, BANK1_ROW0_X, BANK1_ROW7_X },
    { 0x4C, 4, BANK1_ROW7, BANK1_ROW0 },
    { 0x10, 0, BANK0_ROW0, BANK0_ROW7 },        /* the unused bit */
    { 0x80, 0, BANK0_ROW0, BANK0_ROW7 }
};

enum {
    ATTRIBUTE_CASES = sizeof(attribute_cases) / sizeof(attribute_cases[0])
};

static void test_background_attributes(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);

    /* No shades here: BGP does nothing. */
    write(&m, PPU_BGP_ADDRESS, 0x00);

    for (unsigned i = 0; i < ATTRIBUTE_CASES; i++) {
        put_map(&m, MAP_LOW + i, SHAPE, attribute_cases[i].attributes);
    }

    draw(&m, LCD | BG_ON);

    for (unsigned i = 0; i < ATTRIBUTE_CASES; i++) {
        uint16_t base = BG(attribute_cases[i].palette, 0);

        expect_row(&m, i * 8, 0, base, attribute_cases[i].top);
        expect_row(&m, i * 8, 7, base, attribute_cases[i].bottom);
    }

    /* A tile that is all color 0 shows its own palette's too. */
    expect_pixel(&m, 159, 0, BG(0, 0));
    test_machine_destroy(&m);

    /* Three pixels to the left, every pixel keeps its own tile's. */
    begin(&m, HARDWARE_CGB);
    put_map(&m, MAP_LOW, SHAPE, 0x05);
    put_map(&m, MAP_LOW + 1, SHAPE, 0x2B);
    write(&m, PPU_SCX_ADDRESS, 3);
    draw(&m, LCD | BG_ON);
    expect_span(&m, 0, 4, 0, BG(5, 0));
    expect_pixel(&m, 4, 0, BG(5, 2));
    expect_row(&m, 5, 0, BG(3, 0), BANK1_ROW0_X);
    test_machine_destroy(&m);
}

/* The window's attributes are behind its own map. */
static void test_window_attributes(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    write(&m, PPU_WX_ADDRESS, 7 + 40);

    for (unsigned i = 0; i < ATTRIBUTE_CASES; i++) {
        put_map(&m, MAP_HIGH + i, SHAPE, attribute_cases[i].attributes);
        put_map(&m, MAP_LOW + i, SHAPE, 0x06);
    }

    draw(&m, LCD | BG_ON | WINDOW_ON);
    expect_row(&m, 32, 0, BG(6, 0), BANK0_ROW0);

    for (unsigned i = 0; i < ATTRIBUTE_CASES; i++) {
        uint16_t base = BG(attribute_cases[i].palette, 0);

        expect_row(&m, 40 + i * 8, 0, base, attribute_cases[i].top);
        expect_row(&m, 40 + i * 8, 7, base, attribute_cases[i].bottom);
    }

    test_machine_destroy(&m);
}

/* Tile 80 is at 8800 in either bank when the tile numbers are signed. */
static void test_tile_bank_with_signed_tile_numbers(void)
{
    static const uint8_t ones[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
    static const uint8_t twos[8] = { 2, 2, 2, 2, 2, 2, 2, 2 };
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    put_vram(&m, 0, 0x8800, 0xFF);          /* the low plane, color 1 */
    put_vram(&m, 1, 0x8801, 0xFF);          /* the high plane, color 2 */
    put_map(&m, MAP_LOW, 0x80, 0x00);
    put_map(&m, MAP_LOW + 1, 0x80, 0x08);
    draw(&m, PPU_LCDC_LCD_ENABLE | BG_ON);
    expect_row(&m, 0, 0, BG(0, 0), ones);
    expect_row(&m, 8, 0, BG(0, 0), twos);
    test_machine_destroy(&m);
}

/* ---- Compatibility mode ---- */

/*
 * A DMG's shades, and in compatibility mode the colours they pick: background
 * palette 0 through BGP, sprite palettes 0 and 1 through OBP0 and OBP1. None
 * of the CGB's attribute bits counts.
 */
static void test_dmg_palettes_pick_the_colors(void)
{
    /* 1B maps color 0 to 3, 1 to 2, 2 to 1 and 3 to 0; 6C maps 1 to 3, 2 to 2
     * and 3 to 1. */
    static const uint8_t background[8] = { 2, 1, 0, 3, 3, 3, 3, 1 };
    static const uint8_t obp0[8] = { 3, 2, 1, 0, 0, 0, 0, 2 };
    static const uint8_t obp1[8] = { 2, 1, 0, 0, 0, 0, 0, 1 };

    for (size_t i = 0; i < MACHINES - 1; i++) {
        bool cgb = hardware_is_cgb(machines[i]);
        TestMachine m;

        begin(&m, machines[i]);
        write(&m, PPU_BGP_ADDRESS, 0x1B);
        write(&m, PPU_OBP0_ADDRESS, 0x6C);
        write(&m, PPU_OBP1_ADDRESS, 0x1B);
        put_map(&m, MAP_LOW, SHAPE, 0xEF);
        put_sprite(&m, 0, 16, 0, SHAPE, 0x0F);
        put_sprite(&m, 1, 32, 0, SHAPE, 0x1F);
        draw(&m, LCD | BG_ON | OBJ_ON);

        expect_row(&m, 0, 0, cgb ? BG(0, 0) : 0, background);

        for (unsigned x = 0; x < 8; x++) {
            bool clear = x >= 3 && x < 7;       /* the sprite's color 0 */
            uint16_t behind = cgb ? BG(0, 3) : 3;

            expect_pixel(&m, 16 + x, 0, clear ? behind
                : (uint16_t)((cgb ? OBJ(0, 0) : 0) + obp0[x]));
            expect_pixel(&m, 32 + x, 0, clear ? behind
                : (uint16_t)((cgb ? OBJ(1, 0) : 0) + obp1[x]));
        }

        test_machine_destroy(&m);
    }
}

/* ---- What is drawn over what ---- */

/*
 * LCDC bit 0 clear blanks the background and the window on a DMG and in
 * compatibility mode. In CGB mode both are still drawn.
 */
static void test_lcdc_bit_0_clear(void)
{
    static const uint16_t blank[MACHINES - 1] = { 0, BG(0, 0) };

    for (size_t i = 0; i < MACHINES; i++) {
        TestMachine m;

        begin(&m, machines[i]);
        write(&m, PPU_WX_ADDRESS, 7 + 40);
        put_map(&m, MAP_LOW, SHAPE, 0x05);
        put_map(&m, MAP_HIGH, SHAPE, 0x06);
        draw(&m, LCD | WINDOW_ON);

        if (hardware_in_cgb_mode(machines[i])) {
            expect_row(&m, 0, 0, BG(5, 0), BANK0_ROW0);
            expect_row(&m, 40, 0, BG(6, 0), BANK0_ROW0);
        } else {
            expect_span(&m, 0, 160, 0, blank[i]);
        }

        test_machine_destroy(&m);
    }
}

/*
 * A sprite over a tile whose left half is color 0 and right half color 1, for
 * every state of the three priority bits. Over color 0 the sprite always
 * shows.
 */
static void test_background_and_sprite_priority(void)
{
    static const struct {
        uint8_t master;             /* LCDC bit 0 */
        uint8_t sprite;             /* bit 7 of the sprite's flags */
        uint8_t tile;               /* bit 7 of the tile's attributes */
        bool background_in_cgb_mode;
        bool background_elsewhere;  /* where a tile has no attributes */
    } cases[] = {
        { 0, 0x00, 0x00, false, false },
        { 0, 0x00, 0x80, false, false },
        { 0, 0x80, 0x00, false, false },
        { 0, 0x80, 0x80, false, false },
        { 1, 0x00, 0x00, false, false },
        { 1, 0x00, 0x80, true, false },
        { 1, 0x80, 0x00, true, true },
        { 1, 0x80, 0x80, true, true }
    };
    static const uint16_t sprite_pixel[MACHINES] = { 3, OBJ(0, 3), OBJ(0, 3) };
    static const uint16_t tile_pixel[MACHINES] = { 1, BG(0, 1), BG(0, 1) };

    for (size_t i = 0; i < MACHINES; i++) {
        for (size_t c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
            bool background = hardware_in_cgb_mode(machines[i])
                ? cases[c].background_in_cgb_mode
                : cases[c].background_elsewhere;
            TestMachine m;

            begin(&m, machines[i]);
            put_map(&m, MAP_LOW, HALF, cases[c].tile);
            put_sprite(&m, 0, 0, 0, SOLID_3, cases[c].sprite);
            draw(&m, (uint8_t)(LCD | OBJ_ON | cases[c].master));
            expect_span(&m, 0, 4, 0, sprite_pixel[i]);
            expect_span(&m, 4, 8, 0,
                        background ? tile_pixel[i] : sprite_pixel[i]);
            test_machine_destroy(&m);
        }
    }
}

/* ---- Sprites ---- */

/* Bits 0-2 are the palette and bit 3 the bank; the DMG's palette bit and its
 * palettes do nothing. */
static void test_sprite_palette_and_bank(void)
{
    static const struct {
        uint8_t flags;
        uint8_t palette;
        const uint8_t *top;
    } sprites[] = {
        { 0x00, 0, BANK0_ROW0 },
        { 0x07, 7, BANK0_ROW0 },
        { 0x10, 0, BANK0_ROW0 },
        { 0x0D, 5, BANK1_ROW0 },
        { 0x2A, 2, BANK1_ROW0_X },
        { 0x4B, 3, BANK1_ROW7 }
    };
    enum { COUNT = sizeof(sprites) / sizeof(sprites[0]) };
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    write(&m, PPU_OBP0_ADDRESS, 0x00);
    write(&m, PPU_OBP1_ADDRESS, 0x00);

    for (unsigned i = 0; i < COUNT; i++) {
        put_sprite(&m, i, i * 16, 0, SHAPE, sprites[i].flags);
    }

    draw(&m, LCD | BG_ON | OBJ_ON);

    for (unsigned i = 0; i < COUNT; i++) {
        for (unsigned x = 0; x < 8; x++) {
            uint8_t color = sprites[i].top[x];

            expect_pixel(&m, i * 16 + x, 0,
                         color == 0 ? BG(0, 0)
                                    : OBJ(sprites[i].palette, color));
        }
    }

    test_machine_destroy(&m);
}

/* Both tiles of a tall sprite come from the bank. */
static void test_tall_sprite_from_bank_1(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    put_row(&m, 1, 6, 0, 0xFF, 0x00);
    put_row(&m, 1, 7, 0, 0x00, 0xFF);
    put_sprite(&m, 0, 0, 0, 7, 0x09);
    draw(&m, LCD | BG_ON | OBJ_ON | TALL);
    expect_span(&m, 0, 8, 0, OBJ(1, 1));
    expect_span(&m, 0, 8, 8, OBJ(1, 2));
    test_machine_destroy(&m);
}

/*
 * The sprite first in OAM is 4 pixels to the right of the second. Where they
 * overlap the leftmost one shows, on a DMG and in compatibility mode; in CGB
 * mode the first in OAM. Writing OPRI changes that nowhere: the boot ROM's
 * choice is locked in.
 */
static void test_sprite_priority(void)
{
    static const uint16_t first[MACHINES] = { 3, OBJ(0, 3), OBJ(1, 3) };
    static const uint16_t second[MACHINES] = { 2, OBJ(0, 2), OBJ(2, 2) };

    for (size_t i = 0; i < MACHINES; i++) {
        for (uint8_t opri = 0; opri < 2; opri++) {
            unsigned edge = hardware_in_cgb_mode(machines[i]) ? 12 : 16;
            TestMachine m;

            begin(&m, machines[i]);
            write(&m, PPU_OPRI_ADDRESS, opri);
            put_sprite(&m, 0, 12, 0, SOLID_3, 0x01);
            put_sprite(&m, 1, 8, 0, SOLID_2, 0x02);
            draw(&m, LCD | BG_ON | OBJ_ON);
            expect_span(&m, 8, edge, 0, second[i]);
            expect_span(&m, edge, 20, 0, first[i]);
            test_machine_destroy(&m);
        }
    }
}

/* The sprites are ranked before the background is looked at: one that is
 * behind it still hides the sprites after it in OAM. */
static void test_a_hidden_sprite_hides_later_ones(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    put_map(&m, MAP_LOW, HALF, 0x00);
    put_map(&m, MAP_LOW + 1, SOLID_1, 0x00);
    put_sprite(&m, 0, 4, 0, SOLID_3, 0x81);
    put_sprite(&m, 1, 0, 0, SOLID_2, 0x02);
    draw(&m, LCD | BG_ON | OBJ_ON);

    /* Pixels 4 to 7 have both sprites and color 1 behind them. */
    expect_span(&m, 0, 4, 0, OBJ(2, 2));
    expect_span(&m, 4, 12, 0, BG(0, 1));
    test_machine_destroy(&m);
}

/* ---- Writes while a line is drawn ---- */

/* A palette written at the first chance after a line, which is a few dots into
 * HBlank, shows from the next line on. */
static void test_palette_written_in_hblank(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);
    write(&m, PPU_LCDC_ADDRESS, LCD | BG_ON);
    run_to(&m, 0, PPU_MODE_DRAWING);
    run_to(&m, 0, PPU_MODE_HBLANK);
    write(&m, PPU_BCPS_ADDRESS, 0x00);
    write(&m, PPU_BCPD_ADDRESS, 0x77);          /* too early */
    ppu_step(&m.ppu, 4);
    write(&m, PPU_BCPD_ADDRESS, 0x55);
    run_to(&m, 2, PPU_MODE_OAM_SCAN);

    expect_span(&m, 0, 160, 0, 0x0100);
    expect_span(&m, 0, 160, 1, 0x0155);
    test_machine_destroy(&m);
}

/* In CGB mode LCDC bit 0 cleared during a line only takes the background's
 * priority away, from that pixel on. */
static void test_master_priority_written_during_a_line(void)
{
    TestMachine m;

    begin(&m, HARDWARE_CGB);

    for (unsigned column = 0; column < 20; column++) {
        put_map(&m, MAP_LOW + column, SOLID_1, 0x83);
    }

    put_sprite(&m, 0, 0, 1, SOLID_3, 0x00);
    put_sprite(&m, 1, 152, 1, SOLID_3, 0x00);
    write(&m, PPU_LCDC_ADDRESS, LCD | BG_ON | OBJ_ON);
    run_to(&m, 1, PPU_MODE_DRAWING);

    while (m.ppu.line_dot < 180) {
        ppu_step(&m.ppu, 4);
    }

    write(&m, PPU_LCDC_ADDRESS, LCD | OBJ_ON);
    run_to(&m, 2, PPU_MODE_OAM_SCAN);

    expect_span(&m, 0, 152, 1, BG(3, 1));
    expect_span(&m, 152, 160, 1, OBJ(0, 3));
    test_machine_destroy(&m);
}

/*
 * WX matching at a boundary between tiles puts a blank pixel into the line: on
 * a DMG with the window off or already running, on a CGB only with it running,
 * whatever it runs. Dots are those of test_ppu_render, which has the DMG's
 * cases.
 */
static void test_wx_match_at_a_tile_boundary(void)
{
    for (size_t i = 0; i < MACHINES; i++) {
        bool cgb = hardware_is_cgb(machines[i]);
        uint16_t bg = cgb ? BG(0, 0) : 0;
        TestMachine m;

        /* Off: WX 15 matches pixel 8, the first of a tile. */
        begin(&m, machines[i]);
        put_map(&m, MAP_LOW, SOLID_1, 0x00);
        put_map(&m, MAP_LOW + 1, SOLID_3, 0x00);
        write(&m, PPU_WX_ADDRESS, 15);

        /* On for line 0, where WY is met. */
        write(&m, PPU_LCDC_ADDRESS, LCD | BG_ON | WINDOW_ON);
        run_to(&m, 1, PPU_MODE_OAM_SCAN);
        write(&m, PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(&m, PPU_SCREEN_HEIGHT, PPU_MODE_VBLANK);
        expect_span(&m, 0, 8, 1, (uint16_t)(bg + 1));
        expect_pixel(&m, 8, 1, cgb ? (uint16_t)(bg + 3) : bg);
        expect_span(&m, 9, 16, 1, (uint16_t)(bg + 3));
        expect_pixel(&m, 16, 1, cgb ? bg : (uint16_t)(bg + 3));
        test_machine_destroy(&m);

        /* Running: WX 4 shows 5 pixels of tile 0; 12 then matches pixel 5. */
        begin(&m, machines[i]);
        put_map(&m, MAP_HIGH, SOLID_2, 0x00);
        put_map(&m, MAP_HIGH + 1, SOLID_3, 0x00);
        put_map(&m, MAP_HIGH + 2, SOLID_2, 0x00);
        write(&m, PPU_WX_ADDRESS, 4);
        write(&m, PPU_LCDC_ADDRESS, LCD | BG_ON | WINDOW_ON);
        run_to(&m, 1, PPU_MODE_DRAWING);

        while (m.ppu.line_dot < 98) {
            ppu_step(&m.ppu, 4);
        }

        assert(m.ppu.line_dot == 98);
        write(&m, PPU_WX_ADDRESS, 12);
        run_to(&m, 2, PPU_MODE_OAM_SCAN);
        expect_span(&m, 0, 5, 1, (uint16_t)(bg + 2));
        expect_pixel(&m, 5, 1, bg);
        expect_span(&m, 6, 14, 1, (uint16_t)(bg + 3));
        expect_pixel(&m, 14, 1, (uint16_t)(bg + 2));
        test_machine_destroy(&m);
    }
}

int main(void)
{
    test_register_reads();
    test_palette_memory_is_written_through_the_index();
    test_palette_memory_is_closed_while_drawing();
    test_palette_memory_is_locked_outside_cgb_mode();
    test_bit_15_is_not_shown();
    test_reset_clears_the_palettes();
    test_background_attributes();
    test_window_attributes();
    test_tile_bank_with_signed_tile_numbers();
    test_dmg_palettes_pick_the_colors();
    test_lcdc_bit_0_clear();
    test_background_and_sprite_priority();
    test_sprite_palette_and_bank();
    test_tall_sprite_from_bank_1();
    test_sprite_priority();
    test_a_hidden_sprite_hides_later_ones();
    test_palette_written_in_hblank();
    test_master_priority_written_during_a_line();
    test_wx_match_at_a_tile_boundary();

    printf("CGB colour tests passed!\n");

    return 0;
}
