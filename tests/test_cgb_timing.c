/*
 * What a CGB does a few dots off from a DMG: when a write to a PPU register
 * takes hold during drawing, what the fetchers do that a DMG's do not, when
 * palette memory is closed, the STAT write and the end of HALT.
 *
 * The dots are worked out by hand from the pictures and verdicts of ROMs that
 * were checked on a console with a CPU CGB C, named at each test: mealybug
 * tearoom (the *_cgb_c.png pictures), AGE and gambatte. Without scrolling and
 * sprites, pixel x comes out at dot 92 + x, and the fetch of the tile for
 * columns 8 to 15 begins at dot 92, with 2 dots for each of its three steps:
 * the number, the low byte and the high byte.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/emulator_internal.h"
#include "test_util.h"

enum {
    MAP_LOW = 0x1800,
    MAP_HIGH = 0x1C00,
    MAP_COLUMNS = 32,

    LCD = PPU_LCDC_LCD_ENABLE,
    BG_ON = PPU_LCDC_BG_ENABLE,
    OBJ_ON = PPU_LCDC_OBJ_ENABLE,
    OBJ_TALL = PPU_LCDC_OBJ_TALL,
    BG_MAP_HIGH = PPU_LCDC_BG_MAP_HIGH,
    TILES_8000 = PPU_LCDC_TILE_DATA_UNSIGNED,
    WINDOW_ON = PPU_LCDC_WINDOW_ENABLE,

    IDENTITY = 0xE4,
    BLANK = 0,          /* a tile of color 0 */
    SOLID = 1,          /* a tile of color 3 */

    DRAWING_END = 80 + 172
};

static Ppu ppu;
static InterruptRegisters interrupts;
static HardwareMode hardware;
static SpeedSwitch speed;

static void write(uint16_t address, uint8_t value)
{
    ppu_write(&ppu, address, value);
}

/* The LCD off, both kinds of palette memory with a colour for each number that
 * is the number itself, and tiles BLANK and SOLID. */
static void begin(HardwareMode mode, bool doubled)
{
    hardware = mode;
    interrupts_init(&interrupts);
    speed_init(&speed, &hardware);
    speed.doubled = doubled;
    ppu_init(&ppu, &interrupts, &hardware, &speed);
    write(PPU_LCDC_ADDRESS, 0x00);
    write(PPU_BGP_ADDRESS, IDENTITY);
    write(PPU_OBP0_ADDRESS, IDENTITY);

    for (unsigned color = 0; color < 4; color++) {
        ppu.bg_palettes[color * 2] = (uint8_t)color;
        ppu.obj_palettes[color * 2] = (uint8_t)color;
    }

    memset(ppu.vram + SOLID * 16, 0xFF, 16);
}

static void run_to(unsigned ly, unsigned dot)
{
    while (ppu.ly != ly || ppu.line_dot != dot) {
        ppu_step(&ppu, 1);
    }
}

/* The color number on line `y`: a shade on a DMG, and the same number as a
 * colour on a CGB (see begin()). */
static unsigned pixel(unsigned x, unsigned y)
{
    return ppu.framebuffer[y * PPU_SCREEN_WIDTH + x];
}

static void expect(unsigned x, unsigned y, unsigned want)
{
    if (pixel(x, y) != want) {
        fprintf(stderr, "pixel (%u,%u): got %u, want %u\n", x, y, pixel(x, y),
                want);
    }

    assert(pixel(x, y) == want);
}

/* Fills every row of 8 lines of a tile with the same two bytes. */
static void put_rows(size_t vram_offset, uint8_t low, uint8_t high)
{
    for (unsigned row = 0; row < 8; row++) {
        ppu.vram[vram_offset + row * 2] = low;
        ppu.vram[vram_offset + row * 2 + 1] = high;
    }
}

/* ---- When a write takes hold ---- */

/*
 * A write at dot D is seen by a DMG's fetch steps that begin at D - 1 or later,
 * and by a CGB's from D + 1, since both the write and the read differ by a dot:
 * mealybug's m3_lcdc_bg_map_change, m3_scx_high_5_bits and m3_scy_change, each
 * with its second version. In double speed LCDC takes hold a dot earlier (AGE
 * m3-bg-lcdc-ds).
 */
static void test_write_and_the_fetch_of_a_tile_number(void)
{
    static const struct {
        HardwareMode mode;
        bool doubled;
        unsigned dot;
        bool seen;
    } cases[] = {
        { HARDWARE_DMG, false, 93, true },
        { HARDWARE_DMG, false, 94, false },
        { HARDWARE_CGB_COMPATIBILITY, false, 91, true },
        { HARDWARE_CGB_COMPATIBILITY, false, 92, false },
        { HARDWARE_CGB, false, 91, true },
        { HARDWARE_CGB, false, 92, false },
        { HARDWARE_CGB, true, 92, true },
        { HARDWARE_CGB, true, 93, false }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t lcdc = LCD | BG_ON | TILES_8000;
        unsigned want = cases[i].seen ? 3 : 0;

        begin(cases[i].mode, cases[i].doubled);
        memset(ppu.vram + MAP_HIGH, SOLID, MAP_COLUMNS);
        write(PPU_LCDC_ADDRESS, lcdc);
        run_to(1, cases[i].dot);
        write(PPU_LCDC_ADDRESS, lcdc | BG_MAP_HIGH);
        run_to(2, 0);
        expect(7, 1, 0);
        expect(8, 1, want);
        expect(16, 1, 3);

        if (cases[i].doubled) {
            continue;
        }

        /* SCX 8 moves column 1 to the solid tile in column 2. */
        begin(cases[i].mode, false);
        memset(ppu.vram + MAP_LOW + 2, SOLID, MAP_COLUMNS - 2);
        write(PPU_LCDC_ADDRESS, lcdc);
        run_to(1, cases[i].dot);
        write(PPU_SCX_ADDRESS, 8);
        run_to(2, 0);
        expect(7, 1, 0);
        expect(8, 1, want);
        expect(16, 1, 3);

        /* SCY 8 moves to the map's second row. */
        begin(cases[i].mode, false);
        memset(ppu.vram + MAP_LOW + MAP_COLUMNS, SOLID, MAP_COLUMNS);
        write(PPU_LCDC_ADDRESS, lcdc);
        run_to(1, cases[i].dot);
        write(PPU_SCY_ADDRESS, 8);
        run_to(2, 0);
        expect(7, 1, 0);
        expect(8, 1, want);
        expect(16, 1, 3);
    }
}

