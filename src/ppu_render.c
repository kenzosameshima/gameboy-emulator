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
 * in bit 7. On a DMG a pixel's color number (0-3) goes through a palette
 * register to become a shade (0 lightest to 3 darkest).
 *
 * A CGB shows RGB555 colours from palette memory. In CGB mode the color number
 * picks one of the 4 in the palette that the tile's attributes or the sprite's
 * flags name, and BGP, OBP0 and OBP1 do nothing. In compatibility mode the
 * shade picks it: in background palette 0, or in sprite palette 0 for OBP0 and
 * 1 for OBP1 (Pan Docs, "Power Up Sequence", "Compatibility palettes").
 *
 * Sources for the CGB, by the names used below: Pan Docs (gbdev.io/pandocs),
 * SameBoy, the emulator, Core/display.c, and the pictures of two sets of ROMs
 * that were taken on a CPU CGB C: mealybug's (*_cgb_c.png) and AGE's m3-bg-*.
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

    /* CGB mode's own bits of a sprite's flags (Pan Docs, "OAM"). */
    SPRITE_BANK_1 = 0x08,
    SPRITE_CGB_PALETTE = 0x07,

    /* A tile's attributes (Pan Docs, "Tile Maps"). Bit 4 is not used. */
    TILE_OVER_SPRITES = 0x80,
    TILE_Y_FLIP = 0x40,
    TILE_X_FLIP = 0x20,
    TILE_BANK_1 = 0x08,
    TILE_PALETTE = 0x07,

    /*
     * What the FIFO holds for a background or window pixel: the color number,
     * and above it the two attributes that matter once the tile is read. So
     * it is the bare color number wherever tiles have no attributes.
     */
    PIXEL_COLOR = 0x03,
    PIXEL_PALETTE_SHIFT = 2,
    PIXEL_OVER_SPRITES = 0x80,

    RGB555_BITS = 0x7FFF,

    /* Where drawing starts, and the dot pixel 0 comes out at (before SCX). */
    DRAW_START_DOT = 80,
    FIRST_PIXEL_DOT = 92
};

static uint8_t palette_shade(uint8_t palette, uint8_t color)
{
    return (uint8_t)((palette >> (color * 2)) & 0x03);
}

/* A colour in palette memory. Its bit 15 is not used (Pan Docs). */
static uint16_t palette_memory_color(
    const uint8_t memory[PPU_PALETTE_MEMORY_SIZE],
    unsigned palette,
    unsigned color
)
{
    const uint8_t *bytes = &memory[palette * 8 + color * 2];

    return (uint16_t)((bytes[0] | bytes[1] << 8) & RGB555_BITS);
}

/* The framebuffer value for a shade: the shade itself on a DMG, and in
 * compatibility mode the colour it picks. */
static uint16_t shade_pixel(
    HardwareMode mode,
    const uint8_t memory[PPU_PALETTE_MEMORY_SIZE],
    unsigned palette,
    uint8_t shade
)
{
    return hardware_is_cgb(mode)
        ? palette_memory_color(memory, palette, shade)
        : shade;
}

typedef struct LineSprite {
    uint8_t index;   /* position in OAM, which breaks ties */
    int x;           /* leftmost screen column, may be negative */
    uint8_t tile;    /* this and the flags are read by the sprite's fetch */
    uint8_t flags;
    unsigned row;    /* row of the sprite on this line, before any flip */
} LineSprite;

/*
 * Whether the OAM scan takes sprite `index` for a tall one. It goes by the
 * sprite size (LCDC bit 2) of the dot at which it reads the sprite, 2 for each
 * before it. On a CGB a tall size still counts on the dot after it is gone, as
 * if the scan took both at the change. gambatte's sprites/late_sizechange* ROMs
 * show this for sprites 0, 1, 2, 9 and 39, at both speeds.
 */
static bool scanned_as_tall(const Ppu *ppu, unsigned index)
{
    unsigned dot = index * 2;
    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, dot);

    if (hardware_is_cgb(*ppu->hardware)) {
        lcdc |= ppu_register_at(ppu, PPU_LOGGED_LCDC, dot + 1);
    }

    return (lcdc & PPU_LCDC_OBJ_TALL) != 0;
}

/*
 * Picks the first ten sprites in OAM order that cover this line, then
 * orders them by priority: the lower X wins, and OAM order breaks ties.
 */
