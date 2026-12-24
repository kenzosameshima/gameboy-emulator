#include <stdint.h>
#include <string.h>

#include <memory.h>

/*
 * The registers, on a CGB with a CPU CGB C. A DMG has none of them. Sources,
 * by the names used below:
 *
 *   Pan Docs  gbdev.io/pandocs, "CGB Registers" and "Power Up Sequence"
 *   Mooneye   misc/boot_hwio-C and misc/bits/unused_hwio-C of the Mooneye
 *             test suite, checked on real consoles. Their ROMs have no CGB
 *             flag, so they show compatibility mode only
 *   SameBoy   the emulator, Core/memory.c
 *
 *         CGB mode               compatibility mode
 *   SVBK  F8 | the 3 bits        FF, the bank stays 1
 *   FF72  all 8 bits             all 8 bits
 *   FF73  all 8 bits             all 8 bits
 *   FF74  all 8 bits             FF
 *   FF75  8F | bits 4-6          8F | bits 4-6
 *
 * These start at 0, so a reset needs nothing from the CGB's boot state.
 */
enum {
    SVBK_BANK_BITS = 0x07,
    SVBK_UNUSED_BITS = 0xF8,
    FF75_BITS = 0x70,
    FF75_UNUSED_BITS = 0x8F
};

/* Where a work RAM address is in the banks. Only D000-DFFF moves. */
static size_t wram_index(const Memory *memory, uint16_t address)
{
    size_t index = (size_t)(address - MEM_WRAM_START);

    /* Bank 1 is where the address says; 0 selects it too. */
    if (index >= MEM_WRAM_BANK_SIZE && memory->svbk > 1) {
        index += (size_t)(memory->svbk - 1) * MEM_WRAM_BANK_SIZE;
    }

    return index;
}

static uint8_t read_register(const Memory *memory, uint16_t address)
{
    HardwareMode mode = *memory->hardware;

    if (!hardware_is_cgb(mode)) {
        return 0xFF;
    }

    switch (address) {
        case MEM_SVBK_ADDRESS:
            /* CGB mode: Pan Docs (F8 after the boot ROM). Compatibility mode:
             * Pan Docs; Mooneye, both ROMs. */
            return hardware_in_cgb_mode(mode)
                ? (uint8_t)(SVBK_UNUSED_BITS | memory->svbk)
                : 0xFF;

        case MEM_FF72_ADDRESS:
            /* Pan Docs; Mooneye, both ROMs. */
            return memory->ff72;

        case MEM_FF73_ADDRESS:
            return memory->ff73;

        case MEM_FF74_ADDRESS:
            /* Pan Docs; Mooneye, both ROMs, for compatibility mode. */
            return hardware_in_cgb_mode(mode) ? memory->ff74 : 0xFF;

        case MEM_FF75_ADDRESS:
            /* Pan Docs for bits 4-6; Mooneye for the others reading 1, which
             * is assumed to hold in CGB mode too. */
            return (uint8_t)(FF75_UNUSED_BITS | memory->ff75);

        default:
            return 0xFF;
    }
}

static void write_register(Memory *memory, uint16_t address, uint8_t value)
{
    HardwareMode mode = *memory->hardware;

    if (!hardware_is_cgb(mode)) {
        return;
    }

    switch (address) {
        case MEM_SVBK_ADDRESS:
            /* Locked in compatibility mode (SameBoy). No test ROM shows it,
             * and Pan Docs only says what a read gives. */
            if (hardware_in_cgb_mode(mode)) {
                memory->svbk = value & SVBK_BANK_BITS;
            }
            break;

        case MEM_FF72_ADDRESS:
            memory->ff72 = value;
            break;

        case MEM_FF73_ADDRESS:
            memory->ff73 = value;
            break;

        case MEM_FF74_ADDRESS:
            /* In compatibility mode it reads FF whatever is written. */
            if (hardware_in_cgb_mode(mode)) {
                memory->ff74 = value;
            }
            break;

        case MEM_FF75_ADDRESS:
            memory->ff75 = value & FF75_BITS;
            break;

        default:
            break;
    }
}

/*
 * What a DMG's work RAM holds at power on, which its boot ROM does not touch:
 * pages of 00 and of FF by turns, the other way round in every second 2 KiB. In
 * gambatte's dump of a console (wram_dumper_dmg08.bin) 98% of the bits are so,
 * and the rest are scattered. Its ROMs that copy a page they never wrote into OAM
 * go by it (oamdma_srcFE00_readFE00 and _busyread0000, oamdma_srcFF00_readFE00).
 * Other consoles can differ.
 */
static uint8_t dmg_power_on_byte(size_t index)
{
    bool odd_page = (index & 0x0100) != 0;
    bool swapped = (index & 0x0800) != 0;

    return odd_page != swapped ? 0xFF : 0x00;
}

void memory_init(Memory *memory, const HardwareMode *hardware)
{
    memory->hardware = hardware;
    memset(memory->wram, 0, sizeof(memory->wram));

    if (!hardware_is_cgb(*hardware)) {
        for (size_t i = 0; i < 2 * (size_t)MEM_WRAM_BANK_SIZE; i++) {
            memory->wram[i] = dmg_power_on_byte(i);
        }
    }

    memset(memory->hram, 0, sizeof(memory->hram));
    memory->svbk = 0;
    memory->ff72 = 0;
    memory->ff73 = 0;
    memory->ff74 = 0;
    memory->ff75 = 0;
}

uint8_t memory_read(const Memory *memory, uint16_t address)
{
    if (address >= MEM_WRAM_START && address <= MEM_WRAM_END) {
        return memory->wram[wram_index(memory, address)];
    }

    if (address >= MEM_HRAM_START && address <= MEM_HRAM_END) {
        return memory->hram[address - MEM_HRAM_START];
    }

    return read_register(memory, address);
}

void memory_write(Memory *memory, uint16_t address, uint8_t value)
{
    if (address >= MEM_WRAM_START && address <= MEM_WRAM_END) {
        memory->wram[wram_index(memory, address)] = value;
        return;
    }

    if (address >= MEM_HRAM_START && address <= MEM_HRAM_END) {
        memory->hram[address - MEM_HRAM_START] = value;
        return;
    }

    write_register(memory, address, value);
}

void memory_sync_state(Memory *memory, StateIo *io)
{
    /* Only CGB mode can have selected a bank. */
    state_u8(io, &memory->svbk);
    state_require(io, memory->svbk <= (hardware_in_cgb_mode(*memory->hardware)
                                       ? SVBK_BANK_BITS : 0));
    state_u8(io, &memory->ff72);
    state_u8(io, &memory->ff73);
    state_u8(io, &memory->ff74);
    state_u8(io, &memory->ff75);
    state_require(io, (memory->ff75 & ~FF75_BITS) == 0);
    state_bytes(io, memory->wram, sizeof(memory->wram));
    state_bytes(io, memory->hram, sizeof(memory->hram));
}
