#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ppu.h>

#include "ppu_internal.h"

/*
 * Scanline renderer.
 *
 * Tiles are 8x8 pixels of 2 bits, stored as 16 bytes: each row is a low
 * bitplane byte followed by a high bitplane byte, with the leftmost pixel
 * in bit 7. A pixel's color number (0-3) goes through a palette register
 * to become a shade (0 lightest to 3 darkest).
 */

enum {
    TILE_BYTES = 16,
    TILEMAP_COLUMNS = 32,
    TILEMAP_LOW_OFFSET = 0x1800,   /* 9800 */
    TILEMAP_HIGH_OFFSET = 0x1C00,  /* 9C00 */
    SIGNED_TILE_BASE = 0x1000,     /* 9000, where signed tile 0 lives */

    SPRITE_BYTES = 4,
    SPRITE_COUNT = 40,
    SPRITES_PER_LINE = 10,
    SPRITE_Y_OFFSET = 16,
    SPRITE_X_OFFSET = 8,
    WINDOW_X_OFFSET = 7,

    SPRITE_BEHIND_BG = 0x80,
    SPRITE_Y_FLIP = 0x40,
    SPRITE_X_FLIP = 0x20,
    SPRITE_PALETTE_1 = 0x10,

    /* Where drawing starts, and the dot pixel 0 comes out at (before SCX). */
    DRAW_START_DOT = 80,
    FIRST_PIXEL_DOT = 92
};

static uint8_t palette_shade(uint8_t palette, uint8_t color)
{
    return (uint8_t)((palette >> (color * 2)) & 0x03);
}

typedef struct LineSprite {
    uint8_t index;   /* position in OAM, which breaks ties */
    int x;           /* leftmost screen column, may be negative */
    uint8_t tile;
    uint8_t flags;
    unsigned row;    /* row of the sprite on this line, before any flip */
} LineSprite;

/*
 * Picks the first ten sprites in OAM order that cover this line, then
 * orders them by priority: the lower X wins, and OAM order breaks ties.
 */
static unsigned select_sprites(
    const Ppu *ppu,
    uint8_t lcdc,
    LineSprite sprites[SPRITES_PER_LINE]
)
{
    unsigned height = (lcdc & PPU_LCDC_OBJ_TALL) != 0 ? 16 : 8;
    unsigned count = 0;

    for (unsigned i = 0; i < SPRITE_COUNT && count < SPRITES_PER_LINE; i++) {
        const uint8_t *entry = &ppu->oam[i * SPRITE_BYTES];
        int top = (int)entry[0] - SPRITE_Y_OFFSET;
        int row = (int)ppu->ly - top;

        if (row < 0 || row >= (int)height) {
            continue;
        }

        LineSprite sprite = {
            .index = (uint8_t)i,
            .x = (int)entry[1] - SPRITE_X_OFFSET,
            .tile = entry[2],
            .flags = entry[3],
            .row = (unsigned)row
        };

        /* Insertion sort keeps equal X in OAM order. */
        unsigned position = count;

        while (position > 0 && sprites[position - 1].x > sprite.x) {
            sprites[position] = sprites[position - 1];
            position--;
        }

        sprites[position] = sprite;
        count++;
    }

    return count;
}

