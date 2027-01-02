#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <ppu.h>

#include "ppu_internal.h"

enum {
    OAM_SCAN_END_DOT = 80,

    /* The OAM scan reads a row in this many dots, whatever the CPU's speed. */
    OAM_ROW_DOTS = 4,
    OAM_SPRITE_DOTS = OAM_ROW_DOTS / 2,

    /* A position the scan could not read. No line has a sprite there. */
    OAM_HELD_BYTE = 0xFF,

    FIRST_VBLANK_LINE = 144,

    /*
     * The first line after the LCD is switched on is this much shorter than
     * the others. It starts on an M-cycle boundary, so every later line starts
     * 2 dots into an M-cycle, the alignment the boot ROM leaves too (see
     * ppu_enter_boot_phase). The gbmicrotest ROMs that time HBlank on that
     * line (int_hblank_*) and on the next (hblank_int_scx*) show it: SCX
     * 0 | 1-4 | 5-7 end in the same M-cycle on one, 0-2 | 3-6 | 7 on the other.
     */
    LCD_ON_LINE_SHORTFALL = 2,

    /*
     * A palette write is seen by the pixel 1 dot before the write's M-cycle
     * begins, and for that dot reads as the old and the new value ORed; LCDC,
     * SCX, SCY and WX take hold on the dot it begins, and the renderer reads
     * each at its own dot (see ppu_render.c).
     */
    PALETTE_WRITE_LEAD = 1,

    /*
     * The mode 2 pulse for the next line starts this long before a line ends,
     * at both speeds and also on the short line after the LCD is switched on.
     * That it is not with LY, 2 dots before it at normal speed, shows only
     * where the PPU is an odd number of dots off the CPU, after a speed switch
     * and back: gambatte's speedchange/speedchange2_*m2int_m3stat_scx[23]_2 and
     * lcd_offset/ ROMs. Its m2int_m3stat_lcdoffds_1 is for the short line.
     */
    OAM_PULSE_LEAD = 2,

    /*
     * The pulse ends at this dot of the line it announces, by the last STAT
     * write that still raises the interrupt (gambatte's m2enable/late_enable_*).
     * On a DMG that is so for line 0 alone, whose pulse begins with the line (a
     * write in its first M-cycle is too late there, even with the STAT write
     * glitch: m1/m1irq_late_enable_3, m2enable/late_enable_ly0_2); the others end
     * with the line before. Not at line 144 on a CGB, where it ends as VBlank
     * begins (m1/ly143_late_m2enable_*).
     */
    OAM_PULSE_END_DOT = 2,

    /*
     * A CGB's STAT interrupt compares LY with LYC on the dots of a line that
     * are a multiple of this. See ppu_step().
     */
    LYC_COMPARE_DOTS = 4,

    /* From this dot on line 153 it compares 0. */
    LINE_153_COMPARES_0_DOT = 8,

    /* The T-cycles of the CPU into its M-cycle at which the STAT interrupt gets
     * what was written to LYC, and on a CGB to STAT too. */
    STAT_WRITE_LANDS_AFTER = 2,

    /* HBlank ends for the STAT interrupt this early in double speed, before a
     * line that is drawn (gambatte's m0enable/late_enable_ds_2). */
    DOUBLE_SPEED_HBLANK_END_DOT = 455
};

/*
 * The dots at which the CPU sees things happen that the drawing does not
 * depend on. An event is seen by the first access at its dot or later, and
 * those marked "before the end" count back from the end of the line, which the
 * line after the LCD is switched on reaches 2 dots sooner.
 *
 * On a DMG an M-cycle ends 2 dots after a multiple of 4 (see
 * LCD_ON_LINE_SHORTFALL), so a dot here only says which M-cycle an event is
 * in: 4 before the end is met 2 before it, and dot 76 at 78. So it is on a CGB
 * that has not changed its speed. Each switch back to normal speed moves its
 * PPU by a dot against the CPU, though (see emulator_dots_lost()), and in
 * double speed an M-cycle is 2 dots, so there every dot can be told apart.
 */
typedef struct CpuViewDots {
    /* LY shows the next line, before the end. From ly_mixed until then it reads
     * as both numbers ANDed; 0 where no access can fall in between. */
    uint16_t ly_advance;
    uint16_t ly_mixed;

    /* LY reads 153 on line 153 before this dot, then 0. */
    uint16_t ly_153_end;

    /* The LYC flag is over, before the end; on line 153, the dot. */
    uint16_t lyc_flag_end;
    uint16_t lyc_153_flag_end;

    /* STAT reads mode 0 on line 153, before the end. */
    uint16_t vblank_end;

    /* STAT reads mode 2 for the line to come, before the end; 0 is never. */
    uint16_t scan_lead;

    /* STAT reads mode 3 from here. */
    uint16_t drawing_start;

    /* OAM is closed for the line to come, before the end; 0 is never. */
    uint16_t oam_read_blocked;
    uint16_t oam_write_blocked;

    /* OAM writes are open from here to the end of the scan. */
    uint16_t oam_write_open;

    /* OAM writes are closed on the line without a scan. */
    uint16_t oam_write_blocked_lcd_on;

    /* VRAM is closed. */
    uint16_t vram_read_blocked;
    uint16_t vram_write_blocked;

    /* STAT reads mode 0, and VRAM and OAM are open, this long before the HBlank
     * interrupt condition. */
    uint16_t hblank_lead;

    /* Palette memory is closed. A DMG has none. */
    uint16_t palettes_blocked;

    /* It stays closed this long after drawing. */
    uint16_t palettes_blocked_after;
} CpuViewDots;

/*
 * The hblank_lead of 1 is there because on the line where SCX 0-2 | 3-6 | 7
 * share the interrupt's M-cycle, 0-3 | 4-7 share the mode's (gbmicrotest
 * ppu_sprite0_*).
 *
 * A CGB's dots, by the gambatte ROMs that show them on a CPU CGB C. Those with
 * lcdoffset or offset1 to offset3 in the name have the PPU that many dots off
 * the CPU:
 *
 *   ly_advance         lcd_offset/..ly_count_*, enable_display/..ly_count_ds_*,
 *   and ly_mixed       lycint_ly/. AGE lcd-align-ly-cgbBC shows both, and that
 *                      LY is mixed for 2 dots at normal speed
 *   ly_153_end         lcd_offset/..ly_count_*, ly0/lycint152_ly153_*
 *   lyc_flag_end       lcd_offset/..m1stat_*, lycint_lycflag/, ly0/..lyc0flag_*
 *   lyc_153_flag_end   ly0/lycint152_lyc153flag_*, which leave 3 to 6 for normal
 *                      speed and 7 or 8 for double. Taken to be as far from the
 *                      dot the comparison changes at as lyc_flag_end is
 *   vblank_end,        lcd_offset/..m2stat_count_*, ly0/lycint152_ly0stat_*. In
 *   scan_lead          double speed line 153 never reads as mode 0
 *   drawing_start      lcd_offset/..m3stat_count_*
 *   oam_read_blocked   oam_access/preread_*
 *   oam_write_*        oam_access/prewrite_* and midwrite_*,
 *                      enable_display/ly0_late_oamw_*. That there is no gap
 *                      after the scan is known for normal speed only
 *   vram_*             vram_m3/preread_* and prewrite_*,
 *                      enable_display/ly0_late_vram*
 *   hblank_lead        AGE stat-mode-sprites-ds, sprites/..ds_*,
 *                      vram_m3/postread_scx*, oam_access/postread_scx*
 *   palettes_*         cgbpal_m3/ with m3start in the name and
 *                      enable_display/ly0_late_cgbp* for the first, cgbpal_m3end*
 *                      for the second. SameBoy closes them a few dots off
 *                      drawing's ends as well
 */
static const CpuViewDots dmg_view_dots = {
    .ly_advance = 4,
    .ly_mixed = 0,
    .ly_153_end = 0,
    .lyc_flag_end = 4,
    .lyc_153_flag_end = 4,
    .vblank_end = 4,
    .scan_lead = 0,
    .drawing_start = OAM_SCAN_END_DOT,
    .oam_read_blocked = 4,
    .oam_write_blocked = 0,
    .oam_write_open = 76,
    .oam_write_blocked_lcd_on = OAM_SCAN_END_DOT,
    .vram_read_blocked = 76,
    .vram_write_blocked = OAM_SCAN_END_DOT,
    .hblank_lead = 1,
    .palettes_blocked = 0,
    .palettes_blocked_after = 0
};

/* By whether the CPU runs at double speed. */
static const CpuViewDots cgb_view_dots[2] = {
    {
        .ly_advance = 2,
        .ly_mixed = 4,
        .ly_153_end = 2,
        .lyc_flag_end = 2,
        .lyc_153_flag_end = 6,
        .vblank_end = 2,
        .scan_lead = 1,
        .drawing_start = 79,
        .oam_read_blocked = 2,
        .oam_write_blocked = 2,
        .oam_write_open = OAM_SCAN_END_DOT,
        .oam_write_blocked_lcd_on = 78,
        .vram_read_blocked = 81,
        .vram_write_blocked = 81,
        .hblank_lead = 1,
        .palettes_blocked = 82,
        .palettes_blocked_after = 3
    },
    {
        .ly_advance = 2,
        .ly_mixed = 3,
        .ly_153_end = 3,
        .lyc_flag_end = 1,
        .lyc_153_flag_end = 7,
        .vblank_end = 0,
        .scan_lead = 1,
        .drawing_start = 79,
        .oam_read_blocked = 1,
        .oam_write_blocked = 2,
        .oam_write_open = OAM_SCAN_END_DOT,
        .oam_write_blocked_lcd_on = 78,
        .vram_read_blocked = OAM_SCAN_END_DOT,
        .vram_write_blocked = OAM_SCAN_END_DOT,
        .hblank_lead = 0,
        .palettes_blocked = 81,
        .palettes_blocked_after = 2
    }
};

