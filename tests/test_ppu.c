/*
 * PPU timing, interrupts and CPU access rules, through the ppu.h interface:
 * 456 dots per line, 154 lines, mode order, the VBlank and STAT interrupts
 * and when VRAM and OAM can be reached.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <interrupts.h>
#include <ppu.h>

enum {
    LINE = 456,
    FRAME = 456 * 154
};

static Ppu ppu;
static InterruptRegisters interrupts;
static HardwareMode hardware;
static SpeedSwitch speed = { .hardware = &hardware };

static void setup(void)
{
    interrupts_init(&interrupts);
    hardware = HARDWARE_DMG;
    speed.doubled = false;
    ppu_init(&ppu, &interrupts, &hardware, &speed);
}

/*
 * A reset PPU has LY = LYC = 0, which keeps the STAT line high and makes
 * every STAT write request the interrupt (the write glitch). Tests that are
 * not about that move LYC out of the way, as if its M-cycle were over.
 */
static void setup_quiet(void)
{
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0xFF);
    ppu.write_landing = false;
    ppu.lyc_match = false;
}

/* Steps in 4-dot M-cycles, like the machine does. */
static void run(unsigned dots)
{
    assert(dots % 4 == 0);

    for (unsigned i = 0; i < dots; i += 4) {
        ppu_step(&ppu, 4);
    }
}

static uint8_t read(uint16_t address)
{
    return ppu_read(&ppu, address);
}

static unsigned mode(void)
{
    return read(PPU_STAT_ADDRESS) & 0x03;
}

static bool irq(uint8_t source)
{
    return (interrupts.interrupt_flag & source) != 0;
}

static void clear_irqs(void)
{
    interrupts.interrupt_flag = 0;
}

static void test_reset_state(void)
{
    setup();

    assert(read(PPU_LCDC_ADDRESS) == 0x91);
    assert(read(PPU_BGP_ADDRESS) == 0xFC);
    assert(read(PPU_OBP0_ADDRESS) == 0xFF);
    assert(read(PPU_OBP1_ADDRESS) == 0xFF);
    assert(read(PPU_LY_ADDRESS) == 0);

    /* Line 0, OAM scan, and LY == LYC because both are 0. */
    assert(read(PPU_STAT_ADDRESS) == (0x80 | 0x04 | 0x02));
    assert(ppu.frames == 0);
}

static void test_line_timing(void)
{
    setup();

    assert(mode() == PPU_MODE_OAM_SCAN);
    run(76);
    assert(mode() == PPU_MODE_OAM_SCAN);
    run(4);
    assert(mode() == PPU_MODE_DRAWING);
    run(168);
    assert(mode() == PPU_MODE_DRAWING);
    run(4);
    assert(mode() == PPU_MODE_HBLANK);
    run(196);
    assert(mode() == PPU_MODE_HBLANK);
    assert(read(PPU_LY_ADDRESS) == 0);

    /* LY advances 4 dots before the line ends, while the mode is still 0. */
    run(4);
    assert(ppu.line_dot == 452);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert(mode() == PPU_MODE_HBLANK);

    run(4);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert(mode() == PPU_MODE_OAM_SCAN);
    assert(ppu.line_dot == 0);
}

static void test_frame_timing_and_vblank(void)
{
    setup();

    run(143 * LINE + 448);
    assert(read(PPU_LY_ADDRESS) == 143);
    assert(!irq(INTERRUPT_VBLANK));
    assert(ppu.frames == 0);

    /* LY shows 144 from dot 452, but VBlank starts with the line. */
    run(4);
    assert(read(PPU_LY_ADDRESS) == 144);
    assert(!irq(INTERRUPT_VBLANK));

    run(4);
    assert(read(PPU_LY_ADDRESS) == 144);
    assert(mode() == PPU_MODE_VBLANK);
    assert(irq(INTERRUPT_VBLANK));
    assert(ppu.frames == 1);

    /* VBlank lasts 10 lines and covers all of them. */
    clear_irqs();
    run(8 * LINE + 448);
    assert(read(PPU_LY_ADDRESS) == 152);
    assert(mode() == PPU_MODE_VBLANK);

    /* LY shows 153 for 4 dots only, then reads 0 for the whole last line. */
    run(4);
    assert(read(PPU_LY_ADDRESS) == 153);
    assert(mode() == PPU_MODE_VBLANK);

    run(4);
    assert(ppu.ly == 153);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(mode() == PPU_MODE_VBLANK);

    run(448);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(mode() == PPU_MODE_VBLANK);

    /* The last M-cycle of the line reads as HBlank. */
    run(4);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(mode() == PPU_MODE_HBLANK);

    run(4);
    assert(ppu.ly == 0);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(mode() == PPU_MODE_OAM_SCAN);
    assert(!irq(INTERRUPT_VBLANK));

    /* The next frame raises it again, once. */
    run(FRAME);
    assert(irq(INTERRUPT_VBLANK));
    assert(ppu.frames == 2);
}

static void test_lyc_flag_and_interrupt(void)
{
    setup();

    ppu_write(&ppu, PPU_LYC_ADDRESS, 5);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);

    run(5 * LINE);
    assert(read(PPU_LY_ADDRESS) == 5);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    assert(!irq(INTERRUPT_LCD_STAT));

    run(LINE);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);

    /* With the interrupt enabled it fires when LY reaches LYC, once. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 5);
    run(4);
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    run(5 * LINE - 8);   /* dot 452 of line 4: LY already reads 5 */
    assert(!irq(INTERRUPT_LCD_STAT));
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run(4);
    assert(irq(INTERRUPT_LCD_STAT));
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);

    clear_irqs();
    run(LINE - 4);
    assert(!irq(INTERRUPT_LCD_STAT));
}

static void test_stat_mode_interrupts(void)
{
    /* HBlank: at the end of drawing on every visible line. */
    setup_quiet();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
    run(248);
    assert(!irq(INTERRUPT_LCD_STAT));
    run(4);
    assert(irq(INTERRUPT_LCD_STAT));
    clear_irqs();
    run(LINE);
    assert(irq(INTERRUPT_LCD_STAT));

    /*
     * OAM scan: a pulse in the last M-cycle of the line before, so the
     * interrupt is requested at dot 454, before the line starts.
     */
    setup_quiet();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    clear_irqs();
    run(LINE - 4);
    assert(!irq(INTERRUPT_LCD_STAT));
    ppu_step(&ppu, 2);
    assert(irq(INTERRUPT_LCD_STAT));

    /* VBlank: only when line 144 starts. */
    setup_quiet();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_VBLANK_INTERRUPT);
    run(144 * LINE - 4);
    assert(!irq(INTERRUPT_LCD_STAT));
    run(4);
    assert(irq(INTERRUPT_LCD_STAT));
}

/*
 * The interrupt fires when the ORed condition rises. At the end of HBlank
 * the next line's OAM scan keeps it high, so with both enabled the OAM
 * condition does not raise it again.
 */
static void test_stat_interrupt_blocking(void)
{
    setup_quiet();
    ppu_write(&ppu, PPU_STAT_ADDRESS,
              PPU_STAT_HBLANK_INTERRUPT | PPU_STAT_OAM_INTERRUPT);

    /* Line 0 already raised the OAM condition when STAT was written. */
    run(252);
    clear_irqs();
    run(LINE - 252);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert(mode() == PPU_MODE_OAM_SCAN);
    assert(!irq(INTERRUPT_LCD_STAT));
}

