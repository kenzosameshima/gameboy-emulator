/*
 * When the window is there, and what a write during the line does to it and to
 * the length of drawing: WY met once a frame, WX and the window enable bit
 * moved while the line is drawn, and WX 166.
 *
 * The dots are worked out by hand from the verdicts of gambatte's window/ ROMs,
 * which were checked on a DMG and on a CPU CGB C. Without scrolling and sprites
 * pixel x comes out at dot 92 + x and drawing ends at dot 252, or 258 on a line
 * where the window starts. Here it starts at column 40, at dot 132.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <interrupts.h>
#include <ppu.h>

enum {
    MAP_LOW = 0x1800,
    MAP_HIGH = 0x1C00,
    MAP_COLUMNS = 32,

    WINDOW_OFF = PPU_LCDC_LCD_ENABLE | PPU_LCDC_BG_ENABLE |
                 PPU_LCDC_TILE_DATA_UNSIGNED | PPU_LCDC_WINDOW_MAP_HIGH,
    WINDOW_ON = WINDOW_OFF | PPU_LCDC_WINDOW_ENABLE,

    IDENTITY = 0xE4,
    SOLID = 1,              /* a tile of color 3 */
    BACKGROUND = 0,
    WINDOW = 3,

    COLUMN = 40,
    WX = COLUMN + 7,
    PLAIN_END = 252,
    WINDOW_END = 258,

    NEVER = 200             /* a WY or WX that no line or pixel has */
};

typedef struct Console {
    HardwareMode mode;
    bool doubled;
} Console;

static const Console dmg = { HARDWARE_DMG, false };
static const Console cgb = { HARDWARE_CGB, false };
static const Console cgb_doubled = { HARDWARE_CGB, true };

static Ppu ppu;
static InterruptRegisters interrupts;
static HardwareMode hardware;
static SpeedSwitch speed;

static void write(uint16_t address, uint8_t value)
{
    ppu_write(&ppu, address, value);
}

/* The LCD on, at the start of line 0. The background is color 0 and the window
 * color 3. */
static void begin(Console console, uint8_t lcdc, uint8_t wy, uint8_t wx)
{
    hardware = console.mode;
    interrupts_init(&interrupts);
    speed_init(&speed, &hardware);
    speed.doubled = console.doubled;
    ppu_init(&ppu, &interrupts, &hardware, &speed);
    write(PPU_LCDC_ADDRESS, 0x00);
    write(PPU_BGP_ADDRESS, IDENTITY);

    for (unsigned color = 0; color < 4; color++) {
        ppu.bg_palettes[color * 2] = (uint8_t)color;
    }

    memset(ppu.vram + SOLID * 16, 0xFF, 16);
    memset(ppu.vram + MAP_HIGH, SOLID, (size_t)MAP_COLUMNS * MAP_COLUMNS);
    write(PPU_WY_ADDRESS, wy);
    write(PPU_WX_ADDRESS, wx);
    write(PPU_LCDC_ADDRESS, lcdc);
}

static void run_to(unsigned ly, unsigned dot)
{
    while (ppu.ly != ly || ppu.line_dot != dot) {
        ppu_step(&ppu, 1);
    }
}

/* Runs to the end of drawing on the line `ly` and returns its dot. */
static unsigned drawing_end(unsigned ly)
{
    run_to(ly, 81);

    while (ppu.mode == PPU_MODE_DRAWING) {
        ppu_step(&ppu, 1);
    }

    return ppu.line_dot;
}

/* The same, from inside that drawing. */
static unsigned rest_of_drawing(void)
{
    assert(ppu.mode == PPU_MODE_DRAWING);

    while (ppu.mode == PPU_MODE_DRAWING) {
        ppu_step(&ppu, 1);
    }

    return ppu.line_dot;
}