enum {
    /* Nothing the end of a line brings comes sooner than this before it. */
    LINE_END_DOTS = 4
};

/*
 * The CGB's palette and sprite priority registers. A DMG has none of them:
 * they read FF and ignore writes. Sources, by the names used below:
 *
 *   Pan Docs  gbdev.io/pandocs, "Palettes" and "CGB Registers"
 *   Mooneye   misc/boot_hwio-C and misc/bits/unused_hwio-C of the Mooneye
 *             test suite, checked on real consoles. Their ROMs have no CGB
 *             flag, so they show compatibility mode only
 *   SameBoy   the emulator, Core/memory.c
 *
 *                CGB mode                      compatibility mode
 *   BCPS, OCPS   40 | bit 7 and the index      the same
 *   BCPD, OCPD   the byte at the index         FF, writes do nothing
 *   OPRI         FE | bit 0                    FF, writes do nothing
 */
enum {
    PALETTE_INDEX_BITS = 0x3F,
    PALETTE_INDEX_UNUSED_BIT = 0x40,
    PALETTE_INDEX_INCREMENT = 0x80,
    OPRI_UNUSED_BITS = 0xFE,

    /* Every channel at its highest, so white. */
    RGB555_WHITE = 0x7FFF
};

/* The dots of the console, at the speed the CPU runs at. */
static const CpuViewDots *ppu_cpu_view(const Ppu *ppu)
{
    return hardware_is_cgb(*ppu->hardware)
        ? &cgb_view_dots[ppu->speed->doubled] : &dmg_view_dots;
}

/* How many dots the current line lasts. */
static unsigned ppu_line_dots(const Ppu *ppu)
{
    return ppu->lcd_on_line ? PPU_DOTS_PER_LINE - LCD_ON_LINE_SHORTFALL
                            : PPU_DOTS_PER_LINE;
}

/* Whether the line ends in `dots` or fewer. */
static bool ppu_line_ends_within(const Ppu *ppu, unsigned dots)
{
    return ppu->line_dot + dots >= ppu_line_dots(ppu);
}

/* Where a VRAM address is in the bank VBK selects. */
static size_t ppu_vram_index(const Ppu *ppu, uint16_t address)
{
    return (size_t)ppu->vbk * PPU_VRAM_SIZE + (address - PPU_VRAM_START);
}

static bool ppu_lcd_on(const Ppu *ppu)
{
    return (ppu->lcdc & PPU_LCDC_LCD_ENABLE) != 0;
}

/* False after the last visible line, until the frame restarts. */
static bool ppu_next_line_is_visible(const Ppu *ppu)
{
    return ppu->ly + 1 < FIRST_VBLANK_LINE ||
           ppu->ly == PPU_LINES_PER_FRAME - 1;
}

/*
 * Whether the line after this one is announced by a mode 2 pulse in the last
 * M-cycle of this one: every visible line is, and so is line 144, where
 * VBlank begins. Line 0 is not: its pulse comes with the line itself.
 */
static bool ppu_next_line_has_oam_interrupt(const Ppu *ppu)
{
    return ppu->ly + 1 <= FIRST_VBLANK_LINE;
}

/* LY as the CPU sees it, which moves on before the line ends. Line 153 shows its
 * own number for its first dots at most, and 0 to its end. */
static uint8_t ppu_visible_ly(const Ppu *ppu)
{
    const CpuViewDots *view = ppu_cpu_view(ppu);
    unsigned next = ppu->ly + 1u;

    if (ppu->ly == PPU_LINES_PER_FRAME - 1) {
        return ppu->line_dot < view->ly_153_end ? ppu->ly : 0;
    }

    if (ppu_line_ends_within(ppu, view->ly_advance)) {
        return (uint8_t)next;
    }

    return ppu_line_ends_within(ppu, view->ly_mixed)
        ? (uint8_t)(ppu->ly & next) : ppu->ly;
}

/*
 * The LY the LYC flag compares. It is LY, but the line's own number until the
 * flag ends, and on line 153 first 153, then nothing (see ly153_stage) and from
 * dot 8 on 0.
 */
static uint8_t ppu_compared_ly(const Ppu *ppu)
{
    if (ppu->ly == PPU_LINES_PER_FRAME - 1) {
        return ppu->ly153_stage == 0 ? ppu->ly : 0;
    }

    return ppu->lyc_flag_over ? (uint8_t)(ppu->ly + 1) : ppu->ly;
}

/*
 * Whether the CPU finds the line drawn while the PPU is still at it: STAT reads
 * mode 0, and VRAM and OAM are open.
 */
static bool ppu_drawing_looks_over(const Ppu *ppu)
{
    return ppu->line_dot + ppu_cpu_view(ppu)->hblank_lead >=
           ppu->drawing_end_dot;
}

/*
 * The mode bits STAT reads. They are the mode, but for a few dots around some
 * of its changes: see CpuViewDots.
 */
static unsigned ppu_stat_mode(const Ppu *ppu)
{
    const CpuViewDots *view = ppu_cpu_view(ppu);

    if (!ppu_lcd_on(ppu)) {
        return PPU_MODE_HBLANK;
    }

    switch (ppu->mode) {
        case PPU_MODE_OAM_SCAN:
            return ppu->line_dot >= view->drawing_start ? PPU_MODE_DRAWING
                                                        : PPU_MODE_OAM_SCAN;

        case PPU_MODE_DRAWING:
            return ppu_drawing_looks_over(ppu) ? PPU_MODE_HBLANK
                                               : PPU_MODE_DRAWING;

        default:
            break;
    }

    if (ppu_next_line_is_visible(ppu) &&
        ppu_line_ends_within(ppu, view->scan_lead)) {
        return PPU_MODE_OAM_SCAN;
    }

    if (ppu->ly == PPU_LINES_PER_FRAME - 1 &&
        ppu_line_ends_within(ppu, view->vblank_end)) {
        return PPU_MODE_HBLANK;
    }

    return ppu->mode;
}

/*
 * When the CPU can reach VRAM and OAM. Reads and writes differ slightly. The
 * dots are a DMG's, as the Mooneye lcdon timing tables show them; a CGB's are
 * in CpuViewDots.
 *
 *   OAM reads    blocked from 4 dots before the line, through the scan and
 *                drawing
 *   OAM writes   blocked during the scan except its last cycle, and
 *                during drawing. One in the 4 dots before the line changes
 *                OAM's first row too, see ppu_oam_bug_first_row()
 *   VRAM reads   blocked from the scan's last cycle through drawing
 *   VRAM writes  blocked during drawing
 *
 * Everything is open while the LCD is off, and on the first line after it
 * is switched on, which has no scan, until drawing starts. After drawing it
 * opens when STAT reads mode 0 (gambatte's vram_m3/, vramw_m3end/ and
 * oam_access/ with post or m3end in the name, those with SCX 3 above all).
 */
static bool ppu_vram_blocked(const Ppu *ppu, unsigned from)
{
    return ppu_lcd_on(ppu) && ppu->line_dot >= from &&
           (ppu->mode == PPU_MODE_OAM_SCAN ||
            (ppu->mode == PPU_MODE_DRAWING && !ppu_drawing_looks_over(ppu)));
}

static bool ppu_vram_read_blocked(const Ppu *ppu)
{
    return ppu_vram_blocked(ppu, ppu_cpu_view(ppu)->vram_read_blocked);
}

static bool ppu_vram_write_blocked(const Ppu *ppu)
{
    return ppu_vram_blocked(ppu, ppu_cpu_view(ppu)->vram_write_blocked);
}

/* Whether OAM is closed already for the line after this one. */
static bool ppu_oam_blocked_early(const Ppu *ppu, unsigned dots)
{
    return ppu_next_line_is_visible(ppu) && ppu_line_ends_within(ppu, dots);
}

static bool ppu_oam_read_blocked(const Ppu *ppu)
{
    if (!ppu_lcd_on(ppu)) {
        return false;
    }

    return ppu->mode == PPU_MODE_OAM_SCAN ||
           (ppu->mode == PPU_MODE_DRAWING && !ppu_drawing_looks_over(ppu)) ||
           ppu_oam_blocked_early(ppu, ppu_cpu_view(ppu)->oam_read_blocked);
}

static bool ppu_oam_write_blocked(const Ppu *ppu)
{
    const CpuViewDots *view = ppu_cpu_view(ppu);

    if (!ppu_lcd_on(ppu)) {
        return false;
    }

    if (ppu->pre_draw) {
        return ppu->line_dot >= view->oam_write_blocked_lcd_on;
    }

    return (ppu->mode == PPU_MODE_DRAWING && !ppu_drawing_looks_over(ppu)) ||
           (ppu->mode == PPU_MODE_OAM_SCAN &&
            ppu->line_dot < view->oam_write_open) ||
           ppu_oam_blocked_early(ppu, view->oam_write_blocked);
}

/* Palette memory is closed to the CPU while the PPU draws (Pan Docs), a few
 * dots off: see CpuViewDots. */
static bool ppu_palettes_blocked(const Ppu *ppu)
{
    const CpuViewDots *view = ppu_cpu_view(ppu);

    if (!ppu_lcd_on(ppu) || ppu->pre_draw) {
        return false;
    }

    if (ppu->mode == PPU_MODE_HBLANK) {
        return ppu->line_dot <
               ppu->drawing_end_dot + view->palettes_blocked_after;
    }

    return ppu->mode == PPU_MODE_DRAWING &&
           ppu->line_dot >= view->palettes_blocked;
}

/*
 * BCPS and OCPS. Bit 6 is unused and reads 1 (Mooneye). Pan Docs says that
 * they read FF in compatibility mode, but Mooneye's boot_hwio-C reads C8 and
 * D0 there on a real console.
 */
