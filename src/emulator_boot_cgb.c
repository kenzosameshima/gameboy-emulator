#include <stdint.h>

#include "emulator_internal.h"

/*
 * What the CGB's boot ROM leaves where the DMG's leaves something else. The
 * console is one with a CPU CGB C. Sources, by the names used below:
 *
 *   Pan Docs     gbdev.io/pandocs, "Power Up Sequence"
 *   Mooneye      misc/boot_regs-cgb, boot_div-cgbABCDE and boot_hwio-C of the
 *                Mooneye test suite, checked on real consoles. Their ROMs have
 *                no CGB flag, so they show compatibility mode only
 *   disassembly  codeberg.org/ISSOtm/gb-bootroms, src/cgb.asm
 *   collection   github.com/c-sp/game-boy-test-roms: the pictures of DMG ROMs
 *                on a CGB, dmg-acid2-cgb.png and mealybug's *_cgb_c.png
 *   gambatte     the emulator's test ROMs, in the same collection. The ones
 *                used here were checked on a CPU CGB C, in CGB mode
 *
 * In compatibility mode the PPU keeps the DMG's position in the frame: Pan Docs
 * says that LY and STAT depend on the header, and the Mooneye ROMs skip them.
 */

enum {
    /*
     * From Mooneye's boot_div-cgbABCDE: its first read of DIV comes 34 M-cycles
     * after the entry point, right after DIV has turned 27, so the counter was
     * 2700 - 34 * 4 at the entry point.
     *
     * How long the boot ROM runs depends on the header (Pan Docs gives no
     * value for that reason), so this is exact only for headers like that
     * ROM's: compatibility mode, not published by Nintendo.
     */
    COMPATIBILITY_BOOT_DIVIDER = 0x2678,

    /*
     * From gambatte's div/start_inc_1 and _2: DIV turns 1F between the 23rd and
     * the 24th M-cycle after the entry point, so the counter was 1F00 - 24 * 4.
     * That emulator starts with this value too (initstate.cpp).
     */
    CGB_BOOT_DIVIDER = 0x1EA0,

    HEADER_TITLE = 0x0134,
    HEADER_TITLE_SIZE = 16,
    HEADER_NEW_LICENSEE = 0x0144,
    HEADER_OLD_LICENSEE = 0x014B,

    OLD_LICENSEE_NINTENDO = 0x01,
    OLD_LICENSEE_USE_NEW = 0x33
};

/* Writes the four colours of palette `palette`, RGB555 with red lowest. */
static void set_palette(
    uint8_t memory[PPU_PALETTE_MEMORY_SIZE],
    unsigned palette,
    const uint16_t colors[4]
)
{
    for (unsigned i = 0; i < 4; i++) {
        memory[palette * 8 + i * 2] = (uint8_t)colors[i];
        memory[palette * 8 + i * 2 + 1] = (uint8_t)(colors[i] >> 8);
    }
}

/*
 * Palette memory and its index registers.
 *
 * The boot ROM fades its logo out to an all white background, and writes just
 * the first byte of the sprites' palettes, 00 (Pan Docs, "Palettes";
 * disassembly). What the rest holds is random on a real console. Here it is 0,
 * so that every run is the same.
 *
 * For a DMG game it then writes background palette 0 and sprite palettes 0
 * and 1. It picks them by the title; that is left out, and every game gets
 * the ones of a title it does not know (disassembly, combination 0: palette
 * 29 for the background and 4 for both kinds of sprites). The pictures of the
 * collection show the same colours.
 *
 * The index registers are left where those writes ended (disassembly; Mooneye
 * boot_hwio-C for compatibility mode, C8 and D0 with the unused bit).
 */
static void load_boot_palettes(Ppu *ppu, HardwareMode mode)
{
    static const uint16_t white[4] = { 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF };
    static const uint16_t background[4] = { 0x7FFF, 0x1BEF, 0x6180, 0x0000 };
    static const uint16_t sprites[4] = { 0x7FFF, 0x421F, 0x1CF2, 0x0000 };

    for (unsigned palette = 0; palette < 8; palette++) {
        set_palette(ppu->bg_palettes, palette, white);
    }

    /* 64 bytes, which brings the index back to 0, and 1 byte. */
    ppu->bcps = 0x80;
    ppu->ocps = 0x81;

    if (!hardware_in_cgb_mode(mode)) {
        set_palette(ppu->bg_palettes, 0, background);
        set_palette(ppu->obj_palettes, 0, sprites);
        set_palette(ppu->obj_palettes, 1, sprites);
        ppu->bcps = 0x88;
        ppu->ocps = 0x90;
    }
}