/*
 * The tile fetcher and pixel FIFO.
 *
 * Drawing starts at dot 80. The fetcher reads a tile in three
 * steps of 2 dots: the tile number, then the low and the high byte of the
 * tile's row. It can push the 8 pixels into the FIFO 2 dots after that, when
 * the FIFO is empty. Tile 0 is fetched from dot 84, when the shifter starts,
 * and pushed at dot 92, once the 8 pixels before it are out; every later tile
 * is fetched while the previous one is shifted out, and pushed in the dot
 * after the last of its 8 pixels.
 *
 * The shifter starts at dot 84 on 8 pixels that are never shown, so 8 plus
 * SCX mod 8 pixels go out before pixel 0. A position counter, in the units of
 * a sprite's OAM X (the screen column plus 8), follows the shifter: it stays
 * at 0 for the first SCX mod 8 pixels and counts every pixel after, so tile
 * 0's first SCX mod 8 pixels fall at positions below 8 and are not drawn.
 *
 * When the position reaches a sprite's X, shifting stops. The fetcher goes on
 * until 6 dots have passed since the last push (it has the next tile's bytes),
 * then the sprite is fetched in 6 dots, the last of those waiting dots and 5
 * more, while the fetcher and the shifter are both frozen. So the first sprite
 * over a tile costs 6 + max(0, 5 - (X + SCX) mod 8) dots and any other on that
 * tile 6, except a sprite at X 0, which is reached before the SCX pixels are
 * dropped and costs 11.
 *
 * Each step reads the registers as they are at its own dot: the map select
 * (LCDC bit 3), SCX and SCY for the tile number, the tile data select
 * (LCDC bit 4) and SCY for each byte. SCY is read again for each byte, so a
 * change between the number and the bytes, or between the two bytes, mixes
 * rows (the mealybug m3_scy_change picture, tile 0 included).
 *
 * The window goes through the same fetcher and FIFO. When it starts, the FIFO
 * is emptied and the fetcher starts over on window tile 0, so the pixel it
 * starts at and all the ones after come out 6 dots later. From then on the
 * fetcher reads the window's map and rows, tile after tile, and a sprite over
 * the window waits for the window tile being fetched. The window enable bit
 * is read with the number of each window tile after the first: once it is
 * clear the fetcher goes back to the background, with a fresh tile for the
 * pixel that tile would have started at.
 */
enum {
    FETCH_DOTS = 6,
    FIFO_PIXELS = 8,
    FETCH_NUMBER_AGE = 0,
    FETCH_LOW_AGE = 2,
    FETCH_HIGH_AGE = 4,

    /*
     * A fetch step takes 2 dots and reads in the second: LCDC (the map select
     * for the number, the tile data select for the bytes), SCX (the tile
     * column) and SCY are read 1 dot into their step. Registers take hold on
     * the dot the write's M-cycle starts, so a write in the M-cycle starting
     * at dot D is seen by the steps that begin at D - 1 or later (exactly that,
     * for SCX and SCY: the mealybug m3_scx_high_5_bits and m3_scy_change
     * pictures). The number of pixels to throw away and WX are read at fitted
     * dots instead: the first from SCX 3 dots after the start of drawing (82
     * to 85 fit m3_scx_low_3_bits), and WX is compared one dot earlier than
     * the pixel's own dot (the m3_wx_*_change pictures).
     */
    STEP_READ_DOT = 1,
    SCX_DISCARD_READ_DOT = 3,
    WX_COMPARE_LAG = 1,

    /*
     * The shifter starts 4 dots after drawing does. While a sprite waits for
     * the fetcher, LCDC is read 1 dot ahead of each dot, as the fetcher's
     * steps read it, and the OBJ layer off drops the sprite. The sprite's
     * fetch reads the sprite size (LCDC bit 2) for the low byte of its row 4
     * dots in and for the high byte 6 dots in. Fitted to the mealybug
     * m3_lcdc_obj_en_change_variant (exactly 1) and m3_lcdc_obj_size_change*
     * pictures (3 or 4 for the low byte, exactly 6 for the high one).
     */
    SHIFT_START_DOT = 84,
    SPRITE_FETCH_DOTS = 6,
    OBJ_ENABLE_DELAY = 1,
    SPRITE_LOW_READ_DOT = 4,
    SPRITE_HIGH_READ_DOT = 6
};

typedef struct Fetcher {
    bool window;        /* fetching the window's tiles, not the background's */
    unsigned tile;      /* tile column being fetched, 0 at the line's (or the
                           window's) start */
    unsigned window_row;    /* the window's row on this line */
    unsigned age;       /* non-stalled dots since this fetch began */
    uint8_t number;     /* the tile number, once read */
    uint8_t low;
    uint8_t high;
} Fetcher;

/* VRAM offset of one row's byte of a background or window tile. */
static size_t tile_row_address(
    uint8_t lcdc,
    uint8_t number,
    unsigned row,
    unsigned byte
)
{
    size_t tile =
        (lcdc & PPU_LCDC_TILE_DATA_UNSIGNED) != 0
            ? (size_t)number * TILE_BYTES
            : (size_t)(SIGNED_TILE_BASE + (int)(int8_t)number * TILE_BYTES);

    return tile + row * 2 + byte;
}