static void test_access_rules(void)
{
    setup();

    /* OAM scan: VRAM is open, OAM is not. */
    assert(mode() == PPU_MODE_OAM_SCAN);
    ppu_write(&ppu, PPU_VRAM_START, 0x11);
    assert(ppu.vram[0] == 0x11);
    assert(read(PPU_VRAM_START) == 0x11);
    ppu_write(&ppu, PPU_OAM_START, 0x22);
    assert(ppu.oam[0] == 0x00);
    assert(read(PPU_OAM_START) == 0xFF);

    /* Drawing: neither. */
    run(80);
    assert(mode() == PPU_MODE_DRAWING);
    ppu_write(&ppu, PPU_VRAM_START, 0x33);
    assert(ppu.vram[0] == 0x11);
    assert(read(PPU_VRAM_START) == 0xFF);
    ppu_write(&ppu, PPU_OAM_START, 0x44);
    assert(ppu.oam[0] == 0x00);
    assert(read(PPU_OAM_START) == 0xFF);

    /* HBlank: both. */
    run(172);
    assert(mode() == PPU_MODE_HBLANK);
    ppu_write(&ppu, PPU_VRAM_START + 1, 0x55);
    ppu_write(&ppu, PPU_OAM_START + 1, 0x66);
    assert(read(PPU_VRAM_START + 1) == 0x55);
    assert(read(PPU_OAM_START + 1) == 0x66);

    /* VBlank: both. */
    run(144 * LINE - 252);
    assert(mode() == PPU_MODE_VBLANK);
    assert(read(PPU_VRAM_START + 1) == 0x55);
    assert(read(PPU_OAM_START + 1) == 0x66);

    /* DMA writes OAM whatever the mode. */
    run(LINE * 10);
    run(80);
    assert(mode() == PPU_MODE_DRAWING);
    ppu_oam_dma_write(&ppu, 5, 0x77);
    assert(ppu.oam[5] == 0x77);
}

/* Reads and writes of VRAM and OAM at one dot of the current line. */
typedef struct Access {
    bool oam_read, oam_write, vram_read, vram_write;
} Access;

static Access access_now(void)
{
    Access a;

    ppu.vram[0x10] = 0x11;
    ppu.oam[0x10] = 0x22;

    a.vram_read = read(PPU_VRAM_START + 0x10) == 0x11;
    a.oam_read = read(PPU_OAM_START + 0x10) == 0x22;

    ppu_write(&ppu, PPU_VRAM_START + 0x10, 0x33);
    a.vram_write = ppu.vram[0x10] == 0x33;
    ppu_write(&ppu, PPU_OAM_START + 0x10, 0x44);
    a.oam_write = ppu.oam[0x10] == 0x44;

    return a;
}

/*
 * When the CPU can reach VRAM and OAM, dot by dot, from the Mooneye
 * lcdon_timing and lcdon_write_timing tables. On an ordinary line (OAM scan
 * until dot 80, drawing until 252):
 *
 *   OAM reads    blocked from dot 452 of the line before until drawing ends
 *   OAM writes   blocked from dot 0 to 75 and from 80 until drawing ends
 *   VRAM reads   blocked from dot 76 until drawing ends
 *   VRAM writes  blocked from dot 80 until drawing ends
 */
static void test_access_windows(void)
{
    setup();
    run(LINE);   /* line 1, dot 0 */

    Access a = access_now();
    assert(!a.oam_read && !a.oam_write && a.vram_read && a.vram_write);

    run(72);
    a = access_now();
    assert(!a.oam_read && !a.oam_write && a.vram_read && a.vram_write);

    /* The last cycle of the scan: OAM can be written, VRAM cannot be read. */
    run(4);
    assert(ppu.line_dot == 76);
    a = access_now();
    assert(!a.oam_read && a.oam_write && !a.vram_read && a.vram_write);

    run(4);
    a = access_now();
    assert(!a.oam_read && !a.oam_write && !a.vram_read && !a.vram_write);

    run(168);
    assert(ppu.line_dot == 248);
    a = access_now();
    assert(!a.oam_read && !a.oam_write && !a.vram_read && !a.vram_write);

    run(4);
    assert(ppu.line_dot == 252);
    a = access_now();
    assert(a.oam_read && a.oam_write && a.vram_read && a.vram_write);

    run(196);
    assert(ppu.line_dot == 448);
    a = access_now();
    assert(a.oam_read && a.oam_write && a.vram_read && a.vram_write);

    /* OAM reads are blocked 4 dots before the next scan; writes are not. */
    run(4);
    assert(ppu.line_dot == 452);
    a = access_now();
    assert(!a.oam_read && a.oam_write && a.vram_read && a.vram_write);

    /* After the last visible line OAM is not scanned again until the frame
     * restarts, so it stays reachable through VBlank. */
    run(142 * LINE - 452 + 448);
    assert(read(PPU_LY_ADDRESS) == 143);
    a = access_now();
    assert(a.oam_read && a.oam_write);
    run(4);
    a = access_now();
    assert(a.oam_read && a.oam_write && a.vram_read && a.vram_write);
}

/*
 * The first line after the LCD is switched on is different: it starts in
 * mode 0 with no OAM scan, so nothing is blocked until drawing begins.
 */
static void test_first_line_access(void)
{
    setup();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x11);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);

    run(76);
    Access a = access_now();
    assert(a.oam_read && a.oam_write && a.vram_read && a.vram_write);

    run(4);
    assert(mode() == PPU_MODE_DRAWING);
    a = access_now();
    assert(!a.oam_read && !a.oam_write && !a.vram_read && !a.vram_write);

    run(172);
    assert(mode() == PPU_MODE_HBLANK);
    a = access_now();
    assert(a.oam_read && a.oam_write && a.vram_read && a.vram_write);

    /* Line 1 is an ordinary line again. */
    run(LINE - 252);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert(mode() == PPU_MODE_OAM_SCAN);
    a = access_now();
    assert(!a.oam_read && !a.oam_write && a.vram_read && a.vram_write);
}

static void test_lcd_off_and_on(void)
{
    setup();

    run(3 * LINE + 100);
    ppu.framebuffer[0] = 3;

    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x11); /* LCD enable off */

    /* Rewound, blank and stopped. */
    assert(read(PPU_LY_ADDRESS) == 0);
    assert((read(PPU_STAT_ADDRESS) & 0x03) == PPU_MODE_HBLANK);
    assert(ppu.framebuffer[0] == 0);

    run(10 * LINE);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(ppu.frames == 0);
    assert(!irq(INTERRUPT_VBLANK));

    /* VRAM and OAM are open while it is off. */
    ppu_write(&ppu, PPU_VRAM_START, 0x12);
    ppu_write(&ppu, PPU_OAM_START, 0x34);
    assert(read(PPU_VRAM_START) == 0x12);
    assert(read(PPU_OAM_START) == 0x34);

    /* Turning it on starts line 0 in mode 0, with no OAM scan, and goes
     * straight to drawing. */
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(mode() == PPU_MODE_HBLANK);
    run(76);
    assert(mode() == PPU_MODE_HBLANK);
    run(4);
    assert(mode() == PPU_MODE_DRAWING);
}

/*
 * The LY == LYC flag is latched state: it is recomputed when LY or LYC
 * change while the LCD is on and when the LCD turns on, and it freezes while
 * the LCD is off. The STAT interrupt line also keeps its value across the
 * LCD being off, so turning it on does not look like a new rising edge
 * unless the line really rises.
 */
static void test_lyc_flag_across_lcd_off(void)
{
    /* Off while the flag is set: it is retained and LYC changes are ignored. */
    setup();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    ppu_write(&ppu, PPU_LYC_ADDRESS, 5);
    run(5 * LINE);
    assert((read(PPU_STAT_ADDRESS) & 0x07) == PPU_STAT_LYC_FLAG + PPU_MODE_OAM_SCAN);
    clear_irqs();

    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x11);
    assert((read(PPU_STAT_ADDRESS) & 0x07) == PPU_STAT_LYC_FLAG);

    ppu_write(&ppu, PPU_LYC_ADDRESS, 1);
    assert((read(PPU_STAT_ADDRESS) & 0x07) == PPU_STAT_LYC_FLAG);

    /* Turning it on compares LY = 0 with LYC = 1: the flag drops, and
     * falling is not an interrupt. */
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* The flag stays set across off and on (LY = 0 and LYC = 0 at the end):
     * the line never fell, so there is no new interrupt. */
    setup();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    ppu_write(&ppu, PPU_LYC_ADDRESS, 5);
    run(5 * LINE);
    clear_irqs();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x11);
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* Off with the flag clear, then on with LY = LYC: it rises, and the
     * interrupt is requested. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 5);
    run(4);
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    clear_irqs();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x11);
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    assert(irq(INTERRUPT_LCD_STAT));
}


