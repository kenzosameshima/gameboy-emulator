#ifndef PPU_H
#define PPU_H

#include <stdbool.h>
#include <stdint.h>

#include <cycles.h>
#include <hardware.h>
#include <interrupts.h>
#include <speed.h>
#include <state_io.h>

enum {
    PPU_SCREEN_WIDTH = 160,
    PPU_SCREEN_HEIGHT = 144,

    PPU_VRAM_START = 0x8000,
    PPU_VRAM_END = 0x9FFF,
    PPU_VRAM_SIZE = 0x2000,
    PPU_VRAM_BANKS = 2,         /* a DMG has the first only */

    PPU_OAM_START = 0xFE00,
    PPU_OAM_END = 0xFE9F,
    PPU_OAM_SIZE = 0xA0,
    PPU_SPRITE_COUNT = 40,

    /* The rest of OAM's page. */
    PPU_OAM_EXTRA_START = 0xFEA0,
    PPU_OAM_EXTRA_END = 0xFEFF,
    PPU_OAM_EXTRA_SIZE = 24,

    PPU_LCDC_ADDRESS = 0xFF40,
    PPU_STAT_ADDRESS = 0xFF41,
    PPU_SCY_ADDRESS = 0xFF42,
    PPU_SCX_ADDRESS = 0xFF43,
    PPU_LY_ADDRESS = 0xFF44,
    PPU_LYC_ADDRESS = 0xFF45,
    /* FF46 is the OAM DMA register and does not belong to the PPU. */
    PPU_BGP_ADDRESS = 0xFF47,
    PPU_OBP0_ADDRESS = 0xFF48,
    PPU_OBP1_ADDRESS = 0xFF49,
    PPU_WY_ADDRESS = 0xFF4A,
    PPU_WX_ADDRESS = 0xFF4B,
    /* The CGB's video RAM bank. */
    PPU_VBK_ADDRESS = 0xFF4F,
    /* The CGB's palette memory: an index and a data register for the
     * background's (BCPS, BCPD) and for the sprites' (OCPS, OCPD). */
    PPU_BCPS_ADDRESS = 0xFF68,
    PPU_BCPD_ADDRESS = 0xFF69,
    PPU_OCPS_ADDRESS = 0xFF6A,
    PPU_OCPD_ADDRESS = 0xFF6B,
    /* The CGB's sprite priority mode. */
    PPU_OPRI_ADDRESS = 0xFF6C,

    /* 8 palettes of 4 colours of 2 bytes. */
    PPU_PALETTE_MEMORY_SIZE = 64,

    PPU_DOTS_PER_LINE = 456,
    PPU_LINES_PER_FRAME = 154
};

/* LCDC bits. */
enum {
    PPU_LCDC_BG_ENABLE = 0x01,
    PPU_LCDC_OBJ_ENABLE = 0x02,
    PPU_LCDC_OBJ_TALL = 0x04,
    PPU_LCDC_BG_MAP_HIGH = 0x08,
    PPU_LCDC_TILE_DATA_UNSIGNED = 0x10,
    PPU_LCDC_WINDOW_ENABLE = 0x20,
    PPU_LCDC_WINDOW_MAP_HIGH = 0x40,
    PPU_LCDC_LCD_ENABLE = 0x80
};

/* STAT bits. The low two bits are the mode; bit 2 is LY == LYC. */
enum {
    PPU_STAT_LYC_FLAG = 0x04,
    PPU_STAT_HBLANK_INTERRUPT = 0x08,
    PPU_STAT_VBLANK_INTERRUPT = 0x10,
    PPU_STAT_OAM_INTERRUPT = 0x20,
    PPU_STAT_LYC_INTERRUPT = 0x40,
    PPU_STAT_WRITE_MASK = 0x78
};

typedef enum {
    PPU_MODE_HBLANK = 0,
    PPU_MODE_VBLANK = 1,
    PPU_MODE_OAM_SCAN = 2,
    PPU_MODE_DRAWING = 3
} PpuMode;

/*
 * The registers the renderer follows while a line is being drawn: a write
 * changes what later pixels look like, not the ones already out.
 */
typedef enum {
    PPU_LOGGED_LCDC,
    PPU_LOGGED_BGP,
    PPU_LOGGED_OBP0,
    PPU_LOGGED_OBP1,
    PPU_LOGGED_SCX,
    PPU_LOGGED_SCY,
    PPU_LOGGED_WX,
    PPU_LOGGED_WY,
    PPU_LOGGED_COUNT
} PpuLoggedRegister;

typedef struct PpuRegisterWrite {
    uint16_t dot;       /* the dot of the line from which `value` applies */
    uint8_t reg;        /* a PpuLoggedRegister */
    uint8_t value;
} PpuRegisterWrite;