/* The window at column 40 is compared with WX at dot 131. A CGB has the write
 * a dot later (gambatte's source, video.cpp). */
static void test_write_to_wx(void)
{
    static const struct {
        HardwareMode mode;
        unsigned dot;
        bool seen;
    } cases[] = {
        { HARDWARE_DMG, 131, true },
        { HARDWARE_DMG, 132, false },
        { HARDWARE_CGB, 130, true },
        { HARDWARE_CGB, 131, false }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].mode, false);
        memset(ppu.vram + MAP_HIGH, SOLID, MAP_COLUMNS);
        write(PPU_WX_ADDRESS, 200);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000 | WINDOW_ON |
                                PPU_LCDC_WINDOW_MAP_HIGH);
        run_to(1, cases[i].dot);
        write(PPU_WX_ADDRESS, 47);
        run_to(2, 0);
        expect(39, 1, 0);
        expect(40, 1, cases[i].seen ? 3 : 0);
    }
}

/*
 * The background switched off at a dot is off for the pixels from that dot on
 * a DMG and from the next one on a CGB. Only the DMG's first pixel, at dot 92,
 * looks a dot ahead (mealybug m3_lcdc_bg_en_change, m3_lcdc_obj_en_change and
 * its variant).
 */
static void test_background_switched_off(void)
{
    static const struct {
        HardwareMode mode;
        unsigned dot;
        unsigned first_blank;
    } cases[] = {
        { HARDWARE_DMG, 112, 20 },
        { HARDWARE_DMG, 93, 0 },
        { HARDWARE_CGB_COMPATIBILITY, 112, 21 },
        { HARDWARE_CGB_COMPATIBILITY, 92, 1 },
        { HARDWARE_CGB_COMPATIBILITY, 91, 0 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        unsigned first = cases[i].first_blank;

        begin(cases[i].mode, false);
        memset(ppu.vram + MAP_LOW, SOLID, MAP_COLUMNS);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
        run_to(1, cases[i].dot);
        write(PPU_LCDC_ADDRESS, LCD | TILES_8000);
        run_to(2, 0);

        if (first > 0) {
            expect(first - 1, 1, 3);
        }

        expect(first, 1, 0);
        expect(PPU_SCREEN_WIDTH - 1, 1, 0);
    }
}

/*
 * A palette write shows on a CGB from the pixel at its own dot. A DMG has it
 * one pixel earlier, where the old and the new value are ORed (mealybug
 * m3_bgp_change, m3_bgp_change_sprites and m3_obp0_change).
 */
static void test_palette_write_has_no_glitch(void)
{
    static const struct {
        HardwareMode mode;
        unsigned before;        /* column 19, at the dot before the write */
    } cases[] = {
        { HARDWARE_DMG, 3 },
        { HARDWARE_CGB_COMPATIBILITY, 1 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].mode, false);
        put_rows(BLANK * 16, 0xFF, 0x00);       /* now color 1 */
        write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
        run_to(1, 112);
        write(PPU_BGP_ADDRESS, 0x1B);           /* color 1 to shade 2 */
        run_to(2, 0);
        expect(18, 1, 1);
        expect(19, 1, cases[i].before);
        expect(20, 1, 2);
    }
}

/* ---- What the fetchers do ---- */

/*
 * The second tile, for column 8 less the SCX mod 8 the line began with, is the
 * map's at that column plus the whole of SCX as it is by then, and a DMG is a
 * pixel ahead (AGE's m3-bg-scx pictures of a DMG and of a CGB). One column of
 * the map is solid at a time.
 */
static void test_tile_column_counts_all_of_scx(void)
{
    static const struct {
        HardwareMode mode;
        uint8_t from;
        uint8_t to;
        unsigned column;
    } cases[] = {
        { HARDWARE_DMG, 7, 7, 1 }, { HARDWARE_DMG, 7, 6, 1 },
        { HARDWARE_DMG, 7, 5, 0 }, { HARDWARE_DMG, 7, 0, 0 },
        { HARDWARE_DMG, 0, 6, 1 }, { HARDWARE_DMG, 0, 7, 2 },
        { HARDWARE_CGB, 7, 7, 1 }, { HARDWARE_CGB, 7, 6, 0 },
        { HARDWARE_CGB, 7, 0, 0 }, { HARDWARE_CGB, 0, 7, 1 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned solid = 0; solid < 3; solid++) {
            unsigned start = 8u - cases[i].from;
            unsigned want = solid == cases[i].column ? 3 : 0;

            begin(cases[i].mode, false);
            ppu.vram[MAP_LOW + solid] = SOLID;
            write(PPU_SCX_ADDRESS, cases[i].from);
            write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
            run_to(1, cases[i].mode == HARDWARE_DMG ? 92 : 91);
            write(PPU_SCX_ADDRESS, cases[i].to);
            run_to(2, 0);
            expect(0, 1, solid == 0 ? 3 : 0);
            expect(start, 1, want);
            expect(start + 7, 1, want);
        }
    }
}

/*
 * The same when the window is switched off and the background goes on. The
 * window starts at column 7, and its second tile, for column 15, is read at dot
 * 106. A DMG being a pixel ahead there too is assumed: no ROM shows it.
 */