static uint8_t ppu_read_palette_index(const Ppu *ppu, uint8_t index)
{
    return hardware_is_cgb(*ppu->hardware)
        ? (uint8_t)(PALETTE_INDEX_UNUSED_BIT | index) : 0xFF;
}

/* A write is accepted in compatibility mode too (SameBoy). */
static void ppu_write_palette_index(
    const Ppu *ppu,
    uint8_t *index,
    uint8_t value
)
{
    if (hardware_is_cgb(*ppu->hardware)) {
        *index = (uint8_t)(value & ~PALETTE_INDEX_UNUSED_BIT);
    }
}

/*
 * BCPD and OCPD. A read does not move the index and gives FF while the PPU
 * draws (Pan Docs). In compatibility mode it always gives FF (Mooneye, both
 * ROMs), although Pan Docs says that the register works there.
 */
static uint8_t ppu_read_palette(
    const Ppu *ppu,
    const uint8_t memory[PPU_PALETTE_MEMORY_SIZE],
    uint8_t index
)
{
    if (!hardware_in_cgb_mode(*ppu->hardware) || ppu_palettes_blocked(ppu)) {
        return 0xFF;
    }

    return memory[index & PALETTE_INDEX_BITS];
}

/*
 * With bit 7 of the index set, a write moves it on, from 63 to 0, even one
 * that is ignored because the PPU is drawing (Pan Docs, SameBoy). In
 * compatibility mode a write does nothing (SameBoy); Mooneye's
 * unused_hwio-C only shows that nothing can be read back.
 */
static void ppu_write_palette(
    const Ppu *ppu,
    uint8_t memory[PPU_PALETTE_MEMORY_SIZE],
    uint8_t *index,
    uint8_t value
)
{
    if (!hardware_in_cgb_mode(*ppu->hardware)) {
        return;
    }

    if (!ppu_palettes_blocked(ppu)) {
        memory[*index & PALETTE_INDEX_BITS] = value;
    }

    if ((*index & PALETTE_INDEX_INCREMENT) != 0) {
        *index = (uint8_t)(PALETTE_INDEX_INCREMENT |
                           ((*index + 1) & PALETTE_INDEX_BITS));
    }
}

static void ppu_set_lyc_flag(Ppu *ppu, bool flag)
{
    ppu->lyc_flag = flag;

    if (!hardware_is_cgb(*ppu->hardware)) {
        ppu->lyc_match = flag;
    }
}

/*
 * The comparison runs while the LCD is on, against the LY the CPU sees; the
 * flag keeps its value while the LCD is off.
 */
static void ppu_update_lyc_flag(Ppu *ppu)
{
    ppu_set_lyc_flag(ppu, ppu_compared_ly(ppu) == ppu->lyc);
}

/*
 * The comparison of a CGB's STAT interrupt. It has no gap where LY changes, so
 * an LYC that changes along with LY keeps the interrupt line high.
 */
static void ppu_compare_lyc(Ppu *ppu, uint8_t ly)
{
    if (hardware_is_cgb(*ppu->hardware)) {
        ppu->lyc_match = ly == ppu->lyc;
        ppu->lyc_waiting = false;
    }
}

/* Whether the HBlank the PPU is in counts for the STAT interrupt. */
static bool ppu_hblank_for_stat(const Ppu *ppu)
{
    /* It can begin before the mode does. */
    if (ppu->mode == PPU_MODE_DRAWING) {
        return ppu->line_dot >= ppu->hblank_interrupt_dot;
    }

    /* The first line after the LCD is switched on reads as mode 0 but has had
     * no HBlank. */
    if (ppu->mode != PPU_MODE_HBLANK || ppu->pre_draw || !ppu_lcd_on(ppu)) {
        return false;
    }

    return !ppu->speed->doubled ||
           ppu->line_dot < DOUBLE_SPEED_HBLANK_END_DOT ||
           ppu->ly == FIRST_VBLANK_LINE - 1;
}

/* Whether what happened that long ago was in the second half of the M-cycle. */
static bool ppu_in_second_half(const Ppu *ppu, unsigned dots_ago)
{
    return dots_ago <
           speed_real_cycles(ppu->speed->doubled, CYCLES_PER_MCYCLE / 2);
}

/* Requests an interrupt that came `dots_ago`, in the first dot of the M-cycle
 * or not: see InterruptRegisters. */
static void ppu_request(Ppu *ppu, uint8_t source, bool late, unsigned dots_ago)
{
    if (late) {
        interrupts_request_late(ppu->interrupts, source);
    } else {
        interrupts_request(ppu->interrupts, source);
    }

    if (dots_ago + 1 ==
        speed_real_cycles(ppu->speed->doubled, CYCLES_PER_MCYCLE)) {
        ppu->interrupts->first_dot |= source;
    }
}

/*
 * The STAT interrupt line is the OR of every enabled condition, and the
 * interrupt is requested when the line rises, so a condition that stays
 * true across several events requests it only once.
 *
 * While the LCD is off only a STAT write moves it, against the comparison as it
 * was then (gambatte's lycEnable/lcdoff_lycirqen_*).
 *
 * What moves the line now happened `dots_ago`: the PPU steps an M-cycle at a time
 * and can be past it.
 */
static void ppu_update_stat_line_from(Ppu *ppu, unsigned dots_ago)
{
    bool lyc = ppu->lyc_match && (ppu->stat & PPU_STAT_LYC_INTERRUPT) != 0;
    bool hblank = ppu_hblank_for_stat(ppu) &&
                  (ppu->stat & PPU_STAT_HBLANK_INTERRUPT) != 0;
    bool vblank = ppu->mode == PPU_MODE_VBLANK &&
                  (ppu->stat & PPU_STAT_VBLANK_INTERRUPT) != 0;

    /*
     * The mode 2 condition is a pulse, not a level held through the scan: it
     * is high only around the start of the line it announces, so enabling it
     * during the scan does nothing. Line 144 gets one too.
     */
    bool pulse = ppu->oam_pulse && (ppu->stat & PPU_STAT_OAM_INTERRUPT) != 0;
    bool line = lyc || hblank || vblank || pulse;

    if (line && !ppu->stat_line) {
        bool late = ppu_in_second_half(ppu, dots_ago);

        /* On a DMG LYC and VBlank never come late in their M-cycle. The pulse
         * always does, but for line 0's, which comes with the line (gambatte's
         * lyc153int_m2irq_late_retrigger_2). */
        if (!hardware_is_cgb(*ppu->hardware)) {
            late = !lyc && !vblank &&
                   (hblank ? late : ppu->mode != PPU_MODE_OAM_SCAN);
        }

        ppu_request(ppu, INTERRUPT_LCD_STAT, late, dots_ago);
    }

    ppu->stat_line = line;
}

static void ppu_update_stat_line(Ppu *ppu)
{
    ppu_update_stat_line_from(ppu, 0);
}

/* Starts the log of register writes for the line that begins now. */
static void ppu_begin_line_log(Ppu *ppu)
{
    ppu->line_registers[PPU_LOGGED_LCDC] = ppu->lcdc;
    ppu->line_registers[PPU_LOGGED_BGP] = ppu->bgp;
    ppu->line_registers[PPU_LOGGED_OBP0] = ppu->obp0;
    ppu->line_registers[PPU_LOGGED_OBP1] = ppu->obp1;
    ppu->line_registers[PPU_LOGGED_SCX] = ppu->scx;
    ppu->line_registers[PPU_LOGGED_SCY] = ppu->scy;
    ppu->line_registers[PPU_LOGGED_WX] = ppu->wx;
    ppu->line_registers[PPU_LOGGED_WY] = ppu->wy;
    ppu->write_count = 0;
}

static void ppu_log_entry(
    Ppu *ppu,
    unsigned dot,
    PpuLoggedRegister reg,
    uint8_t value
)
{
    if (ppu->write_count < PPU_WRITE_LOG_SIZE) {
        PpuRegisterWrite *write = &ppu->writes[ppu->write_count++];

        write->dot = (uint16_t)dot;
        write->reg = (uint8_t)reg;
        write->value = value;
    }
}

/*
 * How many dots later than a DMG a CGB has a write take hold. At normal speed
 * all but the palettes are one behind them (SameBoy's tables of write conflicts
 * in Core/sm83_cpu.c, and every mealybug picture of a CPU CGB C that writes one
 * of them). In double speed LCDC is a dot earlier (AGE's m3-bg-lcdc-ds, and
 * SameBoy), and so is SCX, but not SCY (SameBoy; no picture here shows these
 * two at that speed).
 *
 * WX and WY are a dot earlier too, which gambatte's window/ ROMs show: late_wx_*
 * for WX and late_wy_* for WY, each with its _ds_ versions.
 */
static unsigned ppu_write_delay(const Ppu *ppu, PpuLoggedRegister reg)
{
    static const uint8_t delays[2][PPU_LOGGED_COUNT] = {
        {
            [PPU_LOGGED_LCDC] = 1, [PPU_LOGGED_SCX] = 1,
            [PPU_LOGGED_SCY] = 1, [PPU_LOGGED_WX] = 1,
            [PPU_LOGGED_WY] = 1
        },
        { [PPU_LOGGED_SCY] = 1 }
    };

    return delays[ppu->speed->doubled][reg];
}

/*
 * Records a write for the pixels still to come. On a DMG a palette write
 * glitches for one dot: it reads as the old and the new value ORed together,
 * then as the new one, which is why the pixel where a palette change starts and
 * the one where its undoing starts are not the same number of dots apart as the
 * writes. A CPU CGB C has no such dot (mealybug m3_bgp_change and
 * m3_obp0_change; SameBoy).
 */