/* What the OAM DMA does with OAM in an M-cycle. */
typedef enum PpuOamUse {
    PPU_OAM_FREE,
    PPU_OAM_COPYING,
    PPU_OAM_STANDING_STILL      /* in HALT or the pause of a speed switch */
} PpuOamUse;

/* An M-cycle in which the OAM DMA has OAM. */
typedef struct PpuOamHold {
    uint16_t dot;       /* the dot of the line it starts at */
    uint8_t index;      /* the byte of OAM the DMA is at */
    uint8_t before;     /* what was there */
} PpuOamHold;

enum {
    /*
     * As many as a line can take. An instruction that writes takes 2 M-cycles
     * at least, which in double speed is 4 dots, so 114 fit in the 456 dots of
     * a line, and one more if it begins inside an instruction that writes in
     * two M-cycles running, such as LD [a16],SP. A DMG has time for 57, of
     * which one to a palette takes two entries.
     */
    PPU_WRITE_LOG_SIZE = 115,

    /* The M-cycles of 2 dots from the start of drawing (dot 80) to the end of
     * a line, the most the OAM DMA can take in it. */
    PPU_OAM_LOG_SIZE = 188
};

typedef struct Ppu {
    /* Bank 0, then bank 1, whose maps hold the CGB's tile attributes. */
    uint8_t vram[PPU_VRAM_BANKS * PPU_VRAM_SIZE];
    uint8_t oam[PPU_OAM_SIZE];

    /* The bytes a CGB has behind OAM, which the PPU does not use. A DMG has
     * none. */
    uint8_t oam_extra[PPU_OAM_EXTRA_SIZE];

    /* Y and X of the sprites the line's OAM scan has read, which are the first
     * `scanned_sprites`. The line is drawn with these, whatever becomes of
     * OAM. They are brought up to date only when OAM is about to change and
     * when drawing starts. */
    uint8_t sprite_positions[PPU_SPRITE_COUNT][2];
    uint8_t scanned_sprites;

    /* The Y and X the PPU read last, which the scan goes on with while the OAM
     * DMA copies. A sprite's fetch leaves its tile number in place of the Y. */
    uint8_t last_position[2];

    /* Of the M-cycle under way; ppu_step() sets it back to PPU_OAM_FREE. */
    PpuOamUse oam_use;

    /*
     * The CGB's palette memory. A colour is RGB555, low byte first; bit 15 is
     * kept but not shown. Compatibility mode draws with background palette 0
     * and sprite palettes 0 and 1. A DMG does not have it.
     */
    uint8_t bg_palettes[PPU_PALETTE_MEMORY_SIZE];
    uint8_t obj_palettes[PPU_PALETTE_MEMORY_SIZE];

    /* One value per pixel, row-major, as emulator_framebuffer() gives it. */
    uint16_t framebuffer[PPU_SCREEN_WIDTH * PPU_SCREEN_HEIGHT];

    uint8_t lcdc;
    uint8_t stat;    /* only the writable bits; the rest is derived */
    uint8_t scy;
    uint8_t scx;
    uint8_t ly;
    uint8_t lyc;
    uint8_t bgp;
    uint8_t obp0;
    uint8_t obp1;
    uint8_t wy;
    uint8_t wx;
    uint8_t vbk;            /* the bank the CPU and the OAM DMA see */
    uint8_t bcps;           /* index in bits 0-5, bit 7 to move on by itself */
    uint8_t ocps;
    uint8_t opri;           /* bit 0 as written; it changes nothing else */

    PpuMode mode;
    uint16_t line_dot;      /* dots into the current line, 0-455 */
    uint8_t window_line;    /* next window row to draw; counts window starts */
    bool window_reached;    /* LY has met WY on this frame with the window on,
                               so the window can start on any line */
    bool window_carried;    /* WX 166 on a DMG: the next line begins with the
                               window */
    bool stat_line;         /* the ORed STAT interrupt condition */
    bool lyc_flag;          /* latched LY == LYC; frozen while the LCD is off */

    /* What the STAT interrupt has for LY == LYC. On a DMG that is lyc_flag; a
     * CGB compares only every 4 dots, and `lyc_waiting` is set while a new LYC
     * waits for that. */
    bool lyc_match;
    bool lyc_waiting;

    /* The CPU has written LYC, or on a CGB STAT, in the M-cycle under way, whose
     * ppu_step() lets the interrupt have the new value and clears it. On a CGB
     * these are the values from before. */
    bool write_landing;
    uint8_t stat_before;
    uint8_t lyc_before;

    uint16_t drawing_end_dot;   /* dot of the line where mode 3 ends */
    uint16_t hblank_interrupt_dot;  /* and where the HBlank interrupt condition
                                       begins, which is no later */
    bool lyc_flag_over;         /* the comparison lyc_flag shows is over for
                                   this line */
    bool pre_draw;              /* first line after LCD on, before drawing starts */
    bool lcd_on_line;           /* the first line after LCD on, 2 dots short */
    bool render_pending;        /* drawing just ended, but a palette write now
                                   still reaches the last pixel */
    bool oam_pulse;             /* the mode 2 interrupt condition, high only
                                   in the last M-cycle of the line before */
    uint8_t ly153_stage;        /* line 153's LYC comparison: 0 compares 153,
                                   1 is the gap, 2 compares 0 */
    uint8_t unsigned_tile_byte; /* the last byte a CGB's fetchers read with LCDC
                                   bit 4 set (cgb_tile_byte in ppu_render.c) */
    uint64_t frames;        /* completed frames since reset */

    /* The logged registers at the start of the line, and the writes since. */
    uint8_t line_registers[PPU_LOGGED_COUNT];
    PpuRegisterWrite writes[PPU_WRITE_LOG_SIZE];
    unsigned write_count;

    /* The M-cycles of this line's drawing in which the OAM DMA has had OAM, for
     * what the sprite fetches read there. */
    PpuOamHold oam_holds[PPU_OAM_LOG_SIZE];
    unsigned oam_hold_count;

    InterruptRegisters *interrupts;
    const HardwareMode *hardware;
    const SpeedSwitch *speed;
} Ppu;