static unsigned select_sprites(
    const Ppu *ppu,
    LineSprite sprites[SPRITES_PER_LINE]
)
{
    unsigned count = 0;

    for (unsigned i = 0; i < SPRITE_COUNT && count < SPRITES_PER_LINE; i++) {
        const uint8_t *scanned = ppu->sprite_positions[i];
        int top = (int)scanned[0] - SPRITE_Y_OFFSET;
        int row = (int)ppu->ly - top;

        if (row < 0 || row >= 16 || (row >= 8 && !scanned_as_tall(ppu, i))) {
            continue;
        }

        LineSprite sprite = {
            .index = (uint8_t)i,
            .x = (int)scanned[1] - SPRITE_X_OFFSET,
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
 * is read with the number of each window tile: once it is clear the fetcher
 * goes back to the background, with a fresh tile for the pixel that tile would
 * have started at.
 *
 * A CGB also reads it in the 6 dots of the start, while the pixels that were in
 * the FIFO are still there: at each dot it is clear one of them goes out after
 * all, so the start costs that much less (gambatte's window/late_disable_*).
 *
 * On a DMG WX 166, which is the last column, does not start the window there:
 * the next line begins with it instead, with no dots lost.
 */
enum {
    FETCH_DOTS = 6,
    FIFO_PIXELS = 8,
    FETCH_NUMBER_AGE = 0,
    FETCH_LOW_AGE = 2,
    FETCH_HIGH_AGE = 4,

    /* WX is compared one dot earlier than the pixel's own dot, fitted to the
     * m3_wx_*_change pictures. */
    WX_COMPARE_LAG = 1,

    /* The position of the last pixel, where WX 166 matches. */
    LAST_POSITION = SPRITE_X_OFFSET + PPU_SCREEN_WIDTH - 1,

    /*
     * The shifter starts 4 dots after drawing does. While a sprite waits for
     * the fetcher, LCDC is read 1 dot ahead of each dot, as the fetcher's
     * steps read it on a DMG, and the OBJ layer off drops the sprite there.
     * Fitted to the mealybug m3_lcdc_obj_en_change_variant (exactly 1).
     */
    SHIFT_START_DOT = 84,

    /* A window left over from the line before (see run_fifo()) is there if the
     * window is on at this dot (gambatte, ppu.cpp). */
    WINDOW_CARRY_DOT = 83,

    SPRITE_FETCH_DOTS = 6,
    OBJ_ENABLE_DELAY = 1
};

/*
 * When a console's renderer reads the registers. Together with the dot a write
 * takes hold at (ppu_write_delay() in ppu.c) this is all that tells the two
 * apart in time.
 */
typedef struct RenderTiming {
    /* Into a fetch step of 2 dots: LCDC (the map select for the number, the
     * tile data select for the bytes), SCX (the tile column) and SCY. */
    uint8_t step_read_dot;

    /* After the dot of the line's first pixel: the BG and OBJ enable bits. The
     * other pixels read them at their own dot, and all do the palettes. */
    uint8_t first_pixel_delay;

    /* Into a sprite's fetch: its tile and flags in OAM, which matters while the
     * OAM DMA runs, and the sprite size (LCDC bit 2), once for each of the two
     * bytes of its row. */
    uint8_t sprite_oam_read_dot;
    uint8_t sprite_low_read_dot;
    uint8_t sprite_high_read_dot;

    /* Whether a sprite is fetched, and so stops the pixels, with the OBJ layer
     * off. It never shows then. */
    bool fetches_hidden_sprites;

    /* How long before the dot WX is met at WY is read, to compare it with LY
     * for this line alone. By the CPU's speed. */
    uint8_t wy_lag[2];
} RenderTiming;

/*
 * DMG, fitted to mealybug's DMG pictures:
 *   step_read_dot      exactly 1 for SCX and SCY (m3_scx_high_5_bits and
 *                      m3_scy_change)
 *   first_pixel_delay  m3_lcdc_bg_en_change and m3_lcdc_obj_en_change
 *   sprite reads       m3_lcdc_obj_size_change*: 3 or 4 for the low byte,
 *                      exactly 6 for the high one. No ROM shows the dot for OAM;
 *                      it is 2 before the low byte, as in SameBoy
 *   window             gambatte's window/ ROMs, late_wy_* and arg/late_wy_* for
 *                      the WY lag, late_disable_* for the enable bit
 *
 * CGB, from mealybug's CGB pictures. A write takes hold a dot later than on a
 * DMG, so these dots are one of the two halves of what they show:
 *   step_read_dot      the bg_map, win_map, scx_high_5_bits and scy ones, each
 *                      with its second version; SameBoy too
 *   first_pixel_delay  m3_lcdc_bg_en_change*, m3_lcdc_obj_en_change*
 *   sprite reads       m3_lcdc_obj_size_change*: exactly 2 for the low byte, 4
 *                      or 5 for the high one; SameBoy has them 2 dots apart.
 *                      OAM is read before the low byte, and 1 is the only dot
 *                      there that gives Hacktix's strikethrough.gb its picture
 *   hidden sprites     SameBoy, and two of gambatte's sprites/ ROMs
 *   window             the same ROMs as on a DMG, and late_reenable_*
 */
static const RenderTiming render_timing[2] = {
    { 1, 1, 2, 4, 6, false, { 2, 2 } },
    { 0, 0, 1, 2, 4, true, { 5, 2 } }
};

static const RenderTiming *ppu_render_timing(const Ppu *ppu)
{
    return &render_timing[hardware_is_cgb(*ppu->hardware)];
}

typedef struct Fetcher {
    bool window;        /* fetching the window's tiles, not the background's */
    unsigned tile;      /* tile column being fetched, 0 at the line's (or the
                           window's) start */
    unsigned window_row;    /* the window's row on this line */
    unsigned age;       /* non-stalled dots since this fetch began */
    uint8_t number;     /* the tile number, once read */
    uint8_t attributes; /* read with the number; 0 outside CGB mode */
    uint8_t low;
    uint8_t high;
    uint8_t unsigned_byte;  /* see cgb_tile_byte() */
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
 * For the functions that take `is_cgb` and run for every dot of a line. They
 * are compiled into run_line() twice, once for each console, so that a DMG
 * does not spend time on what only a CGB does.
 */
#define PER_CONSOLE [[gnu::always_inline]]

/*
 * Reads the number of the tile being fetched, and in CGB mode its attributes,
 * which are at the same place in VRAM bank 1 and read at the same time
 * (SameBoy). `pixel` is the screen column its first pixel is for, which
 * matters when the window turns out to be off: the background goes on from the
 * tile at that column.
 */
PER_CONSOLE static inline void fetch_tile_number(
    const Ppu *ppu,
    bool is_cgb,
    Fetcher *fetcher,
    unsigned dot,
    int pixel
)
{
    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, dot);
    unsigned scx = ppu_register_at(ppu, PPU_LOGGED_SCX, dot);

    if (fetcher->window && (lcdc & PPU_LCDC_WINDOW_ENABLE) == 0) {
        fetcher->window = false;
        fetcher->tile = 1;      /* any but the line's first */
    }

    uint8_t map_select = fetcher->window ? PPU_LCDC_WINDOW_MAP_HIGH
                                         : PPU_LCDC_BG_MAP_HIGH;
    size_t map =
        (lcdc & map_select) != 0 ? TILEMAP_HIGH_OFFSET : TILEMAP_LOW_OFFSET;
    unsigned column = fetcher->tile;

    /*
     * The background's column is that of the pixel plus the whole of SCX, so a
     * change of its low 3 bits during the line can move it to another tile too.
     * A DMG is a pixel ahead there, but for the line's first tile (AGE's
     * m3-bg-scx pictures, of a DMG and of a CGB).
     */
    if (!fetcher->window) {
        unsigned ahead = !is_cgb && fetcher->tile > 0 ? 1 : 0;

        column = (scx + (unsigned)pixel + ahead) / 8;
    }

    unsigned y = fetcher->window
        ? fetcher->window_row
        : (unsigned)(ppu->ly + ppu_register_at(ppu, PPU_LOGGED_SCY, dot)) & 0xFF;

    size_t entry =
        map + (y / 8) * TILEMAP_COLUMNS + (column & (TILEMAP_COLUMNS - 1));

    fetcher->number = ppu->vram[entry];
    fetcher->attributes = hardware_in_cgb_mode(*ppu->hardware)
        ? ppu->vram[PPU_VRAM_SIZE + entry] : 0;
}

/*
 * What a CGB's fetcher gets for a byte of a tile when `dot` is the one that
 * puts its address out. The data comes a dot later, and if LCDC bit 4, which
 * is part of the address, changes in that dot, it is not the tile's:
 *
 *   from 1 to 0   the tile's number, if that is below 80
 *   from 0 to 1   the byte VRAM gave last with the bit set, be it a tile's or
 *                 a sprite's, on this line or an earlier one
 *
 * All four mealybug m3_lcdc_tile_sel*_change pictures need both; two of them
 * need the byte kept from the line before. SameBoy has much the same.
 */
static uint8_t cgb_tile_byte(
    const Ppu *ppu,
    Fetcher *fetcher,
    unsigned dot,
    uint8_t lcdc,
    uint8_t byte
)
{
    bool now = (lcdc & PPU_LCDC_TILE_DATA_UNSIGNED) != 0;
    bool next = (ppu_register_at(ppu, PPU_LOGGED_LCDC, dot + 1) &
                 PPU_LCDC_TILE_DATA_UNSIGNED) != 0;

    if (!now) {
        return next ? fetcher->unsigned_byte : byte;
    }

    fetcher->unsigned_byte = byte;

    return !next && fetcher->number < 0x80 ? fetcher->number : byte;
}

/* Reads one byte (0 low, 1 high) of the tile being fetched. */
PER_CONSOLE static inline uint8_t fetch_tile_byte(
    const Ppu *ppu,
    bool is_cgb,
    Fetcher *fetcher,
    unsigned dot,
    unsigned byte
)
{
    unsigned y = fetcher->window
        ? fetcher->window_row
        : (unsigned)(ppu->ly + ppu_register_at(ppu, PPU_LOGGED_SCY, dot));
    unsigned row = y % 8;
    size_t bank = 0;

    if (fetcher->attributes != 0) {
        row = (fetcher->attributes & TILE_Y_FLIP) != 0 ? 7 - row : row;
        bank = (fetcher->attributes & TILE_BANK_1) != 0 ? PPU_VRAM_SIZE : 0;
    }

    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, dot);

    uint8_t value =
        ppu->vram[bank + tile_row_address(lcdc, fetcher->number, row, byte)];

    return is_cgb ? cgb_tile_byte(ppu, fetcher, dot, lcdc, value) : value;
}

/* The bits of a byte in the opposite order. */
static uint8_t mirrored(uint8_t byte)
{
    unsigned bits = byte;

    bits = (bits & 0x0Fu) << 4 | (bits & 0xF0u) >> 4;
    bits = (bits & 0x33u) << 2 | (bits & 0xCCu) >> 2;
    bits = (bits & 0x55u) << 1 | (bits & 0xAAu) >> 1;

    return (uint8_t)bits;
}

/*
 * Turns the tile the fetcher has read into the FIFO's next 8 pixels. A flip
 * is done on the bytes, which keeps the loop fast: its shifts are constants.
 */
static void push_tile(const Fetcher *fetcher, uint8_t fifo[FIFO_PIXELS])
{
    uint8_t attributes = fetcher->attributes;
    unsigned low = fetcher->low;
    unsigned high = fetcher->high;
    unsigned above =
        (unsigned)(attributes & TILE_PALETTE) << PIXEL_PALETTE_SHIFT |
        ((attributes & TILE_OVER_SPRITES) != 0 ? PIXEL_OVER_SPRITES : 0u);

    if ((attributes & TILE_X_FLIP) != 0) {
        low = mirrored(fetcher->low);
        high = mirrored(fetcher->high);
    }

    for (unsigned i = 0; i < FIFO_PIXELS; i++) {
        unsigned bit = 7 - i;

        fifo[i] = (uint8_t)(above |
                            (((high >> bit) & 1u) << 1) |
                            ((low >> bit) & 1u));
    }
}

/*
 * Does the step of the fetch in progress that falls on this dot, if any.
 */
PER_CONSOLE static inline void fetch_step(
    const Ppu *ppu,
    bool is_cgb,
    Fetcher *fetcher,
    unsigned dot,
    int pixel
)
{
    unsigned read_dot = dot + render_timing[is_cgb].step_read_dot;

    if (fetcher->age == FETCH_NUMBER_AGE) {
        fetch_tile_number(ppu, is_cgb, fetcher, read_dot, pixel);
    } else if (fetcher->age == FETCH_LOW_AGE) {
        fetcher->low = fetch_tile_byte(ppu, is_cgb, fetcher, read_dot, 0);
    } else if (fetcher->age == FETCH_HIGH_AGE) {
        fetcher->high = fetch_tile_byte(ppu, is_cgb, fetcher, read_dot, 1);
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
 * Whether the window can start on this line: WY was met on this frame (see
 * ppu_window_met() in ppu.c), or it is this very line, as the PPU sees it at
 * this moment, and the window is on.
 */
static bool window_on_line(const Ppu *ppu, unsigned dot, bool enabled)
{
    unsigned lag = ppu_render_timing(ppu)->wy_lag[ppu->speed->doubled];

    return ppu->window_reached ||
           (enabled &&
            ppu_register_at(ppu, PPU_LOGGED_WY, dot - lag) == ppu->ly);
}

/*
 * The WX comparison for the pixel that gets to the FIFO's head at `dot` with
 * `position` (in OAM X units, the screen column plus 8; 1 to 7 for the pixels
 * shifted out before pixel 0): WX matches when it equals the position minus 1,
 * the screen column plus 7.
 *
 * On a DMG the window starts at this pixel if it is enabled at that dot, and
 * one pixel later if only at the next. If the bit goes off in the next dot it
 * starts all the same, which the length of mode 3 shows (gambatte's
 * window/late_disable_scx5_1), but as the number of its first tile is read then
 * the background is what comes out (mealybug's
 * m3_lcdc_win_en_change_multiple_wx).
 *
 * On a CGB it starts only if it is enabled at the dot before and at this one.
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

    bool enabled = window_enabled(ppu, dot);

    if (!window_on_line(ppu, dot, enabled)) {
        return WINDOW_NO_MATCH;
    }

    if (hardware_is_cgb(*ppu->hardware)) {
        return enabled && window_enabled(ppu, dot - 1) ? WINDOW_MATCH_START
                                                       : WINDOW_MATCH_DISABLED;
    }

    return enabled                      ? WINDOW_MATCH_START
         : window_enabled(ppu, dot + 1) ? WINDOW_MATCH_DEFERRED
                                        : WINDOW_MATCH_DISABLED;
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
    size_t bank = hardware_in_cgb_mode(*ppu->hardware) &&
                  (sprite->flags & SPRITE_BANK_1) != 0 ? PPU_VRAM_SIZE : 0;

    if ((sprite->flags & SPRITE_Y_FLIP) != 0) {
        row = (height - 1 - row) & (height - 1);
    }

    row &= height - 1;

    if (height == 16) {
        /* A tall sprite is two consecutive tiles; bit 0 is ignored. */
        tile_number = (uint8_t)((tile_number & 0xFE) | (row >= 8 ? 1 : 0));
    }

    return ppu->vram[
        bank + (size_t)tile_number * TILE_BYTES + (row % 8) * 2 + byte
    ];
}

/*
 * Reads the byte of OAM at `index` as a sprite's fetch does at `dot`. While the
 * OAM DMA has OAM the address is the DMA's, and only bit 0 is still the PPU's
 * (SameBoy; strikethrough.gb, checked on a DMG and on three CGBs).
 */
static uint8_t fetched_oam_byte(const Ppu *ppu, unsigned index, unsigned dot)
{
    unsigned later = ppu->oam_hold_count;

    /* `later` becomes the first M-cycle of the DMA after this dot. */
    while (later > 0 && ppu->oam_holds[later - 1].dot > dot) {
        later--;
    }

    if (later > 0) {
        const PpuOamHold *hold = &ppu->oam_holds[later - 1];
        unsigned length = speed_real_cycles(ppu->speed->doubled,
                                            CYCLES_PER_MCYCLE);

        if (dot < hold->dot + length) {
            index = (hold->index & ~1u) | (index & 1);
        }
    }

    /* The line is drawn later: undo what the DMA wrote there since. */
    for (unsigned i = later; i < ppu->oam_hold_count; i++) {
        if (ppu->oam_holds[i].index == index) {
            return ppu->oam_holds[i].before;
        }
    }

    return ppu_oam_byte(ppu, (uint8_t)index);
}

/* Whether the OBJ layer is on for a DMG's sprite fetch at `dot`. */
static bool obj_layer_on(const Ppu *ppu, unsigned dot)
{
    return (ppu_register_at(ppu, PPU_LOGGED_LCDC, dot + OBJ_ENABLE_DELAY) &
            PPU_LCDC_OBJ_ENABLE) != 0;
}

/* The pixels thrown away for SCX mod 8, at position 0. */
typedef struct Discard {
    unsigned count;
    bool over;
} Discard;

/*
 * A pixel goes out at `dot`, to the screen unless it is one of those before
 * column 0. The position stays at 0 until as many pixels have gone as SCX mod 8
 * says, which is read again for each of them, so a write in between counts if
 * the old number is not reached yet (gambatte's enable_display/ly0_late_scx7_*
 * and scx_during_m3/). Past 7 the count starts over.
 */
PER_CONSOLE static inline void shift_out(
    const Ppu *ppu,
    uint8_t pixel,
    unsigned dot,
    unsigned *position,
    Discard *discard,
    uint8_t pixels[PPU_SCREEN_WIDTH],
    unsigned dots[PPU_SCREEN_WIDTH]
)
{
    if (*position >= SPRITE_X_OFFSET) {
        dots[*position - SPRITE_X_OFFSET] = dot;
        pixels[*position - SPRITE_X_OFFSET] = pixel;
    }

    if (!discard->over) {
        unsigned scx = ppu_register_at(ppu, PPU_LOGGED_SCX, dot);

        if (scx % 8 != discard->count % 8) {
            discard->count++;
            return;
        }

        discard->over = true;
    }

    (*position)++;
}

/*
 * Runs the fetcher and the FIFO over the line. Fills `pixels` with the
 * background or window pixel in each column (see PIXEL_COLOR) and `dots` with
 * the dot each one comes out at, and for each sprite whether it was fetched
 * and the dot its fetch began. `unsigned_byte` goes from line to line (see
 * cgb_tile_byte()). `carried` becomes whether a DMG begins the next line with
 * the window. Returns how many times the window started.
 */
PER_CONSOLE static inline unsigned run_fifo(
    const Ppu *ppu,
    bool is_cgb,
    uint8_t lcdc,
    LineSprite sprites[SPRITES_PER_LINE],
    unsigned sprite_count,
    bool fetched[SPRITES_PER_LINE],
    unsigned fetch_dots[SPRITES_PER_LINE],
    uint8_t pixels[PPU_SCREEN_WIDTH],
    unsigned dots[PPU_SCREEN_WIDTH],
    uint8_t *unsigned_byte,
    bool *carried
)
{
    /* The 8 pixels shifted out before tile 0 are never shown. */
    uint8_t fifo[FIFO_PIXELS] = {0};
    unsigned size = FIFO_PIXELS;
    Fetcher fetcher = { .unsigned_byte = *unsigned_byte };
    Discard discard = {0};
    unsigned position = 0;
    bool at_head = false;       /* the next pixel has got to the FIFO's head */
    bool blank_pixel = false;   /* a blank pixel goes out before it */
    unsigned since_push = 0;
    bool sprite_waiting = false;
    unsigned next_sprite = 0;
    unsigned stall = 0;
    const RenderTiming *timing = &render_timing[is_cgb];
    bool window_deferred = false;
    unsigned window_starts = 0;

    /* While the window starts, how many pixels are left of those it took out
     * of the FIFO, which stay in `fifo` until the window's first are pushed. */
    unsigned covered = 0;
    bool uncovered = false;     /* all of them have gone out after all */

    *carried = false;

    /*
     * The window begins the line because of the line before. Its first tile is
     * then its second column's (gambatte, ppu.cpp; no ROM here shows it).
     */
    if (ppu->window_carried && window_enabled(ppu, WINDOW_CARRY_DOT)) {
        fetcher.window = true;
        fetcher.window_row = ppu->window_line;
        fetcher.tile = 1;
        window_starts = 1;
    }

    for (unsigned dot = SHIFT_START_DOT;
         position < SPRITE_X_OFFSET + PPU_SCREEN_WIDTH; dot++) {
        if (stall > 0) {
            if (timing->fetches_hidden_sprites || obj_layer_on(ppu, dot)) {
                stall--;
                continue;
            }

            stall = 0;
            fetched[next_sprite - 1] = false;
        }

        if (size == 0 && (fetcher.age >= FETCH_DOTS || uncovered)) {
            push_tile(&fetcher, fifo);
            size = FIFO_PIXELS;
            covered = 0;
            uncovered = false;
            fetcher.tile++;
            fetcher.age = 0;
            since_push = 0;
        }

        fetch_step(ppu, is_cgb, &fetcher, dot,
                   (int)(position + size) - SPRITE_X_OFFSET);
        since_push++;

        if (size == 0) {
            /* The next tile is not ready yet. */
            if (is_cgb && covered > 0 && !window_enabled(ppu, dot)) {
                shift_out(ppu, fifo[FIFO_PIXELS - covered], dot, &position,
                          &discard, pixels, dots);
                covered--;
                uncovered = covered == 0;
            }

            continue;
        }

        /*
         * WX is compared once for every pixel, the ones before pixel 0
         * included, at the dot it gets to the head of the FIFO, before a
         * sprite there is fetched.
         */
        if (!at_head) {
            at_head = true;

            WindowMatch match = window_deferred
                ? WINDOW_MATCH_START
                : window_match(ppu, position, dot);

            if (fetcher.window) {
                /* Already running: a match can only put a blank pixel in. */
                match = match == WINDOW_NO_MATCH ? WINDOW_NO_MATCH
                                                 : WINDOW_MATCH_DISABLED;
            }

            if (!is_cgb && position == LAST_POSITION &&
                match != WINDOW_NO_MATCH) {
                /* Too late for this line, but it counts as a start. */
                *carried = true;
                window_starts += match == WINDOW_MATCH_START ? 1 : 0;
                match = WINDOW_NO_MATCH;
            }

            window_deferred = match == WINDOW_MATCH_DEFERRED;

            /*
             * WX matching with the window off or already running, on the dot
             * a tile is pushed, puts a blank pixel in and pushes the rest 1
             * pixel right. A CGB has only the second kind: cgb-acid2 rules
             * out the first (SameBoy says so for compatibility mode too), and
             * mealybug's m3_wx_4_change_sprites_cgb_c.png shows the second,
             * in compatibility mode.
             */
            blank_pixel = match == WINDOW_MATCH_DISABLED &&
                          (fetcher.window || !is_cgb) &&
                          size == FIFO_PIXELS && position >= SPRITE_X_OFFSET;

            if (match == WINDOW_MATCH_START) {
                fetcher = (Fetcher){
                    .window = true,
                    .window_row = (uint8_t)(ppu->window_line + window_starts),
                    .unsigned_byte = fetcher.unsigned_byte
                };
                window_starts++;
                covered = size;
                size = 0;

                /* With WX 0, SCX mod 8 above 0 makes it start 1 dot later (the
                 * source of mealybug m3_window_timing_wx_0 says so). */
                if (position != 1 || discard.count == 0) {
                    fetch_step(ppu, is_cgb, &fetcher, dot,
                               (int)position - SPRITE_X_OFFSET);
                }

                continue;
            }
        }

        /*
         * When the position reaches a sprite, its fetch waits for the fetcher
         * to have the next tile, then takes this dot and 5 more with
         * everything frozen. On a DMG, if the OBJ layer is off at any dot
         * before the fetch begins, the sprite is dropped and the pixels go on
         * at once.
         */
        for (;;) {
            if (!sprite_waiting) {
                if (next_sprite == sprite_count ||
                    sprites[next_sprite].x + SPRITE_X_OFFSET > (int)position) {
                    break;
                }

                sprite_waiting = true;
            }

            if (timing->fetches_hidden_sprites || obj_layer_on(ppu, dot)) {
                break;
            }

            fetched[next_sprite++] = false;
            sprite_waiting = false;
        }

        if (sprite_waiting) {
            if (since_push >= FETCH_DOTS) {
                LineSprite *sprite = &sprites[next_sprite];
                unsigned entry = sprite->index * SPRITE_BYTES;
                unsigned oam_dot = dot + timing->sprite_oam_read_dot;

                sprite->tile = fetched_oam_byte(ppu, entry + 2, oam_dot);
                sprite->flags = fetched_oam_byte(ppu, entry + 3, oam_dot);

                if (is_cgb) {
                    fetcher.unsigned_byte = sprite_row_byte(
                        ppu, sprite,
                        dot + timing->sprite_high_read_dot, 1);
                }

                fetched[next_sprite] = true;
                fetch_dots[next_sprite++] = dot;
                sprite_waiting = false;
                stall = SPRITE_FETCH_DOTS - 1;
            }

            continue;
        }

        /* The pixel goes out. */
        uint8_t pixel = 0;

        if (!blank_pixel) {
            pixel = fifo[FIFO_PIXELS - size];
            size--;
        }

        at_head = false;
        shift_out(ppu, pixel, dot, &position, &discard, pixels, dots);
    }

    if ((lcdc & PPU_LCDC_BG_ENABLE) == 0 &&
        !hardware_in_cgb_mode(*ppu->hardware)) {
        /*
         * With the background off, it and the window are blank, though the
         * window still starts and takes its dots (AGE's stat-mode-window). In
         * CGB mode LCDC bit 0 does not switch them off (Pan Docs, "LCDC").
         */
        for (unsigned x = 0; x < PPU_SCREEN_WIDTH; x++) {
            pixels[x] = 0;
        }
    }

    *unsigned_byte = fetcher.unsigned_byte;

    return window_starts;
}

/* How long after the dot of the pixel in column `x` its BG and OBJ enable bits
 * are read. */
static unsigned enable_delay(const RenderTiming *timing, unsigned x)
{
    return x == 0 ? timing->first_pixel_delay : 0;
}

/*
 * The order in which sprites claim pixels, as places in the line's list. That
 * list goes by X, then OAM order, which is also the DMG's priority and that of
 * compatibility mode; in CGB mode only OAM order counts (Pan Docs, "OAM").
 */
static void rank_sprites(
    const Ppu *ppu,
    const LineSprite sprites[SPRITES_PER_LINE],
    unsigned count,
    uint8_t order[SPRITES_PER_LINE]
)
{
    bool by_index = hardware_in_cgb_mode(*ppu->hardware);

    for (unsigned i = 0; i < count; i++) {
        unsigned place = i;

        while (by_index && place > 0 &&
               sprites[order[place - 1]].index > sprites[i].index) {
            order[place] = order[place - 1];
            place--;
        }

        order[place] = (uint8_t)i;
    }
}

/*
 * Whether the background or window pixel hides an opaque sprite pixel, with
 * LCDC as it is at that pixel. Color 0 never does. In CGB mode LCDC bit 0
 * clear takes all priority from the background, and otherwise either the
 * tile or the sprite can give it (Pan Docs, "Tile Maps").
 */
static bool background_hides_sprite(
    const Ppu *ppu,
    uint8_t lcdc,
    uint8_t pixel,
    uint8_t sprite_flags
)
{
    if ((pixel & PIXEL_COLOR) == 0) {
        return false;
    }

    bool behind = (sprite_flags & SPRITE_BEHIND_BG) != 0;

    if (!hardware_in_cgb_mode(*ppu->hardware)) {
        return behind;
    }

    return (lcdc & PPU_LCDC_BG_ENABLE) != 0 &&
           (behind || (pixel & PIXEL_OVER_SPRITES) != 0);
}

/*
 * A palette register for the pixel in column `x`, which comes out at `dot`. In
 * the dot in which a DMG's palette is the old and the new value together (see
 * ppu_log_write()) the line's first pixel is the new one's already. AGE's
 * m3-bg-bgp shows it for BGP; for the sprites' palettes it is assumed.
 */
static uint8_t palette_at(
    const Ppu *ppu,
    PpuLoggedRegister reg,
    unsigned x,
    unsigned dot
)
{
    if (x == 0 && !hardware_is_cgb(*ppu->hardware)) {
        for (unsigned i = 0; i + 1 < ppu->write_count; i++) {
            const PpuRegisterWrite *mixed = &ppu->writes[i];

            /* The two entries of one write are next to each other. */
            if (mixed->reg == reg && mixed->dot == dot &&
                mixed[1].reg == reg && mixed[1].dot == dot + 1) {
                return mixed[1].value;
            }
        }
    }

    return ppu_register_at(ppu, reg, dot);
}

/* The framebuffer value of a sprite's opaque pixel in column `x`, which comes
 * out at `dot`. */
static uint16_t sprite_pixel(
    const Ppu *ppu,
    uint8_t flags,
    unsigned x,
    unsigned dot,
    uint8_t color
)
{
    if (hardware_in_cgb_mode(*ppu->hardware)) {
        return palette_memory_color(ppu->obj_palettes,
                                    flags & SPRITE_CGB_PALETTE, color);
    }

    bool second = (flags & SPRITE_PALETTE_1) != 0;
    uint8_t palette = palette_at(
        ppu, second ? PPU_LOGGED_OBP1 : PPU_LOGGED_OBP0, x, dot);

    return shade_pixel(*ppu->hardware, ppu->obj_palettes, second ? 1 : 0,
                       palette_shade(palette, color));
}

static void render_sprites(
    Ppu *ppu,
    const LineSprite sprites[SPRITES_PER_LINE],
    const bool fetched[SPRITES_PER_LINE],
    const unsigned fetch_dots[SPRITES_PER_LINE],
    unsigned count,
    const unsigned dots[PPU_SCREEN_WIDTH],
    const uint8_t background[PPU_SCREEN_WIDTH],
    uint16_t *line
)
{
    const RenderTiming *timing = ppu_render_timing(ppu);
    bool claimed[PPU_SCREEN_WIDTH] = {false};
    uint8_t order[SPRITES_PER_LINE] = {0};

    rank_sprites(ppu, sprites, count, order);

    for (unsigned rank = 0; rank < count; rank++) {
        unsigned i = order[rank];
        const LineSprite *sprite = &sprites[i];

        if (!fetched[i]) {
            continue;
        }

        uint8_t low = sprite_row_byte(
            ppu, sprite, fetch_dots[i] + timing->sprite_low_read_dot, 0);
        uint8_t high = sprite_row_byte(
            ppu, sprite, fetch_dots[i] + timing->sprite_high_read_dot, 1);

        for (unsigned column = 0; column < 8; column++) {
            int x = sprite->x + (int)column;

            if (x < 0 || x >= PPU_SCREEN_WIDTH || claimed[x]) {
                continue;
            }

            /* The OBJ layer and the palette are those at the pixel's dot. */
            unsigned dot = dots[x];
            uint8_t lcdc = ppu_register_at(
                ppu, PPU_LOGGED_LCDC,
                dot + enable_delay(timing, (unsigned)x));

            if ((lcdc & PPU_LCDC_OBJ_ENABLE) == 0) {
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

            if (background_hides_sprite(ppu, lcdc, background[x],
                                        sprite->flags)) {
                continue;
            }

            line[x] = sprite_pixel(ppu, sprite->flags, (unsigned)x, dot, color);
        }
    }
}

/* One line run through the fetcher, the FIFO and the sprite fetches. */
typedef struct LineRun {
    LineSprite sprites[SPRITES_PER_LINE];
    unsigned sprite_count;
    bool fetched[SPRITES_PER_LINE];
    unsigned fetch_dots[SPRITES_PER_LINE];
    uint8_t pixels[PPU_SCREEN_WIDTH];
    unsigned dots[PPU_SCREEN_WIDTH];
    unsigned window_starts;
    uint8_t unsigned_byte;
    bool window_carried;
} LineRun;

/*
 * The line's sprites are those the OAM scan has picked; the background and
 * window tiles are read as the fetcher gets to them, and on a DMG each sprite
 * is fetched, and stops the pixels, only if the OBJ layer is on when its turn
 * comes.
 */
static void run_line(const Ppu *ppu, LineRun *run)
{
    bool is_cgb = hardware_is_cgb(*ppu->hardware);
    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC, DRAW_START_DOT);

    *run = (LineRun){ .unsigned_byte = ppu->unsigned_tile_byte };
    run->sprite_count = select_sprites(ppu, run->sprites);
    run->window_starts = is_cgb
        ? run_fifo(ppu, true, lcdc, run->sprites, run->sprite_count,
                   run->fetched, run->fetch_dots, run->pixels, run->dots,
                   &run->unsigned_byte, &run->window_carried)
        : run_fifo(ppu, false, lcdc, run->sprites, run->sprite_count,
                   run->fetched, run->fetch_dots, run->pixels, run->dots,
                   &run->unsigned_byte, &run->window_carried);
}

/*
 * The framebuffer value of the background or window pixel in column `x`, which
 * comes out at `dot`. With the background off it is shade 0; that this goes
 * through background palette 0 in compatibility mode is assumed, since the
 * boot ROM only leaves palettes there whose first colour is white.
 */
static uint16_t background_pixel(
    const Ppu *ppu,
    HardwareMode mode,
    unsigned x,
    unsigned dot,
    uint8_t pixel
)
{
    if (hardware_in_cgb_mode(mode)) {
        return palette_memory_color(
            ppu->bg_palettes,
            (pixel >> PIXEL_PALETTE_SHIFT) & TILE_PALETTE,
            pixel & PIXEL_COLOR
        );
    }

    uint8_t lcdc = ppu_register_at(ppu, PPU_LOGGED_LCDC,
                                   dot + enable_delay(ppu_render_timing(ppu),
                                                      x));
    uint8_t shade = (lcdc & PPU_LCDC_BG_ENABLE) != 0
        ? palette_shade(palette_at(ppu, PPU_LOGGED_BGP, x, dot), pixel)
        : 0;

    return shade_pixel(mode, ppu->bg_palettes, 0, shade);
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
    ppu->unsigned_tile_byte = run.unsigned_byte;
    ppu->window_carried = run.window_carried;

    /* The PPU has one place for a sprite's Y and its tile number (SameBoy). */
    for (unsigned i = 0; i < run.sprite_count; i++) {
        if (run.fetched[i]) {
            ppu->last_position[0] = run.sprites[i].tile;
        }
    }

    const HardwareMode mode = *ppu->hardware;

    for (unsigned x = 0; x < PPU_SCREEN_WIDTH; x++) {
        line[x] = background_pixel(ppu, mode, x, run.dots[x], run.pixels[x]);
    }

    render_sprites(ppu, run.sprites, run.fetched, run.fetch_dots,
                   run.sprite_count, run.dots, run.pixels, line);

    if (run.window_starts > 0) {
        ppu->window_line = (uint8_t)(ppu->window_line + run.window_starts);
    }
}

unsigned ppu_drawing_dots(const Ppu *ppu, unsigned *interrupt)
{
    LineRun run;

    run_line(ppu, &run);

    /* Drawing ends in the dot after the last pixel comes out. That pixel can
     * come out in the dot after the one before it. */
    *interrupt = run.dots[PPU_SCREEN_WIDTH - 2] + 2 - DRAW_START_DOT;

    return run.dots[PPU_SCREEN_WIDTH - 1] + 1 - DRAW_START_DOT;
}
