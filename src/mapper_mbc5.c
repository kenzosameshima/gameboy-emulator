#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <memory_map.h>

#include "mapper.h"

/*
 * MBC5: up to 8 MiB of ROM in 16 KiB banks and 128 KiB of RAM in 8 KiB
 * banks. Register writes land in 0000-5FFF:
 *
 *   0000-1FFF  RAM enable (exactly 0x0A enables)
 *   2000-2FFF  ROM bank, low 8 bits
 *   3000-3FFF  ROM bank, bit 8 (bit 0 of the value)
 *   4000-5FFF  RAM bank, 4 bits. On rumble cartridges bit 3 drives the motor
 *              instead of reaching the RAM, which leaves 3 bits
 *
 * Rumble cartridges are a mapper of their own, CARTRIDGE_MAPPER_MBC5_RUMBLE,
 * with the same registers but for that bit. Only they have a step(), so the
 * time the motor is on is counted without costing the others anything.
 *
 * Unlike MBC1 and MBC3, bank 0 is an ordinary choice for the switchable
 * window, so there is no 0 -> 1 remap.
 */

enum {
    MBC5_RAM_ENABLE_END = 0x1FFF,
    MBC5_ROM_BANK_LOW_END = 0x2FFF,
    MBC5_ROM_BANK_HIGH_END = 0x3FFF,
    MBC5_RAM_BANK_END = 0x5FFF,
    MBC5_RAM_ENABLE_VALUE = 0x0A,
    MBC5_RUMBLE_MOTOR = 0x08,       /* of a write to 4000-5FFF */
    MBC5_RUMBLE_BANK_MASK = 0x07
};

static void mbc5_reset(Cartridge *cartridge)
{
    cartridge->state.mbc5 = (Mbc5State){
        .ram_enabled = false,
        .rom_bank = 1,
        .ram_bank = 0,
        .motor = false,
        .on_cycles = 0,
        .period_cycles = 0
    };
}

static uint8_t mbc5_read_rom(const Cartridge *cartridge, uint16_t address)
{
    size_t bank = 0;

    if (address >= CARTRIDGE_ROM_BANK_SIZE) {
        bank = cartridge->state.mbc5.rom_bank & cartridge->rom_bank_mask;
    }

    return cartridge_rom_byte(
        cartridge,
        bank * CARTRIDGE_ROM_BANK_SIZE +
            (address & (CARTRIDGE_ROM_BANK_SIZE - 1))
    );
}

static void mbc5_write_rom(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    Mbc5State *mbc5 = &cartridge->state.mbc5;

    if (address <= MBC5_RAM_ENABLE_END) {
        mbc5->ram_enabled = value == MBC5_RAM_ENABLE_VALUE;
    } else if (address <= MBC5_ROM_BANK_LOW_END) {
        mbc5->rom_bank = (uint16_t)((mbc5->rom_bank & 0x100) | value);
    } else if (address <= MBC5_ROM_BANK_HIGH_END) {
        mbc5->rom_bank = (uint16_t)(
            (mbc5->rom_bank & 0x0FF) | ((value & 0x01) << 8)
        );
    } else if (address <= MBC5_RAM_BANK_END) {
        mbc5->ram_bank = (uint8_t)(value & 0x0F);
    }
}

static void mbc5_rumble_write_rom(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    if (address > MBC5_ROM_BANK_HIGH_END && address <= MBC5_RAM_BANK_END) {
        cartridge->state.mbc5.motor = (value & MBC5_RUMBLE_MOTOR) != 0;
        value &= MBC5_RUMBLE_BANK_MASK;
    }

    mbc5_write_rom(cartridge, address, value);
}

/*
 * Games set the strength by switching the motor on and off quickly, so what
 * counts is the share of the time it was on.
 */
