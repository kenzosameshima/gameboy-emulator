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
 * The background fetcher and pixel FIFO.
 *
 * Drawing starts at dot 80. The fetcher reads a background tile in three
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
     * column) and SCY are read 1 dot into their step. Registers take hold 2
     * dots into the write's M-cycle, so a write in the M-cycle starting at dot
     * D is seen by the steps that begin at D + 1 or later (exactly that, for
     * SCX and SCY: the mealybug m3_scx_high_5_bits and m3_scy_change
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
    SPRITE_HIGH_READ_DOT = 6,

    /*
     * Whether the window is enabled is read, for each later window tile, 7
     * dots before its first pixel. Fitted to the mealybug
     * m3_lcdc_win_en_change_multiple* pictures.
     */
    WINDOW_ENABLE_LEAD = 7,

    /*
     * Starting the window restarts the fetcher on window tile 0: its first
     * pixel and all the ones after come out this many dots later.
     */
    WINDOW_START_DOTS = 6
};

typedef struct Fetcher {
    unsigned tile;      /* tile column being fetched, 0 at the line's start */
    unsigned age;       /* non-stalled dots since this fetch began */
    uint8_t number;     /* the tile number, once read */
    uint8_t low;
    uint8_t high;
} Fetcher;

/* VRAM offset of one row's byte of a background tile, for the given LCDC. */
static size_t background_row_address(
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

/* Does the step of the fetch in progress that falls on this dot. */
static void fetch_step(const Ppu *ppu, Fetcher *fetcher, unsigned dot)
{
    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, dot + STEP_READ_DOT);
    unsigned y = (unsigned)(ppu->ly +
                            ppu_register_at(ppu, PPU_LOGGED_SCY,
                                            dot + STEP_READ_DOT)) & 0xFF;

    if (fetcher->age == FETCH_NUMBER_AGE) {
        size_t map =
            (lcdc & PPU_LCDC_BG_MAP_HIGH) != 0
                ? TILEMAP_HIGH_OFFSET
                : TILEMAP_LOW_OFFSET;
        unsigned scx = ppu_register_at(ppu, PPU_LOGGED_SCX, dot + STEP_READ_DOT);
        unsigned column = ((scx >> 3) + fetcher->tile) & (TILEMAP_COLUMNS - 1);

        fetcher->number = ppu->vram[map + (y / 8) * TILEMAP_COLUMNS + column];
    } else if (fetcher->age == FETCH_LOW_AGE) {
        fetcher->low = ppu->vram[
            background_row_address(lcdc, fetcher->number, y % 8, 0)
        ];
    } else if (fetcher->age == FETCH_HIGH_AGE) {
        fetcher->high = ppu->vram[
            background_row_address(lcdc, fetcher->number, y % 8, 1)
        ];
    }

    fetcher->age++;
}

/*
 * Reads one row of window tile `tile` in the three steps of a fetch that
 * begins at `dot`, each with LCDC as it is at that step's read dot, as the
 * background's steps read it: the window map select for the number, the tile
 * data select for each byte.
 */