static bool has_window(unsigned ly)
{
    const uint16_t *line = &ppu.framebuffer[ly * PPU_SCREEN_WIDTH];

    assert(line[COLUMN - 1] == BACKGROUND);
    assert(line[COLUMN] == BACKGROUND || line[COLUMN] == WINDOW);

    return line[COLUMN] == WINDOW;
}

/* ---- WY ---- */

/* Once met, WY does not matter until the next frame. Set to a line that has
 * passed, it is not met at all. */
static void test_wy_is_met_once_a_frame(void)
{
    const Console consoles[] = { dmg, cgb, cgb_doubled };

    for (size_t i = 0; i < sizeof(consoles) / sizeof(consoles[0]); i++) {
        begin(consoles[i], WINDOW_ON, 5, WX);
        run_to(10, 0);
        write(PPU_WY_ADDRESS, NEVER);
        run_to(20, 0);
        assert(!has_window(4) && has_window(5));
        assert(has_window(10) && has_window(19));

        /* The next frame has no such line. */
        run_to(0, 0);
        run_to(20, 0);
        assert(!has_window(5) && !has_window(19));

        write(PPU_WY_ADDRESS, 10);
        run_to(30, 0);
        assert(!has_window(20) && !has_window(29));
        run_to(0, 0);
        run_to(11, 0);
        assert(!has_window(9) && has_window(10));
    }
}

/* With the window off WY is not met. */
static void test_wy_needs_the_window_on(void)
{
    begin(dmg, WINDOW_OFF, 5, WX);
    run_to(10, 0);
    write(PPU_LCDC_ADDRESS, WINDOW_ON);
    run_to(20, 0);
    assert(!has_window(10) && !has_window(19));

    /* On at the end of the line before is enough. */
    begin(dmg, WINDOW_OFF, 5, WX);
    run_to(4, 454);
    write(PPU_LCDC_ADDRESS, WINDOW_ON);
    run_to(4, 455);
    write(PPU_WY_ADDRESS, NEVER);
    run_to(7, 0);
    assert(has_window(5) && has_window(6));
}

/* WY moved away from line 5 at the end of line 4, one dot too late for the line
 * to be missed and one dot before. */
static void test_dot_wy_is_met_at(void)
{
    const struct {
        Console console;
        unsigned dot;       /* the last one that still moves it in time */
    } cases[] = { { dmg, 454 }, { cgb, 453 }, { cgb_doubled, 454 } };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned late = 0; late < 2; late++) {
            begin(cases[i].console, WINDOW_ON, 5, WX);
            run_to(4, cases[i].dot + late);
            write(PPU_WY_ADDRESS, NEVER);
            run_to(8, 0);
            assert(has_window(5) == (late != 0));
            assert(has_window(7) == (late != 0));
        }
    }
}

/* The same on line 0, which looks at the start of the line itself. */
static void test_dot_wy_0_is_met_at(void)
{
    const struct {
        Console console;
        unsigned wy_dot;
        unsigned lcdc_dot;
    } cases[] = { { dmg, 1, 1 }, { cgb, 1, 1 }, { cgb_doubled, 2, 1 } };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned late = 0; late < 2; late++) {
            begin(cases[i].console, WINDOW_ON, 0, WX);
            run_to(1, 0);
            run_to(0, cases[i].wy_dot + late);
            write(PPU_WY_ADDRESS, NEVER);
            run_to(2, 0);
            assert(has_window(1) == (late != 0));

            begin(cases[i].console, WINDOW_ON, 0, WX);
            run_to(1, 0);
            run_to(0, cases[i].lcdc_dot + late);
            write(PPU_LCDC_ADDRESS, WINDOW_OFF);
            run_to(0, 60);
            write(PPU_LCDC_ADDRESS, WINDOW_ON);
            write(PPU_WY_ADDRESS, NEVER);
            run_to(2, 0);
            assert(has_window(1) == (late != 0));
        }
    }
}