static void ppu_log_write(
    Ppu *ppu,
    PpuLoggedRegister reg,
    uint8_t old_value,
    uint8_t value,
    bool palette
)
{
    if (hardware_is_cgb(*ppu->hardware)) {
        unsigned dot = ppu->line_dot + ppu_write_delay(ppu, reg);

        /* Past the line's last dot nothing is left to draw on it. */
        ppu_log_entry(ppu,
                      dot < PPU_DOTS_PER_LINE ? dot : PPU_DOTS_PER_LINE - 1,
                      reg, value);
    } else if (palette) {
        unsigned dot = ppu->line_dot < PALETTE_WRITE_LEAD
            ? 0
            : ppu->line_dot - PALETTE_WRITE_LEAD;

        ppu_log_entry(ppu, dot, reg, (uint8_t)(old_value | value));
        ppu_log_entry(ppu, dot + 1, reg, value);
    } else {
        ppu_log_entry(ppu, ppu->line_dot, reg, value);
    }
}

uint8_t ppu_register_at(
    const Ppu *ppu,
    PpuLoggedRegister reg,
    unsigned dot
)
{
    uint8_t value = ppu->line_registers[reg];

    for (unsigned i = 0; i < ppu->write_count; i++) {
        if (ppu->writes[i].reg == reg && ppu->writes[i].dot <= dot) {
            value = ppu->writes[i].value;
        }
    }

    return value;
}

/*
 * Whether the window is on and WY is `ly`, each at its own dot of the line.
 *
 * The PPU looks for this at a few moments only, and once it has found it the
 * window can start on every line to the end of the frame, whatever WY becomes:
 *
 *   line 0         dot 1 on a DMG; 2 on a CGB, in double speed 1 for LCDC
 *   lines 0-142    dot 450 for the line itself, and 454 for the next one
 *
 * The moments are gambatte's (ppu.cpp), and its window/ late_wy_*, late_enable_*
 * and arg/ ROMs, checked on a DMG and on a CPU CGB C, show them, but for the
 * one at dot 450. While it draws, the PPU also compares WY with the line it is
 * on, for that line only: see window_on_line() in ppu_render.c.
 */
static bool ppu_window_met(
    const Ppu *ppu,
    unsigned lcdc_dot,
    unsigned wy_dot,
    unsigned ly
)
{
    return (ppu_register_at(ppu, PPU_LOGGED_LCDC, lcdc_dot) &
            PPU_LCDC_WINDOW_ENABLE) != 0 &&
           ppu_register_at(ppu, PPU_LOGGED_WY, wy_dot) == ly;
}

/* Line 0 begins the search again. To be called when its drawing starts. */
static void ppu_find_window_on_line_0(Ppu *ppu)
{
    unsigned wy_dot = hardware_is_cgb(*ppu->hardware) ? 2 : 1;
    unsigned lcdc_dot = ppu->speed->doubled ? 1 : wy_dot;

    ppu->window_reached = ppu_window_met(ppu, lcdc_dot, wy_dot, 0);
}

/* To be called when a visible line ends, with its log still there. */
static void ppu_find_window_at_line_end(Ppu *ppu)
{
    ppu->window_reached = ppu->window_reached ||
                          ppu_window_met(ppu, 450, 450, ppu->ly) ||
                          ppu_window_met(ppu, 454, 454, ppu->ly + 1u);
}

/*
 * Reads the sprites the scan has come to by dot `end`. While the OAM DMA copies
 * the PPU gets nothing new from OAM, and takes each of them to be at the position
 * it read last, which can be from the line before (SameBoy; strikethrough.gb
 * shows a sprite that is only there that way). While the DMA stands still it
 * finds none. Sprite n is read at dot 2n, at both speeds. gambatte's
 * oamdma/late_sp* ROMs, checked on a DMG and on a CPU CGB C, show both ends of
 * that for sprites 0, 1, 2 and 39: a transfer that begins after a sprite is read
 * does not hide it, nor move it by writing over it.
 */
static void ppu_scan_oam(Ppu *ppu, unsigned end, PpuOamUse use)
{
    while (ppu->scanned_sprites < PPU_SPRITE_COUNT &&
           ppu->scanned_sprites * OAM_SPRITE_DOTS < end) {
        uint8_t *position = ppu->sprite_positions[ppu->scanned_sprites];
        const uint8_t *entry = &ppu->oam[ppu->scanned_sprites * 4];

        if (use == PPU_OAM_FREE) {
            memcpy(ppu->last_position, entry, sizeof(ppu->last_position));
        }

        memcpy(position, ppu->last_position, sizeof(ppu->last_position));

        if (use == PPU_OAM_STANDING_STILL) {
            memset(position, OAM_HELD_BYTE, sizeof(ppu->last_position));
        }

        ppu->scanned_sprites++;
    }
}

/* To be called before OAM changes: what the scan has read stays as it was. */
static void ppu_before_oam_change(Ppu *ppu)
{
    if (ppu->mode == PPU_MODE_OAM_SCAN) {
        ppu_scan_oam(ppu, ppu->line_dot, PPU_OAM_FREE);
    }
}

static void ppu_start_frame(Ppu *ppu)
{
    ppu->scanned_sprites = 0;
    ppu->ly = 0;
    ppu->line_dot = 0;
    ppu->window_line = 0;
    ppu->mode = PPU_MODE_OAM_SCAN;
    ppu->pre_draw = false;
    ppu->lcd_on_line = false;
    ppu->render_pending = false;
    ppu->lyc_flag_over = false;
    ppu->oam_pulse = false;
    ppu->ly153_stage = 0;
    ppu_begin_line_log(ppu);
}

/* Moves a reset PPU into VBlank. */
static void ppu_start_in_vblank(
    Ppu *ppu,
    uint8_t ly,
    uint16_t line_dot,
    uint8_t ly153_stage
)
{
    ppu->ly = ly;
    ppu->line_dot = line_dot;
    ppu->mode = PPU_MODE_VBLANK;
    ppu->lyc_flag_over = false;
    ppu->ly153_stage = ly153_stage;
    ppu->oam_pulse = false;
    ppu->window_line = 0;
    ppu_begin_line_log(ppu);

    ppu_update_lyc_flag(ppu);
    ppu_compare_lyc(ppu, ppu_compared_ly(ppu));
    ppu_update_stat_line(ppu);
}

void ppu_enter_boot_phase(Ppu *ppu)
{
    ppu_start_in_vblank(ppu, PPU_LINES_PER_FRAME - 1, 398, 2);
}

void ppu_enter_cgb_boot_phase(Ppu *ppu)
{
    ppu_start_in_vblank(ppu, FIRST_VBLANK_LINE, 166, 0);
}

void ppu_load_boot_tiles(Ppu *ppu, const uint8_t logo[PPU_LOGO_SIZE])
{
    /* The (R) symbol, one row per byte, in the boot ROM at 00D8. */
    static const uint8_t registered[8] = {
        0x3C, 0x42, 0xB9, 0xA5, 0xB9, 0xA5, 0x42, 0x3C
    };

    /*
     * The boot ROM expands each nibble of the logo to a byte by doubling
     * every bit, writes it as two identical rows of a tile, and leaves the
     * second bit plane of those rows at 0.
     */
    unsigned tile_byte = 0x10;

    for (unsigned i = 0; i < PPU_LOGO_SIZE; i++) {
        for (unsigned half = 0; half < 2; half++) {
            unsigned nibble = half == 0 ? logo[i] >> 4 : logo[i] & 0x0F;
            uint8_t row = 0;

            for (unsigned bit = 0; bit < 4; bit++) {
                unsigned set = (nibble >> (3 - bit)) & 1;

                row = (uint8_t)((row << 2) | (set != 0 ? 0x03 : 0x00));
            }

            for (unsigned copy = 0; copy < 2; copy++) {
                ppu->vram[tile_byte] = row;
                tile_byte += 2;
            }
        }
    }

    for (unsigned i = 0; i < sizeof(registered); i++) {
        ppu->vram[tile_byte] = registered[i];
        tile_byte += 2;
    }
}

void ppu_load_boot_map(Ppu *ppu)
{
    /* Tiles 1 to 12, then the (R), on map row 8 and 13 to 24 on row 9. */
    for (unsigned i = 0; i < 12; i++) {
        ppu->vram[0x1904 + i] = (uint8_t)(1 + i);
        ppu->vram[0x1924 + i] = (uint8_t)(13 + i);
    }

    ppu->vram[0x1910] = 0x19;
}

/* A white picture: shade 0 on a DMG. To a CGB 0 is black. */
static void ppu_blank_screen(Ppu *ppu)
{
    uint16_t white = hardware_is_cgb(*ppu->hardware) ? RGB555_WHITE : 0;

    for (size_t i = 0; i < PPU_SCREEN_WIDTH * PPU_SCREEN_HEIGHT; i++) {
        ppu->framebuffer[i] = white;
    }
}

void ppu_init(
    Ppu *ppu,
    InterruptRegisters *interrupts,
    const HardwareMode *hardware,
    const SpeedSwitch *speed
)
{
    ppu->interrupts = interrupts;
    ppu->hardware = hardware;
    ppu->speed = speed;
    ppu_reset(ppu);
}