/*
 * Reads the number of the tile being fetched. `pixel` is the screen column its
 * first pixel is for, which matters when the window turns out to be off: the
 * background goes on from the tile at that column.
 */
static void fetch_tile_number(
    const Ppu *ppu,
    Fetcher *fetcher,
    unsigned dot,
    int pixel
)
{
    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, dot);
    unsigned scx = ppu_register_at(ppu, PPU_LOGGED_SCX, dot);

    if (fetcher->window && fetcher->tile > 0 &&
        (lcdc & PPU_LCDC_WINDOW_ENABLE) == 0) {
        fetcher->window = false;
        fetcher->tile = ((unsigned)pixel + scx) / 8 - scx / 8;
    }

    uint8_t map_select = fetcher->window ? PPU_LCDC_WINDOW_MAP_HIGH
                                         : PPU_LCDC_BG_MAP_HIGH;
    size_t map =
        (lcdc & map_select) != 0 ? TILEMAP_HIGH_OFFSET : TILEMAP_LOW_OFFSET;
    unsigned column = fetcher->window ? fetcher->tile : (scx >> 3) + fetcher->tile;
    unsigned y = fetcher->window
        ? fetcher->window_row
        : (unsigned)(ppu->ly + ppu_register_at(ppu, PPU_LOGGED_SCY, dot)) & 0xFF;

    fetcher->number = ppu->vram[
        map + (y / 8) * TILEMAP_COLUMNS + (column & (TILEMAP_COLUMNS - 1))
    ];
}

/* Reads one byte (0 low, 1 high) of the tile being fetched. */
static uint8_t fetch_tile_byte(
    const Ppu *ppu,
    const Fetcher *fetcher,
    unsigned dot,
    unsigned byte
)
{
    unsigned y = fetcher->window
        ? fetcher->window_row
        : (unsigned)(ppu->ly + ppu_register_at(ppu, PPU_LOGGED_SCY, dot));

    return ppu->vram[tile_row_address(
        ppu_register_at(ppu, PPU_LOGGED_LCDC, dot), fetcher->number, y % 8, byte)];
}

/* Does the step of the fetch in progress that falls on this dot, if any. */
static void fetch_step(
    const Ppu *ppu,
    Fetcher *fetcher,
    unsigned dot,
    int pixel
)
{
    if (fetcher->age == FETCH_NUMBER_AGE) {
        fetch_tile_number(ppu, fetcher, dot + STEP_READ_DOT, pixel);
    } else if (fetcher->age == FETCH_LOW_AGE) {
        fetcher->low = fetch_tile_byte(ppu, fetcher, dot + STEP_READ_DOT, 0);
    } else if (fetcher->age == FETCH_HIGH_AGE) {
        fetcher->high = fetch_tile_byte(ppu, fetcher, dot + STEP_READ_DOT, 1);
    }

    fetcher->age++;
}

typedef enum WindowMatch {
    WINDOW_NO_MATCH,
    WINDOW_MATCH_START,      /* the window starts at this pixel */
    WINDOW_MATCH_DEFERRED,   /* the window starts at the next pixel */
    WINDOW_MATCH_DISABLED    /* WX matched with the window off */
} WindowMatch;

static bool window_enabled(const Ppu *ppu, unsigned dot)
{
    return (ppu_register_at(ppu, PPU_LOGGED_LCDC, dot) &
            PPU_LCDC_WINDOW_ENABLE) != 0;
}

/*
 * The WX comparison for the pixel that gets to the FIFO's head at `dot` with
 * `position` (in OAM X units, the screen column plus 8; 1 to 7 for the pixels
 * shifted out before pixel 0): WX matches when it equals the position minus 1,
 * the screen column plus 7. The window enable is read at that dot and the next:
 * on at both, the window starts at this pixel; on only from the next dot, it
 * starts one pixel later; off at the next dot, it does not start.
 */
static WindowMatch window_match(
    const Ppu *ppu,
    unsigned position,
    unsigned dot
)
{
    unsigned wx = ppu_register_at(ppu, PPU_LOGGED_WX, dot - WX_COMPARE_LAG);

    if (wx + 1 != position) {
        return WINDOW_NO_MATCH;
    }

    if (!window_enabled(ppu, dot + 1)) {
        return WINDOW_MATCH_DISABLED;
    }

    return window_enabled(ppu, dot) ? WINDOW_MATCH_START : WINDOW_MATCH_DEFERRED;
}