/* While a line is drawn WY is compared with it too, until the window's pixel. */
static void test_wy_set_to_the_line_being_drawn(void)
{
    const struct {
        Console console;
        unsigned dot;       /* the last one in time for column 40 */
    } cases[] = { { dmg, 130 }, { cgb, 126 }, { cgb_doubled, 130 } };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned late = 0; late < 2; late++) {
            begin(cases[i].console, WINDOW_ON, NEVER, WX);
            run_to(5, cases[i].dot + late);
            write(PPU_WY_ADDRESS, 5);
            assert(rest_of_drawing() == (late ? PLAIN_END : WINDOW_END));
            run_to(8, 0);
            assert(has_window(5) == (late == 0));

            /* It is found at the end of the line in any case. */
            assert(has_window(6) && has_window(7));
        }
    }
}

/* ---- The length of drawing ---- */

/*
 * AGE's stat-mode-window: STAT read at 4 moments, 4 dots apart, on lines with
 * each SCX mod 8, for these WX. Its LCDC has bit 0 clear, which blanks the
 * window but does not take its dots away. The values are those the ROM expects,
 * of a DMG CPU C (-dmgC) and of a CGB with a DMG game (-ncmBCE). The two differ
 * for WX 166 alone.
 */
static void test_age_stat_mode_window(void)
{
    static const uint8_t wxs[] = {
        0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 162, 163, 164, 165, 166, 167
    };
    static const char *const no_window[4] = {
        "00003333", "00000000", "00000000", "00000000"
    };
    static const char *const window[4] = {
        "33333333", "00333333", "00000033", "00000000"
    };
    static const char *const window_at_wx_0[4] = {
        "33333333", "03333333", "00000333", "00000000"
    };
    const Console consoles[] = { dmg, { HARDWARE_CGB_COMPATIBILITY, false } };

    for (size_t i = 0; i < sizeof(consoles) / sizeof(consoles[0]); i++) {
        for (size_t j = 0; j < sizeof(wxs); j++) {
            uint8_t wx = wxs[j];
            bool starts = wx < 166 ||
                          (wx == 166 && consoles[i].mode != HARDWARE_DMG);
            const char *const *want = !starts ? no_window
                                    : wx == 0 ? window_at_wx_0 : window;

            begin(consoles[i], PPU_LCDC_LCD_ENABLE | PPU_LCDC_WINDOW_ENABLE,
                  8, wx);

            for (unsigned ly = 8; ly < 40; ly++) {
                unsigned read = ly / 8 - 1;
                unsigned scx = ly % 8;

                run_to(ly, 4);
                write(PPU_SCX_ADDRESS, (uint8_t)scx);
                run_to(ly, 254 + read * 4);

                unsigned mode = ppu_read(&ppu, PPU_STAT_ADDRESS) & 3u;

                assert(mode == (unsigned)(want[read][scx] - '0'));
            }
        }
    }
}

/* A window that WX moves away from in time costs nothing, and one it moves to
 * costs its 6 dots. */
static void test_wx_written_while_drawing(void)
{
    const struct {
        Console console;
        unsigned dot;       /* the last one in time for column 40 */
    } cases[] = { { dmg, 131 }, { cgb, 130 }, { cgb_doubled, 131 } };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned late = 0; late < 2; late++) {
            begin(cases[i].console, WINDOW_ON, 0, WX);
            run_to(5, cases[i].dot + late);
            write(PPU_WX_ADDRESS, NEVER);
            assert(rest_of_drawing() == (late ? WINDOW_END : PLAIN_END));
            run_to(6, 0);
            assert(has_window(5) == (late != 0));

            begin(cases[i].console, WINDOW_ON, 0, NEVER);
            run_to(5, cases[i].dot + late);
            write(PPU_WX_ADDRESS, WX);
            assert(rest_of_drawing() == (late ? PLAIN_END : WINDOW_END));
            run_to(6, 0);
            assert(has_window(5) == (late == 0));
        }
    }
}

