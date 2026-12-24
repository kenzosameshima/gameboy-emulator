/*
 * Scanline rendering through the ppu.h interface: background, scrolling,
 * tile data and map selection, window, palettes and sprites.
 *
 * Expected pixels are worked out by hand from the tile bytes below, not
 * computed with the renderer's own steps.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <interrupts.h>
#include <ppu.h>

enum {
    FRAME_DOTS = 456 * 154,

    /* VRAM offsets (address - 0x8000). */
    MAP_LOW = 0x1800,   /* 9800 */
    MAP_HIGH = 0x1C00,  /* 9C00 */

    /* LCDC building blocks. */
    LCD_ON = PPU_LCDC_LCD_ENABLE,
    BG_ON = PPU_LCDC_BG_ENABLE,
    OBJ_ON = PPU_LCDC_OBJ_ENABLE,
    OBJ_TALL = PPU_LCDC_OBJ_TALL,
    BG_MAP_HIGH = PPU_LCDC_BG_MAP_HIGH,
    TILES_UNSIGNED = PPU_LCDC_TILE_DATA_UNSIGNED,
    WINDOW_ON = PPU_LCDC_WINDOW_ENABLE,
    WINDOW_MAP_HIGH = PPU_LCDC_WINDOW_MAP_HIGH,

    IDENTITY = 0xE4
};

/*
 * Tile A, one row per two bytes (low plane, high plane). Colors per row:
 *   0: 0 2 3 3 3 3 2 0     4: 1 0 1 0 1 0 1 0
 *   1: 1 1 1 1 1 1 1 1     5: 2 0 2 0 2 0 2 0
 *   2: 2 2 2 2 2 2 2 2     6: 1 0 0 0 0 0 0 2
 *   3: 3 3 3 3 3 3 3 3     7: 0 0 0 0 0 0 0 0
 */
static const uint8_t TILE_A[16] = {
    0x3C, 0x7E, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF,
    0xAA, 0x00, 0x00, 0xAA, 0x80, 0x01, 0x00, 0x00
};

static const uint8_t TILE_A_COLORS[8][8] = {
    { 0, 2, 3, 3, 3, 3, 2, 0 },
    { 1, 1, 1, 1, 1, 1, 1, 1 },
    { 2, 2, 2, 2, 2, 2, 2, 2 },
    { 3, 3, 3, 3, 3, 3, 3, 3 },
    { 1, 0, 1, 0, 1, 0, 1, 0 },
    { 2, 0, 2, 0, 2, 0, 2, 0 },
    { 1, 0, 0, 0, 0, 0, 0, 2 },
    { 0, 0, 0, 0, 0, 0, 0, 0 }
};

static uint8_t solid_tile(uint8_t color, uint8_t out[16])
{
    for (unsigned row = 0; row < 8; row++) {
        out[row * 2] = (color & 1) != 0 ? 0xFF : 0x00;
        out[row * 2 + 1] = (color & 2) != 0 ? 0xFF : 0x00;
    }

    return color;
}

static Ppu ppu;
static InterruptRegisters interrupts;
static HardwareMode hardware = HARDWARE_DMG;
static const SpeedSwitch speed = { .hardware = &hardware };

/* A blank machine with the LCD off, so VRAM and OAM can be filled freely. */
static void begin(void)
{
    interrupts_init(&interrupts);
    ppu_init(&ppu, &interrupts, &hardware, &speed);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_write(&ppu, PPU_BGP_ADDRESS, IDENTITY);
    ppu_write(&ppu, PPU_OBP0_ADDRESS, IDENTITY);
    ppu_write(&ppu, PPU_OBP1_ADDRESS, IDENTITY);
}

static void put_tile(unsigned number, const uint8_t bytes[16])
{
    memcpy(&ppu.vram[number * 16], bytes, 16);
}

static void put_tile_at(size_t vram_offset, const uint8_t bytes[16])
{
    memcpy(&ppu.vram[vram_offset], bytes, 16);
}

static void put_solid_tile(unsigned number, uint8_t color)
{
    uint8_t bytes[16];

    solid_tile(color, bytes);
    put_tile(number, bytes);
}

static void put_sprite(
    unsigned index,
    uint8_t y,
    uint8_t x,
    uint8_t tile,
    uint8_t flags
)
{
    uint8_t entry[4] = { y, x, tile, flags };

    for (unsigned i = 0; i < 4; i++) {
        ppu_write(&ppu, (uint16_t)(PPU_OAM_START + index * 4 + i), entry[i]);
    }
}

/*
 * Turns the LCD on with `lcdc` and runs two whole frames: line 0 of the first
 * has no sprites.
 */
static void draw(uint8_t lcdc)
{
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(lcdc | LCD_ON));

    for (unsigned dots = 0; dots < 2 * FRAME_DOTS; dots += 4) {
        ppu_step(&ppu, 4);
    }
}

static uint16_t pixel(unsigned x, unsigned y)
{
    return ppu.framebuffer[y * PPU_SCREEN_WIDTH + x];
}

/* Asserts that the 8 pixels from (x, y) are the given colors under the
 * identity palette. */
static void expect_row(unsigned x, unsigned y, const uint8_t colors[8])
{
    for (unsigned i = 0; i < 8; i++) {
        if (pixel(x + i, y) != colors[i]) {
            fprintf(stderr, "pixel (%u,%u): got %u, want %u\n", x + i, y,
                    pixel(x + i, y), colors[i]);
        }

        assert(pixel(x + i, y) == colors[i]);
    }
}

static void expect_tile(unsigned x, unsigned y)
{
    for (unsigned row = 0; row < 8; row++) {
        expect_row(x, y + row, TILE_A_COLORS[row]);
    }
}

static void expect_blank(unsigned x, unsigned y, unsigned width,
                         unsigned height, uint16_t shade)
{
    for (unsigned dy = 0; dy < height; dy++) {
        for (unsigned dx = 0; dx < width; dx++) {
            assert(pixel(x + dx, y + dy) == shade);
        }
    }
}

static void test_background_tile(void)
{
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW + 0] = 1;
    ppu.vram[MAP_LOW + 1] = 1;
    ppu.vram[MAP_LOW + 32] = 1;   /* the tile below the first one */

    draw(BG_ON | TILES_UNSIGNED);

    expect_tile(0, 0);
    expect_tile(8, 0);
    expect_tile(0, 8);

    /* Everything else is tile 0, which is all color 0. */
    expect_blank(16, 0, 144, 8, 0);
    expect_blank(8, 8, 152, 8, 0);
    expect_blank(0, 16, 160, 128, 0);
    assert(ppu.frames == 2);
}

/* The first line after the LCD is switched on has no scan and so no sprites. */
static void test_first_line_has_no_sprites(void)
{
    begin();
    put_solid_tile(1, 3);
    put_sprite(0, 16, 8, 1, 0);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | OBJ_ON | TILES_UNSIGNED));

    for (unsigned frame = 0; frame < 2; frame++) {
        while (ppu.frames == frame) {
            ppu_step(&ppu, 4);
        }

        for (unsigned y = 0; y < 8; y++) {
            assert(pixel(0, y) == (frame == 0 && y == 0 ? 0 : 3));
        }
    }
}