static void test_tile_column_after_the_window(void)
{
    static const struct {
        HardwareMode mode;
        unsigned column;
    } cases[] = {
        { HARDWARE_DMG, 2 }, { HARDWARE_CGB, 1 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t lcdc = LCD | BG_ON | TILES_8000 | PPU_LCDC_WINDOW_MAP_HIGH;

        begin(cases[i].mode, false);
        ppu.vram[MAP_LOW + cases[i].column] = SOLID;
        write(PPU_WX_ADDRESS, 14);
        write(PPU_LCDC_ADDRESS, lcdc | WINDOW_ON);
        run_to(1, 104);
        write(PPU_LCDC_ADDRESS, lcdc);
        run_to(2, 0);
        expect(14, 1, 0);
        expect(15, 1, 3);
        expect(22, 1, 3);
        expect(23, 1, 0);
    }
}

/*
 * A DMG's palette is the old and the new value together in the dot before a
 * write, but the line's first pixel is the new one's already (AGE's m3-bg-bgp;
 * assumed for the sprites' palettes). With SCX 1 it comes out at dot 93, and
 * under a sprite at column 0 at dot 103.
 */
static void test_first_pixel_has_no_mixed_palette(void)
{
    begin(HARDWARE_DMG, false);
    write(PPU_SCX_ADDRESS, 1);
    write(PPU_BGP_ADDRESS, 0xFF);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
    run_to(1, 94);
    write(PPU_BGP_ADDRESS, IDENTITY);
    run_to(1, 400);
    write(PPU_BGP_ADDRESS, 0xFF);
    run_to(2, 95);
    write(PPU_BGP_ADDRESS, IDENTITY);
    run_to(3, 0);
    expect(0, 1, 0);
    expect(1, 1, 0);
    expect(0, 2, 3);
    expect(1, 2, 3);
    expect(2, 2, 0);

    begin(HARDWARE_DMG, false);
    memcpy(ppu.oam, (const uint8_t[]){ 16, 8, SOLID, 0 }, 4);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000 | OBJ_ON);
    run_to(1, 104);
    write(PPU_OBP0_ADDRESS, 0x00);
    run_to(1, 400);
    write(PPU_OBP0_ADDRESS, IDENTITY);
    run_to(2, 105);
    write(PPU_OBP0_ADDRESS, 0x00);
    run_to(3, 0);
    expect(0, 1, 0);
    expect(1, 1, 0);
    expect(0, 2, 3);
    expect(1, 2, 3);
    expect(2, 2, 0);
}

/* A sprite whose layer is off still takes its 11 dots on a CGB (SameBoy;
 * gambatte sprites/, two more ROMs of which pass), but does not show. */
static void test_hidden_sprite_is_fetched(void)
{
    static const struct {
        HardwareMode mode;
        unsigned end;
    } cases[] = {
        { HARDWARE_DMG, DRAWING_END },
        { HARDWARE_CGB_COMPATIBILITY, DRAWING_END + 11 },
        { HARDWARE_CGB, DRAWING_END + 11 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].mode, false);
        memcpy(ppu.oam, (const uint8_t[]){ 16, 8, SOLID, 0 }, 4);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
        run_to(1, 81);
        assert(ppu.drawing_end_dot == cases[i].end);
        run_to(2, 0);
        expect(0, 1, 0);
    }
}

/*
 * The sprite at column 8 is fetched from dot 105. It is tile 2 while sprites
 * are tall, color 3, and tile 3 when they are not, color 0, so what shows is
 * how many of its two bytes were read before the write. A CGB reads them 2 dots
 * earlier into the fetch than a DMG (mealybug m3_lcdc_obj_size_change and
 * m3_lcdc_obj_size_change_scx).
 */
static void test_sprite_size_is_read_earlier(void)
{
    static const struct {
        HardwareMode mode;
        unsigned dot;
        unsigned color;
    } cases[] = {
        { HARDWARE_DMG, 109, 0 }, { HARDWARE_DMG, 110, 1 },
        { HARDWARE_DMG, 111, 1 }, { HARDWARE_DMG, 112, 3 },
        { HARDWARE_CGB_COMPATIBILITY, 106, 0 },
        { HARDWARE_CGB_COMPATIBILITY, 107, 1 },
        { HARDWARE_CGB_COMPATIBILITY, 108, 1 },
        { HARDWARE_CGB_COMPATIBILITY, 109, 3 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        uint8_t lcdc = LCD | BG_ON | TILES_8000 | OBJ_ON;

        begin(cases[i].mode, false);
        put_rows(2 * 16, 0xFF, 0xFF);
        memcpy(ppu.oam, (const uint8_t[]){ 16, 16, 3, 0 }, 4);
        write(PPU_LCDC_ADDRESS, lcdc | OBJ_TALL);
        run_to(1, cases[i].dot);
        write(PPU_LCDC_ADDRESS, lcdc);
        run_to(2, 0);
        expect(8, 1, cases[i].color);
    }
}

/* Checks the 8 pixels from column `x` on line `y`, given as two bytes. */
static void expect_bytes(unsigned x, unsigned y, unsigned low, unsigned high)
{
    for (unsigned i = 0; i < 8; i++) {
        unsigned bit = 7 - i;

        expect(x + i, y, ((high >> bit) & 1u) << 1 | ((low >> bit) & 1u));
    }
}

/*
 * LCDC bit 4 changing right after a byte's address went out spoils the byte on
 * a CGB (mealybug m3_lcdc_tile_sel_change and _win_change, each with its second
 * version). From 1 to 0 the byte is the tile's number, if that is below 80.
 */
static void test_tile_select_cleared_during_a_fetch(void)
{
    static const struct {
        uint8_t number;
        unsigned dot;
        uint8_t low;
        uint8_t high;
    } cases[] = {
        { 0x35, 93, 0x00, 0x00 },
        { 0x35, 94, 0x35, 0x00 },
        { 0x35, 95, 0xFF, 0x00 },
        { 0x35, 96, 0xFF, 0x35 },
        { 0x35, 97, 0xFF, 0xFF },
        { 0x85, 94, 0xFF, 0xFF }    /* the same tile with either setting */
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(HARDWARE_CGB_COMPATIBILITY, false);
        put_rows((size_t)cases[i].number * 16, 0xFF, 0xFF);
        memset(ppu.vram + MAP_LOW, cases[i].number, MAP_COLUMNS);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
        run_to(1, cases[i].dot);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(2, 0);
        expect_bytes(8, 1, cases[i].low, cases[i].high);
    }
}

/* From 0 to 1 the byte is the last one that was read with bit 4 set, also when
 * that was on an earlier line, or a sprite's. */
static void test_tile_select_set_during_a_fetch(void)
{
    uint8_t number = 0x35;

    begin(HARDWARE_CGB_COMPATIBILITY, false);
    put_rows((size_t)number * 16, 0x0F, 0x3C);
    put_rows(0x1000 + (size_t)number * 16, 0xFF, 0xFF);
    memset(ppu.vram + MAP_LOW, number, MAP_COLUMNS);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
    run_to(1, 300);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON);
    run_to(3, 94);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
    run_to(4, 0);
    expect_bytes(0, 3, 0xFF, 0xFF);
    expect_bytes(8, 3, 0x3C, 0x3C);
    expect_bytes(16, 3, 0x0F, 0x3C);

    /* A sprite at column 0 is fetched from dot 97 and moves the fetch of the
     * tile for column 16 to dot 111, so its low byte is read at 113. */
    begin(HARDWARE_CGB_COMPATIBILITY, false);
    put_rows(SOLID * 16, 0x00, 0xF0);
    put_rows((size_t)number * 16, 0x0F, 0x3C);
    put_rows(0x1000 + (size_t)number * 16, 0xFF, 0xFF);
    memset(ppu.vram + MAP_LOW, number, MAP_COLUMNS);
    memcpy(ppu.oam, (const uint8_t[]){ 16, 8, SOLID, 0 }, 4);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON);
    run_to(1, 113);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
    run_to(2, 0);
    expect_bytes(16, 1, 0xF0, 0x3C);

    /* The low byte at dot 94 is spoiled by a change from 1 to 0, and is the
     * tile's number. What is kept is still what VRAM gave, and the low byte at
     * dot 102 is that. */
    begin(HARDWARE_CGB_COMPATIBILITY, false);
    put_rows((size_t)number * 16, 0x0F, 0x3C);
    put_rows(0x1000 + (size_t)number * 16, 0xFF, 0xFF);
    memset(ppu.vram + MAP_LOW, number, MAP_COLUMNS);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
    run_to(1, 94);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON);
    run_to(1, 102);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON | TILES_8000);
    run_to(2, 0);
    expect_bytes(8, 1, number, 0xFF);
    expect_bytes(16, 1, 0x0F, 0x3C);
}