/*
 * LY moves on at dot 452 but the LY == LYC flag is recomputed only when the
 * new line starts, so it reads 0 for those 4 dots, whatever LYC is.
 */
static void test_lyc_flag_gap_at_line_change(void)
{
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    run(LINE - 8);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);

    run(4);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);

    run(4);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);

    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 1);
    run(LINE - 4);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run(4);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
}

/*
 * With the OAM interrupt enabled, line 144 is announced like any visible line
 * (a pulse at dot 454 of line 143), and VBlank follows when it starts.
 */
static void test_mode2_interrupt_at_vblank_start(void)
{
    setup();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);

    run(143 * LINE + 100);
    clear_irqs();
    run(LINE - 112);
    assert(read(PPU_LY_ADDRESS) == 143);
    assert(!irq(INTERRUPT_LCD_STAT));
    assert(!irq(INTERRUPT_VBLANK));

    run(8);     /* dot 452: LY moves on, 2 dots before the pulse */
    assert(read(PPU_LY_ADDRESS) == 144);
    assert(!irq(INTERRUPT_LCD_STAT));
    ppu_step(&ppu, 2);
    assert(irq(INTERRUPT_LCD_STAT));
    assert(!irq(INTERRUPT_VBLANK));

    ppu_step(&ppu, 2);
    assert(read(PPU_LY_ADDRESS) == 144);
    assert(irq(INTERRUPT_VBLANK));

    /* Line 145 has no mode 2, so nothing more. */
    clear_irqs();
    run(LINE);
    assert(!irq(INTERRUPT_LCD_STAT));
}

/*
 * The mode 2 condition is a pulse, not a level: enabling the interrupt while
 * a line is being scanned does nothing, and only the start of line 0
 * announces it, because that line has no line before it to do so.
 */
static void test_mode2_pulse(void)
{
    setup_quiet();
    clear_irqs();
    run(40);
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    assert(mode() == PPU_MODE_OAM_SCAN);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* Line 153 does not announce line 0: that one comes with the line. */
    setup_quiet();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    run(153 * LINE);
    clear_irqs();
    run(LINE - 4);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* Line 0 raises it with the line itself. */
    run(4);
    assert(ppu.ly == 0 && ppu.line_dot == 0);
    assert(irq(INTERRUPT_LCD_STAT));

    /* Enabling it on that dot fires it; a cycle later it does not. */
    setup_quiet();
    run(153 * LINE + LINE);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    assert(irq(INTERRUPT_LCD_STAT));

    setup_quiet();
    run(153 * LINE + LINE + 4);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    assert(!irq(INTERRUPT_LCD_STAT));
}

/*
 * The DMG's STAT write glitch: for the cycle of the write every enable bit
 * reads as set, so writing STAT requests the interrupt whenever the PPU is in
 * HBlank or VBlank, in the pulse that announces a line, or LY = LYC, if the
 * line was low before. Not while scanning or drawing.
 */
static void test_stat_write_glitch(void)
{
    /* HBlank. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 100);
    run(260);
    assert(mode() == PPU_MODE_HBLANK);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(irq(INTERRUPT_LCD_STAT));

    /* Drawing and the scan: nothing. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 100);
    run(40);
    assert(mode() == PPU_MODE_OAM_SCAN);
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(!irq(INTERRUPT_LCD_STAT));
    run(60);
    assert(mode() == PPU_MODE_DRAWING);
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* The first M-cycle of a line is in none of the modes. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 100);
    run(LINE - 4);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(irq(INTERRUPT_LCD_STAT));
    run(4);
    assert(ppu.line_dot == 0);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* VBlank. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 100);
    run(144 * LINE + 100);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(irq(INTERRUPT_LCD_STAT));

    /* LY = LYC, even while drawing. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    run(100);
    assert(mode() == PPU_MODE_DRAWING);
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(irq(INTERRUPT_LCD_STAT));

    /* A line that is already high does not rise again. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 100);
    run(260);
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
    assert(irq(INTERRUPT_LCD_STAT));
    clear_irqs();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
    assert(!irq(INTERRUPT_LCD_STAT));

    /* The glitch leaves the written value in place. */
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_WRITE_MASK) ==
           PPU_STAT_HBLANK_INTERRUPT);
}

/*
 * The first line after the LCD is switched on reads as mode 0 but has had no
 * HBlank, so neither enabling the HBlank interrupt nor the STAT write glitch
 * requests anything there. The HBlank at the end of drawing does.
 */
static void test_first_line_after_lcd_on_has_no_hblank(void)
{
    setup_quiet();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);
    assert(mode() == PPU_MODE_HBLANK);
    clear_irqs();

    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
    assert(!irq(INTERRUPT_LCD_STAT));

    run(40);
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert(!irq(INTERRUPT_LCD_STAT));
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
    assert(!irq(INTERRUPT_LCD_STAT));

    run(216);
    assert(mode() == PPU_MODE_HBLANK);
    assert(irq(INTERRUPT_LCD_STAT));
}

/*
 * A CPU waiting in HALT notices a request made late in an M-cycle one cycle
 * after a running CPU does, so the PPU marks the sources that fall late: the
 * mode 2 pulse does, the others do not.
 */
/*
 * Line 153 is odd: LY reads 0 from its first dot, STAT reads mode 0 in its
 * last M-cycle, and the LYC comparison goes 153, then nothing for an M-cycle,
 * then 0. The figures are gbmicrotest line_153_* ROMs, read on a DMG.
 */
static void test_line_153(void)
{
    /* LYC = 0: the flag is clear at dot 4 and set from dot 8. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    run(152 * LINE + 32);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run(LINE - 32 + 4);
    assert(ppu.ly == 153 && ppu.line_dot == 4);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run(4);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);

    /* It stays set through the end of the line, with mode 0 in the last
     * M-cycle, and into line 0. */
    run(440);
    assert(ppu.line_dot == 448);
    assert(mode() == PPU_MODE_VBLANK);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    run(4);
    assert(mode() == PPU_MODE_HBLANK);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    run(4);
    assert(ppu.ly == 0);
    assert(mode() == PPU_MODE_OAM_SCAN);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);

    /* LYC = 153: set for the first M-cycle of the line, clear after it. */
    setup();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 153);
    run(152 * LINE + 452);
    assert(read(PPU_LY_ADDRESS) == 153);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run(4);
    assert(ppu.ly == 153 && ppu.line_dot == 0);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    run(4);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run(448);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    assert(mode() == PPU_MODE_HBLANK);

    /* LYC = 0 raises the interrupt on line 153, not when line 0 starts. */
    setup_quiet();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    run(152 * LINE + LINE);
    clear_irqs();
    run(4);
    assert(!irq(INTERRUPT_LCD_STAT));
    run(4);
    assert(irq(INTERRUPT_LCD_STAT));
}

/*
 * A cartridge starts running with the PPU in VBlank, 58 dots before the first
 * frame: line 153, where LY already reads 0 and equals LYC = 0. The 2 dots
 * past a whole M-cycle are the PPU's alignment to the CPU clock.
 */
static void test_boot_phase(void)
{
    setup();
    ppu_enter_boot_phase(&ppu);

    assert(ppu.ly == 153 && ppu.line_dot == 398);
    assert(read(PPU_LY_ADDRESS) == 0);
    assert(mode() == PPU_MODE_VBLANK);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    assert(ppu.frames == 0);

    run(52);
    assert(mode() == PPU_MODE_VBLANK);

    run(4);
    assert(mode() == PPU_MODE_HBLANK);

    run(8);
    assert(ppu.ly == 0 && ppu.line_dot == 6);
    assert(mode() == PPU_MODE_OAM_SCAN);

    /* The first frame ends with VBlank 144 lines later. */
    run(144 * LINE - 4);
    assert(ppu.ly == 144);
    assert(irq(INTERRUPT_VBLANK));
    assert(ppu.frames == 1);
}

/*
 * The first M-cycle of line 1 that finds STAT in mode 0 after drawing, as 4
 * times its number (252 is the 63rd). Line 1 starts 2 dots into an M-cycle,
 * because the line before it, the first with the LCD on, is 2 dots short; the
 * gbmicrotest and Mooneye ROMs the figures come from measure such lines.
 */