static void test_background_palette(void)
{
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;

    /* 0x1B maps colors 0 1 2 3 to shades 3 2 1 0. */
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0x1B);
    draw(BG_ON | TILES_UNSIGNED);

    static const uint8_t row0[8] = { 3, 1, 0, 0, 0, 0, 1, 3 };

    expect_row(0, 0, row0);
    /* The empty tiles around it are color 0, which is now shade 3. */
    assert(pixel(8, 0) == 3);
    assert(pixel(0, 100) == 3);

    /* A palette that sends every color to shade 2. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0xAA);
    draw(BG_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 8, 8, 2);
}

static void test_scrolling(void)
{
    /* SCX moves the picture left; tile at map column 1 slides to x = 0. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW + 1] = 1;
    ppu_write(&ppu, PPU_SCX_ADDRESS, 8);
    draw(BG_ON | TILES_UNSIGNED);
    expect_tile(0, 0);
    expect_blank(8, 0, 152, 8, 0);

    /* A scroll that is not a multiple of 8 shifts it by that many pixels. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW + 1] = 1;
    ppu_write(&ppu, PPU_SCX_ADDRESS, 3);
    draw(BG_ON | TILES_UNSIGNED);
    expect_tile(5, 0);
    expect_blank(0, 0, 5, 8, 0);

    /* SCY moves it up: screen line 0 shows tile row 2. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    ppu_write(&ppu, PPU_SCY_ADDRESS, 2);
    draw(BG_ON | TILES_UNSIGNED);
    expect_row(0, 0, TILE_A_COLORS[2]);
    expect_row(0, 1, TILE_A_COLORS[3]);
    expect_row(0, 5, TILE_A_COLORS[7]);

    /* The 256x256 map wraps: with SCX = 252 the tile at column 0 sits 4
     * pixels in, and the last four columns of the map fill the left. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    put_solid_tile(2, 3);
    ppu.vram[MAP_LOW + 31] = 2;
    ppu_write(&ppu, PPU_SCX_ADDRESS, 252);
    draw(BG_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 4, 8, 3);
    expect_row(4, 0, TILE_A_COLORS[0]);

    /* And vertically: SCY = 252 shows the last map row first. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    put_solid_tile(2, 2);
    ppu.vram[MAP_LOW + 31 * 32] = 2;
    ppu_write(&ppu, PPU_SCY_ADDRESS, 252);
    draw(BG_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 4, 4, 0 + 2);
    expect_row(0, 4, TILE_A_COLORS[0]);
}

static void test_tile_data_addressing(void)
{
    /* Bit 4 clear: signed numbers around 9000, so 0x00 is at 9000. */
    begin();
    put_tile_at(0x1000, TILE_A);
    uint8_t solid3[16];
    uint8_t solid1[16];

    solid_tile(3, solid3);
    solid_tile(1, solid1);

    put_tile_at(0x0800, solid3);        /* number 0x80 = -128 -> 8800 */
    put_tile_at(0x0FF0, solid1);        /* number 0xFF = -1   -> 8FF0 */
    ppu.vram[MAP_LOW + 0] = 0x00;
    ppu.vram[MAP_LOW + 1] = 0x80;
    ppu.vram[MAP_LOW + 2] = 0xFF;

    draw(BG_ON);

    expect_tile(0, 0);
    expect_blank(8, 0, 8, 8, 3);
    expect_blank(16, 0, 8, 8, 1);

    /* Bit 4 set: unsigned numbers from 8000, so 0x80 is at 8800 too but
     * 0x00 is at 8000 and no longer at 9000. */
    begin();
    put_tile_at(0x1000, TILE_A);
    put_tile_at(0x0800, solid3);
    ppu.vram[MAP_LOW + 0] = 0x00;
    ppu.vram[MAP_LOW + 1] = 0x80;
    draw(BG_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 8, 8, 0);
    expect_blank(8, 0, 8, 8, 3);
}

static void test_background_map_select(void)
{
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    ppu.vram[MAP_HIGH] = 0;

    draw(BG_ON | TILES_UNSIGNED);
    expect_tile(0, 0);

    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    ppu.vram[MAP_HIGH] = 0;
    draw(BG_ON | TILES_UNSIGNED | BG_MAP_HIGH);
    expect_blank(0, 0, 8, 8, 0);

    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_HIGH] = 1;
    draw(BG_ON | TILES_UNSIGNED | BG_MAP_HIGH);
    expect_tile(0, 0);
}

static void test_background_disabled(void)
{
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0xFF);

    /* With bit 0 clear the background is blank, whatever the palette. */
    draw(TILES_UNSIGNED);
    expect_blank(0, 0, 160, 144, 0);

    /* Color numbers under a disabled background count as 0, so a sprite that
     * asks to be behind BG colors 1-3 still shows. */
    begin();
    put_tile(1, TILE_A);
    put_solid_tile(2, 3);
    ppu.vram[MAP_LOW] = 2;
    put_sprite(0, 16, 8, 1, 0x80);
    draw(OBJ_ON | TILES_UNSIGNED);
    expect_tile(0, 0);
}

static void test_window(void)
{
    /* Window at x = 80 (WX = 87) from line 8, with its own map at 9C00. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_HIGH] = 1;
    ppu.vram[MAP_HIGH + 32] = 1;   /* second window row */
    ppu_write(&ppu, PPU_WX_ADDRESS, 87);
    ppu_write(&ppu, PPU_WY_ADDRESS, 8);

    draw(BG_ON | TILES_UNSIGNED | WINDOW_ON | WINDOW_MAP_HIGH);

    expect_tile(80, 8);
    expect_tile(80, 16);   /* continues from the window's own line counter */
    expect_blank(0, 0, 160, 8, 0);
    expect_blank(0, 8, 80, 136, 0);
    expect_blank(88, 8, 72, 136, 0);

    /* Window disabled: nothing is drawn. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_HIGH] = 1;
    ppu_write(&ppu, PPU_WX_ADDRESS, 87);
    ppu_write(&ppu, PPU_WY_ADDRESS, 8);
    draw(BG_ON | TILES_UNSIGNED | WINDOW_MAP_HIGH);
    expect_blank(0, 0, 160, 144, 0);

    /* WX below 7 pushes the window's left edge off screen: with WX = 3 the
     * first visible column is column 4 of the window's first tile. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_HIGH] = 1;
    ppu_write(&ppu, PPU_WX_ADDRESS, 3);
    draw(BG_ON | TILES_UNSIGNED | WINDOW_ON | WINDOW_MAP_HIGH);
    static const uint8_t cut[4] = { 3, 3, 2, 0 };

    for (unsigned i = 0; i < 4; i++) {
        assert(pixel(i, 0) == cut[i]);
    }

    /* The window needs the background enabled too. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_HIGH] = 1;
    ppu_write(&ppu, PPU_WX_ADDRESS, 7);
    draw(TILES_UNSIGNED | WINDOW_ON | WINDOW_MAP_HIGH);
    expect_blank(0, 0, 160, 144, 0);

    /* WX above 166 hides it. */
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_HIGH] = 1;
    ppu_write(&ppu, PPU_WX_ADDRESS, 167);
    draw(BG_ON | TILES_UNSIGNED | WINDOW_ON | WINDOW_MAP_HIGH);
    expect_blank(0, 0, 160, 144, 0);
}