/*
 * The sound registers read as the DMG's do. Channel 1 still plays the second
 * note of the start-up sound, at volume 0. The boot ROM writes 80 to NR11,
 * which is a length of 64, and frequency 7C1 to NR13 and NR14 (disassembly).
 *
 * A trigger does not move the duty step, so a program can hear where in its
 * waveform the note was: gambatte's eight ch1_init_pos ROMs sample that. With
 * the note's 252 T-cycles a step, only this place, to an M-cycle, gives what
 * all eight expect. For compatibility mode, where the boot ROM takes another
 * time, it is assumed.
 */
static void load_boot_note(Apu *apu)
{
    ApuChannel *channel = &apu->channel[0];

    apu->registers[APU_NR13_ADDRESS - APU_REGISTERS_START] = 0xC1;
    apu->registers[APU_NR14_ADDRESS - APU_REGISTERS_START] = 0x87;
    channel->length = 64;
    channel->position = 6;
    channel->timer = 148;
}

static uint8_t header_byte(const Emulator *emulator, unsigned address)
{
    return cartridge_read(&emulator->cartridge, (uint16_t)address);
}

/*
 * The number the boot ROM picks the colours of a DMG game with: the sum of
 * the title's bytes if Nintendo published it, or 0. It is left in B (Pan
 * Docs).
 */
static uint8_t title_checksum(const Emulator *emulator)
{
    uint8_t old_licensee = header_byte(emulator, HEADER_OLD_LICENSEE);
    bool nintendo = old_licensee == OLD_LICENSEE_NINTENDO;

    if (old_licensee == OLD_LICENSEE_USE_NEW) {
        nintendo = header_byte(emulator, HEADER_NEW_LICENSEE) == '0' &&
                   header_byte(emulator, HEADER_NEW_LICENSEE + 1) == '1';
    }

    uint8_t sum = 0;

    for (unsigned i = 0; nintendo && i < HEADER_TITLE_SIZE; i++) {
        sum = (uint8_t)(sum + header_byte(emulator, HEADER_TITLE + i));
    }

    return sum;
}

void emulator_apply_cgb_boot_state(Emulator *emulator)
{
    Registers *registers = &emulator->cpu.registers;

    /* The same in both modes (Pan Docs; Mooneye boot_regs-cgb). SP and PC are
     * the DMG's. */
    registers->a = 0x11;
    registers->f = FLAG_Z;
    registers->b = 0x00;
    registers->c = 0x00;

    if (hardware_in_cgb_mode(emulator->hardware)) {
        /* Pan Docs. */
        registers->d = 0xFF;
        registers->e = 0x56;
        registers->h = 0x00;
        registers->l = 0x0D;

        /* P1 stays CF (Pan Docs): this path never writes it (disassembly). */

        emulator->timer.divider = CGB_BOOT_DIVIDER;
        ppu_enter_cgb_boot_phase(&emulator->ppu);
    } else {
        uint8_t checksum = title_checksum(emulator);

        /* Pan Docs; Mooneye boot_regs-cgb for a checksum of 0. */
        registers->b = checksum;
        registers->d = 0x00;
        registers->e = 0x08;
        registers->h = 0x00;
        registers->l = 0x7C;

        /* For these two the boot ROM also puts the logo on the map, for games
         * that move it, and HL is left where that ended (Pan Docs). */
        if (checksum == 0x43 || checksum == 0x58) {
            registers->h = 0x99;
            registers->l = 0x1A;
            ppu_load_boot_map(&emulator->ppu);
        }

        /* Neither group selected, so P1 reads FF (Mooneye boot_hwio-C): the
         * player can pick colours with the buttons, and the boot ROM leaves
         * them like this each time it has read them (disassembly). */
        joypad_write(&emulator->joypad, 0x30);

        emulator->timer.divider = COMPATIBILITY_BOOT_DIVIDER;
    }

    load_boot_palettes(&emulator->ppu, emulator->hardware);

    /* Pan Docs. Mooneye's boot_hwio-C has 00 too, but does not check it. */
    emulator->dma.register_value = 0x00;

    /* 00 and FF in turn (disassembly), except on the first revision, CGB 0. */
    for (unsigned i = 0; i < APU_WAVE_RAM_SIZE; i++) {
        emulator->apu.wave_ram[i] = i % 2 == 0 ? 0x00 : 0xFF;
    }

    load_boot_note(&emulator->apu);
}