static unsigned line_1_hblank_cycle(void)
{
    while (ppu.ly != 1 || mode() != PPU_MODE_DRAWING) {
        run(4);
    }

    while (mode() != PPU_MODE_HBLANK) {
        run(4);
        assert(ppu.line_dot < 456);
    }

    assert(ppu.line_dot % 4 == 2);
    return ppu.line_dot - 2u;
}

/* The same, with the window set up. */
static unsigned window_hblank_start(uint8_t lcdc, uint8_t wy, uint8_t wx)
{
    setup();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_write(&ppu, PPU_WY_ADDRESS, wy);
    ppu_write(&ppu, PPU_WX_ADDRESS, wx);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, lcdc);

    return line_1_hblank_cycle();
}

/*
 * Starting the window restarts the fetcher and lengthens mode 3 by 6 dots,
 * whatever WX from 0 to 15: the gbmicrotest win*_a and _b ROMs find line 1
 * still drawing at one M-cycle and in mode 0 at the next, 256 here.
 * Nothing changes if the window is off, below the line or past the right edge.
 * One that is blank because the background is off still takes its dots (AGE's
 * stat-mode-window).
 */
static void test_window_lengthens_mode3(void)
{
    enum {
        LCD_ON = 0x91,
        WINDOW_ON = 0x20
    };

    assert(window_hblank_start(LCD_ON, 0, 7) == 252);
    assert(window_hblank_start(LCD_ON | WINDOW_ON, 0, 7) == 256);

    /* STAT's mode 0 comes at dot 251 + 6 = 257, in the M-cycle up to 258. */
    for (uint8_t wx = 0; wx <= 15; wx++) {
        assert(window_hblank_start(LCD_ON | WINDOW_ON, 0, wx) == 256);
    }

    /* The window is not on this line. */
    assert(window_hblank_start(LCD_ON | WINDOW_ON, 2, 7) == 252);
    assert(window_hblank_start(LCD_ON | WINDOW_ON, 0, 167) == 252);

    /* The background is off. */
    assert(window_hblank_start((LCD_ON | WINDOW_ON) & ~PPU_LCDC_BG_ENABLE,
                               0, 7) == 256);

    /* It adds to SCX: 251 + 6 + 3 = 260, in the M-cycle up to 262. */
    setup();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_write(&ppu, PPU_SCX_ADDRESS, 3);
    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
    ppu_write(&ppu, PPU_WX_ADDRESS, 7);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, LCD_ON | WINDOW_ON);

    assert(line_1_hblank_cycle() == 260);
}

static void test_late_requests(void)
{
    setup();
    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    clear_irqs();
    run(LINE - 4);
    interrupts.late = 0;
    ppu_step(&ppu, 2);
    assert(irq(INTERRUPT_LCD_STAT));
    assert((interrupts.late & INTERRUPT_LCD_STAT) != 0);

    /*
     * HBlank begins at dot 252 + SCX, anywhere in its M-cycle, and the request
     * is late when that is in the last 2 dots of the cycle.
     */
    static const struct {
        uint8_t scx;
        bool late;
    } hblank[] = {
        { 0, true }, { 1, false }, { 2, false }, { 3, true },
        { 4, true }, { 5, false }, { 6, false }, { 7, true }
    };

    for (size_t i = 0; i < sizeof(hblank) / sizeof(hblank[0]); i++) {
        setup_quiet();
        ppu_write(&ppu, PPU_SCX_ADDRESS, hblank[i].scx);
        ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
        clear_irqs();

        while (!irq(INTERRUPT_LCD_STAT)) {
            interrupts.late = 0;
            run(4);
        }

        assert(((interrupts.late & INTERRUPT_LCD_STAT) != 0) == hblank[i].late);
    }

    setup();
    run(144 * LINE - 4);
    interrupts.late = 0;
    run(4);
    assert(irq(INTERRUPT_VBLANK));
    assert((interrupts.late & INTERRUPT_VBLANK) == 0);
}

static void put_oam_sprite(unsigned index, uint8_t x)
{
    ppu_write(&ppu, (uint16_t)(PPU_OAM_START + index * 4), 16);   /* line 0 */
    ppu_write(&ppu, (uint16_t)(PPU_OAM_START + index * 4 + 1), x);
}

/* line_1_hblank_cycle() with `sprites` (OAM X) on the line. */
static unsigned hblank_start(uint8_t lcdc, uint8_t scx, const uint8_t *sprites,
                             size_t count)
{
    setup();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_write(&ppu, PPU_SCX_ADDRESS, scx);

    for (size_t i = 0; i < count; i++) {
        put_oam_sprite((unsigned)i, sprites[i]);
    }

    ppu_write(&ppu, PPU_LCDC_ADDRESS, lcdc);

    return line_1_hblank_cycle();
}

/*
 * Mode 3 lasts 172 dots, plus SCX mod 8, plus, when sprites are on the line,
 * their penalties: 6 per sprite with X < 168, and for the first sprite in
 * each 8-pixel column of the picture another max(0, 5 - (X + SCX) mod 8). STAT
 * shows its end 1 dot early, at dot 251 + n, and the M-cycles of line 1 end at
 * dots 254, 258 and so on, so n extra dots cost n / 4 M-cycles, rounded down.
 * The figures below are rows of the Mooneye intr_2_mode0_timing_sprites
 * table, worked out by hand.
 */
static void test_mode3_length(void)
{
    enum { OBJ = 0x93, NO_OBJ = 0x91 };

    /*
     * SCX 0-3 add nothing, 4-7 one M-cycle. The gbmicrotest ppu_sprite0 ROMs
     * show it on line 1 with the OBJ layer on and no sprite on the line; the
     * layer by itself changes nothing here.
     */
    for (uint8_t scx = 0; scx <= 7; scx++) {
        unsigned expected = scx <= 3 ? 252 : 256;

        assert(hblank_start(OBJ, scx, NULL, 0) == expected);
        assert(hblank_start(NO_OBJ, scx, NULL, 0) == expected);
    }

    /* One sprite: 11 dots at X = 0 down to 6 dots from X = 5. */
    static const uint8_t x0[] = { 0 };
    static const uint8_t x3[] = { 3 };
    static const uint8_t x4[] = { 4 };
    static const uint8_t x7[] = { 7 };

    assert(hblank_start(OBJ, 0, x0, 1) == 260);
    assert(hblank_start(OBJ, 0, x3, 1) == 260);
    assert(hblank_start(OBJ, 0, x4, 1) == 256);
    assert(hblank_start(OBJ, 0, x7, 1) == 256);

    /* Ten sprites at the same X share one alignment penalty. */
    static const uint8_t ten_at_0[10] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const uint8_t ten_at_2[10] = { 2, 2, 2, 2, 2, 2, 2, 2, 2, 2 };

    assert(hblank_start(OBJ, 0, ten_at_0, 10) == 316);
    assert(hblank_start(OBJ, 0, ten_at_2, 10) == 312);

    /* Sprites a tile apart each pay their own. */
    static const uint8_t apart_0[10] = { 0, 8, 16, 24, 32, 40, 48, 56, 64, 72 };
    static const uint8_t apart_4[10] = { 4, 12, 20, 28, 36, 44, 52, 60, 68, 76 };
    static const uint8_t two_apart[2] = { 0, 8 };

    assert(hblank_start(OBJ, 0, apart_0, 10) == 360);
    assert(hblank_start(OBJ, 0, apart_4, 10) == 320);
    assert(hblank_start(OBJ, 0, two_apart, 2) == 272);

    /* The alignment uses X + SCX, except at X = 0, which always costs 11
     * (the gbmicrotest ppu_spritex_vs_scx table). */
    static const uint8_t x1[] = { 1 };

    assert(hblank_start(OBJ, 3, x1, 1) == 260);
    assert(hblank_start(OBJ, 3, x0, 1) == 264);

    /* Sprites past the right edge cost nothing, and a disabled OBJ layer
     * none either. */
    static const uint8_t off_right[] = { 168 };

    assert(hblank_start(OBJ, 0, off_right, 1) == 252);
    assert(hblank_start(NO_OBJ, 0, x0, 1) == 252);

    /* Only ten sprites are looked at per line. */
    static const uint8_t eleven[11] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };

    assert(hblank_start(OBJ, 0, eleven, 11) == 316);
}