static void test_sprite_basics(void)
{
    begin();
    put_tile(1, TILE_A);
    put_sprite(0, 16, 8, 1, 0);   /* top-left corner of the screen */

    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    expect_tile(0, 0);

    /* Color 0 is transparent: the background shows through. */
    begin();
    put_tile(1, TILE_A);
    put_solid_tile(2, 2);
    ppu.vram[MAP_LOW] = 2;
    put_sprite(0, 16, 8, 1, 0);
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    assert(pixel(0, 0) == 2);   /* sprite color 0 over BG shade 2 */
    assert(pixel(1, 0) == 2);   /* sprite color 2 */
    assert(pixel(2, 0) == 3);   /* sprite color 3 */

    /* Disabled sprites are not drawn. */
    begin();
    put_tile(1, TILE_A);
    put_sprite(0, 16, 8, 1, 0);
    draw(BG_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 8, 8, 0);

    /* They show with the background off. */
    begin();
    put_tile(1, TILE_A);
    put_sprite(0, 16, 8, 1, 0);
    draw(OBJ_ON | TILES_UNSIGNED);
    expect_tile(0, 0);

    /* A sprite partly off the left edge shows its right columns. */
    begin();
    put_tile(1, TILE_A);
    put_sprite(0, 16, 4, 1, 0);   /* screen x = -4 */
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    assert(pixel(0, 0) == 3);     /* tile column 4 of row 0 */
    assert(pixel(2, 0) == 2);     /* column 6 */
    assert(pixel(3, 0) == 0);     /* column 7 */
    assert(pixel(4, 0) == 0);
}

static void test_sprite_flips_and_palettes(void)
{
    /* X flip mirrors a row: tile row 6 is 1 0 0 0 0 0 0 2. */
    begin();
    put_tile(1, TILE_A);
    put_sprite(0, 16, 8, 1, 0x20);
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    static const uint8_t flipped[8] = { 2, 0, 0, 0, 0, 0, 0, 1 };

    expect_row(0, 6, flipped);

    /* Y flip: screen line 0 shows tile row 7 and line 7 shows row 0. */
    begin();
    put_tile(1, TILE_A);
    put_sprite(0, 16, 8, 1, 0x40);
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    expect_row(0, 0, TILE_A_COLORS[7]);
    expect_row(0, 1, TILE_A_COLORS[6]);
    expect_row(0, 7, TILE_A_COLORS[0]);

    /* Bit 4 picks OBP1. Here OBP1 inverts the colors and OBP0 does not. */
    begin();
    put_tile(1, TILE_A);
    ppu_write(&ppu, PPU_OBP1_ADDRESS, 0x1B);
    put_sprite(0, 16, 8, 1, 0x00);
    put_sprite(1, 16, 24, 1, 0x10);
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    expect_row(0, 1, TILE_A_COLORS[1]);
    for (unsigned i = 0; i < 8; i++) {
        /* Color 1 under OBP1 = 0x1B is shade 2. */
        assert(pixel(16 + i, 1) == 2);
    }
    /* Transparent color 0 stays transparent even though OBP1 maps it. */
    assert(pixel(16, 0) == 0);
}

static void test_sprite_priority_flag(void)
{
    /* BG color 2 under the sprite, and BG color 0 further right. */
    begin();
    put_tile(1, TILE_A);
    put_solid_tile(2, 2);
    ppu.vram[MAP_LOW] = 2;
    put_sprite(0, 16, 8, 1, 0x80);    /* behind BG colors 1-3 */
    put_sprite(1, 16, 24, 1, 0x80);   /* over BG color 0 */
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);

    expect_blank(0, 0, 8, 8, 2);      /* hidden by the BG */
    expect_tile(16, 0);               /* nothing to hide behind */
}

static void test_sprite_priority_between_sprites(void)
{
    uint8_t solid3[16];
    uint8_t solid1[16];

    solid_tile(3, solid3);
    solid_tile(1, solid1);

    /* Lower X wins: sprite 0 (x = 8..15) sits under sprite 1 (x = 4..11)
     * where they overlap. */
    begin();
    put_tile(2, solid3);
    put_tile(3, solid1);
    put_sprite(0, 16, 16, 2, 0);
    put_sprite(1, 16, 12, 3, 0);
    draw(OBJ_ON | TILES_UNSIGNED);
    expect_blank(4, 0, 8, 8, 1);      /* sprite 1: x = 4..11 */
    expect_blank(12, 0, 4, 8, 3);     /* sprite 0 where sprite 1 ends */

    /* The same X: the lower OAM index wins. */
    begin();
    put_tile(2, solid3);
    put_tile(3, solid1);
    put_sprite(0, 16, 8, 2, 0);
    put_sprite(1, 16, 8, 3, 0);
    draw(OBJ_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 8, 8, 3);

    /* An opaque sprite hidden behind the background still blocks a lower
     * priority sprite below it. */
    begin();
    put_solid_tile(4, 2);
    ppu.vram[MAP_LOW] = 4;
    put_tile(2, solid3);
    put_tile(3, solid1);
    put_sprite(0, 16, 8, 2, 0x80);    /* wins, but is behind BG color 2 */
    put_sprite(1, 16, 8, 3, 0);       /* would show, but loses priority */
    draw(BG_ON | OBJ_ON | TILES_UNSIGNED);
    expect_blank(0, 0, 8, 8, 2);
}

static void test_sprite_8x16(void)
{
    uint8_t solid1[16];

    solid_tile(1, solid1);

    /* Tile number 3 in 8x16 mode means tiles 2 (top) and 3 (bottom). */
    begin();
    put_tile(2, solid1);
    put_tile(3, TILE_A);
    put_sprite(0, 16, 8, 3, 0);
    draw(OBJ_ON | OBJ_TALL | TILES_UNSIGNED);
    expect_blank(0, 0, 8, 8, 1);
    expect_tile(0, 8);
    expect_blank(0, 16, 8, 8, 0);

    /* Y flip swaps the halves and flips each. */
    begin();
    put_tile(2, solid1);
    put_tile(3, TILE_A);
    put_sprite(0, 16, 8, 2, 0x40);
    draw(OBJ_ON | OBJ_TALL | TILES_UNSIGNED);
    expect_row(0, 0, TILE_A_COLORS[7]);
    expect_row(0, 7, TILE_A_COLORS[0]);
    expect_blank(0, 8, 8, 8, 1);
}

static void test_sprites_per_line_limit(void)
{
    /* Eleven sprites on one line: only the first ten in OAM order show. */
    begin();
    put_solid_tile(1, 3);

    for (unsigned i = 0; i < 11; i++) {
        put_sprite(i, 16, (uint8_t)(8 + i * 8), 1, 0);
    }

    draw(OBJ_ON | TILES_UNSIGNED);

    for (unsigned i = 0; i < 10; i++) {
        assert(pixel(i * 8, 0) == 3);
    }

    assert(pixel(80, 0) == 0);

    /* The limit is per line: the next line has room again. */
    begin();
    put_solid_tile(1, 3);

    for (unsigned i = 0; i < 11; i++) {
        put_sprite(i, (uint8_t)(16 + (i == 10 ? 8 : 0)), (uint8_t)(8 + i * 8),
                   1, 0);
    }

    draw(OBJ_ON | TILES_UNSIGNED);
    assert(pixel(80, 0) == 0);
    assert(pixel(80, 8) == 3);
}

static void test_lcd_off_blanks_the_screen(void)
{
    begin();
    put_tile(1, TILE_A);
    ppu.vram[MAP_LOW] = 1;
    draw(BG_ON | TILES_UNSIGNED);
    assert(pixel(2, 0) == 3);

    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    expect_blank(0, 0, 160, 144, 0);
}