/*
 * The picture processing unit: VRAM, OAM, the LCD registers, the mode
 * state machine (456 dots per line, 454 for the first after the LCD is
 * switched on, 154 lines, OAM scan then drawing then HBlank, then VBlank),
 * the VBlank and STAT interrupts, and the scanline
 * renderer.
 *
 * Time comes from ppu_step() in T-cycles, which are dots: 4 for an M-cycle,
 * or 2 in a CGB's double speed, where the picture takes as long as ever. The
 * drawing goes by the same dots in either; when a write takes hold and what the
 * CPU sees of a line differ a little (see ppu_write_delay() and CpuViewDots in
 * ppu.c). A CGB's renderer reads the registers at other dots of a fetch than a
 * DMG's, fetches sprites that are switched off, and gets some tiles wrong when
 * LCDC bit 4 changes (see RenderTiming and cgb_tile_byte() in ppu_render.c).
 * Each visible line is rendered when drawing ends. A
 * tile fetcher and pixel FIFO produce
 * the background and the window: each tile is read at its own dots, with the
 * scroll registers and the map and tile data selects as they were then, and
 * pixel x comes out at dot 92 + SCX mod 8 + x. The palettes and the BG and
 * OBJ enable bits are those in force at the pixel's dot, from a log of the
 * writes made during the line, and so are WX, WY and the window enable bit that
 * start the window, which restarts the fetcher and so delays its pixels by 6
 * dots. A write to one of these or to SCX during drawing moves its end. The line's sprites are picked at the
 * start of drawing by the positions the OAM scan read, two sprites in 4 dots,
 * and fetched through the FIFO: reaching one stops the
 * pixels until the fetcher has its next tile, then for the 6 dots of the
 * sprite's own fetch, which reads the sprite size for each byte of the row.
 * Drawing lasts until the last pixel is out (see ppu_render.c), which moves
 * when HBlank starts. VRAM is unreadable
 * while drawing and OAM while scanning or drawing, as on hardware: reads give
 * 0xFF and writes are dropped, unless the LCD is off.
 *
 * On a CGB the colours come from palette memory. In CGB mode a tile has
 * attributes, at its place on the map in VRAM bank 1, which the fetcher reads
 * with the tile number. The CPU can write neither while a line is drawn, so
 * they need no log: the line is drawn before the first write that reaches
 * them.
 *
 * Reset state is the DMG after its boot ROM: LCD on, BGP 0xFC, at the
 * start of line 0. The CGB's palette memory is all 0, black.
 *
 * `hardware` and `speed` must outlive the PPU. In double speed ppu_step() is
 * called with 2 dots for an M-cycle, and what the CPU sees falls on other dots.
 */

void ppu_init(
    Ppu *ppu,
    InterruptRegisters *interrupts,
    const HardwareMode *hardware,
    const SpeedSwitch *speed
);

/* Back to the reset state; VRAM, OAM and palette memory are cleared, the
 * picture is white. */
void ppu_reset(Ppu *ppu);