/*
 * The first M-cycle that finds the HBlank interrupt requested, as 4 times its
 * number, on line 0 or 1 after the LCD is switched on. The interrupt comes at
 * dot 252 + SCX mod 8 of both, but the M-cycles end 2 dots apart. The groups
 * are those of the gbmicrotest int_hblank_incs_scx* ROMs for line 0 and
 * hblank_int_scx* for line 1.
 */
static void test_hblank_interrupt_cycle_after_lcd_on(void)
{
    static const unsigned expected[2][8] = {
        { 252, 256, 256, 256, 256, 260, 260, 260 },
        { 252, 252, 252, 256, 256, 256, 256, 260 }
    };

    for (uint8_t ly = 0; ly < 2; ly++) {
        for (uint8_t scx = 0; scx < 8; scx++) {
            setup_quiet();
            ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
            ppu_write(&ppu, PPU_SCX_ADDRESS, scx);
            ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);

            while (ppu.ly != ly || mode() != PPU_MODE_DRAWING) {
                run(4);
            }

            ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
            clear_irqs();

            while (!irq(INTERRUPT_LCD_STAT)) {
                run(4);
            }

            assert(ppu.line_dot / 4 * 4 == expected[ly][scx]);
        }
    }
}

/*
 * The mode 3 length rule, as hardware measured it (Mooneye
 * intr_2_mode0_timing_sprites, the gbmicrotest win and ppu_sprite0 ROMs):
 * 172 dots, plus SCX mod 8, plus 6 when the window starts on the line, and
 * with the OBJ layer on, plus the stall of each of the first ten
 * sprites on the line, taken in drawing order (lower X first, then OAM
 * order): 6 for X below 168, and max(0, 5 - (X + SCX) mod 8) more for the
 * first sprite over each 8-pixel column of the picture, where X = 0 counts as
 * X + SCX mod 8 = 0 (the gbmicrotest ppu_spritex_vs_scx table). The columns
 * are those of the tile, background or window, under the sprite's first pixel
 * (Pan Docs, "OBJ penalty algorithm"), so from the pixel the window starts at
 * they are counted from there. `window_x` is that pixel in OAM X units, or 0
 * when the window does not start on the line, which it does not for WX 166 on
 * a DMG (the next line begins with it, but its tiles are where the background's
 * would be).
 */
static unsigned mode3_length_rule(uint8_t scx, bool obj, unsigned window_x,
                                  const uint8_t *xs, size_t count)
{
    unsigned dots = 172 + (scx & 7u) + (window_x > 0 ? 6u : 0u);

    if (!obj) {
        return dots;
    }

    uint8_t sorted[10];
    size_t n = count < 10 ? count : 10;

    for (size_t i = 0; i < n; i++) {
        size_t j = i;

        while (j > 0 && sorted[j - 1] > xs[i]) {
            sorted[j] = sorted[j - 1];
            j--;
        }

        sorted[j] = xs[i];
    }

    enum { WINDOW_COLUMNS = 1024 };     /* past any background column */
    unsigned previous_column = UINT32_MAX;

    for (size_t i = 0; i < n; i++) {
        if (sorted[i] >= 168) {
            continue;
        }

        /* X = 0 is reached before the SCX pixels are dropped. */
        unsigned offset = sorted[i] == 0 ? (scx & ~7u) : sorted[i] + (unsigned)scx;

        if (window_x > 0 && sorted[i] >= window_x) {
            offset = WINDOW_COLUMNS * 8 + sorted[i] - window_x;
        }

        dots += 6;

        if (offset / 8 != previous_column) {
            previous_column = offset / 8;
            dots += offset % 8 < 5 ? 5 - offset % 8 : 0;
        }
    }

    return dots;
}

/* Steps one dot at a time until line `ly` is in HBlank after drawing, and
 * returns the exact dot of the line where drawing ended. STAT reads mode 0
 * from the dot before. */
static unsigned drawing_end_on_line(uint8_t ly)
{
    while (ppu.ly != ly || mode() != PPU_MODE_DRAWING) {
        ppu_step(&ppu, 1);
    }

    while (mode() == PPU_MODE_DRAWING) {
        ppu_step(&ppu, 1);
    }

    assert(ppu.mode == PPU_MODE_DRAWING);
    ppu_step(&ppu, 1);
    assert(ppu.mode == PPU_MODE_HBLANK);

    return ppu.line_dot;
}

/*
 * Sweeps SCX, the OBJ layer, the window and many sprite layouts, and checks
 * the exact dot drawing ends on the first line after the LCD is switched on
 * and on the normal line after it. The layouts come from a fixed generator
 * and include X 0 to 7, X past the right edge, sprites sharing a column and
 * more than ten on the line.
 */
static void test_mode3_length_rule(void)
{
    enum { LAYOUTS = 48 };
    static const uint8_t window_xs[] = { 0, 7, 12, 50, 166, 167 };
    uint32_t seed = 12345;

    for (unsigned layout = 0; layout < LAYOUTS; layout++) {
        uint8_t xs[12];
        size_t count = layout % 13;

        for (size_t i = 0; i < count; i++) {
            seed = seed * 1103515245u + 12345u;

            /* Half the layouts crowd the left edge and share columns. */
            xs[i] = (uint8_t)(layout % 2 == 0 ? (seed >> 16) % 176
                                              : (seed >> 16) % 24);
        }

        for (uint8_t scx = 0; scx < 16; scx++) {
            for (unsigned obj = 0; obj < 2; obj++) {
                for (size_t w = 0; w <= sizeof(window_xs); w++) {
                    bool window_on = w < sizeof(window_xs);
                    uint8_t wx = window_on ? window_xs[w] : 0;
                    uint8_t lcdc = (uint8_t)(0x91 | (obj ? 0x02 : 0) |
                                             (window_on ? 0x20 : 0));
                    unsigned window_x = window_on && wx < 166 ? wx + 1u : 0;
                    unsigned expected = 80 + mode3_length_rule(
                        scx, obj != 0, window_x, xs, count);

                    /* The first line after LCD on has no sprites. */
                    unsigned first = 80 + mode3_length_rule(
                        scx, false, window_x, xs, count);

                    /* WX 0 with a fine scroll starts the window 1 dot
                     * later (mealybug m3_window_timing_wx_0). */
                    if (window_on && wx == 0 && (scx & 7) != 0) {
                        expected++;
                        first++;
                    }

                    setup_quiet();
                    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
                    ppu_write(&ppu, PPU_SCX_ADDRESS, scx);
                    ppu_write(&ppu, PPU_WY_ADDRESS, 0);
                    ppu_write(&ppu, PPU_WX_ADDRESS, wx);

                    /* Y 16 covers lines 0 to 7. */
                    for (size_t i = 0; i < count; i++) {
                        put_oam_sprite((unsigned)i, xs[i]);
                    }

                    ppu_write(&ppu, PPU_LCDC_ADDRESS, lcdc);

                    assert(drawing_end_on_line(0) == first);
                    assert(drawing_end_on_line(1) == expected);
                }
            }
        }
    }
}

/*
 * The OAM bug. OAM is 20 rows of four 16-bit words and the OAM scan reads
 * one row per M-cycle; the expected words are worked out bit by bit from
 * the hardware description, not from the code.
 */
static void set_oam_word(unsigned row, unsigned word, uint16_t value)
{
    unsigned index = row * 8 + word * 2;

    ppu_oam_dma_write(&ppu, (uint8_t)index, (uint8_t)(value & 0xFF));
    ppu_oam_dma_write(&ppu, (uint8_t)(index + 1), (uint8_t)(value >> 8));
}

/* Runs to dot `dot` of line `ly` in steps of 2 dots, the M-cycles of a CGB in
 * double speed. */
static void run_by_2_to(unsigned ly, unsigned dot)
{
    while (ppu.ly != ly || ppu.line_dot != dot) {
        ppu_step(&ppu, 2);
    }
}