/*
 * Steps to dot `dot` of line `ly`, in M-cycles of 4 dots. The first line after
 * the LCD is switched on is 2 dots short, so on every line after it the
 * M-cycles start at dots 2, 6, 10 and so on.
 */
static void run_to(unsigned ly, unsigned dot)
{
    while (ppu.ly != ly || ppu.line_dot != dot) {
        ppu_step(&ppu, 4);
    }
}

static void finish_frame(void)
{
    while (ppu.ly != 0 || ppu.line_dot >= 4) {
        ppu_step(&ppu, 4);
    }
}

/* Every pixel of the picture is `value`. */
static void expect_screen(uint16_t value)
{
    expect_blank(0, 0, PPU_SCREEN_WIDTH, PPU_SCREEN_HEIGHT, value);
}

/* Four background tiles, one of each color, and two sprites, side by side. */
static void draw_every_shade(void)
{
    begin();

    /* What a CGB shows: a colour that names its palette and its number. */
    for (uint8_t i = 0; i < PPU_PALETTE_MEMORY_SIZE; i += 2) {
        ppu.bg_palettes[i] = (uint8_t)(0x10 + i / 2);
        ppu.obj_palettes[i] = (uint8_t)(0x40 + i / 2);
    }

    for (uint8_t color = 0; color < 4; color++) {
        put_solid_tile(color + 1u, color);
        ppu.vram[MAP_LOW + color] = (uint8_t)(color + 1);
    }

    /* Color 0 of a sprite is clear: a palette that maps color 3 to each. */
    ppu_write(&ppu, PPU_OBP0_ADDRESS, 0x40);    /* color 3 is shade 1 */
    ppu_write(&ppu, PPU_OBP1_ADDRESS, 0x80);    /* color 3 is shade 2 */
    put_sprite(0, 16 + 16, 8, 4, 0);
    put_sprite(1, 16 + 16, 16, 4, 0x10);

    draw(BG_ON | TILES_UNSIGNED | OBJ_ON);
}

static void expect_every_shade(const uint16_t values[4],
                               const uint16_t sprites[2])
{
    for (unsigned color = 0; color < 4; color++) {
        expect_blank(color * 8, 0, 8, 8, values[color]);
    }

    expect_blank(0, 16, 8, 8, sprites[0]);
    expect_blank(8, 16, 8, 8, sprites[1]);
    expect_blank(16, 16, 8, 8, values[0]);      /* the background */
}

static void test_pixels_on_each_console(void)
{
    static const uint16_t shades[4] = { 0, 1, 2, 3 };
    static const uint16_t shades_of_sprites[2] = { 1, 2 };

    /* Background palette 0. */
    static const uint16_t colors[4] = { 0x10, 0x11, 0x12, 0x13 };

    /* Color 1 of palette 0 and color 2 of palette 1, which OBP0 and OBP1 give
     * for color 3; in CGB mode color 3 itself, of palette 0 for both. */
    static const uint16_t compatibility_sprites[2] = { 0x41, 0x46 };
    static const uint16_t cgb_sprites[2] = { 0x43, 0x43 };

    draw_every_shade();
    expect_every_shade(shades, shades_of_sprites);

    hardware = HARDWARE_CGB;
    draw_every_shade();
    expect_every_shade(colors, cgb_sprites);

    hardware = HARDWARE_CGB_COMPATIBILITY;
    draw_every_shade();
    expect_every_shade(colors, compatibility_sprites);

    hardware = HARDWARE_DMG;
}

/* White is shade 0 on a DMG, but 0 is black to a CGB. */
static void test_cleared_screen_is_white(void)
{
    static const struct {
        HardwareMode hardware;
        uint16_t white;
    } consoles[] = {
        { HARDWARE_DMG, 0 },
        { HARDWARE_CGB_COMPATIBILITY, 0x7FFF },
        { HARDWARE_CGB, 0x7FFF }
    };

    for (size_t i = 0; i < sizeof(consoles) / sizeof(consoles[0]); i++) {
        hardware = consoles[i].hardware;

        ppu_init(&ppu, &interrupts, &hardware, &speed);
        expect_screen(consoles[i].white);

        /* A black picture, then the LCD off. */
        begin();
        ppu_write(&ppu, PPU_BGP_ADDRESS, 0xFF);
        draw(BG_ON);
        assert(pixel(0, 0) != consoles[i].white);
        ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
        expect_screen(consoles[i].white);

        draw(BG_ON);
        ppu_reset(&ppu);
        expect_screen(consoles[i].white);
    }

    hardware = HARDWARE_DMG;
}

/*
 * Registers written while a line is drawn change the pixels still to come.
 * Pixel x comes out at dot 92 + x, and a palette write made in the M-cycle
 * that starts at dot D takes hold at D - 1; for that one dot it reads as the
 * old and the new value ORed, so setting a palette starts one pixel earlier
 * than undoing it would.
 */
static void test_palette_written_during_a_line(void)
{
    begin();
    put_solid_tile(0, 1);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0x04);     /* color 1 is shade 1 */
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 102);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0x08);     /* shade 2; glitch is 0x0C */
    run_to(1, 114);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0x04);
    finish_frame();

    /* Dot 101 is pixel 9: the ORed value, shade 3. */
    assert(pixel(8, 1) == 1);
    assert(pixel(9, 1) == 3);
    assert(pixel(10, 1) == 2);

    /* The undoing glitches at dot 113, pixel 21, then restores shade 1. */
    assert(pixel(20, 1) == 2);
    assert(pixel(21, 1) == 3);
    assert(pixel(22, 1) == 1);

    /* The lines around it are untouched. */
    assert(pixel(10, 0) == 1);
    assert(pixel(10, 2) == 1);
}

/*
 * With SCX 2 the last pixel comes out at dot 92 + 2 + 159 = 253 and drawing
 * ends at 254, where an M-cycle starts. A palette write in that M-cycle glitches
 * at 253, so it still reaches the last pixel; one in the next does not.
 */
static void test_palette_write_reaches_the_last_pixel(void)
{
    for (unsigned late = 0; late < 2; late++) {
        begin();
        put_solid_tile(0, 1);
        ppu_write(&ppu, PPU_BGP_ADDRESS, 0x04);     /* color 1 is shade 1 */
        ppu_write(&ppu, PPU_SCX_ADDRESS, 2);
        ppu_write(&ppu, PPU_LCDC_ADDRESS,
                  (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

        run_to(1, 254 + 4 * late);
        ppu_write(&ppu, PPU_BGP_ADDRESS, 0x08);     /* the glitch is 0x0C */
        finish_frame();

        assert(pixel(158, 1) == 1);
        assert(pixel(159, 1) == (late == 0 ? 3 : 1));
        assert(pixel(0, 2) == 2);
    }
}

/* A sprite fetch stalls the pixels from its position on, so they come out
 * later and see palette writes that the unstalled ones would not. */
static void test_sprite_stall_delays_its_pixels(void)
{
    begin();
    put_solid_tile(1, 1);
    put_sprite(0, 17, 8, 1, 0);                 /* x = 0, row 1 is line 1 */
    ppu_write(&ppu, PPU_OBP0_ADDRESS, 0x04);    /* color 1 is shade 1 */
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | OBJ_ON));

    run_to(1, 102);
    ppu_write(&ppu, PPU_OBP0_ADDRESS, 0x08);    /* shade 2 from dot 102 */
    finish_frame();

    /*
     * A sprite at OAM X = 8 costs 6 + 5 = 11 dots, so its pixels come out at
     * dots 103 to 110, all after the write. Without the stall, pixel 0 would
     * have come out at dot 92 and still been shade 1.
     */
    for (unsigned x = 0; x < 8; x++) {
        assert(pixel(x, 1) == 2);
    }
}