/*
 * From dot 84 a pixel is thrown away at each dot until there are SCX mod 8, by
 * SCX as it is at that dot, so a write counts while the old number is not
 * reached. A number that has gone by is met again 8 pixels later.
 */
static void test_scx_written_while_drawing(void)
{
    const struct {
        Console console;
        uint8_t before;
        uint8_t after;
        unsigned dot;       /* the last one in time */
        unsigned thrown_away;
    } cases[] = {
        { dmg, 0, 5, 84, 5 }, { cgb, 0, 5, 83, 5 },
        { cgb_doubled, 0, 5, 84, 5 },
        { dmg, 3, 5, 87, 5 }, { cgb, 3, 5, 86, 5 },
        { cgb_doubled, 3, 5, 87, 5 },
        { dmg, 5, 1, 89, 9 }, { dmg, 5, 1, 85, 1 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].console, WINDOW_OFF, 0, 0);
        write(PPU_SCX_ADDRESS, cases[i].before);
        run_to(5, cases[i].dot);
        write(PPU_SCX_ADDRESS, cases[i].after);
        assert(rest_of_drawing() == PLAIN_END + cases[i].thrown_away);
        assert(drawing_end(6) == PLAIN_END + (unsigned)cases[i].after);
    }

    /* A dot later than the first of them each. */
    for (size_t i = 0; i < 6; i++) {
        begin(cases[i].console, WINDOW_OFF, 0, 0);
        write(PPU_SCX_ADDRESS, cases[i].before);
        run_to(5, cases[i].dot + 1);
        write(PPU_SCX_ADDRESS, cases[i].after);
        assert(rest_of_drawing() == PLAIN_END + (unsigned)cases[i].before);
    }
}

/*
 * The window switched off around its start. On a DMG it has started for good at
 * dot 132. On a CGB each dot of the start with the window off lets a pixel out
 * that was there before, so only the dots with it on are lost.
 */
static void test_window_switched_off_as_it_starts(void)
{
    const struct {
        Console console;
        unsigned dot;
        unsigned end;
    } cases[] = {
        { dmg, 132, PLAIN_END },
        { dmg, 133, WINDOW_END },
        { dmg, 137, WINDOW_END },
        { cgb, 131, PLAIN_END },
        { cgb, 132, PLAIN_END + 1 },
        { cgb, 134, PLAIN_END + 3 },
        { cgb, 137, WINDOW_END },
        { cgb_doubled, 132, PLAIN_END },
        { cgb_doubled, 133, PLAIN_END + 1 },
        { cgb_doubled, 138, WINDOW_END }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].console, WINDOW_ON, 0, WX);
        run_to(5, cases[i].dot);
        write(PPU_LCDC_ADDRESS, WINDOW_OFF);

        unsigned end = rest_of_drawing();

        if (end != cases[i].end) {
            fprintf(stderr, "case %zu: got %u, want %u\n", i, end,
                    cases[i].end);
        }

        assert(end == cases[i].end);
        run_to(6, 0);

        /* Without a window there are only background tiles again. */
        assert(ppu.framebuffer[5 * PPU_SCREEN_WIDTH + 100] == BACKGROUND);
    }
}

/* On a DMG a window switched off in the dot after its start costs the 6 dots
 * but shows none of its tiles, and the background goes on where it was: here
 * with a solid tile at column 56. */
static void test_dmg_window_off_before_its_first_tile(void)
{
    const uint16_t *line = &ppu.framebuffer[5 * PPU_SCREEN_WIDTH];

    for (unsigned late = 0; late < 2; late++) {
        begin(dmg, WINDOW_ON, 5, WX);
        ppu.vram[MAP_LOW + 7] = SOLID;
        run_to(5, 133 + late);
        write(PPU_LCDC_ADDRESS, WINDOW_OFF);
        assert(rest_of_drawing() == WINDOW_END);
        run_to(6, 0);
        assert(line[39] == BACKGROUND && line[48] == BACKGROUND);
        assert(line[40] == (late ? WINDOW : BACKGROUND));
        assert(line[47] == (late ? WINDOW : BACKGROUND));
        assert(line[55] == BACKGROUND && line[56] == WINDOW);
        assert(line[63] == WINDOW && line[64] == BACKGROUND);
    }
}