void ppu_reset(Ppu *ppu)
{
    memset(ppu->vram, 0, sizeof(ppu->vram));
    memset(ppu->oam, 0, sizeof(ppu->oam));
    memset(ppu->oam_extra, 0, sizeof(ppu->oam_extra));
    memset(ppu->bg_palettes, 0, sizeof(ppu->bg_palettes));
    memset(ppu->obj_palettes, 0, sizeof(ppu->obj_palettes));
    ppu_blank_screen(ppu);

    ppu->lcdc = 0x91;
    ppu->stat = 0;
    ppu->scy = 0;
    ppu->scx = 0;
    ppu->lyc = 0;
    ppu->bgp = 0xFC;
    ppu->obp0 = 0xFF;
    ppu->obp1 = 0xFF;
    ppu->wy = 0;
    ppu->wx = 0;
    ppu->vbk = 0;
    ppu->unsigned_tile_byte = 0;
    ppu->window_reached = false;
    ppu->window_carried = false;
    ppu->bcps = 0;
    ppu->ocps = 0;
    ppu->opri = 0;
    ppu->stat_line = false;
    ppu->frames = 0;

    /* Not used before they are set, but a save state holds them. */
    ppu->drawing_end_dot = 0;
    ppu->hblank_interrupt_dot = 0;
    memset(ppu->sprite_positions, 0, sizeof(ppu->sprite_positions));
    ppu->oam_use = PPU_OAM_FREE;
    memset(ppu->last_position, 0, sizeof(ppu->last_position));
    memset(ppu->writes, 0, sizeof(ppu->writes));
    memset(ppu->oam_holds, 0, sizeof(ppu->oam_holds));
    ppu->oam_hold_count = 0;

    ppu->lyc_waiting = false;
    ppu->write_landing = false;
    ppu->stat_before = 0;
    ppu->lyc_before = 0;

    ppu_start_frame(ppu);
    ppu_update_lyc_flag(ppu);
    ppu_compare_lyc(ppu, ppu->ly);
}

/*
 * FEA0-FEFF. A CPU CGB C ignores bits 3 and 4 of the address, which leaves
 * three groups of 8 bytes, at FEA0, FEC0 and FEE0 (SameBoy, Core/memory.c;
 * gambatte, memory.cpp). Later revisions differ. What it holds at power on is
 * not known, and starts here at 0. A DMG has no memory there and reads 0 (Pan
 * Docs, "FEA0-FEFF range"; gambatte oamdma/oamdma_src*_busypushFEA1).
 */
static size_t ppu_oam_extra_index(uint16_t address)
{
    size_t offset = (size_t)(address - PPU_OAM_EXTRA_START);

    return (offset >> 5) * 8 + (offset & 7);
}

uint8_t ppu_oam_byte(const Ppu *ppu, uint8_t low)
{
    return low < PPU_OAM_SIZE
        ? ppu->oam[low]
        : ppu->oam_extra[ppu_oam_extra_index((uint16_t)(PPU_OAM_START + low))];
}

uint8_t ppu_read(const Ppu *ppu, uint16_t address)
{
    if (address >= PPU_VRAM_START && address <= PPU_VRAM_END) {
        return ppu_vram_read_blocked(ppu)
            ? 0xFF
            : ppu->vram[ppu_vram_index(ppu, address)];
    }

    if (address >= PPU_OAM_START && address <= PPU_OAM_END) {
        return ppu_oam_read_blocked(ppu)
            ? 0xFF
            : ppu->oam[address - PPU_OAM_START];
    }

    if (address >= PPU_OAM_EXTRA_START && address <= PPU_OAM_EXTRA_END) {
        return ppu_oam_read_blocked(ppu)
            ? 0xFF
            : ppu->oam_extra[ppu_oam_extra_index(address)];
    }

    switch (address) {
        case PPU_LCDC_ADDRESS:
            return ppu->lcdc;

        case PPU_STAT_ADDRESS:
            return (uint8_t)(
                0x80 |
                (ppu->stat & PPU_STAT_WRITE_MASK) |
                (ppu->lyc_flag ? PPU_STAT_LYC_FLAG : 0) |
                ppu_stat_mode(ppu)
            );

        case PPU_SCY_ADDRESS:
            return ppu->scy;

        case PPU_SCX_ADDRESS:
            return ppu->scx;

        case PPU_LY_ADDRESS:
            return ppu_visible_ly(ppu);

        case PPU_LYC_ADDRESS:
            return ppu->lyc;

        case PPU_BGP_ADDRESS:
            return ppu->bgp;

        case PPU_OBP0_ADDRESS:
            return ppu->obp0;

        case PPU_OBP1_ADDRESS:
            return ppu->obp1;

        case PPU_WY_ADDRESS:
            return ppu->wy;

        case PPU_WX_ADDRESS:
            return ppu->wx;

        case PPU_VBK_ADDRESS:
            /* Not on a DMG. On a CGB the unused bits read 1 (Pan Docs, "CGB
             * Registers"), in compatibility mode too, where it reads FE
             * (Mooneye misc/boot_hwio-C). */
            return hardware_is_cgb(*ppu->hardware)
                ? (uint8_t)(0xFE | ppu->vbk) : 0xFF;

        case PPU_BCPS_ADDRESS:
            return ppu_read_palette_index(ppu, ppu->bcps);

        case PPU_BCPD_ADDRESS:
            return ppu_read_palette(ppu, ppu->bg_palettes, ppu->bcps);

        case PPU_OCPS_ADDRESS:
            return ppu_read_palette_index(ppu, ppu->ocps);

        case PPU_OCPD_ADDRESS:
            return ppu_read_palette(ppu, ppu->obj_palettes, ppu->ocps);

        case PPU_OPRI_ADDRESS:
            /* CGB mode: SameBoy. Compatibility mode: Pan Docs; Mooneye, both
             * ROMs. */
            return hardware_in_cgb_mode(*ppu->hardware)
                ? (uint8_t)(OPRI_UNUSED_BITS | ppu->opri) : 0xFF;

        default:
            return 0xFF;
    }
}

/*
 * Works out when the drawing under way ends, from the writes logged so far. No
 * line comes near the limit, which only keeps the PPU from waiting for a dot
 * that never comes.
 */
static void ppu_find_drawing_end(Ppu *ppu)
{
    unsigned interrupt;
    unsigned end = OAM_SCAN_END_DOT + ppu_drawing_dots(ppu, &interrupt);

    interrupt += OAM_SCAN_END_DOT;
    ppu->drawing_end_dot = (uint16_t)(
        end < PPU_DOTS_PER_LINE ? end : PPU_DOTS_PER_LINE - 1);
    ppu->hblank_interrupt_dot = (uint16_t)(
        interrupt < ppu->drawing_end_dot ? interrupt : ppu->drawing_end_dot);
}

/* To be called after a write to LCDC, SCX, WX or WY, which can change what is
 * left of the line. */
static void ppu_drawing_changed(Ppu *ppu)
{
    if (ppu->mode == PPU_MODE_DRAWING) {
        ppu_find_drawing_end(ppu);
    }
}

static void ppu_write_lcdc(Ppu *ppu, uint8_t value)
{
    bool was_on = ppu_lcd_on(ppu);

    ppu->lcdc = value;

    if (was_on && !ppu_lcd_on(ppu)) {
        /* Turning the LCD off blanks the screen and rewinds to line 0. */
        ppu_blank_screen(ppu);
        ppu_start_frame(ppu);
        ppu->window_carried = false;
        ppu->mode = PPU_MODE_HBLANK;
    } else if (!was_on && ppu_lcd_on(ppu)) {
        /*
         * The first line starts in mode 0 with no OAM scan and goes straight
         * to drawing at dot 80.
         */
        ppu_start_frame(ppu);
        ppu->mode = PPU_MODE_HBLANK;
        ppu->pre_draw = true;
        ppu->lcd_on_line = true;
        ppu_update_lyc_flag(ppu);
        ppu_compare_lyc(ppu, ppu->ly);
        ppu_update_stat_line(ppu);
    }
}

/* Draws the line whose drawing has just ended, if it is still to be drawn. */
static void ppu_render_pending_line(Ppu *ppu)
{
    if (ppu->render_pending) {
        ppu->render_pending = false;
        ppu_render_scanline(ppu);
    }
}

/*
 * To be called before a write to STAT or LYC. True if it reaches the interrupt
 * only during the M-cycle, in ppu_step(); the registers read as written at once.
 */
static bool ppu_write_lands_later(Ppu *ppu)
{
    if (!hardware_is_cgb(*ppu->hardware) || !ppu_lcd_on(ppu)) {
        return false;
    }

    if (!ppu->write_landing) {
        ppu->write_landing = true;
        ppu->stat_before = ppu->stat;
        ppu->lyc_before = ppu->lyc;
    }

    return true;
}

/*
 * In the M-cycle in which a line's comparison ends, a DMG's write to STAT or LYC
 * finds the interrupt line as the comparison still held it, so what the write
 * raises is no new rise (gambatte's m2enable/late_enable_after_lycint_2,
 * lycEnable/ff45_enable_weirdpoint_3 and others). Gives whether the comparison
 * holds the line. To be called before the write.
 */
static bool ppu_hold_line_for_write(Ppu *ppu)
{
    bool ending = ppu_lcd_on(ppu) && ppu->lyc_flag_over &&
                  ppu->ly != PPU_LINES_PER_FRAME - 1 && ppu->lyc == ppu->ly;

    if (ending && (ppu->stat & PPU_STAT_LYC_INTERRUPT) != 0) {
        ppu->stat_line = true;
    }

    return ending || ppu->lyc_match;
}

static void ppu_write_stat(Ppu *ppu, uint8_t value)
{
    bool later = ppu_write_lands_later(ppu);

    /*
     * The DMG's STAT write glitch: while the write happens every enable bit
     * reads as set, so the line is high in any mode but drawing, or whenever
     * LY = LYC, and the interrupt is requested if that raises a line that was
     * low. The new enables then apply as usual. A CGB has no such moment
     * (SameBoy, Core/sm83_cpu.c; 127 more of gambatte's ROMs pass without it).
     */
    if (!hardware_is_cgb(*ppu->hardware)) {
        ppu_hold_line_for_write(ppu);
        ppu->stat = PPU_STAT_WRITE_MASK;
        ppu_update_stat_line(ppu);
    }

    ppu->stat = (uint8_t)(value & PPU_STAT_WRITE_MASK);

    if (!later) {
        ppu_update_stat_line(ppu);
    }
}