/* LCDC takes hold on the dot its M-cycle starts, 1 later than a palette. */
static void test_lcdc_written_during_a_line(void)
{
    begin();
    put_solid_tile(0, 3);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 102);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | TILES_UNSIGNED));
    finish_frame();

    /* Dot 102 is pixel 10: from there the background is off. */
    assert(pixel(9, 1) == 3);
    assert(pixel(10, 1) == 0);
}

/*
 * The background fetcher reads each tile with the registers as they are then.
 * Tile k's fetch begins at dot 84 + 8k; its number is read at the step's
 * second dot, its low byte 2 dots after that and its high byte 2 after that.
 * A register write takes hold 2 dots into its M-cycle. The tests write in the
 * M-cycle starting at dot 96, taking hold at 98: after tile 1's number is read
 * (dot 93) and before tile 2's (dot 101), so tile 1 must still look the old
 * way and tile 2 the new one.
 */
static void fill_row(size_t map, unsigned row, uint8_t tile_of_column(unsigned))
{
    for (unsigned column = 0; column < 32; column++) {
        ppu.vram[map + row * 32 + column] = tile_of_column(column);
    }
}

static uint8_t cycling_tile(unsigned column)
{
    return (uint8_t)(column % 3 + 1);   /* tiles 1, 2, 3, 1, 2, 3 ... */
}

static uint8_t tile_one(unsigned column)
{
    (void)column;

    return 1;
}

static uint8_t tile_two(unsigned column)
{
    (void)column;

    return 2;
}

static void test_scx_written_during_a_line(void)
{
    begin();
    put_solid_tile(1, 1);
    put_solid_tile(2, 2);
    put_solid_tile(3, 3);
    fill_row(MAP_LOW, 0, cycling_tile);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 98);
    ppu_write(&ppu, PPU_SCX_ADDRESS, 8);        /* one tile column to the right */
    finish_frame();

    assert(pixel(0, 1) == 1);                   /* column 0 */
    assert(pixel(8, 1) == 2);                   /* column 1 */
    assert(pixel(16, 1) == 1);                  /* column 3, not 2 */
    assert(pixel(24, 1) == 2);                  /* column 4 */
}

static void test_scy_written_during_a_line(void)
{
    begin();
    put_solid_tile(1, 1);
    put_solid_tile(2, 2);
    fill_row(MAP_LOW, 0, tile_one);
    fill_row(MAP_LOW, 1, tile_two);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 98);
    ppu_write(&ppu, PPU_SCY_ADDRESS, 8);        /* one tile row down */
    finish_frame();

    assert(pixel(8, 1) == 1);
    assert(pixel(16, 1) == 2);
}

/*
 * Tile 0 is fetched from dot 84, when the shifter starts: its number is read
 * at dot 85 and its bytes at 87 and 89. An SCY write that takes hold at dot
 * 86 comes after the number and before the bytes.
 */
static void test_scy_written_during_tile_0s_fetch(void)
{
    begin();
    put_solid_tile(1, 1);
    put_solid_tile(2, 2);
    fill_row(MAP_LOW, 0, tile_one);
    fill_row(MAP_LOW, 1, tile_two);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 86);
    ppu_write(&ppu, PPU_SCY_ADDRESS, 8);        /* one tile row down */
    finish_frame();

    assert(pixel(0, 1) == 1);
    assert(pixel(8, 1) == 2);
}

static void test_map_select_written_during_a_line(void)
{
    begin();
    put_solid_tile(1, 1);
    put_solid_tile(2, 2);
    fill_row(MAP_LOW, 0, tile_one);
    fill_row(MAP_HIGH, 0, tile_two);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 98);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | BG_MAP_HIGH));
    finish_frame();

    assert(pixel(8, 1) == 1);
    assert(pixel(16, 1) == 2);
}

static void test_tile_data_select_written_during_a_line(void)
{
    uint8_t signed_tile[16];

    begin();
    put_solid_tile(1, 1);                       /* 8010, the unsigned tile 1 */
    solid_tile(2, signed_tile);
    put_tile_at(0x1010, signed_tile);           /* 9010, the signed tile 1 */
    fill_row(MAP_LOW, 0, tile_one);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 98);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON));
    finish_frame();

    assert(pixel(8, 1) == 1);
    assert(pixel(16, 1) == 2);
}

/*
 * The window starts where WX equals the pixel counter plus 7, with WX as it is
 * when the pixel comes out, not as it is when the line ends. A WX write takes
 * hold on the dot its M-cycle starts. For WX below 7 the match comes in the
 * dots before the first pixel: counter -3 for WX 4, at dot 89.
 */
static void window_setup(uint8_t wx)
{
    begin();
    put_solid_tile(1, 1);
    put_solid_tile(2, 2);
    fill_row(MAP_LOW, 0, tile_one);
    fill_row(MAP_HIGH, 0, tile_two);
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, wx);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));
}

static void test_wx_written_before_the_window_starts(void)
{
    window_setup(167);                          /* off the right edge */

    run_to(1, 102);
    ppu_write(&ppu, PPU_WX_ADDRESS, 47);        /* from dot 102, before pixel 40 */
    run_to(1, 162);
    ppu_write(&ppu, PPU_WX_ADDRESS, 167);       /* too late to matter */
    finish_frame();

    assert(pixel(39, 1) == 1);
    assert(pixel(40, 1) == 2);
    assert(pixel(159, 1) == 2);
}

static void test_wx_below_seven_matches_before_the_first_pixel(void)
{
    window_setup(4);                            /* 3 pixels of window cut */

    run_to(1, 86);
    ppu_write(&ppu, PPU_WX_ADDRESS, 100);       /* from dot 86: before the match */
    finish_frame();

    assert(pixel(0, 1) == 1);                   /* no window at the start... */
    assert(pixel(92, 1) == 1);
    assert(pixel(93, 1) == 2);                  /* ...but at WX 100 */

    window_setup(4);

    run_to(1, 90);
    ppu_write(&ppu, PPU_WX_ADDRESS, 100);       /* from dot 90: after the match */
    finish_frame();

    assert(pixel(0, 1) == 2);                   /* WX 4 matched at dot 89 */
    assert(pixel(159, 1) == 2);
}

/*
 * Starting the window restarts the fetcher, so its pixels come out 6 dots
 * later than the background's would: pixel x at dot 98 + x for WX 7. A BGP
 * write in the M-cycle starting at dot 102 glitches at dot 101, which is
 * pixel 3, and holds from dot 102.
 */
static void test_window_pixels_start_6_dots_late(void)
{
    window_setup(7);

    run_to(1, 102);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0x00);     /* every color is shade 0 */
    finish_frame();

    assert(pixel(2, 1) == 2);
    assert(pixel(3, 1) == 2);                   /* the ORed glitch dot */
    assert(pixel(4, 1) == 0);
}

/*
 * Window tiles are read in the fetcher's 2-dot steps, each reading LCDC 1 dot
 * in: tile 0 from the dot the window starts, tile 1 from when tile 0 is pushed
 * 6 dots later, and each later tile from the dot after the last pixel of the
 * tile two before it. WX 7 starts the window at dot 92, so tile 0's number is
 * read at 93 and tile 1's at 99; an LCDC write in the M-cycle starting at dot
 * 98 takes hold there, between the two.
 *
 * A sprite at the window's first pixel is fetched after the window's tile 0
 * and holds pixel 0 back, but no fetch moves: the picture is the same.
 */