/*
 * Runs the fetcher and the FIFO over the line. Fills `colors` with the
 * background or window color number of each pixel and `dots` with the dot
 * each one comes out at, and for each sprite whether it was fetched and the
 * dot its fetch began. Returns how many times the window started.
 */
static unsigned run_fifo(
    const Ppu *ppu,
    uint8_t lcdc,
    const LineSprite sprites[SPRITES_PER_LINE],
    unsigned sprite_count,
    bool fetched[SPRITES_PER_LINE],
    unsigned fetch_dots[SPRITES_PER_LINE],
    uint8_t colors[PPU_SCREEN_WIDTH],
    unsigned dots[PPU_SCREEN_WIDTH]
)
{
    /* The 8 pixels shifted out before tile 0 are never shown. */
    uint8_t fifo[FIFO_PIXELS] = {0};
    unsigned size = FIFO_PIXELS;
    Fetcher fetcher = {0};
    const unsigned fine_scroll =
        ppu_register_at(ppu, PPU_LOGGED_SCX,
                        DRAW_START_DOT + SCX_DISCARD_READ_DOT) & 7;
    unsigned held = fine_scroll;
    unsigned position = 0;
    bool at_head = false;       /* the next pixel has got to the FIFO's head */
    bool blank_pixel = false;   /* a blank pixel goes out before it */
    unsigned since_push = 0;
    bool sprite_waiting = false;
    unsigned next_sprite = 0;
    unsigned stall = 0;
    const bool window_line =
        (lcdc & PPU_LCDC_BG_ENABLE) != 0 && ppu->ly >= ppu->wy;
    bool window_deferred = false;
    unsigned window_starts = 0;

    for (unsigned dot = SHIFT_START_DOT;
         position < SPRITE_X_OFFSET + PPU_SCREEN_WIDTH; dot++) {
        if (stall > 0) {
            stall--;
            continue;
        }

        if (size == 0 && fetcher.age >= FETCH_DOTS) {
            for (unsigned i = 0; i < FIFO_PIXELS; i++) {
                unsigned bit = 7 - i;

                fifo[i] = (uint8_t)((((fetcher.high >> bit) & 1) << 1) |
                                    ((fetcher.low >> bit) & 1));
            }

            size = FIFO_PIXELS;
            fetcher.tile++;
            fetcher.age = 0;
            since_push = 0;
        }

        fetch_step(ppu, &fetcher, dot,
                   (int)(position + size) - SPRITE_X_OFFSET);
        since_push++;

        if (size == 0) {
            continue;   /* the next tile is not ready yet */
        }

        /*
         * WX is compared once for every pixel, the ones before pixel 0
         * included, at the dot it gets to the head of the FIFO, before a
         * sprite there is fetched.
         */
        if (!at_head) {
            at_head = true;

            WindowMatch match = !window_line      ? WINDOW_NO_MATCH
                              : window_deferred   ? WINDOW_MATCH_START
                              : window_match(ppu, position, dot);

            if (fetcher.window) {
                /* Already running: a match can only put a blank pixel in. */
                match = match == WINDOW_NO_MATCH ? WINDOW_NO_MATCH
                                                 : WINDOW_MATCH_DISABLED;
            }

            window_deferred = match == WINDOW_MATCH_DEFERRED;

            /*
             * WX matching with the window off or already running, on the dot
             * a tile is pushed, puts a blank pixel in and pushes the rest 1
             * pixel right.
             */
            blank_pixel = match == WINDOW_MATCH_DISABLED &&
                          size == FIFO_PIXELS && position >= SPRITE_X_OFFSET;

            if (match == WINDOW_MATCH_START) {
                fetcher = (Fetcher){
                    .window = true,
                    .window_row = (uint8_t)(ppu->window_line + window_starts)
                };
                window_starts++;
                size = 0;

                /* With WX 0, SCX mod 8 above 0 makes it start 1 dot later (the
                 * source of mealybug m3_window_timing_wx_0 says so). */
                if (position != 1 || fine_scroll == 0) {
                    fetch_step(ppu, &fetcher, dot, 0);
                }

                continue;
            }
        }

        /*
         * When the position reaches a sprite, its fetch waits for the fetcher
         * to have the next tile, then takes this dot and 5 more with
         * everything frozen. If the OBJ layer is off at any dot before the
         * fetch begins, the sprite is dropped and the pixels go on at once.
         */
        for (;;) {
            if (!sprite_waiting) {
                if (next_sprite == sprite_count ||
                    sprites[next_sprite].x + SPRITE_X_OFFSET > (int)position) {
                    break;
                }

                sprite_waiting = true;
            }

            if ((ppu_register_at(ppu, PPU_LOGGED_LCDC,
                                 dot + OBJ_ENABLE_DELAY) &
                 PPU_LCDC_OBJ_ENABLE) != 0) {
                break;
            }

            fetched[next_sprite++] = false;
            sprite_waiting = false;
        }

        if (sprite_waiting) {
            if (since_push >= FETCH_DOTS) {
                fetched[next_sprite] = true;
                fetch_dots[next_sprite++] = dot;
                sprite_waiting = false;
                stall = SPRITE_FETCH_DOTS - 1;
            }

            continue;
        }

        /* The pixel goes out. */
        uint8_t color = 0;

        if (!blank_pixel) {
            color = fifo[FIFO_PIXELS - size];
            size--;
        }

        at_head = false;

        if (position >= SPRITE_X_OFFSET) {
            dots[position - SPRITE_X_OFFSET] = dot;
            colors[position - SPRITE_X_OFFSET] = color;
        }

        /* The position stays at 0 for the first SCX mod 8 pixels. */
        if (held > 0) {
            held--;
        } else {
            position++;
        }
    }

    if ((lcdc & PPU_LCDC_BG_ENABLE) == 0) {
        /* With the background off, it and the window are blank. */
        for (unsigned x = 0; x < PPU_SCREEN_WIDTH; x++) {
            colors[x] = 0;
        }
    }

    return window_starts;
}