/* ---- What the CPU sees ---- */

/*
 * Palette memory closes 2 dots after the scan and opens 3 after drawing, or 1
 * and 2 in double speed: the only dots that pass all 28 of gambatte's ROMs for
 * the first (cgbpal_m3start*, ly0_late_cgbp*) and all 24 for the second
 * (cgbpal_m3end*).
 */
static void test_palette_memory_is_closed_off_drawing(void)
{
    static const struct {
        bool doubled;
        unsigned dot;
        bool open;
    } cases[] = {
        { false, 81, true }, { false, 82, false },
        { false, DRAWING_END + 2, false }, { false, DRAWING_END + 3, true },
        { true, 80, true }, { true, 81, false },
        { true, DRAWING_END + 1, false }, { true, DRAWING_END + 2, true }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(HARDWARE_CGB, cases[i].doubled);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(1, cases[i].dot);
        write(PPU_BCPS_ADDRESS, 2);
        assert(ppu_read(&ppu, PPU_BCPD_ADDRESS) == (cases[i].open ? 1 : 0xFF));
    }
}

/* What the CPU finds at a dot. */
typedef enum {
    LY_READS,           /* the value */
    STAT_READS,         /* the LYC flag, with LYC = LY, and the mode */
    OAM_READS,          /* 1 if open, as the next three */
    OAM_WRITES,
    VRAM_READS,
    VRAM_WRITES,
    DMA_HBLANK          /* whether the VRAM DMA takes it for HBlank */
} View;

static unsigned look(View view)
{
    enum { MARK = 0x5A };

    switch (view) {
        case LY_READS:
            return ppu_read(&ppu, PPU_LY_ADDRESS);

        case STAT_READS:
            return ppu_read(&ppu, PPU_STAT_ADDRESS) & 0x07;

        case OAM_READS:
            return ppu_read(&ppu, PPU_OAM_START) != 0xFF;

        case OAM_WRITES:
            write(PPU_OAM_START, MARK);
            return ppu.oam[0] == MARK;

        case VRAM_READS:
            return ppu_read(&ppu, PPU_VRAM_START) != 0xFF;

        case VRAM_WRITES:
            write(PPU_VRAM_START, MARK);
            return ppu.vram[0] == MARK;

        case DMA_HBLANK:
        default:
            return ppu_hblank_for_dma(&ppu);
    }
}

/*
 * What the CPU sees around the changes of a line, by the dot of the access:
 * each row has the last dot of the old and the first of the new. At normal speed
 * a program gets to dots other than 2 past a multiple of 4 only after a switch
 * to double speed and back, as gambatte's ROMs with lcdoffset or offset1 to
 * offset3 in the name do, from which, all checked on a CPU CGB C, the dots come.
 * AGE's lcd-align-ly-cgbBC reads LY at all of them; at dot 453, 3 dots off, it
 * has 0, 2, 80 and 98 for lines 1, 2, 8F and 98. The others are in lycint_ly/,
 * lycint_lycflag/, ly0/, enable_display/, oam_access/, vram_m3/ and
 * dma/hdma_late_enable_*.
 */