static void window_map_select_written_at_98(bool sprite_at_column_0)
{
    window_setup(7);

    if (sprite_at_column_0) {
        put_sprite(0, 17, 8, 0, 0);             /* transparent */
        ppu_write(&ppu, PPU_LCDC_ADDRESS,
                  (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED |
                            WINDOW_ON | WINDOW_MAP_HIGH));
    }

    run_to(1, 98);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED | WINDOW_ON));
    finish_frame();

    assert(pixel(0, 1) == 2);                   /* window map 9C00, tile 2 */
    assert(pixel(7, 1) == 2);
    assert(pixel(8, 1) == 1);                   /* window map 9800, tile 1 */
    assert(pixel(16, 1) == 1);
}

static void test_window_map_select_written_during_a_line(void)
{
    window_map_select_written_at_98(false);
    window_map_select_written_at_98(true);
}

/*
 * Tile 1's fetch begins when tile 0 is pushed, at dot 98, even when a sprite
 * over tile 0 then holds tile 0's pixels back. With a sprite at column 4, an
 * LCDC write that takes hold at dot 102 still comes after tile 1's number is
 * read (dot 99) and before tile 2's.
 */
static void test_window_tile_fetch_not_moved_by_a_sprite_stall(void)
{
    window_setup(7);
    put_sprite(0, 17, 12, 0, 0);                /* transparent, at column 4 */
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(1, 102);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED | WINDOW_ON));
    finish_frame();

    assert(pixel(8, 1) == 2);                   /* tile 1 from map 9C00 */
    assert(pixel(15, 1) == 2);
    assert(pixel(16, 1) == 1);                  /* tile 2 from map 9800 */
}

/*
 * A sprite over the window waits for the window's tile, not for the background
 * tile it hides. WX 10 starts the window at pixel 3, so its tiles begin at
 * pixels 3 and 11 and pixel x comes out at dot 98 + x; the background's would
 * begin at 8 and 16.
 *
 * A sprite at column 11 is over the first pixel of window tile 1, so it costs
 * 6 + 5 dots and that pixel comes out at 109 + 11 = 120 (3 pixels into a
 * background tile, it would cost 8 and the pixel come out at 117). A sprite at
 * column 3 is over the window's own first pixel: 101 + 11 = 112, not 109. The
 * BGP write in the M-cycle at dot `dot` glitches 1 dot before it.
 */
static void sprite_over_window(uint8_t column, unsigned dot)
{
    begin();
    put_solid_tile(1, 1);
    fill_row(MAP_LOW, 0, tile_one);
    put_sprite(0, 17, (uint8_t)(column + 8), 0, 0);     /* transparent */
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, 10);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED | WINDOW_ON));

    run_to(1, dot);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0xE8);     /* color 1 is shade 2 */
    finish_frame();
}

static void test_sprite_over_the_window_waits_for_its_tile(void)
{
    sprite_over_window(11, 118);
    assert(pixel(10, 1) == 1);                  /* dot 108 */
    assert(pixel(11, 1) == 2);                  /* dot 120; at 117, 3 */

    sprite_over_window(11, 122);
    assert(pixel(11, 1) == 1);                  /* dot 120 */
    assert(pixel(12, 1) == 3);                  /* dot 121: E4 | E8 */
    assert(pixel(13, 1) == 2);

    sprite_over_window(3, 110);
    assert(pixel(2, 1) == 1);                   /* dot 94, background */
    assert(pixel(3, 1) == 2);                   /* dot 112; at 109, 3 */

    sprite_over_window(3, 114);
    assert(pixel(3, 1) == 1);                   /* dot 112 */
    assert(pixel(4, 1) == 3);                   /* dot 113: E4 | E8 */
}

/*
 * Window tile 0's bytes are read at dots 95 and 97 for WX 7, both after a
 * tile data select write that takes hold at dot 94; its number, at 93, is
 * read before it. Tile 1 in the unsigned area is color 1, in the signed one
 * color 2.
 */
static void test_window_tile_data_select_written_during_tile_0s_fetch(void)
{
    uint8_t signed_tile[16];

    window_setup(7);
    solid_tile(2, signed_tile);
    put_tile_at(0x1010, signed_tile);           /* 9010, the signed tile 1 */
    fill_row(MAP_HIGH, 0, tile_one);

    run_to(1, 94);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | WINDOW_ON | WINDOW_MAP_HIGH));
    finish_frame();

    assert(pixel(0, 1) == 2);
    assert(pixel(7, 1) == 2);
}

/*
 * A sprite at OAM X = 24 (screen column 16) is reached at dot 92 + 16 = 108,
 * when the fetcher has just started tile 2; its fetch waits until dot 113 and
 * reads the low byte of its row at dot 117 and the high byte at dot 119, each
 * with the sprite size (LCDC bit 2) as it is then. An LCDC write takes hold on
 * the dot its M-cycle starts. A Y-flipped sprite shows tile 2 (color 1: low byte
 * FF, high byte 00) when it is 8 pixels tall and tile 3 (color 2: low byte 00,
 * high byte FF) when it is 16.
 */
static void sprite_size_setup(void)
{
    begin();
    put_solid_tile(2, 1);
    put_solid_tile(3, 2);
    put_sprite(0, 16, 24, 2, 0x40);             /* top at line 0, Y flip */
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED));
}

static uint16_t sprite_pixel_after_size_write(unsigned dot)
{
    sprite_size_setup();

    run_to(1, dot);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | OBJ_TALL | TILES_UNSIGNED));
    finish_frame();

    return pixel(16, 1);
}

static void test_sprite_size_written_during_a_line(void)
{
    /* Taking hold at 114, before both reads: 8x16, tile 3. */
    assert(sprite_pixel_after_size_write(114) == 2);

    /* At 118, between them: the low byte of tile 2 and the high byte of
     * tile 3, so color 3. */
    assert(sprite_pixel_after_size_write(118) == 3);

    /* At 122, after both: still 8x8, tile 2. */
    assert(sprite_pixel_after_size_write(122) == 1);
}

/*
 * The OBJ layer must be on 1 dot after the position reaches a sprite (dot
 * 108 + 1 for the sprite above) for it to be fetched: a write taking hold at
 * 106 shows it, one taking hold at 110 does not.
 */
static void test_obj_enabled_during_a_line_before_a_sprite_is_fetched(void)
{
    begin();
    put_solid_tile(2, 1);
    put_sprite(0, 16, 24, 2, 0);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 106);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED));
    finish_frame();

    assert(pixel(16, 1) == 1);

    begin();
    put_solid_tile(2, 1);
    put_sprite(0, 16, 24, 2, 0);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(1, 110);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED));
    finish_frame();

    assert(pixel(16, 1) == 0);
}

/*
 * Turning the OBJ layer off while a sprite waits for the fetcher drops the
 * sprite, and the pixels go on from that dot. The sprite at OAM X = 24 is
 * reached at dot 108 and would be fetched from 113; OBJ off from 110 drops
 * it at dot 109, so pixel 16 comes out at 109 instead of 119 (or 108 had
 * the sprite never been reached). A BGP write in the M-cycle at 110 reads as
 * the old and the new value ORed at dot 109 and as the new one from 110.
 */