/* The few pixels left of a tile can all go out before the window's first tile
 * has come. SCX 7 leaves one at column 40. */
static void test_cgb_window_off_with_one_pixel_left(void)
{
    begin(cgb, WINDOW_ON, 0, WX);
    write(PPU_SCX_ADDRESS, 7);
    run_to(5, 132 + 7);
    write(PPU_LCDC_ADDRESS, WINDOW_OFF);
    assert(rest_of_drawing() == PLAIN_END + 7 + 1);
}

/* On a CGB the window has to be on a dot before it starts, too. */
static void test_window_switched_on_as_it_starts(void)
{
    const struct {
        Console console;
        unsigned dot;       /* the last one in time */
    } cases[] = { { dmg, 133 }, { cgb, 130 }, { cgb_doubled, 131 } };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned late = 0; late < 2; late++) {
            begin(cases[i].console, WINDOW_ON, 0, WX);
            run_to(5, 60);
            write(PPU_LCDC_ADDRESS, WINDOW_OFF);
            run_to(5, cases[i].dot + late);
            write(PPU_LCDC_ADDRESS, WINDOW_ON);
            assert(rest_of_drawing() == (late ? PLAIN_END : WINDOW_END));
        }
    }
}

/* ---- Sprites ---- */

/*
 * The scan goes by the sprite size of the dot it reads each sprite at, twice its
 * number. On a CGB at normal speed a size that shrinks at that very dot still
 * counts as tall.
 */
static void test_sprite_size_written_during_the_scan(void)
{
    const struct {
        Console console;
        bool grows;
        unsigned lead;      /* of the last write in time before that dot */
        unsigned step;      /* to the next one */
    } cases[] = {
        { dmg, true, 0, 1 }, { dmg, false, 0, 1 },
        { cgb, true, 0, 1 }, { cgb, false, 1, 1 },
        { cgb_doubled, true, 0, 2 }, { cgb_doubled, false, 0, 2 }
    };
    static const unsigned sprites[] = { 1, 9, 39 };
    const uint8_t low = WINDOW_OFF | PPU_LCDC_OBJ_ENABLE;
    const uint8_t tall = low | PPU_LCDC_OBJ_TALL;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (size_t s = 0; s < sizeof(sprites) / sizeof(sprites[0]); s++) {
            for (unsigned late = 0; late < 2; late++) {
                bool grows = cases[i].grows;

                begin(cases[i].console, grows ? low : tall, 0, 0);
                run_to(5, 440);

                /* Line 6 is row 8, which only a tall sprite has. It ends 6 dots
                 * later for the sprite, which is at the end of a tile. */
                ppu.oam[sprites[s] * 4] = 14;
                ppu.oam[sprites[s] * 4 + 1] = 8 + 7;
                run_to(6, sprites[s] * 2 - cases[i].lead +
                          late * cases[i].step);
                write(PPU_LCDC_ADDRESS, grows ? tall : low);
                assert(drawing_end(6) ==
                       PLAIN_END + (grows == (late == 0) ? 6u : 0u));
            }
        }
    }
}

/*
 * A DMG gives up a sprite's fetch when the OBJ layer goes off during it. The
 * sprite is reached at dot 108 and fetched from 113 to 118. A CGB does not look.
 */
