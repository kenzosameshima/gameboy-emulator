#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <memory_map.h>

#include "mapper.h"

/*
 * Hudson HuC1: up to 1 MiB of ROM in 16 KiB banks, RAM in 8 KiB banks and an
 * infrared port. Register writes land in 0000-5FFF:
 *
 *   0000-1FFF  selects what A000-BFFF shows: the infrared port (low nibble
 *              0xE) or the RAM (anything else)
 *   2000-3FFF  ROM bank, 6 bits
 *   4000-5FFF  RAM bank
 *
 * The first register is not the RAM enable of an MBC1. Games write 0x0A and
 * 0x00 there as if it were, but the RAM can be read and written either way.
 * Bank 0 is an ordinary choice for the switchable window.
 *
 * The port reads 0xC1 when it sees light and 0xC0 when it does not, and a
 * write switches the cartridge's own on (1) or off (0). It does not see its
 * own; the front end brings a partner's.
 */

enum {
    HUC1_SELECT_END = 0x1FFF,
    HUC1_ROM_BANK_END = 0x3FFF,
    HUC1_RAM_BANK_END = 0x5FFF,

    HUC1_SELECT_INFRARED = 0x0E,
    HUC1_ROM_BANK_BITS = 0x3F,
    HUC1_RAM_BANK_BITS = 0x07,

    HUC1_NO_LIGHT = 0xC0
};

static void huc1_reset(Cartridge *cartridge)
{
    cartridge->state.huc1 = (Huc1State){
        .infrared_selected = false,
        .rom_bank = 1,
        .ram_bank = 0,
        .infrared_light = false,
        .infrared_led = false
    };
}

static uint8_t huc1_read_rom(const Cartridge *cartridge, uint16_t address)
{
    size_t bank = 0;

    if (address >= CARTRIDGE_ROM_BANK_SIZE) {
        bank = cartridge->state.huc1.rom_bank & cartridge->rom_bank_mask;
    }

    return cartridge_rom_byte(
        cartridge,
        bank * CARTRIDGE_ROM_BANK_SIZE +
            (address & (CARTRIDGE_ROM_BANK_SIZE - 1))
    );
}

static void huc1_write_rom(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    Huc1State *huc1 = &cartridge->state.huc1;

    if (address <= HUC1_SELECT_END) {
        huc1->infrared_selected = (value & 0x0F) == HUC1_SELECT_INFRARED;
    } else if (address <= HUC1_ROM_BANK_END) {
        huc1->rom_bank = (uint8_t)(value & HUC1_ROM_BANK_BITS);
    } else if (address <= HUC1_RAM_BANK_END) {
        huc1->ram_bank = (uint8_t)(value & HUC1_RAM_BANK_BITS);
    }

    /* 6000-7FFF does nothing. Games write there as they would on an MBC1. */
}

static bool huc1_has_ram(const Cartridge *cartridge)
{
    return cartridge->ram != NULL && cartridge->ram_size != 0;
}

static size_t huc1_ram_offset(const Cartridge *cartridge, uint16_t address)
{
    size_t offset = (size_t)cartridge->state.huc1.ram_bank *
                        CARTRIDGE_RAM_BANK_SIZE +
                    (size_t)(address - MEM_CART_RAM_START);

    return offset % cartridge->ram_size;
}

static uint8_t huc1_read_ram(const Cartridge *cartridge, uint16_t address)
{
    if (cartridge->state.huc1.infrared_selected) {
        return (uint8_t)(HUC1_NO_LIGHT |
                         (cartridge->state.huc1.infrared_light ? 1 : 0));
    }

    if (!huc1_has_ram(cartridge)) {
        return 0xFF;
    }

    return cartridge->ram[huc1_ram_offset(cartridge, address)];
}

static void huc1_write_ram(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    if (cartridge->state.huc1.infrared_selected) {
        cartridge->state.huc1.infrared_led = (value & 0x01) != 0;
        return;
    }

    if (!huc1_has_ram(cartridge)) {
        return;
    }

    cartridge->ram[huc1_ram_offset(cartridge, address)] = value;
}

static void huc1_sync_state(Cartridge *cartridge, StateIo *io)
{
    Huc1State *huc1 = &cartridge->state.huc1;

    state_bool(io, &huc1->infrared_selected);
    state_u8(io, &huc1->rom_bank);
    state_require(io, huc1->rom_bank <= HUC1_ROM_BANK_BITS);
    state_u8(io, &huc1->ram_bank);
    state_require(io, huc1->ram_bank <= HUC1_RAM_BANK_BITS);
    state_bool(io, &huc1->infrared_led);
}

const MapperOps MAPPER_HUC1 = {
    .reset = huc1_reset,
    .read_rom = huc1_read_rom,
    .write_rom = huc1_write_rom,
    .read_ram = huc1_read_ram,
    .write_ram = huc1_write_ram,
    .sync_state = huc1_sync_state
};