static void test_obj_disabled_while_a_sprite_waits_drops_it(void)
{
    begin();
    put_solid_tile(0, 1);                       /* the background, color 1 */
    put_solid_tile(2, 3);
    put_sprite(0, 17, 24, 2, 0);                /* row 1 is line 1 */
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED));

    run_to(1, 110);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0xE8);     /* color 1 is shade 2 */
    finish_frame();

    assert(pixel(15, 1) == 1);                  /* dot 107 */
    assert(pixel(16, 1) == 3);                  /* dot 109: E4 | E8 */
    assert(pixel(17, 1) == 2);                  /* dot 110 */
}

/*
 * A sprite at OAM X = 0 is reached before the SCX mod 8 pixels are dropped,
 * while the fetcher is starting tile 0, so it costs 6 + 5 dots whatever SCX
 * is. With SCX 3 pixel 0 comes out at 92 + 3 + 11 = 106; were its cost 6 +
 * max(0, 5 - (X + SCX) mod 8) = 8, it would come out at 103. A BGP write in
 * the M-cycle at 106 is ORed at 105 and new from 106.
 */
static void test_sprite_at_x_0_costs_11_dots_whatever_scx(void)
{
    begin();
    put_solid_tile(0, 1);
    put_sprite(0, 17, 0, 0, 0);                 /* off screen, row 1 is line 1 */
    ppu_write(&ppu, PPU_SCX_ADDRESS, 3);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED));

    run_to(1, 106);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0xE8);     /* color 1 is shade 2 */
    finish_frame();

    assert(pixel(0, 1) == 2);
    assert(pixel(1, 1) == 2);
}

static uint8_t tile_three(unsigned column)
{
    (void)column;

    return 3;
}

/*
 * Whether the window is enabled is looked at once per window tile, when its
 * number is read 7 dots before its first pixel. With WX 10 the window
 * starts at pixel 3 and its pixels come out at dot 98 + x, so tile k's first
 * pixel is at dot 101 + 8k and its check at dot 94 + 8k: tile 2 at 110 and
 * tile 3 at 118. An LCDC write in the M-cycle starting at dot 114 takes
 * hold there, between the two: tiles 0 to 2 (pixels 3 to 26) are window and
 * the background starts over at pixel 27 with a fresh tile whose first pixel
 * is that one. Setting the enable again does not bring the window back.
 */
static void test_window_ends_at_a_tile_boundary(void)
{
    begin();
    put_tile(1, TILE_A);
    put_solid_tile(2, 2);
    put_solid_tile(3, 3);
    fill_row(MAP_LOW, 0, cycling_tile);         /* column 3 is tile 1 */
    fill_row(MAP_HIGH, 0, tile_three);          /* the window is color 3 */
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, 10);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(4, 114);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_MAP_HIGH));
    run_to(4, 126);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));
    finish_frame();

    assert(pixel(3, 4) == 3);
    assert(pixel(26, 4) == 3);

    /* Tile 1 row 4 is 1 0 1 0 1 0 1 0, starting at pixel 27 (an ordinary
     * background tile would be at pixel 24, and give 0 here). */
    assert(pixel(27, 4) == 1);
    assert(pixel(28, 4) == 0);
    assert(pixel(29, 4) == 1);

    /* The next column is tile 2, and the window did not return. */
    assert(pixel(35, 4) == 2);
    assert(pixel(36, 4) == 2);
}

/*
 * The window's own line counter counts window starts, not lines: a line where
 * the window starts twice moves it on by 2.
 */
static void test_window_line_counts_window_starts(void)
{
    begin();
    put_solid_tile(2, 2);
    put_solid_tile(3, 3);
    fill_row(MAP_LOW, 0, tile_two);
    fill_row(MAP_HIGH, 0, tile_three);
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, 10);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(1, 2);
    assert(ppu.window_line == 1);               /* line 0 drew the window */

    run_to(1, 114);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,           /* window off: ends at pixel 27 */
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_MAP_HIGH));
    run_to(1, 118);
    ppu_write(&ppu, PPU_WX_ADDRESS, 60);        /* matches pixel 53 */
    run_to(1, 122);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(2, 2);
    assert(ppu.window_line == 3);               /* two starts on line 1 */
}

/*
 * The window's line counter is 8 bits. Two starts on a line can take it past
 * 255 in the middle of the line, and the row wraps to 0 instead of running
 * off the end of the tile map (which the sanitizers would report).
 */
static void test_window_row_wraps_past_255(void)
{
    begin();
    put_solid_tile(2, 2);
    put_solid_tile(3, 3);
    fill_row(MAP_LOW, 0, tile_two);
    fill_row(MAP_HIGH, 0, tile_three);
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, 10);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(1, 2);
    ppu.window_line = 255;

    run_to(1, 114);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,           /* window off, then on again */
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_MAP_HIGH));
    run_to(1, 118);
    ppu_write(&ppu, PPU_WX_ADDRESS, 60);
    run_to(1, 122);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(2, 2);
    assert(ppu.window_line == 1);
    assert(pixel(60, 1) == 3);      /* the second start shows map row 0 */
}

/*
 * The first pixel of the line comes out at dot 92 but reads the BG enable bit
 * 1 dot later, at 93. A write whose M-cycle starts at dot 93 (the test steps 3
 * dots off the M-cycle grid to get there) takes hold there: pixel 0 already
 * sees the background off. One starting at dot 95 leaves pixels 0 to 2 (dots
 * 92 to 94) seeing it on.
 */
static void test_first_pixel_reads_bg_enable_a_dot_late(void)
{
    begin();
    put_solid_tile(0, 3);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(4, 90);
    ppu_step(&ppu, 3);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | TILES_UNSIGNED));
    finish_frame();

    assert(pixel(0, 4) == 0);
    assert(pixel(1, 4) == 0);

    begin();
    put_solid_tile(0, 3);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED));

    run_to(4, 94);
    ppu_step(&ppu, 1);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, (uint8_t)(LCD_ON | TILES_UNSIGNED));
    finish_frame();

    assert(pixel(0, 4) == 3);
    assert(pixel(2, 4) == 3);
    assert(pixel(3, 4) == 0);
}

static uint8_t tile_two_or_three(unsigned column)
{
    return (uint8_t)(column % 2 + 2);           /* tiles 2, 3, 2, 3 ... */
}

/*
 * A window that is already running starts over when WX matches the pixel
 * counter at a boundary between its tiles: that pixel is blank and the rest
 * of the window comes 1 pixel later. WX 4 starts the window before the first
 * pixel with 3 pixels cut, so its tiles begin at pixels -3, 5, 13. Changing WX
 * to 12 (which matches pixel 5) in the M-cycle starting at dot 98 comes after
 * the first match (dot 89) and before the second (dot 102).
 */
static void test_wx_match_at_a_window_tile_boundary(void)
{
    begin();
    put_solid_tile(1, 1);
    put_solid_tile(2, 2);
    put_solid_tile(3, 3);
    fill_row(MAP_LOW, 0, tile_one);             /* background color 1 */
    fill_row(MAP_HIGH, 0, tile_two_or_three);   /* window colors 2, 3, 2 ... */
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, 4);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(4, 98);
    ppu_write(&ppu, PPU_WX_ADDRESS, 12);
    finish_frame();

    assert(pixel(0, 4) == 2);                   /* tile 0, 5 pixels shown */
    assert(pixel(4, 4) == 2);
    assert(pixel(5, 4) == 0);                   /* the blank pixel */
    assert(pixel(6, 4) == 3);                   /* tile 1, one pixel late */
    assert(pixel(13, 4) == 3);
    assert(pixel(14, 4) == 2);                  /* tile 2 */
}