static void test_what_the_cpu_sees_by_dot(void)
{
    enum {
        FLAG = PPU_STAT_LYC_FLAG,
        HBLANK = PPU_MODE_HBLANK,
        VBLANK = PPU_MODE_VBLANK,
        SCAN = PPU_MODE_OAM_SCAN,
        DRAWING = PPU_MODE_DRAWING
    };

    static const struct {
        bool doubled;
        View view;
        uint8_t ly;
        uint16_t dot;
        unsigned before;    /* at the dot before */
        unsigned want;
    } cases[] = {
        /* 5 AND 6 is 4. */
        { false, LY_READS, 5, 452, 5, 4 }, { false, LY_READS, 5, 454, 4, 6 },
        { false, LY_READS, 1, 454, 0, 2 }, { false, LY_READS, 2, 454, 2, 3 },
        { false, LY_READS, 0x8F, 454, 0x80, 0x90 },
        { true, LY_READS, 5, 453, 5, 4 }, { true, LY_READS, 5, 454, 4, 6 },
        { false, LY_READS, 152, 454, 152, 153 },
        { false, LY_READS, 153, 2, 153, 0 }, { true, LY_READS, 153, 3, 153, 0 },

        /* The line after the LCD is switched on ends at dot 454. */
        { false, LY_READS, 0, 452, 0, 1 }, { true, LY_READS, 0, 452, 0, 1 },

        { false, STAT_READS, 5, 454, FLAG | HBLANK, HBLANK },
        { false, STAT_READS, 5, 455, HBLANK, SCAN },
        { true, STAT_READS, 5, 455, FLAG | HBLANK, SCAN },
        { false, STAT_READS, 5, 79, FLAG | SCAN, FLAG | DRAWING },
        { true, STAT_READS, 5, 79, FLAG | SCAN, FLAG | DRAWING },
        { false, STAT_READS, 5, DRAWING_END - 1, FLAG | DRAWING,
          FLAG | HBLANK },
        { true, STAT_READS, 5, DRAWING_END, FLAG | DRAWING, FLAG | HBLANK },
        { false, STAT_READS, 143, 454, FLAG | HBLANK, HBLANK },
        { true, STAT_READS, 143, 455, FLAG | HBLANK, HBLANK },
        { false, STAT_READS, 153, 6, FLAG | VBLANK, VBLANK },
        { true, STAT_READS, 153, 7, FLAG | VBLANK, VBLANK },
        { false, STAT_READS, 153, 454, VBLANK, HBLANK },
        { false, STAT_READS, 153, 455, HBLANK, SCAN },
        { true, STAT_READS, 153, 455, VBLANK, SCAN },

        { false, OAM_READS, 5, 454, 1, 0 }, { true, OAM_READS, 5, 455, 1, 0 },
        { false, OAM_READS, 153, 454, 1, 0 },
        { false, OAM_WRITES, 5, 454, 1, 0 }, { true, OAM_WRITES, 5, 454, 1, 0 },
        { false, OAM_WRITES, 5, 79, 0, 0 }, { true, OAM_WRITES, 5, 79, 0, 0 },
        { false, OAM_WRITES, 0, 78, 1, 0 }, { true, OAM_WRITES, 0, 78, 1, 0 },
        { false, OAM_READS, 143, 455, 1, 1 }, { false, OAM_WRITES, 143, 455, 1, 1 },

        { false, VRAM_READS, 5, 81, 1, 0 }, { true, VRAM_READS, 5, 80, 1, 0 },
        { false, VRAM_WRITES, 5, 81, 1, 0 }, { true, VRAM_WRITES, 5, 80, 1, 0 },
        { false, VRAM_READS, 0, 81, 1, 0 }, { false, VRAM_WRITES, 0, 81, 1, 0 },

        { false, DMA_HBLANK, 5, 455, 1, 0 }, { true, DMA_HBLANK, 5, 455, 1, 0 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned back = 0; back < 2; back++) {
            unsigned want = back != 0 ? cases[i].before : cases[i].want;

            begin(HARDWARE_CGB, cases[i].doubled);
            write(PPU_LYC_ADDRESS, cases[i].ly);
            write(PPU_LCDC_ADDRESS, LCD | BG_ON);
            run_to(cases[i].ly, cases[i].dot - back);

            unsigned got = look(cases[i].view);

            if (got != want) {
                fprintf(stderr, "case %zu, %u back: got %u, want %u\n", i, back,
                        got, want);
            }

            assert(got == want);
        }
    }
}

/*
 * A DMG's STAT write reads as every enable set for a moment, and so asks for an
 * interrupt in HBlank whatever is written. A CGB's does not (SameBoy; gambatte
 * has 127 more ROMs pass without it).
 */
static void test_stat_write_has_no_glitch(void)
{
    static const struct {
        HardwareMode mode;
        uint8_t value;
        bool requested;
    } cases[] = {
        { HARDWARE_DMG, 0x00, true },
        { HARDWARE_CGB_COMPATIBILITY, 0x00, false },
        { HARDWARE_CGB, 0x00, false },
        { HARDWARE_CGB, PPU_STAT_HBLANK_INTERRUPT, true }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].mode, false);
        write(PPU_LYC_ADDRESS, 100);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(1, 300);
        interrupts.interrupt_flag = 0;
        write(PPU_STAT_ADDRESS, cases[i].value);
        ppu_step(&ppu, 4);
        assert((interrupts.interrupt_flag != 0) == cases[i].requested);
    }
}

static bool stat_requested(void)
{
    return (interrupts.interrupt_flag & INTERRUPT_LCD_STAT) != 0;
}

/*
 * A CGB's STAT interrupt gets a write to STAT or LYC 2 T-cycles into its
 * M-cycle, after what happens on that dot, and compares a new LYC only on dots
 * that are a multiple of 4. The dots are those at which gambatte's ROMs write.
 */