static void ppu_write_lyc(Ppu *ppu, uint8_t value)
{
    if (!ppu_lcd_on(ppu)) {
        ppu->lyc = value;
        return;
    }

    if (ppu_write_lands_later(ppu)) {
        ppu->lyc = value;
        ppu_update_lyc_flag(ppu);
        return;
    }

    /* On a DMG the flag has the new LYC at once, the interrupt in ppu_step(). */
    bool match = ppu_hold_line_for_write(ppu);

    ppu->write_landing = true;
    ppu->lyc = value;
    ppu_update_lyc_flag(ppu);
    ppu->lyc_match = match;
}

/*
 * A DMG takes a write to OAM in the last M-cycle before a line, though the scan
 * has its first row by then: that row gets what is on OAM's lines, the row the
 * CPU has just written to. AGE's oam-write-dmgC shows it, and SameBoy has the
 * same rule. It is bitwise, as the rules of ppu_oam_bug() are.
 */
static void ppu_oam_bug_first_row(Ppu *ppu, uint16_t address)
{
    enum { ROW = 8, WORD = 2 };

    if (hardware_is_cgb(*ppu->hardware) ||
        !ppu_oam_blocked_early(ppu, ppu_cpu_view(ppu)->oam_read_blocked)) {
        return;
    }

    unsigned offset = address - PPU_OAM_START;
    const uint8_t *row = ppu->oam + offset / ROW * ROW;
    const uint8_t *word = ppu->oam + offset / WORD * WORD;

    for (unsigned i = 0; i < WORD; i++) {
        uint8_t a = ppu->oam[i];
        uint8_t b = row[i];
        uint8_t c = word[i];

        ppu->oam[i] = (uint8_t)((a & b) | (a & c) | (b & c));
    }

    memmove(ppu->oam + WORD, row + WORD, ROW - WORD);
}

void ppu_write(Ppu *ppu, uint16_t address, uint8_t value)
{
    if (address < PPU_BGP_ADDRESS || address > PPU_OBP1_ADDRESS) {
        ppu_render_pending_line(ppu);
    }

    if (address >= PPU_VRAM_START && address <= PPU_VRAM_END) {
        if (!ppu_vram_write_blocked(ppu)) {
            ppu->vram[ppu_vram_index(ppu, address)] = value;
        }

        return;
    }

    if (address >= PPU_OAM_START && address <= PPU_OAM_END) {
        if (!ppu_oam_write_blocked(ppu)) {
            ppu_before_oam_change(ppu);
            ppu->oam[address - PPU_OAM_START] = value;
            ppu_oam_bug_first_row(ppu, address);
        }

        return;
    }

    if (address >= PPU_OAM_EXTRA_START && address <= PPU_OAM_EXTRA_END) {
        /* On a DMG it stays 0, which is what a read gives. */
        if (hardware_is_cgb(*ppu->hardware) && !ppu_oam_write_blocked(ppu)) {
            ppu->oam_extra[ppu_oam_extra_index(address)] = value;
        }

        return;
    }

    switch (address) {
        case PPU_LCDC_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_LCDC, ppu->lcdc, value, false);
            ppu_write_lcdc(ppu, value);
            ppu_drawing_changed(ppu);
            break;

        case PPU_STAT_ADDRESS:
            ppu_write_stat(ppu, value);
            break;

        case PPU_SCY_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_SCY, ppu->scy, value, false);
            ppu->scy = value;
            break;

        case PPU_SCX_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_SCX, ppu->scx, value, false);
            ppu->scx = value;
            ppu_drawing_changed(ppu);
            break;

        case PPU_LYC_ADDRESS:
            ppu_write_lyc(ppu, value);
            break;

        case PPU_BGP_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_BGP, ppu->bgp, value, true);
            ppu->bgp = value;
            break;

        case PPU_OBP0_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_OBP0, ppu->obp0, value, true);
            ppu->obp0 = value;
            break;

        case PPU_OBP1_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_OBP1, ppu->obp1, value, true);
            ppu->obp1 = value;
            break;

        case PPU_WY_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_WY, ppu->wy, value, false);
            ppu->wy = value;
            ppu_drawing_changed(ppu);
            break;

        case PPU_WX_ADDRESS:
            ppu_log_write(ppu, PPU_LOGGED_WX, ppu->wx, value, false);
            ppu->wx = value;
            ppu_drawing_changed(ppu);
            break;

        case PPU_VBK_ADDRESS:
            /* Locked in compatibility mode (SameBoy, Core/memory.c). No test
             * ROM shows it, and Pan Docs only says what a read gives. */
            if (hardware_in_cgb_mode(*ppu->hardware)) {
                ppu->vbk = value & 0x01;
            }
            break;

        case PPU_BCPS_ADDRESS:
            ppu_write_palette_index(ppu, &ppu->bcps, value);
            break;

        case PPU_BCPD_ADDRESS:
            ppu_write_palette(ppu, ppu->bg_palettes, &ppu->bcps, value);
            break;

        case PPU_OCPS_ADDRESS:
            ppu_write_palette_index(ppu, &ppu->ocps, value);
            break;

        case PPU_OCPD_ADDRESS:
            ppu_write_palette(ppu, ppu->obj_palettes, &ppu->ocps, value);
            break;

        case PPU_OPRI_ADDRESS:
            /*
             * Only the boot ROM's write picks how sprites are ranked: 0 in
             * CGB mode, 1 in compatibility mode. After it a write is kept in
             * CGB mode but changes nothing, and is ignored in compatibility
             * mode (SameBoy; Pan Docs has this as still to be verified). So
             * the renderer asks for the mode, not for this register.
             */
            if (hardware_in_cgb_mode(*ppu->hardware)) {
                ppu->opri = value & 0x01;
            }
            break;

        default:
            /* LY is read-only. */
            break;
    }
}

void ppu_hold_oam(Ppu *ppu, PpuOamUse use, uint8_t index)
{
    ppu_before_oam_change(ppu);

    if (ppu->mode == PPU_MODE_DRAWING &&
        ppu->oam_hold_count < PPU_OAM_LOG_SIZE) {
        ppu->oam_holds[ppu->oam_hold_count++] = (PpuOamHold){
            .dot = ppu->line_dot,
            .index = index,
            .before = ppu_oam_byte(ppu, index)
        };
    }

    ppu->oam_use = use;
}

void ppu_oam_dma_write(Ppu *ppu, uint8_t index, uint8_t value)
{
    ppu_render_pending_line(ppu);
    ppu_before_oam_change(ppu);

    if (index < PPU_OAM_SIZE) {
        ppu->oam[index] = value;
    }
}

void ppu_oam_extra_dma_write(Ppu *ppu, uint8_t low, uint8_t value)
{
    ppu->oam_extra[ppu_oam_extra_index((uint16_t)(PPU_OAM_START + low))] =
        value;
}

/*
 * The OAM bug works on 16-bit words, but every rule is bitwise, so it is
 * applied to the low and the high byte of each word alike.
 */
void ppu_oam_bug(Ppu *ppu, PpuOamBug kind)
{
    enum { ROW = 8, ROWS = PPU_OAM_SIZE / ROW };

    if (ppu->mode != PPU_MODE_OAM_SCAN) {
        return;
    }

    /*
     * The row hit is the one the scan reads in the next M-cycle: an access
     * in the scan's first M-cycle corrupts row 1, and one in its last (row
     * 20, past the end) corrupts nothing (Blargg's 4-scanline_timing).
     */
    unsigned row = ppu->line_dot / OAM_ROW_DOTS + 1;

    if (row >= ROWS) {
        return;
    }

    ppu_before_oam_change(ppu);

    uint8_t *current = ppu->oam + row * ROW;
    uint8_t *previous = current - ROW;

    if (kind == PPU_OAM_BUG_READ_INCREASE) {
        /* Not when reading one of the first four rows or the last one. */
        if (row >= 4 && row < ROWS - 1) {
            uint8_t *two_before = previous - ROW;

            for (unsigned i = 0; i < 2; i++) {
                uint8_t a = two_before[i];
                uint8_t b = previous[i];
                uint8_t c = current[i];
                uint8_t d = previous[4 + i];

                previous[i] = (uint8_t)((b & (a | c | d)) | (a & c & d));
            }

            memcpy(two_before, previous, ROW);
            memcpy(current, previous, ROW);
        }

        kind = PPU_OAM_BUG_READ;
    }

    for (unsigned i = 0; i < 2; i++) {
        uint8_t a = current[i];
        uint8_t b = previous[i];
        uint8_t c = previous[4 + i];

        current[i] = kind == PPU_OAM_BUG_WRITE
            ? (uint8_t)(((a ^ c) & (b ^ c)) ^ c)
            : (uint8_t)(b | (a & c));
    }

    memcpy(current + 2, previous + 2, ROW - 2);
}

/* The STAT interrupt gets the values written in this M-cycle. */
static void ppu_land_write(Ppu *ppu)
{
    if (!ppu->write_landing) {
        return;
    }

    uint8_t stat = ppu->stat_before;
    uint8_t lyc = ppu->lyc_before;

    ppu->write_landing = false;
    ppu->lyc_waiting |= lyc != ppu->lyc;
    ppu->stat = stat;
    ppu->lyc = lyc;
}

/*
 * What of a line's end the STAT interrupt sees before the new mode: HBlank is
 * over before LY is compared again, so the comparison can raise a line that
 * HBlank held (gambatte's miscmstatirq/lycwirq_trigger_m0_late_*), except before
 * VBlank, which HBlank blocks (m1/m1irq_m0disable_*).
 *
 * At normal speed a write that lands at this very dot comes after the comparison
 * and along with the mode: LYC still meets the old STAT
 * (lycEnable/ff41_disable_2), and VBlank and line 0's pulse the new one
 * (m1/m1irq_disable_1, m2enable/disable_ly0_1). In double speed it comes after
 * both, as at any other dot (miscmstatirq/
 * lycstatwirq_trigger_ly00_10_50_ds_lcdoffset1_2).
 */