static void test_obj_layer_switched_off_during_a_fetch(void)
{
    const struct {
        Console console;
        unsigned dot;
        unsigned stall;
    } cases[] = {
        { dmg, 113, 4 }, { dmg, 114, 5 }, { dmg, 118, 9 }, { dmg, 119, 10 },
        { dmg, 120, 11 }, { cgb, 113, 11 }, { cgb, 118, 11 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].console, WINDOW_OFF | PPU_LCDC_OBJ_ENABLE, 0, 0);
        run_to(5, 440);
        ppu.oam[0] = 16 + 6;
        ppu.oam[1] = 24;
        run_to(6, cases[i].dot);
        write(PPU_LCDC_ADDRESS, WINDOW_OFF);
        assert(rest_of_drawing() == PLAIN_END + cases[i].stall);
    }

    /* The sprite does not show, even if the layer is back for its later
     * pixels. */
    begin(dmg, WINDOW_OFF | PPU_LCDC_OBJ_ENABLE, 0, 0);
    write(PPU_OBP0_ADDRESS, IDENTITY);
    run_to(5, 440);
    memcpy(ppu.oam, (const uint8_t[]){ 16 + 6, 24, SOLID, 0 }, 4);
    run_to(6, 115);
    write(PPU_LCDC_ADDRESS, WINDOW_OFF);
    run_to(6, 117);
    write(PPU_LCDC_ADDRESS, WINDOW_OFF | PPU_LCDC_OBJ_ENABLE);
    run_to(8, 0);
    assert(ppu.framebuffer[6 * PPU_SCREEN_WIDTH + 23] == BACKGROUND);
    assert(ppu.framebuffer[7 * PPU_SCREEN_WIDTH + 23] == WINDOW);
}

/* What holds the last pixel back, a sprite or a CGB's window there, does not hold
 * back the HBlank interrupt, only the mode. */