/*
 * Moves a reset PPU to where the boot ROM leaves it when the cartridge starts
 * running: in VBlank, 58 dots before the first frame, which is dot 398 of
 * line 153. The two dots past a whole M-cycle are the PPU's alignment to the
 * CPU clock after the boot ROM. Switching the LCD on starts a line on a whole
 * cycle, but that line is 2 dots short, so the ones after it are aligned the
 * same way. Measured with the gbmicrotest power-on and HBlank ROMs.
 *
 * ppu_enter_cgb_boot_phase() is for a game in CGB mode, whose boot ROM ends in
 * another part of VBlank: dot 166 of line 144. Of the dots an M-cycle apart it
 * is the only one where all of gambatte's display_startstate ROMs read what
 * they do on a CPU CGB C, and that emulator starts there too (initstate.cpp).
 */
void ppu_enter_boot_phase(Ppu *ppu);
void ppu_enter_cgb_boot_phase(Ppu *ppu);

enum {
    PPU_LOGO_SIZE = 48      /* the Nintendo logo in the cartridge header */
};

/*
 * Fills VRAM the way the boot ROM leaves it: the logo from the cartridge
 * header (0104-0133) expanded into tiles 1 to 24 and the (R) symbol as tile
 * 25, then the tile map rows at 9904 and 9924 that show them. Games that never
 * clear VRAM, and the test ROMs that use these tiles as pictures, see it. The
 * CGB leaves the tiles too, but rarely the map.
 */
void ppu_load_boot_tiles(Ppu *ppu, const uint8_t logo[PPU_LOGO_SIZE]);
void ppu_load_boot_map(Ppu *ppu);

/*
 * VRAM, OAM with the rest of its page, and the registers FF40-FF45, FF47-FF4B,
 * FF4F and FF68-FF6C.
 * `address` must be one of those; the Bus routes only those.
 */
uint8_t ppu_read(const Ppu *ppu, uint16_t address);
void ppu_write(Ppu *ppu, uint16_t address, uint8_t value);

/*
 * The OAM DMA has OAM in the M-cycle that the next ppu_step() passes. While it
 * copies, the scan takes every sprite it comes to for one at the position it
 * read last; while it stands still, the scan finds none. A sprite fetched in
 * that time gets its tile and flags from the two bytes around `index`, where the
 * transfer is, instead of its own. To be called in each M-cycle of a transfer,
 * before its byte is written.
 */
void ppu_hold_oam(Ppu *ppu, PpuOamUse use, uint8_t index);

/* Writes an OAM byte regardless of the mode, as OAM DMA does. */
void ppu_oam_dma_write(Ppu *ppu, uint8_t index, uint8_t value);

/* The same for the memory behind OAM, which a CGB's VRAM DMA can reach: `low` is
 * the low byte of the address, from A0 up. */
void ppu_oam_extra_dma_write(Ppu *ppu, uint8_t low, uint8_t value);

/*
 * The DMG OAM bug. OAM is 20 rows of 8 bytes (four 16-bit words), and the
 * OAM scan reads one row per M-cycle. When the CPU puts an address in
 * FE00-FEFF on the bus during the scan (an OAM read or write, blocked or
 * not, or a 16-bit increment or decrement of a register holding one), the
 * row the scan reads in the next M-cycle is corrupted from the row before
 * it: an access in the scan's first M-cycle hits row 1, one in its last
 * hits nothing. Outside the scan this does nothing.
 *
 *   WRITE          word 0 = ((a ^ c) & (b ^ c)) ^ c, words 1-3 copied
 *   READ           word 0 = b | (a & c), words 1-3 copied
 *   READ_INCREASE  a read and an increment in the same M-cycle: the row
 *                  before is mixed with the two around it and copied over
 *                  both, then a READ follows
 *
 * a is word 0 of the row hit, b and c words 0 and 2 of the row before it.
 * READ_INCREASE mixes rows only when the row hit is 4 to 18.
 */
typedef enum PpuOamBug {
    PPU_OAM_BUG_WRITE,
    PPU_OAM_BUG_READ,
    PPU_OAM_BUG_READ_INCREASE
} PpuOamBug;

void ppu_oam_bug(Ppu *ppu, PpuOamBug kind);

void ppu_step(Ppu *ppu, CpuCycles cycles);

/*
 * Whether the CGB's VRAM DMA takes this moment for an HBlank: from 1 dot after
 * HBlank begins to 1 before the line ends, and always while the LCD is off. The
 * first line after the LCD is switched on is no HBlank before it is drawn.
 */
bool ppu_hblank_for_dma(const Ppu *ppu);

void ppu_sync_state(Ppu *ppu, StateIo *io);

#endif