static void ppu_compare_new_line(Ppu *ppu)
{
    bool last = ppu->ly == PPU_LINES_PER_FRAME - 1;
    unsigned dots_ago = (unsigned)ppu->line_dot - ppu_line_dots(ppu);

    if (ppu->ly < FIRST_VBLANK_LINE - 1) {
        ppu->mode = PPU_MODE_OAM_SCAN;
        ppu_update_stat_line_from(ppu, dots_ago);
    }

    if (!hardware_is_cgb(*ppu->hardware)) {
        return;
    }

    ppu_compare_lyc(ppu, last ? 0 : (uint8_t)(ppu->ly + 1));
    ppu_update_stat_line_from(ppu, dots_ago);

    if (!ppu->speed->doubled && dots_ago == 0) {
        ppu_land_write(ppu);
    }
}

/* Moves to the next line (or the next frame), picking the new mode. */
static void ppu_finish_line(Ppu *ppu)
{
    unsigned dots_ago = (unsigned)ppu->line_dot - ppu_line_dots(ppu);

    if (ppu->ly < FIRST_VBLANK_LINE) {
        ppu_find_window_at_line_end(ppu);
    }

    ppu_compare_new_line(ppu);

    ppu->ly++;
    ppu->scanned_sprites = 0;
    ppu->lcd_on_line = false;
    ppu->lyc_flag_over = false;
    ppu->oam_pulse = ppu->oam_pulse && ppu->ly < FIRST_VBLANK_LINE &&
                     hardware_is_cgb(*ppu->hardware);
    ppu->ly153_stage = 0;
    ppu_begin_line_log(ppu);

    if (ppu->ly == FIRST_VBLANK_LINE) {
        ppu->mode = PPU_MODE_VBLANK;
        ppu->frames++;

        ppu_request(ppu, INTERRUPT_VBLANK,
                    hardware_is_cgb(*ppu->hardware) &&
                    ppu_in_second_half(ppu, dots_ago), dots_ago);
    } else if (ppu->ly == PPU_LINES_PER_FRAME) {
        ppu_start_frame(ppu);
        ppu->oam_pulse = true;
    } else if (ppu->ly < FIRST_VBLANK_LINE) {
        ppu->mode = PPU_MODE_OAM_SCAN;
    }

    ppu_update_lyc_flag(ppu);
    ppu_update_stat_line_from(ppu, dots_ago);
}

/* Drawing starts: renders the line and works out when it will end. */
static void ppu_start_drawing(Ppu *ppu)
{
    /* The first line after the LCD is switched on has no scan and so no sprites
     * (gambatte's enable_display_ly0_sprites_m0stat_*, and SameBoy). */
    ppu_scan_oam(ppu, OAM_SCAN_END_DOT,
                 ppu->lcd_on_line ? PPU_OAM_STANDING_STILL : PPU_OAM_FREE);

    if (ppu->ly == 0) {
        ppu_find_window_on_line_0(ppu);
    }

    ppu->oam_hold_count = 0;
    ppu->mode = PPU_MODE_DRAWING;
    ppu_find_drawing_end(ppu);
    ppu_update_stat_line(ppu);
}

/* What the CPU sees of the next line in the last dots of this one. */
static void ppu_announce_next_line(Ppu *ppu)
{
    if (!ppu->lyc_flag_over &&
        ppu_line_ends_within(ppu, ppu_cpu_view(ppu)->lyc_flag_end)) {
        ppu->lyc_flag_over = true;

        /* The flag reads 0 until the new line starts. Not on line 153, which
         * compares 0 and is followed by line 0. */
        if (ppu->ly != PPU_LINES_PER_FRAME - 1) {
            ppu_set_lyc_flag(ppu, false);
        }
    }

    /* Before the pulse this is no time at all, and moves nothing. */
    unsigned dots_ago = (unsigned)ppu->line_dot + OAM_PULSE_LEAD -
                        ppu_line_dots(ppu);

    if (ppu->line_dot >= ppu_line_dots(ppu) - OAM_PULSE_LEAD) {
        ppu->oam_pulse = ppu_next_line_has_oam_interrupt(ppu);
    }

    /* Once for both, so that where they come together the line stays high if
     * the comparison held it. */
    ppu_update_stat_line_from(ppu, dots_ago);
}

static void ppu_advance(Ppu *ppu, CpuCycles cycles, PpuOamUse oam_use)
{
    ppu_render_pending_line(ppu);
    ppu->line_dot = (uint16_t)(ppu->line_dot + cycles);

    for (;;) {
        if (ppu->pre_draw) {
            if (ppu->line_dot < OAM_SCAN_END_DOT) {
                return;
            }

            ppu->pre_draw = false;
            ppu_start_drawing(ppu);
        } else if (ppu->mode == PPU_MODE_OAM_SCAN) {
            if (oam_use != PPU_OAM_FREE) {
                ppu_scan_oam(ppu, ppu->line_dot, oam_use);
            }

            if (ppu->oam_pulse && ppu->line_dot >= OAM_PULSE_END_DOT) {
                ppu->oam_pulse = false;
                ppu_update_stat_line(ppu);
            }

            if (ppu->line_dot < OAM_SCAN_END_DOT) {
                return;
            }

            ppu_start_drawing(ppu);
        } else if (ppu->mode == PPU_MODE_DRAWING) {
            if (ppu->line_dot < ppu->hblank_interrupt_dot) {
                return;
            }

            /*
             * The interrupt condition begins at hblank_interrupt_dot, which can
             * be anywhere in the M-cycle that ends at line_dot.
             */
            ppu_update_stat_line_from(
                ppu, (unsigned)ppu->line_dot - ppu->hblank_interrupt_dot
            );

            if (ppu->line_dot < ppu->drawing_end_dot) {
                return;
            }

            /*
             * The mode changes at drawing_end_dot. The last pixel is 1 dot
             * back, where a palette write made now still reaches it, so when no
             * dot has passed since the line is drawn on the next access or
             * step.
             */
            ppu->render_pending = true;

            if (ppu->line_dot >= ppu->drawing_end_dot + PALETTE_WRITE_LEAD) {
                ppu_render_pending_line(ppu);
            }

            ppu->mode = PPU_MODE_HBLANK;
            ppu_update_stat_line_from(
                ppu, (unsigned)ppu->line_dot - ppu->hblank_interrupt_dot
            );
        } else {
            /* HBlank and VBlank both last until the end of the line. */
            if (ppu->ly == PPU_LINES_PER_FRAME - 1) {
                /* LY already reads 0 here, so the comparison changes twice
                 * early in the line instead of at its end. */
                if (ppu->ly153_stage == 0 &&
                    ppu->line_dot >= ppu_cpu_view(ppu)->lyc_153_flag_end) {
                    ppu->ly153_stage = 1;
                    ppu_set_lyc_flag(ppu, false);
                    ppu_update_stat_line(ppu);
                }

                if (ppu->ly153_stage == 1 &&
                    ppu->line_dot >= LINE_153_COMPARES_0_DOT) {
                    ppu->ly153_stage = 2;
                    ppu_update_lyc_flag(ppu);
                    ppu_compare_lyc(ppu, 0);
                    ppu_update_stat_line_from(
                        ppu, ppu->line_dot - LINE_153_COMPARES_0_DOT
                    );
                }
            }

            /* Nothing below comes sooner; this spares most steps the rest. */
            if (ppu_line_ends_within(ppu, LINE_END_DOTS)) {
                ppu_announce_next_line(ppu);
            }

            if (ppu->line_dot < ppu_line_dots(ppu)) {
                return;
            }

            uint16_t carried = (uint16_t)(ppu->line_dot - ppu_line_dots(ppu));

            ppu_finish_line(ppu);
            ppu->line_dot = carried;
        }
    }
}

/* As ppu_advance(), with the comparison a new LYC waits for on its dot, after
 * whatever else happens there. */
static void ppu_advance_comparing(Ppu *ppu, CpuCycles cycles, PpuOamUse oam_use)
{
    unsigned to_compare = LYC_COMPARE_DOTS - ppu->line_dot % LYC_COMPARE_DOTS;

    if (ppu->lyc_waiting && to_compare <= cycles) {
        ppu_advance(ppu, (CpuCycles)to_compare, oam_use);
        cycles = (CpuCycles)(cycles - to_compare);

        /* A new line has compared by itself. */
        if (ppu->lyc_waiting) {
            bool compares_0 = ppu->ly == PPU_LINES_PER_FRAME - 1 &&
                              ppu->line_dot >= LINE_153_COMPARES_0_DOT;

            ppu_compare_lyc(ppu, compares_0 ? 0 : ppu->ly);
            ppu_update_stat_line(ppu);
        }
    }

    ppu_advance(ppu, cycles, oam_use);
}

/*
 * A DMG's STAT interrupt has a new LYC when it next compares, 2 dots after the
 * write and before anything else that happens on that dot. So an old LYC that
 * held the line lets go of it before an HBlank 2 dots after the write (gambatte's
 * m0enable/lycdisable_ff45_3) but not before one a dot after it (..scx3_3). In the
 * last M-cycle of a line that is the next line's own comparison, which comes after
 * HBlank is over (miscmstatirq/lycwirq_trigger_m0_late_ly44_lyc45_4). STAT is not
 * late: m0enable/lycdisable_ff41_scx3_2, with HBlank a dot after the write.
 *
 * Steps to right before that dot, and gives the cycles that are left.
 */
static CpuCycles ppu_land_dmg_lyc(Ppu *ppu, CpuCycles cycles, PpuOamUse oam_use)
{
    CpuCycles before = STAT_WRITE_LANDS_AFTER - 1;

    if (before > cycles) {
        before = cycles;
    }

    ppu_advance(ppu, before, oam_use);
    ppu->write_landing = false;

    if (!ppu->lyc_flag_over) {
        ppu->lyc_match = ppu->lyc_flag;
        ppu_update_stat_line(ppu);
    }

    return (CpuCycles)(cycles - before);
}