static void test_hblank_interrupt_before_the_last_pixel(void)
{
    const struct {
        Console console;
        uint8_t sprite_x;
        uint8_t wx;
        unsigned interrupt;
        unsigned end;
    } cases[] = {
        { dmg, 0, NEVER, PLAIN_END, PLAIN_END },
        { dmg, 167, NEVER, PLAIN_END, PLAIN_END + 6 },
        { cgb, 167, NEVER, PLAIN_END, PLAIN_END + 6 },
        { cgb_doubled, 167, NEVER, PLAIN_END, PLAIN_END + 6 },
        { dmg, 166, NEVER, PLAIN_END + 6, PLAIN_END + 6 },
        { dmg, 0, 166, PLAIN_END, PLAIN_END },
        { cgb, 0, 166, PLAIN_END, PLAIN_END + 6 },
        { cgb, 0, 165, PLAIN_END + 6, PLAIN_END + 6 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        begin(cases[i].console, WINDOW_ON | PPU_LCDC_OBJ_ENABLE, 0,
              cases[i].wx);
        run_to(5, 440);

        if (cases[i].sprite_x != 0) {
            ppu.oam[0] = 16 + 6;
            ppu.oam[1] = cases[i].sprite_x;
        }

        run_to(6, 100);
        write(PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
        run_to(6, cases[i].interrupt - 1);
        interrupts.interrupt_flag = 0;
        assert(ppu.mode == PPU_MODE_DRAWING);
        ppu_step(&ppu, 1);
        assert(interrupts.interrupt_flag == INTERRUPT_LCD_STAT);
        interrupts.interrupt_flag = 0;

        while (ppu.line_dot < cases[i].end) {
            assert(ppu.mode == PPU_MODE_DRAWING);
            ppu_step(&ppu, 1);
        }

        /* It is one request, not another with the mode. */
        assert(ppu.mode == PPU_MODE_HBLANK);
        assert(interrupts.interrupt_flag == 0);
    }
}

/* ---- WX 166 ---- */

/*
 * On a CGB the window starts at the last column. On a DMG it does not, but the
 * next line begins with it and loses no time, and so on to the end of the
 * frame. Its first row, 0, went to the line it did not show on.
 */
static void test_wx_166(void)
{
    enum { LAST = PPU_SCREEN_WIDTH - 1 };

    begin(cgb, WINDOW_ON, 5, 166);

    for (unsigned ly = 5; ly < 8; ly++) {
        assert(drawing_end(ly) == WINDOW_END);
        run_to(ly + 1, 0);
        assert(ppu.framebuffer[ly * PPU_SCREEN_WIDTH + LAST - 1] == BACKGROUND);
        assert(ppu.framebuffer[ly * PPU_SCREEN_WIDTH + LAST] == WINDOW);
    }

    begin(dmg, WINDOW_ON, 5, 166);

    /* Row 1 of the window's tile is color 1. */
    ppu.vram[SOLID * 16 + 3] = 0;
    run_to(5, 0);

    for (unsigned ly = 5; ly < 8; ly++) {
        const uint16_t *line = &ppu.framebuffer[ly * PPU_SCREEN_WIDTH];
        unsigned want = ly == 5 ? BACKGROUND : ly == 6 ? 1 : WINDOW;

        assert(drawing_end(ly) == PLAIN_END);
        run_to(ly + 1, 0);
        assert(line[0] == want && line[80] == want && line[LAST] == want);
    }

    /* Switched off, it does not come back by itself. */
    write(PPU_LCDC_ADDRESS, WINDOW_OFF);
    write(PPU_WX_ADDRESS, NEVER);
    run_to(9, 0);
    write(PPU_LCDC_ADDRESS, WINDOW_ON);
    run_to(11, 0);
    assert(ppu.framebuffer[8 * PPU_SCREEN_WIDTH] == BACKGROUND);
    assert(ppu.framebuffer[10 * PPU_SCREEN_WIDTH] == BACKGROUND);
}

/* What a line that begins with the window looks like: its first tile is the
 * window's second, and the window has to be on at dot 83. */
static void test_line_begun_by_wx_166(void)
{
    for (unsigned late = 0; late < 2; late++) {
        const uint16_t *line = &ppu.framebuffer[6 * PPU_SCREEN_WIDTH];

        begin(dmg, WINDOW_ON, 5, 166);
        ppu.vram[MAP_HIGH] = 0;
        ppu.vram[MAP_HIGH + 2] = 0;
        run_to(6, 83 + late);
        write(PPU_LCDC_ADDRESS, WINDOW_OFF);
        run_to(6, 85);
        write(PPU_LCDC_ADDRESS, WINDOW_ON);
        run_to(7, 0);
        assert(line[0] == (late ? WINDOW : BACKGROUND));
        assert(line[7] == (late ? WINDOW : BACKGROUND));
        assert(line[8] == BACKGROUND);
        assert(line[16] == (late ? WINDOW : BACKGROUND));
    }
}

/* ---- The log ---- */

/* However many writes a line has had, the next one counts. */
static void test_a_dmg_line_with_many_writes(void)
{
    begin(dmg, WINDOW_ON, 0, NEVER);
    run_to(5, 4);

    for (unsigned i = 0; i < 25; i++) {
        write(PPU_BGP_ADDRESS, IDENTITY);
    }

    write(PPU_WX_ADDRESS, WX);
    assert(drawing_end(5) == WINDOW_END);
    run_to(6, 0);
    assert(has_window(5));
}

int main(void)
{
    test_wy_is_met_once_a_frame();
    test_wy_needs_the_window_on();
    test_dot_wy_is_met_at();
    test_dot_wy_0_is_met_at();
    test_wy_set_to_the_line_being_drawn();
    test_age_stat_mode_window();
    test_wx_written_while_drawing();
    test_scx_written_while_drawing();
    test_window_switched_off_as_it_starts();
    test_dmg_window_off_before_its_first_tile();
    test_cgb_window_off_with_one_pixel_left();
    test_window_switched_on_as_it_starts();
    test_sprite_size_written_during_the_scan();
    test_obj_layer_switched_off_during_a_fetch();
    test_hblank_interrupt_before_the_last_pixel();
    test_wx_166();
    test_line_begun_by_wx_166();
    test_a_dmg_line_with_many_writes();

    printf("PPU window tests passed!\n");

    return 0;
}