/* As setup_quiet(), for the only console with double speed. */
static void setup_double_speed(void)
{
    setup_quiet();
    hardware = HARDWARE_CGB;
    speed.doubled = true;
}

static uint8_t stat_mode(void)
{
    return read(PPU_STAT_ADDRESS) & 0x03;
}

/*
 * An HBlank request is late when it comes in the second half of the M-cycle,
 * which in double speed is the last of its 2 dots. Drawing ends at dot 252 + SCX.
 * With steps of 4, SCX 0 to 3 leave 0, 3, 2 and 1 dots of the step after it.
 */
static void test_late_hblank_by_step(void)
{
    static const struct {
        unsigned step;
        uint8_t scx;
        bool late;
    } cases[] = {
        { 2, 0, true }, { 2, 1, false }, { 2, 2, true }, { 2, 3, false },
        { 4, 0, true }, { 4, 1, false }, { 4, 2, false }, { 4, 3, true }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        setup_quiet();

        if (cases[i].step == 2) {
            setup_double_speed();
        }

        ppu_write(&ppu, PPU_SCX_ADDRESS, cases[i].scx);
        ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
        clear_irqs();
        interrupts_begin_cycle(&interrupts);

        while (!irq(INTERRUPT_LCD_STAT)) {
            ppu_step(&ppu, cases[i].step);
        }

        assert(ppu.ly == 0);
        assert(ppu.line_dot >= 252u + cases[i].scx);
        assert(ppu.line_dot < 252u + cases[i].scx + cases[i].step);
        assert((interrupts.second_half != 0) == cases[i].late);
    }
}

/*
 * A write to IF still decides about what the PPU requests on the next dot, so
 * that is marked: SCX 3 at either speed, and nothing a dot sooner or later.
 */
static void test_request_in_the_first_dot(void)
{
    for (unsigned variant = 0; variant < 3 * 8; variant++) {
        uint8_t scx = variant % 8;
        bool doubled = variant >= 16;
        unsigned step = doubled ? 2 : 4;

        setup_quiet();
        hardware = variant < 8 ? HARDWARE_DMG : HARDWARE_CGB;
        speed.doubled = doubled;
        ppu_write(&ppu, PPU_SCX_ADDRESS, scx);

        /* To dot 82 of line 1: the M-cycles of a normal line start 2 dots in. */
        while (ppu.ly != 1 || ppu.line_dot != 82) {
            ppu_step(&ppu, 2);
        }

        ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
        ppu_step(&ppu, step);
        clear_irqs();

        while (!irq(INTERRUPT_LCD_STAT)) {
            interrupts_begin_cycle(&interrupts);
            ppu_step(&ppu, step);
        }

        unsigned into_cycle = (252u + scx - 82) % step;

        assert(interrupts.first_dot ==
               (into_cycle == 1 ? INTERRUPT_LCD_STAT : 0));
        interrupts_begin_cycle(&interrupts);
        assert(interrupts.first_dot == 0);
    }
}

/*
 * After drawing VRAM and OAM open when STAT reads mode 0: the dot before the
 * drawing's end at normal speed, and that dot itself in double speed.
 */
static void test_access_after_drawing(void)
{
    for (unsigned variant = 0; variant < 3 * 8; variant++) {
        uint8_t scx = variant % 8;
        bool doubled = variant >= 16;
        unsigned opens = 252u + scx - (doubled ? 0 : 1);

        setup_quiet();
        hardware = variant < 8 ? HARDWARE_DMG : HARDWARE_CGB;
        speed.doubled = doubled;
        ppu_write(&ppu, PPU_SCX_ADDRESS, scx);

        while (ppu.ly != 1 || ppu.line_dot != 240) {
            ppu_step(&ppu, 1);
        }

        for (unsigned dot = 240; dot < 270; dot++) {
            bool open = dot >= opens;
            Access a = access_now();

            assert(ppu.line_dot == dot);
            assert(stat_mode() ==
                   (open ? PPU_MODE_HBLANK : PPU_MODE_DRAWING));
            assert(a.vram_read == open && a.vram_write == open);
            assert(a.oam_read == open && a.oam_write == open);
            ppu_step(&ppu, 1);
        }
    }
}

/*
 * On a CGB the other requests are in the half of the M-cycle that the dot of
 * their event is in, wherever the PPU is in the M-cycle. On a DMG the mode 2
 * pulse is always late, and VBlank and LYC never are.
 */
static void test_half_of_the_cycle_by_dot(void)
{
    static const struct {
        uint8_t stat;
        uint8_t lyc;
        uint8_t source;
        uint8_t from_line;      /* where the wait begins */
        uint16_t dot;           /* of the event, from the start of that line */
        bool late_on_dmg;
    } cases[] = {
        { 0x00, 0xFF, INTERRUPT_VBLANK, 143, 456, false },
        { PPU_STAT_VBLANK_INTERRUPT, 0xFF, INTERRUPT_LCD_STAT, 143, 456, false },
        { PPU_STAT_LYC_INTERRUPT, 6, INTERRUPT_LCD_STAT, 5, 456, false },
        { PPU_STAT_LYC_INTERRUPT, 0, INTERRUPT_LCD_STAT, 152, 464, false },
        { PPU_STAT_OAM_INTERRUPT, 0xFF, INTERRUPT_LCD_STAT, 5, 454, true }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (unsigned variant = 0; variant < 10; variant++) {
            /* 0-3 a DMG, 4-7 a CGB, 8-9 a CGB in double speed. */
            unsigned step = variant < 8 ? 4 : 2;
            unsigned start = 4 + variant % step;

            setup_quiet();
            hardware = variant < 4 ? HARDWARE_DMG : HARDWARE_CGB;
            speed.doubled = variant >= 8;

            while (ppu.ly != cases[i].from_line || ppu.line_dot != start) {
                ppu_step(&ppu, 1);
            }

            ppu_write(&ppu, PPU_LYC_ADDRESS, cases[i].lyc);
            ppu_write(&ppu, PPU_STAT_ADDRESS, cases[i].stat);
            ppu_step(&ppu, step);
            clear_irqs();

            unsigned dot = start + step;

            while (!irq(cases[i].source)) {
                interrupts_begin_cycle(&interrupts);
                ppu_step(&ppu, step);
                dot += step;
                assert(dot < 468);
            }

            unsigned ago = dot - cases[i].dot;

            assert(ago < step);
            assert(((interrupts.second_half & cases[i].source) != 0) ==
                   (variant < 4 ? cases[i].late_on_dmg : ago < step / 2));
        }
    }
}

/* The pulse of line 0, whose dots begin again before the request. */
static void test_half_of_the_cycle_on_line_0(void)
{
    for (unsigned start = 0; start < 4; start++) {
        setup_quiet();
        hardware = HARDWARE_CGB;

        while (ppu.ly != 153 || ppu.line_dot != 20 + start) {
            ppu_step(&ppu, 1);
        }

        ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
        ppu_step(&ppu, 4);
        clear_irqs();

        while (!irq(INTERRUPT_LCD_STAT)) {
            interrupts_begin_cycle(&interrupts);
            ppu_step(&ppu, 4);
        }

        assert(ppu.ly == 0 && ppu.line_dot == start);
        assert((interrupts.second_half != 0) == (start < 2));
    }
}

/*
 * In double speed the CPU sees a line from dot 0 on in steps of 2. What comes
 * before a line comes in its last M-cycle, from dot 454 (AGE spsw-mode0 and
 * stat-mode-window-ds, gambatte's lycint_ly_ds_*). Memory is not closed before
 * the scan or the drawing itself (gambatte's preread_ds_*).
 */