static void test_stat_and_lyc_writes_land_later(void)
{
    enum {
        LYC = PPU_STAT_LYC_INTERRUPT,
        OAM = PPU_STAT_OAM_INTERRUPT,
        VBLANK = PPU_STAT_VBLANK_INTERRUPT,
        HBLANK = PPU_STAT_HBLANK_INTERRUPT
    };

    static const struct {
        const char *name;
        bool doubled;
        uint8_t stat;           /* before the write */
        uint8_t lyc;
        unsigned ly;            /* when the M-cycle of the write begins */
        unsigned dot;
        uint16_t address;
        uint8_t value;
        bool requested;
    } cases[] = {
        { "LYC disabled before its line", false, LYC, 5,
          4, 450, PPU_STAT_ADDRESS, 0, false },
        { "LYC disabled as its line begins", false, LYC, 5,
          4, 454, PPU_STAT_ADDRESS, 0, true },
        { "LYC disabled before its line, doubled", true, LYC, 5,
          4, 454, PPU_STAT_ADDRESS, 0, false },
        { "LYC disabled on its line, doubled", true, LYC, 5,
          5, 0, PPU_STAT_ADDRESS, 0, true },

        { "VBlank disabled as it begins", false, VBLANK, 200,
          143, 454, PPU_STAT_ADDRESS, 0, false },
        { "VBlank disabled in it", false, VBLANK, 200,
          144, 2, PPU_STAT_ADDRESS, 0, true },
        { "line 0's pulse disabled as it begins", false, OAM, 200,
          153, 454, PPU_STAT_ADDRESS, 0, false },
        { "line 0's pulse disabled in it", false, OAM, 200,
          0, 2, PPU_STAT_ADDRESS, 0, true },

        { "the pulse enabled as the line begins", false, 0, 200,
          4, 454, PPU_STAT_ADDRESS, OAM, true },
        { "the pulse enabled as it ends", false, 0, 200,
          5, 0, PPU_STAT_ADDRESS, OAM, false },
        { "the pulse enabled on the line, doubled", true, 0, 200,
          5, 0, PPU_STAT_ADDRESS, OAM, true },
        { "the pulse enabled after it, doubled", true, 0, 200,
          5, 2, PPU_STAT_ADDRESS, OAM, false },
        { "line 144's pulse enabled in time", false, 0, 200,
          143, 450, PPU_STAT_ADDRESS, OAM, true },
        { "line 144's pulse enabled as VBlank begins", false, 0, 200,
          143, 454, PPU_STAT_ADDRESS, OAM, false },

        { "HBlank enabled at its end, doubled", true, 0, 200,
          4, 452, PPU_STAT_ADDRESS, HBLANK, true },
        { "HBlank enabled after it, doubled", true, 0, 200,
          4, 454, PPU_STAT_ADDRESS, HBLANK, false },
        { "HBlank enabled before VBlank, doubled", true, 0, 200,
          143, 454, PPU_STAT_ADDRESS, HBLANK, true },

        { "LYC moved on in time for a comparison", false, LYC, 5,
          5, 446, PPU_LYC_ADDRESS, 6, true },
        { "LYC moved on along with LY", false, LYC, 5,
          5, 450, PPU_LYC_ADDRESS, 6, false },
        { "LYC = 153 compared at dot 4, doubled", true, LYC, 200,
          153, 2, PPU_LYC_ADDRESS, 153, true },
        { "LYC = 153 after that, doubled", true, LYC, 200,
          153, 4, PPU_LYC_ADDRESS, 153, false },
        { "LYC = 0 after that, doubled", true, LYC, 200,
          153, 4, PPU_LYC_ADDRESS, 0, true },

        /* These write what is there already. */
        { "LYC on the line after HBlank", false, LYC | HBLANK, 6,
          5, 450, PPU_LYC_ADDRESS, 6, true },
        { "LYC = 144 after HBlank", false, LYC | HBLANK, 144,
          143, 450, PPU_LYC_ADDRESS, 144, false }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        CpuCycles cycle = cases[i].doubled ? 2 : 4;
        bool early = cases[i].dot < 100;

        begin(HARDWARE_CGB, cases[i].doubled);
        write(PPU_STAT_ADDRESS, cases[i].stat);
        write(PPU_LYC_ADDRESS, cases[i].lyc);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);

        /* Line 0 is one of the second frame. */
        run_to(cases[i].ly == 0 ? 153 : cases[i].ly - early, 440);
        interrupts.interrupt_flag = 0;
        run_to(cases[i].ly, cases[i].dot);
        write(cases[i].address, cases[i].value);

        for (unsigned dots = 0; dots < 16; dots += cycle) {
            ppu_step(&ppu, cycle);
        }

        if (stat_requested() != cases[i].requested) {
            fprintf(stderr, "%s: requested %d\n", cases[i].name,
                    stat_requested());
            assert(false);
        }
    }
}

/* The dot at which a new LYC that matches asks for the interrupt. The registers
 * read as written at once. */