static void fetch_window_row(
    const Ppu *ppu,
    unsigned tile,
    unsigned dot,
    unsigned row,
    uint8_t *low,
    uint8_t *high
)
{
    uint8_t number_lcdc = ppu_register_at(
        ppu, PPU_LOGGED_LCDC, dot + FETCH_NUMBER_AGE + STEP_READ_DOT);
    size_t map =
        (number_lcdc & PPU_LCDC_WINDOW_MAP_HIGH) != 0
            ? TILEMAP_HIGH_OFFSET
            : TILEMAP_LOW_OFFSET;
    uint8_t number =
        ppu->vram[map + (row / 8) * TILEMAP_COLUMNS + (tile & (TILEMAP_COLUMNS - 1))];

    *low = ppu->vram[background_row_address(
        ppu_register_at(ppu, PPU_LOGGED_LCDC, dot + FETCH_LOW_AGE + STEP_READ_DOT),
        number, row % 8, 0)];
    *high = ppu->vram[background_row_address(
        ppu_register_at(ppu, PPU_LOGGED_LCDC, dot + FETCH_HIGH_AGE + STEP_READ_DOT),
        number, row % 8, 1)];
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
 * The WX comparison for the pixel shifted out at `dot` with `position` (in
 * OAM X units, the screen column plus 8; 1 to 7 for the pixels shifted out
 * before pixel 0): WX matches when it equals the position minus 1, the
 * screen column plus 7. The window enable is read at that dot and the next:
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
 * background (or window) color number of each pixel and `dots` with the dot
 * each one comes out at, and for each sprite whether it was fetched and the
 * dot its fetch began. Returns how many times the window started.
 */
static unsigned render_background(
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
    unsigned head = 0;
    unsigned size = FIFO_PIXELS;
    Fetcher fetcher = {0};
    unsigned held =
        ppu_register_at(ppu, PPU_LOGGED_SCX,
                        DRAW_START_DOT + SCX_DISCARD_READ_DOT) & 7;
    unsigned position = 0;
    unsigned since_push = 0;
    bool sprite_waiting = false;
    unsigned next_sprite = 0;
    unsigned stall = 0;
    unsigned x = 0;
    const unsigned fine_scroll = held;
    bool window_line =
        (lcdc & PPU_LCDC_BG_ENABLE) != 0 && ppu->ly >= ppu->wy;
    bool window_deferred = false;
    bool window_started = false;
    unsigned window_starts = 0;
    int window_start = 0;
    unsigned window_tile = (unsigned)-1;
    uint8_t window_low = 0;
    uint8_t window_high = 0;
    unsigned window_fetch_start = 0;
    unsigned reached = 0;   /* the dot the next pixel got to the FIFO's head */
    bool pending = false;   /* that pixel has not gone out yet */

    for (unsigned dot = SHIFT_START_DOT;; dot++) {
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

            head = 0;
            size = FIFO_PIXELS;
            fetcher.tile++;
            fetcher.age = 0;
            since_push = 0;
        }

        fetch_step(ppu, &fetcher, dot);
        since_push++;

        if (size == 0) {
            continue;   /* the next tile is not ready yet */
        }

        /*
         * When the position reaches a sprite, its fetch waits for the fetcher
         * to have the next tile, then takes this dot and 5 more with
         * everything frozen. If the OBJ layer is off at any dot before the
         * fetch begins, the sprite is dropped and the pixels go on at once.
         * The window's fetch counts from before the sprite's (`reached`).
         */
        if (!pending) {
            pending = true;
            reached = dot;
        }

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

        /*
         * WX is compared at every pixel shifted out, the ones before pixel 0
         * included, at the dot it goes out. A start holds the pixels back:
         * this one is the window's first.
         */
        bool running = window_started;
        bool tile_start = size == FIFO_PIXELS;
        WindowMatch match = WINDOW_NO_MATCH;

        if (window_line && !running) {
            match = window_deferred ? WINDOW_MATCH_START
                                    : window_match(ppu, position, dot);
            window_deferred = match == WINDOW_MATCH_DEFERRED;
        }

        if (match == WINDOW_MATCH_START) {
            window_started = true;
            window_starts++;
            window_tile = (unsigned)-1;
            window_start = (int)position - SPRITE_X_OFFSET;
            stall = WINDOW_START_DOTS;

            /* With WX 0, SCX mod 8 above 0 makes it start 1 dot later (the
             * source of mealybug m3_window_timing_wx_0 says so). */
            if (window_start == -WINDOW_X_OFFSET && fine_scroll != 0) {
                stall++;
            }

            /* Its fetch takes the last 6 dots of the hold, counted from
             * before a sprite at this pixel was fetched. */
            window_fetch_start = reached + stall - WINDOW_START_DOTS;
        }

        if (position < SPRITE_X_OFFSET) {
            /* Not on the screen: the position stays at 0 for the first
             * SCX mod 8 pixels. */
            head++;
            size--;
            pending = false;

            if (held > 0) {
                held--;
            } else {
                position++;
            }

            continue;
        }

        /*
         * The window enable is looked at when each window tile is fetched, not
         * for each pixel: a tile already being fetched is shown whole. When
         * it is clear at the next one the window ends and the background
         * starts over with a fresh tile whose first pixel is this one. Only a
         * new match of WX with the pixel counter starts the window again.
         */
        if (running && x > 0) {
            unsigned window_column = (unsigned)((int)x - window_start);

            if (window_column % 8 == 0 &&
                (ppu_register_at(
                     ppu, PPU_LOGGED_LCDC,
                     dot - WINDOW_ENABLE_LEAD) &
                 PPU_LCDC_WINDOW_ENABLE) == 0) {
                unsigned scx = ppu_register_at(ppu, PPU_LOGGED_SCX,
                                               dot + STEP_READ_DOT);

                window_started = false;
                fetcher.tile = (x + scx) / 8 - scx / 8;
                fetcher.age = 0;
                size = 0;
                pending = false;
                continue;
            }
        }

        dots[x] = window_started && !running ? dot + stall : dot;
        colors[x] = fifo[head++];
        size--;
        position++;
        pending = false;

        /*
         * WX matching with the window off, on the dot the next tile's number
         * is read, puts a blank pixel in and pushes the rest 1 pixel right.
         */
        if (match == WINDOW_MATCH_DISABLED && tile_start) {
            colors[x] = 0;
            head--;
            size++;
        }

        if (window_line) {
            bool blank_pixel = false;

            /*
             * WX matching the pixel counter while the window is already
             * running, at a boundary between its tiles, puts a blank pixel in
             * and pushes the rest of the window 1 pixel to the right.
             */
            if (running && window_started &&
                ppu_register_at(ppu, PPU_LOGGED_WX, dot - WX_COMPARE_LAG) ==
                    x + WINDOW_X_OFFSET &&
                ((int)x - window_start) % 8 == 0) {
                window_start += 1;
                blank_pixel = true;
            }

            if (window_started) {
                unsigned column = (unsigned)((int)x - window_start);

                /*
                 * The window enable is looked at when each window tile is
                 * fetched, not for each pixel: a tile already being fetched is
                 * shown whole. Clearing it ends the window at the next tile,
                 * and only a new match of WX with the pixel counter starts it
                 * again.
                 *
                 * Tile 0 is fetched where the window starts, tile 1 from when
                 * tile 0 is pushed 6 dots later, and each later tile from when
                 * the one before it is pushed, the dot after the last pixel of
                 * the tile before that.
                 */
                if (column / 8 != window_tile) {
                    window_tile = column / 8;

                    unsigned fetch_start =
                        window_tile == 0 ? window_fetch_start
                        : window_tile == 1 ? window_fetch_start + FETCH_DOTS
                        : dots[window_start + 8 * (int)window_tile - 9] + 1;

                    fetch_window_row(ppu, window_tile, fetch_start,
                                     ppu->window_line + window_starts - 1,
                                     &window_low,
                                     &window_high);
                }
            }

            if (window_started) {
                unsigned column = (unsigned)((int)x - window_start);

                unsigned bit = 7 - column % 8;

                colors[x] = (uint8_t)(blank_pixel
                    ? 0
                    : (((window_high >> bit) & 1) << 1) |
                      ((window_low >> bit) & 1));
            }
        }

        if (++x == PPU_SCREEN_WIDTH) {
            break;
        }
    }

    if ((lcdc & PPU_LCDC_BG_ENABLE) == 0) {
        /* With the background off, it and the window are blank. */
        for (x = 0; x < PPU_SCREEN_WIDTH; x++) {
            colors[x] = 0;
        }

        return 0;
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
    uint8_t *line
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

            line[x] = palette_shade(
                ppu_register_at(ppu, palette_register, dot),
                color
            );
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
    run->window_starts = render_background(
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
    uint8_t *line = &ppu->framebuffer[ppu->ly * PPU_SCREEN_WIDTH];

    run_line(ppu, &run);

    for (unsigned x = 0; x < PPU_SCREEN_WIDTH; x++) {
        unsigned dot = run.dots[x];

        line[x] = (ppu_register_at(ppu, PPU_LOGGED_LCDC,
                                   dot + enable_delay(x)) &
                   PPU_LCDC_BG_ENABLE) != 0
            ? palette_shade(
                ppu_register_at(ppu, PPU_LOGGED_BGP, dot),
                run.colors[x]
            )
            : 0;
    }

    render_sprites(ppu, run.sprites, run.fetched, run.fetch_dots,
                   run.sprite_count, run.dots, run.colors, line);

    if (run.window_starts > 0) {
        ppu->window_line = (uint8_t)(ppu->window_line + run.window_starts);
    }
}

unsigned ppu_drawing_dots(const Ppu *ppu)
{
    /*
     * Two fitted terms remain. Turning the OBJ layer on shortens mode 3 by 3
     * dots even with no sprite on the line (the gbmicrotest ppu_sprite0
     * ROMs), and a window start, which holds the pixels back 6 dots, makes it
     * only 3 longer (the gbmicrotest win ROMs put it 2 to 4 dots later).
     */
    enum {
        OBJ_LAYER_SAVING = 3,
        WINDOW_SAVING = 3
    };

    LineRun run;

    run_line(ppu, &run);

    /* Drawing ends in the dot after the last pixel comes out. */
    unsigned end = run.dots[PPU_SCREEN_WIDTH - 1] + 1;

    if ((ppu_register_at(ppu, PPU_LOGGED_LCDC, DRAW_START_DOT) &
         PPU_LCDC_OBJ_ENABLE) != 0) {
        end -= OBJ_LAYER_SAVING;
    }

    if (run.window_starts > 0) {
        end -= WINDOW_SAVING;
    }

    return end - DRAW_START_DOT;
}