static void test_line_in_double_speed(void)
{
    setup_double_speed();
    ppu_write(&ppu, PPU_SCX_ADDRESS, 0);

    run_by_2_to(1, 76);
    ppu_write(&ppu, PPU_OAM_START, 0x12);       /* still closed */
    assert(ppu.oam[0] != 0x12);
    run_by_2_to(1, 78);
    ppu_write(&ppu, PPU_OAM_START, 0x34);       /* no gap as on a DMG */
    assert(ppu.oam[0] != 0x34);
    assert(stat_mode() == PPU_MODE_OAM_SCAN);
    assert(read(PPU_VRAM_START) != 0xFF);
    run_by_2_to(1, 80);
    assert(stat_mode() == PPU_MODE_DRAWING);
    assert(read(PPU_VRAM_START) == 0xFF);
    run_by_2_to(1, 250);
    assert(stat_mode() == PPU_MODE_DRAWING);
    run_by_2_to(1, 252);
    assert(stat_mode() == PPU_MODE_HBLANK);

    ppu_write(&ppu, PPU_STAT_ADDRESS, PPU_STAT_OAM_INTERRUPT);
    clear_irqs();
    run_by_2_to(1, 452);
    assert(read(PPU_LY_ADDRESS) == 1);
    assert(read(PPU_OAM_START) != 0xFF);
    assert(!irq(INTERRUPT_LCD_STAT));
    run_by_2_to(1, 454);
    assert(read(PPU_LY_ADDRESS) == 2);
    assert(read(PPU_OAM_START) != 0xFF);
    assert(irq(INTERRUPT_LCD_STAT));
    run_by_2_to(2, 0);
    assert(read(PPU_OAM_START) == 0xFF);

    run_by_2_to(143, 454);
    assert(!irq(INTERRUPT_VBLANK));
    ppu_step(&ppu, 2);
    assert(irq(INTERRUPT_VBLANK));
    assert(ppu.ly == 144 && ppu.line_dot == 0);
}

/* One dot out of step with the CPU, as after two switches, OAM is closed in the
 * line's last M-cycle (gambatte's preread_ds_lcdoffset1_*). */
static void test_oam_read_a_dot_off(void)
{
    setup_double_speed();
    run_by_2_to(1, 0);
    ppu_step(&ppu, 1);
    run_by_2_to(1, 453);
    assert(read(PPU_OAM_START) != 0xFF);
    run_by_2_to(1, 455);
    assert(read(PPU_OAM_START) == 0xFF);
}

/* The mode reads 0 from the HBlank condition's own dot, not a dot early as at
 * normal speed: with SCX 1 drawing ends at 253, which dot 252 does not show
 * (AGE stat-mode-sprites-ds, gambatte's sprites/.._m3stat_ds_*). */
static void test_mode_0_in_double_speed(void)
{
    setup_double_speed();
    ppu_write(&ppu, PPU_SCX_ADDRESS, 1);
    run_by_2_to(1, 252);
    assert(stat_mode() == PPU_MODE_DRAWING);
    run_by_2_to(1, 254);
    assert(stat_mode() == PPU_MODE_HBLANK);
}

/* Line 153 compares 153 until dot 7, nothing at dot 7, then 0. It reads as mode
 * 1 to its end (gambatte's ly0/lycint152_lyc153flag_ds_*, _ly0stat_ds_*). */
static void test_frame_end_in_double_speed(void)
{
    setup_double_speed();
    ppu_write(&ppu, PPU_LYC_ADDRESS, 153);
    run_by_2_to(153, 6);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);
    run_by_2_to(153, 8);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    ppu_step(&ppu, 2);
    ppu_write(&ppu, PPU_LYC_ADDRESS, 0);
    run_by_2_to(152, 0);
    run_by_2_to(153, 6);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) == 0);
    run_by_2_to(153, 8);
    assert((read(PPU_STAT_ADDRESS) & PPU_STAT_LYC_FLAG) != 0);

    run_by_2_to(153, 454);
    assert(stat_mode() == PPU_MODE_VBLANK);
    run_by_2_to(0, 0);
    assert(stat_mode() == PPU_MODE_OAM_SCAN);
}

/* The line after the LCD comes on is 454 dots long. */
static void test_first_line_in_double_speed(void)
{
    setup_double_speed();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);

    for (unsigned dots = 0; dots < 452; dots += 2) {
        ppu_step(&ppu, 2);
    }

    assert(ppu.ly == 0);
    ppu_step(&ppu, 2);
    assert(ppu.ly == 1 && ppu.line_dot == 0);
}

static uint16_t oam_word(unsigned row, unsigned word)
{
    unsigned index = row * 8 + word * 2;

    return (uint16_t)(ppu.oam[index] | (ppu.oam[index + 1] << 8));
}

/*
 * Fills OAM with distinct bytes and stops at the M-cycle of line 1's OAM
 * scan in which an access corrupts `row` (1-19). That is the M-cycle before
 * the one that reads it: Blargg's 4-scanline_timing corrupts from the
 * scan's first M-cycle to its 19th and not in its last.
 */
static void stop_at_scan_row(unsigned row)
{
    assert(row >= 1 && row <= 19);
    setup_quiet();
    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);

    for (unsigned i = 0; i < PPU_OAM_SIZE; i++) {
        ppu_oam_dma_write(&ppu, (uint8_t)i, (uint8_t)(i * 7 + 3));
    }

    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);

    while (ppu.ly != 1 || ppu.line_dot != 0) {
        ppu_step(&ppu, 1);
    }

    assert(ppu.mode == PPU_MODE_OAM_SCAN);
    run((row - 1) * 4);
}

/* True when every OAM byte outside rows first..last is as in `before`. */
static bool oam_unchanged_outside(const uint8_t *before, unsigned first,
                                  unsigned last)
{
    for (unsigned i = 0; i < PPU_OAM_SIZE; i++) {
        if ((i / 8 < first || i / 8 > last) && ppu.oam[i] != before[i]) {
            return false;
        }
    }

    return true;
}

/*
 * A write corrupts the row being read: word 0 becomes, bit by bit, a | b
 * where c is 1 and a & b where c is 0 (a = its word 0, b and c = words 0
 * and 2 of the row before), and words 1-3 are copied from the row before.
 */
static void test_oam_bug_write(void)
{
    uint8_t before[PPU_OAM_SIZE];

    stop_at_scan_row(5);
    set_oam_word(4, 0, 0xAAAA);
    set_oam_word(4, 1, 0x1111);
    set_oam_word(4, 2, 0xF0F0);
    set_oam_word(4, 3, 0x2222);
    set_oam_word(5, 0, 0xCCCC);
    memcpy(before, ppu.oam, sizeof(before));

    ppu_oam_bug(&ppu, PPU_OAM_BUG_WRITE);

    assert(oam_word(5, 0) == 0xE8E8);
    assert(oam_word(5, 1) == 0x1111);
    assert(oam_word(5, 2) == 0xF0F0);
    assert(oam_word(5, 3) == 0x2222);
    assert(oam_unchanged_outside(before, 5, 5));
}

/* A read is the same with word 0 = b | (a & c). */
static void test_oam_bug_read(void)
{
    uint8_t before[PPU_OAM_SIZE];

    stop_at_scan_row(5);
    set_oam_word(4, 0, 0xAAAA);
    set_oam_word(4, 1, 0x1111);
    set_oam_word(4, 2, 0xF0F0);
    set_oam_word(4, 3, 0x2222);
    set_oam_word(5, 0, 0xCCCC);
    memcpy(before, ppu.oam, sizeof(before));

    ppu_oam_bug(&ppu, PPU_OAM_BUG_READ);

    assert(oam_word(5, 0) == 0xEAEA);
    assert(oam_word(5, 1) == 0x1111);
    assert(oam_word(5, 2) == 0xF0F0);
    assert(oam_word(5, 3) == 0x2222);
    assert(oam_unchanged_outside(before, 5, 5));
}

/*
 * A read and an increment in the same M-cycle, reading row 6: word 0 of
 * row 5 becomes, bit by bit, a | c | d where b is 1 and a & c & d where b
 * is 0 (a = word 0 of row 4, b = word 0 of row 5, c = word 0 of row 6,
 * d = word 2 of row 5), and row 5 is copied over rows 4 and 6. The read
 * that follows then leaves row 6 as it is.
 */
