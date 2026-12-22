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
 *
 * The PPU keeps the DMG's position in the frame: Pan Docs says that LY and
 * STAT depend on the header, and the Mooneye ROMs skip them.
 */

enum {
    /*
     * From Mooneye's boot_div-cgbABCDE: its first read of DIV comes 34 M-cycles
     * after the entry point, right after DIV has turned 27, so the counter was
     * 2700 - 34 * 4 at the entry point.
     *
     * How long the boot ROM runs depends on the header (Pan Docs gives no
     * value for that reason), so this is exact only for headers like that
     * ROM's: compatibility mode, not published by Nintendo. No source gives a
     * measured value for CGB mode, which starts with this one too.
     */
    CGB_BOOT_DIVIDER = 0x2678,

    HEADER_TITLE = 0x0134,
    HEADER_TITLE_SIZE = 16,
    HEADER_NEW_LICENSEE = 0x0144,
    HEADER_OLD_LICENSEE = 0x014B,

    OLD_LICENSEE_NINTENDO = 0x01,
    OLD_LICENSEE_USE_NEW = 0x33
};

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
    }

    emulator->timer.divider = CGB_BOOT_DIVIDER;

    /* Pan Docs. Mooneye's boot_hwio-C has 00 too, but does not check it. */
    emulator->dma.register_value = 0x00;

    /* 00 and FF in turn (disassembly), except on the first revision, CGB 0. */
    for (unsigned i = 0; i < APU_WAVE_RAM_SIZE; i++) {
        emulator->apu.wave_ram[i] = i % 2 == 0 ? 0x00 : 0xFF;
    }
}