/*
 * The BG and OBJ enable bits of LCDC are read at the pixel's own dot, except
 * for the first pixel of the line, which reads them 1 dot later. (The palettes
 * are not affected.) Fitted to m3_lcdc_bg_en_change and m3_lcdc_obj_en_change.
 */
static unsigned enable_delay(unsigned x)
{
    return x == 0 ? 1 : 0;
}

/*
 * Reads one byte (0 low, 1 high) of the sprite's row on this line, with the
 * sprite size (LCDC bit 2) as it is at `dot`, when the fetch reads that byte.
 * A size change between the two reads mixes rows, or tiles, of the sprite.
 */
static uint8_t sprite_row_byte(
    const Ppu *ppu,
    const LineSprite *sprite,
    unsigned dot,
    unsigned byte
)
{
    unsigned height =
        (ppu_register_at(ppu, PPU_LOGGED_LCDC, dot) & PPU_LCDC_OBJ_TALL) != 0
            ? 16 : 8;
    unsigned row = sprite->row;
    uint8_t tile_number = sprite->tile;

    if ((sprite->flags & SPRITE_Y_FLIP) != 0) {
        row = (height - 1 - row) & (height - 1);
    }

    row &= height - 1;

    if (height == 16) {
        /* A tall sprite is two consecutive tiles; bit 0 is ignored. */
        tile_number = (uint8_t)((tile_number & 0xFE) | (row >= 8 ? 1 : 0));
    }

    return ppu->vram[(size_t)tile_number * TILE_BYTES + (row % 8) * 2 + byte];
}