static void test_oam_bug_read_increase(void)
{
    uint8_t before[PPU_OAM_SIZE];

    stop_at_scan_row(6);
    set_oam_word(4, 0, 0x8C8C);
    set_oam_word(5, 0, 0x5555);
    set_oam_word(5, 1, 0x1111);
    set_oam_word(5, 2, 0x8383);
    set_oam_word(5, 3, 0x2222);
    set_oam_word(6, 0, 0xB0B0);
    memcpy(before, ppu.oam, sizeof(before));

    ppu_oam_bug(&ppu, PPU_OAM_BUG_READ_INCREASE);

    for (unsigned row = 4; row <= 6; row++) {
        assert(oam_word(row, 0) == 0x9595);
        assert(oam_word(row, 1) == 0x1111);
        assert(oam_word(row, 2) == 0x8383);
        assert(oam_word(row, 3) == 0x2222);
    }

    assert(oam_unchanged_outside(before, 4, 6));
}

/*
 * The scan's last M-cycle corrupts nothing, nor does anything outside the
 * OAM scan. A read and increment while reading row 3 or the last row is a
 * plain read.
 */
static void test_oam_bug_limits(void)
{
    uint8_t before[PPU_OAM_SIZE];

    stop_at_scan_row(19);
    run(4);     /* dot 76, the scan's last M-cycle */
    assert(ppu.mode == PPU_MODE_OAM_SCAN);
    memcpy(before, ppu.oam, sizeof(before));
    ppu_oam_bug(&ppu, PPU_OAM_BUG_WRITE);
    assert(memcmp(before, ppu.oam, sizeof(before)) == 0);

    run(80);    /* drawing */
    ppu_oam_bug(&ppu, PPU_OAM_BUG_WRITE);
    assert(memcmp(before, ppu.oam, sizeof(before)) == 0);

    run(LINE - 156 - 4);    /* HBlank, the line's last M-cycle */
    assert(ppu.mode == PPU_MODE_HBLANK);
    ppu_oam_bug(&ppu, PPU_OAM_BUG_WRITE);
    assert(memcmp(before, ppu.oam, sizeof(before)) == 0);

    /* VBlank, at the dot that would read row 5 on a visible line. */
    while (ppu.ly != 144 || ppu.line_dot != 20) {
        ppu_step(&ppu, 1);
    }

    assert(ppu.mode == PPU_MODE_VBLANK);
    ppu_oam_bug(&ppu, PPU_OAM_BUG_WRITE);
    assert(memcmp(before, ppu.oam, sizeof(before)) == 0);

    ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
    ppu_oam_bug(&ppu, PPU_OAM_BUG_WRITE);
    assert(memcmp(before, ppu.oam, sizeof(before)) == 0);

    static const unsigned plain_rows[] = { 3, 19 };

    for (size_t i = 0; i < sizeof(plain_rows) / sizeof(plain_rows[0]); i++) {
        unsigned row = plain_rows[i];

        stop_at_scan_row(row);
        set_oam_word(row - 1, 0, 0xAAAA);
        set_oam_word(row - 1, 2, 0xF0F0);
        set_oam_word(row, 0, 0xCCCC);
        memcpy(before, ppu.oam, sizeof(before));

        ppu_oam_bug(&ppu, PPU_OAM_BUG_READ_INCREASE);

        assert(oam_word(row, 0) == 0xEAEA);
        assert(oam_word(row, 2) == 0xF0F0);
        assert(oam_unchanged_outside(before, row, row));
    }
}

/*
 * A write that OAM still takes while the scan already has its first row: row 0
 * gets words 1 to 3 of the row written to, and each bit of word 0 is the one
 * that most of word 0 of either row and the word written to have.
 */
static void test_oam_write_before_a_line(void)
{
    /* The dot, whether row 0 changes, for a write to row 3, word 3. */
    static const struct {
        uint8_t ly;
        uint16_t dot;
        bool hit;
    } cases[] = {
        { 1, 450, false },
        { 1, 454, true },
        { 142, 454, true },
        { 143, 454, false },    /* no scan follows */
        { 144, 454, false },
        { 153, 450, false },
        { 153, 454, true }
    };
    uint8_t before[PPU_OAM_SIZE];

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        for (int cgb = 0; cgb <= 1; cgb++) {
            setup();
            run_by_2_to(cases[i].ly, cases[i].dot);
            set_oam_word(0, 0, 0xCCCC);
            set_oam_word(0, 3, 0x7777);
            set_oam_word(3, 0, 0xAAAA);
            set_oam_word(3, 1, 0x1111);
            set_oam_word(3, 2, 0x2222);
            set_oam_word(3, 3, 0xF055);
            memcpy(before, ppu.oam, sizeof(before));
            hardware = cgb ? HARDWARE_CGB : HARDWARE_DMG;

            ppu_write(&ppu, PPU_OAM_START + 3 * 8 + 6, 0xF0);

            hardware = HARDWARE_DMG;

            if (cases[i].hit && !cgb) {
                assert(oam_word(3, 3) == 0xF0F0);
                assert(oam_word(0, 0) == 0xE8E8);
                assert(oam_word(0, 1) == 0x1111);
                assert(oam_word(0, 2) == 0x2222);
                assert(oam_word(0, 3) == 0xF0F0);
                before[3 * 8 + 6] = 0xF0;
                assert(oam_unchanged_outside(before, 0, 0));
            } else {
                assert(memcmp(before, ppu.oam, 8) == 0);
            }
        }
    }

    /* A write to row 0 itself changes only its byte. */
    setup();
    run_by_2_to(1, 454);
    set_oam_word(0, 0, 0xCCCC);
    set_oam_word(0, 1, 0x1111);
    memcpy(before, ppu.oam, sizeof(before));
    ppu_write(&ppu, PPU_OAM_START + 2, 0x81);
    before[2] = 0x81;
    assert(memcmp(before, ppu.oam, sizeof(before)) == 0);
}

static void test_register_access(void)
{
    setup();

    /* Only STAT bits 3-6 are writable; bit 7 reads as 1. */
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0xFF);
    assert((read(PPU_STAT_ADDRESS) & 0xF8) == (0x80 | 0x78));
    ppu_write(&ppu, PPU_STAT_ADDRESS, 0x00);
    assert((read(PPU_STAT_ADDRESS) & 0xF8) == 0x80);

    /* LY cannot be written. */
    ppu_write(&ppu, PPU_LY_ADDRESS, 77);
    assert(read(PPU_LY_ADDRESS) == 0);

    static const uint16_t plain[] = {
        PPU_SCY_ADDRESS, PPU_SCX_ADDRESS, PPU_LYC_ADDRESS, PPU_BGP_ADDRESS,
        PPU_OBP0_ADDRESS, PPU_OBP1_ADDRESS, PPU_WY_ADDRESS, PPU_WX_ADDRESS
    };

    for (size_t i = 0; i < sizeof(plain) / sizeof(plain[0]); i++) {
        ppu_write(&ppu, plain[i], (uint8_t)(0x40 + i));
        assert(read(plain[i]) == 0x40 + i);
    }
}

int main(void)
{
    test_reset_state();
    test_line_timing();
    test_frame_timing_and_vblank();
    test_lyc_flag_and_interrupt();
    test_stat_mode_interrupts();
    test_stat_interrupt_blocking();
    test_access_rules();
    test_access_windows();
    test_first_line_access();
    test_lcd_off_and_on();
    test_lyc_flag_across_lcd_off();
    test_lyc_flag_gap_at_line_change();
    test_mode2_interrupt_at_vblank_start();
    test_mode2_pulse();
    test_stat_write_glitch();
    test_first_line_after_lcd_on_has_no_hblank();
    test_line_153();
    test_boot_phase();
    test_window_lengthens_mode3();
    test_late_requests();
    test_mode3_length();
    test_hblank_interrupt_cycle_after_lcd_on();
    test_mode3_length_rule();
    test_late_hblank_by_step();
    test_request_in_the_first_dot();
    test_access_after_drawing();
    test_half_of_the_cycle_by_dot();
    test_half_of_the_cycle_on_line_0();
    test_line_in_double_speed();
    test_oam_read_a_dot_off();
    test_mode_0_in_double_speed();
    test_frame_end_in_double_speed();
    test_first_line_in_double_speed();
    test_oam_bug_write();
    test_oam_bug_read();
    test_oam_bug_read_increase();
    test_oam_bug_limits();
    test_oam_write_before_a_line();
    test_register_access();

    printf("PPU timing tests passed!\n");

    return 0;
}