/*
 * A CGB's STAT interrupt gets a write to STAT or LYC in the middle of its
 * M-cycle, and what happens on that dot goes by the old value. A new LYC then
 * waits for the next dot that is a multiple of 4. All of it is measured with the
 * dot of the write in gambatte's ROMs, checked on a CPU CGB C, at both speeds and
 * with the PPU at other dots of the M-cycle (lycEnable/, m0enable/, m1/ and
 * m2enable/). A DMG has a new STAT at once; for LYC see ppu_land_dmg_lyc().
 */
void ppu_step(Ppu *ppu, CpuCycles cycles)
{
    PpuOamUse oam_use = ppu->oam_use;

    ppu->oam_use = PPU_OAM_FREE;

    if (!ppu_lcd_on(ppu)) {
        ppu->write_landing = false;
        return;
    }

    if (ppu->write_landing && !hardware_is_cgb(*ppu->hardware)) {
        cycles = ppu_land_dmg_lyc(ppu, cycles, oam_use);
    } else if (ppu->write_landing) {
        CpuCycles lands = speed_real_cycles(ppu->speed->doubled,
                                            STAT_WRITE_LANDS_AFTER);
        uint8_t stat = ppu->stat;
        uint8_t lyc = ppu->lyc;

        if (lands > cycles) {
            lands = cycles;
        }

        /* Swapped until ppu_land_write() swaps them back. */
        ppu->stat = ppu->stat_before;
        ppu->lyc = ppu->lyc_before;
        ppu->stat_before = stat;
        ppu->lyc_before = lyc;
        ppu_advance_comparing(ppu, lands, oam_use);
        ppu_land_write(ppu);
        ppu_update_stat_line(ppu);
        cycles = (CpuCycles)(cycles - lands);
    }

    ppu_advance_comparing(ppu, cycles, oam_use);
}

/*
 * The 1 dot is what mealybug's hdma_timing-C shows on a real CGB. Mode 0 and
 * the M-cycle it is seen in are the same for SCX 1 and 2, but at SCX 2, where
 * drawing ends on the last dot of that M-cycle, the block comes an M-cycle
 * later. It does so at both speeds.
 *
 * The line's last dot is no longer HBlank: a transfer that is enabled then
 * waits for the next line's (gambatte's dma/hdma_late_enable_*lcdoffset*_2),
 * as STAT reads mode 2 there. That it is so before VBlank too is assumed.
 */
bool ppu_hblank_for_dma(const Ppu *ppu)
{
    if (ppu->mode != PPU_MODE_HBLANK || ppu->pre_draw) {
        return false;
    }

    return !ppu_lcd_on(ppu) || (ppu->line_dot > ppu->drawing_end_dot &&
                                !ppu_line_ends_within(ppu, 1));
}

void ppu_sync_state(Ppu *ppu, StateIo *io)
{
    state_u8(io, &ppu->lcdc);
    state_u8(io, &ppu->stat);
    state_require(io, (ppu->stat & ~PPU_STAT_WRITE_MASK) == 0);
    state_u8(io, &ppu->scy);
    state_u8(io, &ppu->scx);
    state_u8(io, &ppu->ly);
    state_require(io, ppu->ly < PPU_LINES_PER_FRAME);
    state_u8(io, &ppu->lyc);
    state_u8(io, &ppu->bgp);
    state_u8(io, &ppu->obp0);
    state_u8(io, &ppu->obp1);
    state_u8(io, &ppu->wy);
    state_u8(io, &ppu->wx);

    uint8_t mode = (uint8_t)ppu->mode;

    state_u8(io, &mode);
    state_require(io, mode <= PPU_MODE_DRAWING);
    ppu->mode = (PpuMode)mode;

    state_u16(io, &ppu->line_dot);
    state_require(io, ppu->line_dot < PPU_DOTS_PER_LINE);
    state_u8(io, &ppu->window_line);
    state_bool(io, &ppu->stat_line);
    state_bool(io, &ppu->lyc_flag);

    /* Drawing would never end with a dot that line_dot wraps before. */
    state_u16(io, &ppu->drawing_end_dot);
    state_require(io, ppu->drawing_end_dot < PPU_DOTS_PER_LINE);
    state_bool(io, &ppu->lyc_flag_over);
    state_bool(io, &ppu->pre_draw);
    state_bool(io, &ppu->lcd_on_line);
    state_bool(io, &ppu->render_pending);
    state_bool(io, &ppu->oam_pulse);
    state_u8(io, &ppu->ly153_stage);
    state_require(io, ppu->ly153_stage <= 2);
    state_u64(io, &ppu->frames);

    /* Only CGB mode can have selected bank 1. */
    state_u8(io, &ppu->vbk);
    state_require(io,
                  ppu->vbk <= (hardware_in_cgb_mode(*ppu->hardware) ? 1 : 0));

    /* A DMG has no palette index registers, and only CGB mode has OPRI. */
    unsigned index_bits = hardware_is_cgb(*ppu->hardware)
        ? PALETTE_INDEX_INCREMENT | PALETTE_INDEX_BITS : 0;

    state_u8(io, &ppu->bcps);
    state_require(io, (ppu->bcps & ~index_bits) == 0);
    state_u8(io, &ppu->ocps);
    state_require(io, (ppu->ocps & ~index_bits) == 0);
    state_u8(io, &ppu->opri);
    state_require(io,
                  ppu->opri <= (hardware_in_cgb_mode(*ppu->hardware) ? 1 : 0));

    /* A DMG has no use for it and leaves it at 0. */
    state_u8(io, &ppu->unsigned_tile_byte);
    state_require(io, ppu->unsigned_tile_byte == 0 ||
                      hardware_is_cgb(*ppu->hardware));

    /* Only a DMG has a window start left over for the next line. */
    state_bool(io, &ppu->window_reached);
    state_bool(io, &ppu->window_carried);
    state_require(io, !ppu->window_carried ||
                      !hardware_is_cgb(*ppu->hardware));

    /* On a DMG the first is lyc_flag, and nothing waits. */
    state_bool(io, &ppu->lyc_match);
    state_require(io, ppu->lyc_match == ppu->lyc_flag ||
                      hardware_is_cgb(*ppu->hardware));
    state_bool(io, &ppu->lyc_waiting);
    state_require(io, !ppu->lyc_waiting || hardware_is_cgb(*ppu->hardware));
    state_u16(io, &ppu->hblank_interrupt_dot);
    state_require(io, ppu->hblank_interrupt_dot <= ppu->drawing_end_dot);

    /* A state is saved between instructions, when no write is landing. */
    ppu->write_landing = false;
    ppu->stat_before = 0;
    ppu->lyc_before = 0;

    state_bytes(io, ppu->line_registers, sizeof(ppu->line_registers));

    uint8_t write_count = (uint8_t)ppu->write_count;

    state_u8(io, &write_count);
    state_require(io, write_count <= PPU_WRITE_LOG_SIZE);
    ppu->write_count = write_count;

    /* All of the log, so that the size does not depend on the count. */
    for (unsigned i = 0; i < PPU_WRITE_LOG_SIZE; i++) {
        PpuRegisterWrite *write = &ppu->writes[i];

        state_u16(io, &write->dot);
        state_require(io, write->dot < PPU_DOTS_PER_LINE);
        state_u8(io, &write->reg);
        state_require(io, write->reg < PPU_LOGGED_COUNT);
        state_u8(io, &write->value);
    }

    state_bytes(io, ppu->vram, sizeof(ppu->vram));
    state_bytes(io, ppu->oam, sizeof(ppu->oam));
    state_bytes(io, ppu->oam_extra, sizeof(ppu->oam_extra));

    for (size_t i = 0; i < PPU_OAM_EXTRA_SIZE; i++) {
        state_require(io, ppu->oam_extra[i] == 0 ||
                          hardware_is_cgb(*ppu->hardware));
    }

    for (size_t i = 0; i < PPU_SPRITE_COUNT; i++) {
        state_bytes(io, ppu->sprite_positions[i],
                    sizeof(ppu->sprite_positions[i]));
    }

    state_u8(io, &ppu->scanned_sprites);
    state_require(io, ppu->scanned_sprites <= PPU_SPRITE_COUNT);
    state_bytes(io, ppu->last_position, sizeof(ppu->last_position));
    ppu->oam_use = PPU_OAM_FREE;
    state_bytes(io, ppu->bg_palettes, sizeof(ppu->bg_palettes));
    state_bytes(io, ppu->obj_palettes, sizeof(ppu->obj_palettes));

    /* A front end looks its colours up with these: a shade on a DMG, RGB555
     * on a CGB. */
    uint16_t highest = hardware_is_cgb(*ppu->hardware) ? 0x7FFF : 3;

    for (size_t i = 0; i < PPU_SCREEN_WIDTH * PPU_SCREEN_HEIGHT; i++) {
        state_u16(io, &ppu->framebuffer[i]);
        state_require(io, ppu->framebuffer[i] <= highest);
    }

    /* All of this log too. */
    uint8_t hold_count = (uint8_t)ppu->oam_hold_count;

    state_u8(io, &hold_count);
    state_require(io, hold_count <= PPU_OAM_LOG_SIZE);
    ppu->oam_hold_count = hold_count;

    for (unsigned i = 0; i < PPU_OAM_LOG_SIZE; i++) {
        PpuOamHold *hold = &ppu->oam_holds[i];

        state_u16(io, &hold->dot);
        state_require(io, hold->dot < PPU_DOTS_PER_LINE);
        state_u8(io, &hold->index);
        state_u8(io, &hold->before);
    }
}