static void mbc5_rumble_step(Cartridge *cartridge, CpuCycles cycles)
{
    Mbc5State *mbc5 = &cartridge->state.mbc5;

    mbc5->period_cycles += cycles;

    if (mbc5->motor) {
        mbc5->on_cycles += cycles;
    }
}

static uint16_t mbc5_rumble_take(Cartridge *cartridge)
{
    Mbc5State *mbc5 = &cartridge->state.mbc5;
    uint16_t share = 0;

    if (mbc5->period_cycles != 0) {
        share = (uint16_t)(mbc5->on_cycles * UINT16_MAX / mbc5->period_cycles);
    }

    mbc5->on_cycles = 0;
    mbc5->period_cycles = 0;

    return share;
}

static bool mbc5_ram_available(const Cartridge *cartridge)
{
    return cartridge->ram != NULL &&
           cartridge->ram_size != 0 &&
           cartridge->state.mbc5.ram_enabled;
}

static size_t mbc5_ram_offset(const Cartridge *cartridge, uint16_t address)
{
    size_t offset = (size_t)cartridge->state.mbc5.ram_bank *
                        CARTRIDGE_RAM_BANK_SIZE +
                    (size_t)(address - MEM_CART_RAM_START);

    return offset % cartridge->ram_size;
}

static uint8_t mbc5_read_ram(const Cartridge *cartridge, uint16_t address)
{
    if (!mbc5_ram_available(cartridge)) {
        return 0xFF;
    }

    return cartridge->ram[mbc5_ram_offset(cartridge, address)];
}

static void mbc5_write_ram(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    if (!mbc5_ram_available(cartridge)) {
        return;
    }

    cartridge->ram[mbc5_ram_offset(cartridge, address)] = value;
}

static void mbc5_sync_state(Cartridge *cartridge, StateIo *io)
{
    Mbc5State *mbc5 = &cartridge->state.mbc5;

    state_bool(io, &mbc5->ram_enabled);
    state_u16(io, &mbc5->rom_bank);
    state_require(io, mbc5->rom_bank <= 0x1FF);
    state_u8(io, &mbc5->ram_bank);
    state_require(io, mbc5->ram_bank <= 0x0F);
}

/*
 * The motor is saved as bit 3 of the bank byte, where a write has it: no
 * other MBC5 state has a field more, and a state from before the motor was
 * emulated, which kept that bit in ram_bank, loads with it.
 */
static void mbc5_rumble_sync_state(Cartridge *cartridge, StateIo *io)
{
    Mbc5State *mbc5 = &cartridge->state.mbc5;
    uint8_t written = 0;

    /* As state_bool() does: a load must not read what it is about to set. */
    if (!io->loading) {
        written = (uint8_t)(mbc5->ram_bank |
                            (mbc5->motor ? MBC5_RUMBLE_MOTOR : 0));
    }

    state_bool(io, &mbc5->ram_enabled);
    state_u16(io, &mbc5->rom_bank);
    state_require(io, mbc5->rom_bank <= 0x1FF);
    state_u8(io, &written);
    state_require(io, written <= 0x0F);
    mbc5->ram_bank = (uint8_t)(written & MBC5_RUMBLE_BANK_MASK);
    mbc5->motor = (written & MBC5_RUMBLE_MOTOR) != 0;
}

const MapperOps MAPPER_MBC5 = {
    .reset = mbc5_reset,
    .read_rom = mbc5_read_rom,
    .write_rom = mbc5_write_rom,
    .read_ram = mbc5_read_ram,
    .write_ram = mbc5_write_ram,
    .sync_state = mbc5_sync_state
};

const MapperOps MAPPER_MBC5_RUMBLE = {
    .reset = mbc5_reset,
    .read_rom = mbc5_read_rom,
    .write_rom = mbc5_rumble_write_rom,
    .read_ram = mbc5_read_ram,
    .write_ram = mbc5_write_ram,
    .step = mbc5_rumble_step,
    .take_rumble = mbc5_rumble_take,
    .sync_state = mbc5_rumble_sync_state
};