static void test_new_lyc_waits_for_a_comparison(void)
{
    static const struct {
        HardwareMode mode;
        bool doubled;
        unsigned dot;
        unsigned requested_at;
    } cases[] = {
        { HARDWARE_DMG, false, 50, 52 },
        { HARDWARE_CGB, false, 48, 52 }, { HARDWARE_CGB, false, 49, 52 },
        { HARDWARE_CGB, false, 50, 56 }, { HARDWARE_CGB, false, 51, 56 },
        { HARDWARE_CGB, true, 50, 52 }, { HARDWARE_CGB, true, 51, 56 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].mode, cases[i].doubled);
        write(PPU_LYC_ADDRESS, 200);
        write(PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(5, cases[i].dot);
        interrupts.interrupt_flag = 0;
        write(PPU_LYC_ADDRESS, 5);
        assert(ppu_read(&ppu, PPU_LYC_ADDRESS) == 5);
        assert((ppu_read(&ppu, PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);

        assert(!stat_requested());
        ppu_step(&ppu, cases[i].doubled ? 2 : 4);

        while (ppu.line_dot < cases[i].requested_at) {
            assert(!stat_requested());
            ppu_step(&ppu, 1);
        }

        assert(stat_requested());
    }
}

/* A step shorter than the time a write takes to land has it land at its end. */
static void test_write_lands_in_a_short_step(void)
{
    begin(HARDWARE_CGB, false);
    write(PPU_LYC_ADDRESS, 143);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON);
    run_to(143, 454);
    interrupts.interrupt_flag = 0;
    write(PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    ppu_step(&ppu, 1);
    assert(interrupts.interrupt_flag == INTERRUPT_LCD_STAT);
    assert(ppu.ly == 143 && ppu.line_dot == 455);
}

/*
 * On a DMG, whether a write to STAT or LYC in the M-cycles around a line's end,
 * or what comes after it, raises the interrupt line. The dots are those the
 * gambatte ROMs write at.
 */
static void test_dmg_writes_around_a_line_end(void)
{
    enum {
        LYC = PPU_STAT_LYC_INTERRUPT,
        OAM = PPU_STAT_OAM_INTERRUPT,
        VBLANK = PPU_STAT_VBLANK_INTERRUPT,
        HBLANK = PPU_STAT_HBLANK_INTERRUPT
    };
    static const struct {
        const char *name;
        uint8_t stat;           /* before the write */
        uint8_t lyc;
        unsigned ly;            /* when the M-cycle of the write begins */
        unsigned dot;
        uint16_t address;
        uint8_t value;
        bool requested;
    } cases[] = {
        { "the pulse enabled while LYC holds", LYC, 5,
          5, 450, PPU_STAT_ADDRESS, OAM, true },
        { "the pulse enabled as LYC ends", LYC, 5,
          5, 454, PPU_STAT_ADDRESS, OAM, false },
        { "the pulse enabled with no LYC", LYC, 200,
          5, 454, PPU_STAT_ADDRESS, OAM, true },
        { "the pulse enabled with LYC not enabled", 0, 5,
          5, 454, PPU_STAT_ADDRESS, OAM, true },
        { "HBlank enabled as LYC = 143 ends", LYC, 143,
          143, 454, PPU_STAT_ADDRESS, HBLANK, false },
        { "VBlank enabled as LYC = 144 ends", LYC, 144,
          144, 454, PPU_STAT_ADDRESS, VBLANK, false },
        { "VBlank enabled after LYC = 144", LYC, 144,
          145, 2, PPU_STAT_ADDRESS, VBLANK, true },

        { "LYC moved on an M-cycle early", LYC, 5,
          5, 450, PPU_LYC_ADDRESS, 6, true },
        { "LYC moved on along with LY", LYC, 5,
          5, 454, PPU_LYC_ADDRESS, 6, false },
        { "LYC moved on an M-cycle late", LYC, 5,
          6, 2, PPU_LYC_ADDRESS, 6, true },
        { "LYC = 153 in its last M-cycle", LYC, 200,
          153, 2, PPU_LYC_ADDRESS, 153, true },
        { "LYC = 153 after it", LYC, 200,
          153, 6, PPU_LYC_ADDRESS, 153, false },

        /* The first of these writes what is there already. */
        { "LYC on the line after HBlank", LYC | HBLANK, 6,
          5, 450, PPU_LYC_ADDRESS, 6, true },
        { "a new LYC on the line after HBlank", LYC | HBLANK, 200,
          5, 454, PPU_LYC_ADDRESS, 6, true },
        { "LYC on the line after HBlank and the pulse", LYC | HBLANK | OAM, 6,
          5, 450, PPU_LYC_ADDRESS, 6, false },
        { "LYC = 144 after HBlank", LYC | HBLANK, 144,
          143, 450, PPU_LYC_ADDRESS, 144, false },
        { "LYC disabled after it took over from HBlank", LYC | HBLANK, 6,
          6, 2, PPU_STAT_ADDRESS, 0, true },

        { "line 0's pulse enabled before it", 0, 200,
          153, 454, PPU_STAT_ADDRESS, OAM, true },
        { "line 0's pulse enabled in its M-cycle", 0, 200,
          0, 2, PPU_STAT_ADDRESS, OAM, false }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        bool early = cases[i].dot < 100;

        begin(HARDWARE_DMG, false);
        write(PPU_LYC_ADDRESS, cases[i].lyc);
        write(PPU_STAT_ADDRESS, cases[i].stat);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(cases[i].ly == 0 ? 153 : cases[i].ly - early, 440);
        interrupts.interrupt_flag = 0;
        run_to(cases[i].ly, cases[i].dot);
        write(cases[i].address, cases[i].value);

        for (unsigned dots = 0; dots < 8; dots += 4) {
            ppu_step(&ppu, 4);
        }

        if (stat_requested() != cases[i].requested) {
            fprintf(stderr, "%s: requested %d\n", cases[i].name,
                    stat_requested());
            assert(false);
        }
    }
}

/* On a DMG HBlank takes over the line from an LYC that is written over a dot
 * before it begins, but not 2 dots before, and not from one disabled in STAT. */
static void test_dmg_lyc_lands_before_hblank(void)
{
    static const struct {
        uint16_t address;
        uint8_t value;
        unsigned lead;
        bool requested;
    } cases[] = {
        { PPU_LYC_ADDRESS, 200, 3, true },
        { PPU_LYC_ADDRESS, 200, 2, true },
        { PPU_LYC_ADDRESS, 200, 1, false },
        { PPU_LYC_ADDRESS, 200, 0, false },
        { PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT, 1, true },
        { PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT, 0, false }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(HARDWARE_DMG, false);
        write(PPU_LYC_ADDRESS, 5);
        write(PPU_STAT_ADDRESS,
              PPU_STAT_LYC_INTERRUPT | PPU_STAT_HBLANK_INTERRUPT);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(5, 100);
        interrupts.interrupt_flag = 0;
        run_to(5, ppu.hblank_interrupt_dot - cases[i].lead);
        write(cases[i].address, cases[i].value);
        ppu_step(&ppu, 4);
        assert(stat_requested() == cases[i].requested);
    }
}

/* On a DMG the pulse comes late in its M-cycle, which a CPU in HALT notices,
 * but not line 0's. */
static void test_dmg_pulse_is_late_but_on_line_0(void)
{
    for (unsigned ly = 0; ly <= 5; ly += 5) {
        begin(HARDWARE_DMG, false);
        write(PPU_LYC_ADDRESS, 200);
        write(PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
        write(PPU_LCDC_ADDRESS, LCD | BG_ON);
        run_to(ly == 0 ? 153 : ly - 1, 450);
        interrupts.interrupt_flag = 0;
        interrupts.late = 0;

        while (!stat_requested()) {
            ppu_step(&ppu, 1);
        }

        assert(ppu.line_dot == (ly == 0 ? 0 : 454));
        assert((interrupts.late != 0) == (ly != 0));
    }
}

/* While the LCD is off LY = LYC stays as it was, whatever LYC becomes, and a
 * STAT write that enables it again asks for the interrupt (gambatte's
 * lycEnable/lcdoff_lycirqen_*, the same on both consoles). */
static void test_stat_write_with_the_lcd_off(void)
{
    static const HardwareMode modes[] = { HARDWARE_DMG, HARDWARE_CGB };

    for (size_t i = 0; i < 2; i++) {
        for (unsigned matched = 0; matched < 2; matched++) {
            begin(modes[i], false);
            write(PPU_LYC_ADDRESS, matched ? 146 : 200);
            write(PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
            write(PPU_LCDC_ADDRESS, LCD | BG_ON);
            run_to(146, 20);
            write(PPU_LCDC_ADDRESS, 0x00);
            write(PPU_LYC_ADDRESS, matched ? 255 : 146);
            interrupts.interrupt_flag = 0;
            write(PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
            assert(modes[i] == HARDWARE_DMG || !stat_requested());
            write(PPU_STAT_ADDRESS, 0x00);
            interrupts.interrupt_flag = 0;
            write(PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
            assert(stat_requested() == (matched != 0));
        }
    }
}

/* The CGB's boot ROM leaves the PPU on line 144, where LYC = 0 does not match. */
static void test_boot_phase_does_not_match(void)
{
    begin(HARDWARE_CGB, false);
    write(PPU_LCDC_ADDRESS, LCD | BG_ON);
    ppu_enter_cgb_boot_phase(&ppu);
    interrupts.interrupt_flag = 0;
    write(PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    ppu_step(&ppu, 4);
    assert(!stat_requested());
}

/*
 * In HALT a CGB notices every request an M-cycle later than a DMG notices
 * VBlank, which is requested early in its cycle (SameBoy; gambatte halt/, all
 * of whose ROMs pass with it; Mooneye vblank_stat_intr-C).
 */
static void test_halt_notices_a_request_later(void)
{
    static const char *path = "test_cgb_timing_rom.gb";
    static const struct {
        EmulatorModel model;
        uint8_t cgb_flag;
        CpuCycles halted;       /* T-cycles from the request to the wake-up */
    } cases[] = {
        { EMULATOR_MODEL_DMG, 0x00, 0 },
        { EMULATOR_MODEL_CGB, 0x00, 4 },
        { EMULATOR_MODEL_CGB, 0x80, 4 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        static uint8_t rom[0x8000];
        Emulator *emulator = emulator_create();
        CpuCycles halted = 0;

        rom[0x0100] = 0x76;     /* HALT */
        rom[0x0143] = cases[i].cgb_flag;
        test_write_file(path, rom, sizeof(rom));
        assert(emulator != NULL);
        emulator_set_model(emulator, cases[i].model);
        assert(emulator_load_rom(emulator, path) == EMULATOR_OK);
        emulator->interrupts.interrupt_flag = 0;
        emulator->interrupts.interrupt_enable = INTERRUPT_VBLANK;

        while (emulator->interrupts.interrupt_flag == 0) {
            cpu_step(&emulator->cpu);
        }

        assert(emulator->cpu.halted);

        while (cpu_step(&emulator->cpu), emulator->cpu.halted) {
            halted = (CpuCycles)(halted + 4);
        }

        assert(halted == cases[i].halted);
        emulator_destroy(emulator);
    }

    remove(path);
}

/*
 * On a DMG HALT notices a request made early in an M-cycle at once, but not one in
 * the first M-cycle it waits. VBlank comes early.
 */
static void test_halt_waits_two_cycles(void)
{
    static const char *path = "test_cgb_timing_rom.gb";
    static const struct {
        uint16_t dot;           /* as HALT begins, on line 143 */
        unsigned waited;        /* M-cycles */
    } cases[] = { { 450, 2 }, { 446, 2 }, { 442, 3 }, { 438, 4 } };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        static uint8_t rom[0x8000];
        Emulator *emulator = emulator_create();
        unsigned waited = 0;

        rom[0x0100] = 0x76;     /* HALT */
        test_write_file(path, rom, sizeof(rom));
        assert(emulator != NULL);
        emulator_set_model(emulator, EMULATOR_MODEL_DMG);
        assert(emulator_load_rom(emulator, path) == EMULATOR_OK);

        while (emulator->ppu.ly != 143 ||
               emulator->ppu.mode != PPU_MODE_HBLANK) {
            ppu_step(&emulator->ppu, 4);
        }

        emulator->ppu.line_dot = cases[i].dot;
        emulator->interrupts.interrupt_flag = 0;
        emulator->interrupts.interrupt_enable = INTERRUPT_VBLANK;
        cpu_step(&emulator->cpu);
        assert(emulator->cpu.halted);

        while (cpu_step(&emulator->cpu), emulator->cpu.halted) {
            waited++;
        }

        assert(waited == cases[i].waited);
        emulator_destroy(emulator);
    }

    remove(path);
}

int main(void)
{
    test_write_and_the_fetch_of_a_tile_number();
    test_write_to_wx();
    test_background_switched_off();
    test_palette_write_has_no_glitch();
    test_tile_column_counts_all_of_scx();
    test_tile_column_after_the_window();
    test_first_pixel_has_no_mixed_palette();
    test_hidden_sprite_is_fetched();
    test_sprite_size_is_read_earlier();
    test_tile_select_cleared_during_a_fetch();
    test_tile_select_set_during_a_fetch();
    test_palette_memory_is_closed_off_drawing();
    test_what_the_cpu_sees_by_dot();
    test_stat_write_has_no_glitch();
    test_stat_and_lyc_writes_land_later();
    test_new_lyc_waits_for_a_comparison();
    test_write_lands_in_a_short_step();
    test_dmg_writes_around_a_line_end();
    test_dmg_lyc_lands_before_hblank();
    test_dmg_pulse_is_late_but_on_line_0();
    test_stat_write_with_the_lcd_off();
    test_boot_phase_does_not_match();
    test_halt_notices_a_request_later();
    test_halt_waits_two_cycles();

    printf("CGB timing tests passed!\n");

    return 0;
}