static void render_sprites(
    Ppu *ppu,
    const LineSprite sprites[SPRITES_PER_LINE],
    const bool fetched[SPRITES_PER_LINE],
    const unsigned fetch_dots[SPRITES_PER_LINE],
    unsigned count,
    const unsigned dots[PPU_SCREEN_WIDTH],
    const uint8_t background_colors[PPU_SCREEN_WIDTH],
    uint16_t *line
)
{
    bool claimed[PPU_SCREEN_WIDTH] = {false};

    for (unsigned i = 0; i < count; i++) {
        const LineSprite *sprite = &sprites[i];

        if (!fetched[i]) {
            continue;
        }

        uint8_t low = sprite_row_byte(ppu, sprite,
                                      fetch_dots[i] + SPRITE_LOW_READ_DOT, 0);
        uint8_t high = sprite_row_byte(ppu, sprite,
                                       fetch_dots[i] + SPRITE_HIGH_READ_DOT, 1);

        PpuLoggedRegister palette_register =
            (sprite->flags & SPRITE_PALETTE_1) != 0
                ? PPU_LOGGED_OBP1
                : PPU_LOGGED_OBP0;

        for (unsigned column = 0; column < 8; column++) {
            int x = sprite->x + (int)column;

            if (x < 0 || x >= PPU_SCREEN_WIDTH || claimed[x]) {
                continue;
            }

            /* The OBJ layer and the palette are those at the pixel's dot. */
            unsigned dot = dots[x];

            if ((ppu_register_at(ppu, PPU_LOGGED_LCDC,
                                 dot + enable_delay((unsigned)x)) &
                 PPU_LCDC_OBJ_ENABLE) == 0) {
                continue;
            }

            unsigned tile_column =
                (sprite->flags & SPRITE_X_FLIP) != 0 ? 7 - column : column;
            unsigned bit = 7 - tile_column;
            uint8_t color = (uint8_t)((((high >> bit) & 1) << 1) |
                                      ((low >> bit) & 1));

            if (color == 0) {
                continue;
            }

            /* The highest-priority opaque sprite pixel decides, even if
             * the background hides it. */
            claimed[x] = true;

            if ((sprite->flags & SPRITE_BEHIND_BG) != 0 &&
                background_colors[x] != 0) {
                continue;
            }

            line[x] = ppu_pixel(ppu, palette_shade(
                ppu_register_at(ppu, palette_register, dot),
                color
            ));
        }
    }
}

/* One line run through the fetcher, the FIFO and the sprite fetches. */
typedef struct LineRun {
    LineSprite sprites[SPRITES_PER_LINE];
    unsigned sprite_count;
    bool fetched[SPRITES_PER_LINE];
    unsigned fetch_dots[SPRITES_PER_LINE];
    uint8_t colors[PPU_SCREEN_WIDTH];
    unsigned dots[PPU_SCREEN_WIDTH];
    unsigned window_starts;
} LineRun;

/*
 * The line's sprites are picked at the start of drawing; the background and
 * window tiles are read as the fetcher gets to them, and each sprite is
 * fetched, and stops the pixels, only if the OBJ layer is on when its turn
 * comes.
 */
static void run_line(const Ppu *ppu, LineRun *run)
{
    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, DRAW_START_DOT);

    *run = (LineRun){0};
    run->sprite_count = select_sprites(ppu, lcdc, run->sprites);
    run->window_starts = run_fifo(
        ppu, lcdc, run->sprites, run->sprite_count, run->fetched,
        run->fetch_dots, run->colors, run->dots
    );
}

void ppu_render_scanline(Ppu *ppu)
{
    if (ppu->ly >= PPU_SCREEN_HEIGHT) {
        return;
    }

    /*
     * The BG and OBJ enable bits, the palettes and what starts the window
     * (WX, the window enable bit) are those at each pixel's own dot.
     */
    LineRun run;
    uint16_t *line = &ppu->framebuffer[ppu->ly * PPU_SCREEN_WIDTH];

    run_line(ppu, &run);

    for (unsigned x = 0; x < PPU_SCREEN_WIDTH; x++) {
        unsigned dot = run.dots[x];

        uint8_t shade = (ppu_register_at(ppu, PPU_LOGGED_LCDC,
                                         dot + enable_delay(x)) &
                         PPU_LCDC_BG_ENABLE) != 0
            ? palette_shade(
                ppu_register_at(ppu, PPU_LOGGED_BGP, dot),
                run.colors[x]
            )
            : 0;

        line[x] = ppu_pixel(ppu, shade);
    }

    render_sprites(ppu, run.sprites, run.fetched, run.fetch_dots,
                   run.sprite_count, run.dots, run.colors, line);

    if (run.window_starts > 0) {
        ppu->window_line = (uint8_t)(ppu->window_line + run.window_starts);
    }
}

unsigned ppu_drawing_dots(const Ppu *ppu)
{
    LineRun run;

    run_line(ppu, &run);

    /* Drawing ends in the dot after the last pixel comes out. */
    return run.dots[PPU_SCREEN_WIDTH - 1] + 1 - DRAW_START_DOT;
}