/*
 * WX below 7 is compared while the pixels before pixel 0 are shifted out, at
 * their own dots, not counted back from pixel 0. A sprite at screen column 0
 * holds pixel 0 back from dot 92 to 103, but WX 4 still matches at dot 89
 * (position 5), so a WX write that takes hold at dot 90 comes too late.
 */
static void test_wx_below_seven_matches_before_a_sprite_stall(void)
{
    window_setup(4);
    put_sprite(0, 17, 8, 0, 0);                 /* transparent, at column 0 */
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | OBJ_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));

    run_to(1, 90);
    ppu_write(&ppu, PPU_WX_ADDRESS, 100);       /* from dot 90 */
    finish_frame();

    assert(pixel(0, 1) == 2);
    assert(pixel(92, 1) == 2);
}

/*
 * The window enable is read at the dot of the WX match and at the next one.
 * WX 16 matches pixel 9 at dot 101. Turned on at dot 102, only the second
 * read sees it, and the window starts one pixel late, at pixel 10.
 */
static void test_window_enabled_one_dot_after_the_match_starts_late(void)
{
    window_setup(16);
    run_to(1, 2);       /* WY is met on line 0 */
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_MAP_HIGH));

    run_to(1, 102);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_ON |
                        WINDOW_MAP_HIGH));          /* from dot 102 */
    finish_frame();

    assert(pixel(9, 1) == 1);
    assert(pixel(10, 1) == 2);
    assert(pixel(159, 1) == 2);
}

/*
 * WX matching with the window off puts a blank pixel in when it falls on the
 * dot the fetcher pushes a background tile: WX 15 matches pixel 8, the first
 * of tile 1. Anywhere else (WX 16, pixel 9) nothing shows. The window has to
 * have been on when WY was met, here on line 0.
 */
static void window_off_with_wx(uint8_t wx)
{
    window_setup(wx);
    run_to(1, 2);
    ppu_write(&ppu, PPU_LCDC_ADDRESS,
              (uint8_t)(LCD_ON | BG_ON | TILES_UNSIGNED | WINDOW_MAP_HIGH));
    finish_frame();
}

static void test_wx_match_with_the_window_off_at_a_tile_boundary(void)
{
    window_off_with_wx(15);

    assert(pixel(7, 1) == 1);
    assert(pixel(8, 1) == 0);
    assert(pixel(9, 1) == 1);

    window_off_with_wx(16);

    assert(pixel(8, 1) == 1);
    assert(pixel(9, 1) == 1);
    assert(pixel(10, 1) == 1);
}

/*
 * The boot ROM leaves the logo from the cartridge header in tiles 1 to 24,
 * with only the low bit plane set and each row twice, the (R) symbol in tile
 * 25, and the tile map rows that show them. The bytes are the well known
 * VRAM contents after the DMG boot ROM.
 */
static void test_boot_vram(void)
{
    static const uint8_t logo[PPU_LOGO_SIZE] = {
        0xCE, 0xED, 0x66, 0x66, 0xCC, 0x0D, 0x00, 0x0B,
        0x03, 0x73, 0x00, 0x83, 0x00, 0x0C, 0x00, 0x0D,
        0x00, 0x08, 0x11, 0x1F, 0x88, 0x89, 0x00, 0x0E,
        0xDC, 0xCC, 0x6E, 0xE6, 0xDD, 0xDD, 0xD9, 0x99,
        0xBB, 0xBB, 0x67, 0x63, 0x6E, 0x0E, 0xEC, 0xCC,
        0xDD, 0xDC, 0x99, 0x9F, 0xBB, 0xB9, 0x33, 0x3E
    };
    static const uint8_t tile_1[16] = {
        0xF0, 0x00, 0xF0, 0x00, 0xFC, 0x00, 0xFC, 0x00,
        0xFC, 0x00, 0xFC, 0x00, 0xF3, 0x00, 0xF3, 0x00
    };
    static const uint8_t registered[16] = {
        0x3C, 0x00, 0x42, 0x00, 0xB9, 0x00, 0xA5, 0x00,
        0xB9, 0x00, 0xA5, 0x00, 0x42, 0x00, 0x3C, 0x00
    };

    begin();
    ppu_load_boot_tiles(&ppu, logo);
    ppu_load_boot_map(&ppu);

    assert(memcmp(&ppu.vram[0x0010], tile_1, 16) == 0);
    assert(memcmp(&ppu.vram[0x0190], registered, 16) == 0);

    /* Tile 0 and everything past the (R) is empty. */
    for (unsigned i = 0; i < 16; i++) {
        assert(ppu.vram[i] == 0);
        assert(ppu.vram[0x01A0 + i] == 0);
    }

    for (unsigned i = 0; i < 12; i++) {
        assert(ppu.vram[MAP_LOW + 0x104 + i] == 1 + i);
        assert(ppu.vram[MAP_LOW + 0x124 + i] == 13 + i);
    }

    assert(ppu.vram[MAP_LOW + 0x110] == 0x19);
    assert(ppu.vram[MAP_LOW] == 0);
}

int main(void)
{
    test_pixels_on_each_console();
    test_cleared_screen_is_white();
    test_background_tile();
    test_first_line_has_no_sprites();
    test_background_palette();
    test_scrolling();
    test_tile_data_addressing();
    test_background_map_select();
    test_background_disabled();
    test_window();
    test_sprite_basics();
    test_sprite_flips_and_palettes();
    test_sprite_priority_flag();
    test_sprite_priority_between_sprites();
    test_sprite_8x16();
    test_sprites_per_line_limit();
    test_lcd_off_blanks_the_screen();
    test_palette_written_during_a_line();
    test_palette_write_reaches_the_last_pixel();
    test_sprite_stall_delays_its_pixels();
    test_lcdc_written_during_a_line();
    test_scx_written_during_a_line();
    test_scy_written_during_a_line();
    test_scy_written_during_tile_0s_fetch();
    test_map_select_written_during_a_line();
    test_tile_data_select_written_during_a_line();
    test_wx_written_before_the_window_starts();
    test_wx_below_seven_matches_before_the_first_pixel();
    test_window_pixels_start_6_dots_late();
    test_window_map_select_written_during_a_line();
    test_window_tile_fetch_not_moved_by_a_sprite_stall();
    test_sprite_over_the_window_waits_for_its_tile();
    test_window_tile_data_select_written_during_tile_0s_fetch();
    test_window_ends_at_a_tile_boundary();
    test_window_line_counts_window_starts();
    test_window_row_wraps_past_255();
    test_first_pixel_reads_bg_enable_a_dot_late();
    test_wx_match_at_a_window_tile_boundary();
    test_wx_below_seven_matches_before_a_sprite_stall();
    test_window_enabled_one_dot_after_the_match_starts_late();
    test_wx_match_with_the_window_off_at_a_tile_boundary();
    test_sprite_size_written_during_a_line();
    test_obj_enabled_during_a_line_before_a_sprite_is_fetched();
    test_obj_disabled_while_a_sprite_waits_drops_it();
    test_sprite_at_x_0_costs_11_dots_whatever_scx();
    test_boot_vram();

    printf("PPU rendering tests passed!\n");

    return 0;
}
