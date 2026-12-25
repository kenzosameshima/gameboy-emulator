#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cycles.h>
#include <memory_map.h>

#include "mapper.h"

/*
 * MBC7: up to 2 MiB of ROM in 16 KiB banks, a two-axis accelerometer (an
 * ADXL202E) and a serial EEPROM (a 93LC56) instead of RAM. Register writes land
 * in 0000-5FFF:
 *
 *   0000-1FFF  first enable (exactly 0A enables)
 *   2000-3FFF  ROM bank, 7 bits (0 is a real choice, as on an MBC5)
 *   4000-5FFF  second enable (exactly 40 enables)
 *
 * With both enables on, bits 4 to 7 of an address in A000-AFFF pick a register:
 *
 *   0  writing 55 erases the latched sample: both axes read 8000
 *   1  writing AA latches a sample, if the last one was erased
 *   2  X, low byte     3  X, high byte
 *   4  Y, low byte     5  Y, high byte
 *   6  reads 00
 *   8  the EEPROM's pins: bit 7 CS, bit 6 CLK, bit 1 DI, bit 0 DO
 *
 * Everything else, and all of B000-BFFF, reads FF.
 *
 * The EEPROM follows its datasheet (Microchip DS21712): 128 words of 16 bits,
 * written to one bit at a time. With CS high it takes DI at each rising edge of
 * CLK: a 1 to start, two bits of opcode, eight of address (the first is ignored)
 * and, for WRITE and WRAL, 16 of data. READ gives a 0 and then the word, and
 * goes on to the next words for as long as it is clocked. A program cycle starts
 * when CS goes low after the last bit. It takes time, in which DO reads 0 with
 * CS high and no command is taken. Otherwise DO floats, which reads as 1.
 */

enum {
    MBC7_ENABLE_LOW_END = 0x1FFF,
    MBC7_ROM_BANK_END = 0x3FFF,
    MBC7_ENABLE_HIGH_END = 0x5FFF,
    MBC7_REGISTERS_END = 0xAFFF,
    MBC7_ENABLE_LOW_VALUE = 0x0A,
    MBC7_ENABLE_HIGH_VALUE = 0x40,
    MBC7_LAST_ROM_BANK = 0x7F,

    MBC7_ERASE_LATCH = 0x0,
    MBC7_LATCH = 0x1,
    MBC7_X_LOW = 0x2,
    MBC7_X_HIGH = 0x3,
    MBC7_Y_LOW = 0x4,
    MBC7_Y_HIGH = 0x5,
    MBC7_ZERO = 0x6,
    MBC7_EEPROM = 0x8,

    MBC7_ERASE_LATCH_VALUE = 0x55,
    MBC7_LATCH_VALUE = 0xAA,

    MBC7_ERASED_SAMPLE = 0x8000,
    MBC7_LEVEL_SAMPLE = 0x81D0,
    MBC7_COUNTS_PER_G = 0x70,

    MBC7_PIN_CS = 0x80,
    MBC7_PIN_CLK = 0x40,
    MBC7_PIN_DI = 0x02,
    MBC7_PIN_DO = 0x01,

    MBC7_COMMAND_BITS = 10,
    MBC7_WORD_BITS = 16,
    MBC7_WORDS = 128,

    /* The top two bits of a command, or four if those are 0. */
    MBC7_OPCODE_MASK = 0x300,
    MBC7_WRITE = 0x100,
    MBC7_READ = 0x200,
    MBC7_ERASE = 0x300,
    MBC7_LONG_OPCODE_MASK = 0x3C0,
    MBC7_WRITE_DISABLE = 0x000,
    MBC7_WRITE_ALL = 0x040,
    MBC7_ERASE_ALL = 0x080,

    /* The datasheet's typical times, in T-cycles: 4 ms to write or erase a
     * word, 8 ms to erase all of them and 16 ms to write them. */
    MBC7_WORD_CYCLES = 16777,
    MBC7_ERASE_ALL_CYCLES = 33554,
    MBC7_WRITE_ALL_CYCLES = 67109
};

static void mbc7_reset(Cartridge *cartridge)
{
    cartridge->state.mbc7 = (Mbc7State){
        .rom_bank = 1,
        .x = MBC7_ERASED_SAMPLE,
        .y = MBC7_ERASED_SAMPLE
    };

    /* A new EEPROM comes erased. */
    memset(cartridge->ram, 0xFF, cartridge->ram_size);
}

static uint8_t mbc7_read_rom(const Cartridge *cartridge, uint16_t address)
{
    size_t bank = 0;

    if (address >= CARTRIDGE_ROM_BANK_SIZE) {
        bank = cartridge->state.mbc7.rom_bank & cartridge->rom_bank_mask;
    }

    return cartridge_rom_byte(
        cartridge,
        bank * CARTRIDGE_ROM_BANK_SIZE +
            (address & (CARTRIDGE_ROM_BANK_SIZE - 1))
    );
}

static void mbc7_write_rom(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    Mbc7State *mbc7 = &cartridge->state.mbc7;

    if (address <= MBC7_ENABLE_LOW_END) {
        mbc7->enabled_low = value == MBC7_ENABLE_LOW_VALUE;
    } else if (address <= MBC7_ROM_BANK_END) {
        mbc7->rom_bank = value & MBC7_LAST_ROM_BANK;
    } else if (address <= MBC7_ENABLE_HIGH_END) {
        mbc7->enabled_high = value == MBC7_ENABLE_HIGH_VALUE;
    }
}

/* The word at an address, in the cartridge RAM with its high byte first. */
static uint16_t eeprom_word(const Cartridge *cartridge, unsigned address)
{
    const uint8_t *bytes = cartridge->ram + 2 * (address % MBC7_WORDS);

    return (uint16_t)(bytes[0] << 8 | bytes[1]);
}

static void eeprom_set_word(
    Cartridge *cartridge,
    unsigned address,
    uint16_t word
)
{
    uint8_t *bytes = cartridge->ram + 2 * (address % MBC7_WORDS);

    bytes[0] = (uint8_t)(word >> 8);
    bytes[1] = (uint8_t)word;
}

static void eeprom_set_all(Cartridge *cartridge, uint16_t word)
{
    for (unsigned address = 0; address < MBC7_WORDS; address++) {
        eeprom_set_word(cartridge, address, word);
    }
}

static void eeprom_enter(Mbc7Eeprom *eeprom, Mbc7EepromPhase phase)
{
    eeprom->phase = (uint8_t)phase;
    eeprom->bits = 0;
}

/* All 10 bits of a command are in. */
static void eeprom_begin(Mbc7Eeprom *eeprom)
{
    Mbc7EepromPhase program = eeprom->write_enabled ? MBC7_EEPROM_COMPLETE
                                                    : MBC7_EEPROM_DONE;

    switch (eeprom->command & MBC7_OPCODE_MASK) {
        case MBC7_READ:
            /* The zero ahead of the data. */
            eeprom->data_out = false;
            eeprom_enter(eeprom, MBC7_EEPROM_READ);
            return;

        case MBC7_WRITE:
            eeprom_enter(eeprom, MBC7_EEPROM_DATA);
            return;

        case MBC7_ERASE:
            eeprom_enter(eeprom, program);
            return;

        default:
            break;
    }

    switch (eeprom->command & MBC7_LONG_OPCODE_MASK) {
        case MBC7_WRITE_ALL:
            eeprom_enter(eeprom, MBC7_EEPROM_DATA);
            break;

        case MBC7_ERASE_ALL:
            eeprom_enter(eeprom, program);
            break;

        case MBC7_WRITE_DISABLE:
            eeprom->write_enabled = false;
            eeprom_enter(eeprom, MBC7_EEPROM_DONE);
            break;

        default:
            eeprom->write_enabled = true;
            eeprom_enter(eeprom, MBC7_EEPROM_DONE);
            break;
    }
}

/* The next bit of data, from the next word when one is through. */
static void eeprom_give_bit(Cartridge *cartridge, Mbc7Eeprom *eeprom)
{
    if (eeprom->bits == 0) {
        eeprom->data = eeprom_word(cartridge, eeprom->command);
        eeprom->command = (uint16_t)(
            MBC7_READ | ((eeprom->command + 1u) % MBC7_WORDS)
        );
    }

    eeprom->data_out = (eeprom->data & 0x8000) != 0;
    eeprom->data = (uint16_t)(eeprom->data << 1);
    eeprom->bits = (uint8_t)((eeprom->bits + 1) % MBC7_WORD_BITS);
}

/* A rising edge of CLK with CS high. */
static void eeprom_clock(Cartridge *cartridge, Mbc7Eeprom *eeprom)
{
    switch (eeprom->phase) {
        case MBC7_EEPROM_IDLE:
            if (eeprom->di && eeprom->busy_cycles == 0) {
                eeprom->command = 0;
                eeprom_enter(eeprom, MBC7_EEPROM_COMMAND);
            }
            break;

        case MBC7_EEPROM_COMMAND:
            eeprom->command = (uint16_t)(eeprom->command << 1 | eeprom->di);

            if (++eeprom->bits == MBC7_COMMAND_BITS) {
                eeprom_begin(eeprom);
            }
            break;

        case MBC7_EEPROM_DATA:
            eeprom->data = (uint16_t)(eeprom->data << 1 | eeprom->di);

            if (++eeprom->bits == MBC7_WORD_BITS) {
                eeprom_enter(eeprom, eeprom->write_enabled
                                         ? MBC7_EEPROM_COMPLETE
                                         : MBC7_EEPROM_DONE);
            }
            break;

        case MBC7_EEPROM_READ:
            eeprom_give_bit(cartridge, eeprom);
            break;

        default:
            break;
    }
}

/* CS goes low after a command that programs. Nothing can be read before the
 * cycle ends, so the words change at its start. */
static void eeprom_program(Cartridge *cartridge, Mbc7Eeprom *eeprom)
{
    switch (eeprom->command & MBC7_OPCODE_MASK) {
        case MBC7_WRITE:
            eeprom_set_word(cartridge, eeprom->command, eeprom->data);
            eeprom->busy_cycles = MBC7_WORD_CYCLES;
            break;

        case MBC7_ERASE:
            eeprom_set_word(cartridge, eeprom->command, 0xFFFF);
            eeprom->busy_cycles = MBC7_WORD_CYCLES;
            break;

        default:
            if ((eeprom->command & MBC7_LONG_OPCODE_MASK) == MBC7_ERASE_ALL) {
                eeprom_set_all(cartridge, 0xFFFF);
                eeprom->busy_cycles = MBC7_ERASE_ALL_CYCLES;
            } else {
                eeprom_set_all(cartridge, eeprom->data);
                eeprom->busy_cycles = MBC7_WRITE_ALL_CYCLES;
            }
            break;
    }
}

static void eeprom_write_pins(Cartridge *cartridge, uint8_t value)
{
    Mbc7Eeprom *eeprom = &cartridge->state.mbc7.eeprom;
    bool clk = (value & MBC7_PIN_CLK) != 0;
    bool rising = clk && !eeprom->clk;

    eeprom->cs = (value & MBC7_PIN_CS) != 0;
    eeprom->clk = clk;
    eeprom->di = (value & MBC7_PIN_DI) != 0;

    if (!eeprom->cs) {
        if (eeprom->phase == MBC7_EEPROM_COMPLETE) {
            eeprom_program(cartridge, eeprom);
        }

        eeprom_enter(eeprom, MBC7_EEPROM_IDLE);
    } else if (rising) {
        eeprom_clock(cartridge, eeprom);
    }
}

static uint8_t eeprom_read_pins(const Mbc7Eeprom *eeprom)
{
    bool data_out = true;

    if (eeprom->phase == MBC7_EEPROM_READ) {
        data_out = eeprom->data_out;
    } else if (eeprom->cs && eeprom->phase == MBC7_EEPROM_IDLE) {
        data_out = eeprom->busy_cycles == 0;
    }

    return (uint8_t)((eeprom->cs ? MBC7_PIN_CS : 0) |
                     (eeprom->clk ? MBC7_PIN_CLK : 0) |
                     (eeprom->di ? MBC7_PIN_DI : 0) |
                     (data_out ? MBC7_PIN_DO : 0));
}

static void mbc7_step(Cartridge *cartridge, CpuCycles cycles)
{
    Mbc7Eeprom *eeprom = &cartridge->state.mbc7.eeprom;

    eeprom->busy_cycles -= cycles < eeprom->busy_cycles ? cycles
                                                        : eeprom->busy_cycles;
}

/* What the sensor gives for `g`, which cartridge_set_tilt() keeps small. */
static uint16_t mbc7_sample(double g)
{
    double counts = g * (int)MBC7_COUNTS_PER_G;
    int nearest = (int)(counts < 0.0 ? counts - 0.5 : counts + 0.5);

    return (uint16_t)(MBC7_LEVEL_SAMPLE - nearest);
}

static bool mbc7_registers_open(const Mbc7State *mbc7, uint16_t address)
{
    return mbc7->enabled_low && mbc7->enabled_high &&
           address <= MBC7_REGISTERS_END;
}

static uint8_t mbc7_read_ram(const Cartridge *cartridge, uint16_t address)
{
    const Mbc7State *mbc7 = &cartridge->state.mbc7;

    if (!mbc7_registers_open(mbc7, address)) {
        return 0xFF;
    }

    switch ((address >> 4) & 0x0F) {
        case MBC7_X_LOW:
            return (uint8_t)mbc7->x;

        case MBC7_X_HIGH:
            return (uint8_t)(mbc7->x >> 8);

        case MBC7_Y_LOW:
            return (uint8_t)mbc7->y;

        case MBC7_Y_HIGH:
            return (uint8_t)(mbc7->y >> 8);

        case MBC7_ZERO:
            return 0x00;

        case MBC7_EEPROM:
            return eeprom_read_pins(&mbc7->eeprom);

        default:
            return 0xFF;
    }
}

static void mbc7_write_ram(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    Mbc7State *mbc7 = &cartridge->state.mbc7;

    if (!mbc7_registers_open(mbc7, address)) {
        return;
    }

    switch ((address >> 4) & 0x0F) {
        case MBC7_ERASE_LATCH:
            if (value == MBC7_ERASE_LATCH_VALUE) {
                mbc7->latched = false;
                mbc7->x = MBC7_ERASED_SAMPLE;
                mbc7->y = MBC7_ERASED_SAMPLE;
            }
            break;

        case MBC7_LATCH:
            if (value == MBC7_LATCH_VALUE && !mbc7->latched) {
                mbc7->latched = true;
                mbc7->x = mbc7_sample(cartridge->tilt_x);
                mbc7->y = mbc7_sample(cartridge->tilt_y);
            }
            break;

        case MBC7_EEPROM:
            eeprom_write_pins(cartridge, value);
            break;

        default:
            break;
    }
}

/* Loaded values only go as far as the machine takes them itself. The address
 * needs no check: eeprom_word() and eeprom_set_word() wrap it. */
static void eeprom_sync_state(Mbc7Eeprom *eeprom, StateIo *io)
{
    state_bool(io, &eeprom->cs);
    state_bool(io, &eeprom->clk);
    state_bool(io, &eeprom->di);
    state_bool(io, &eeprom->data_out);
    state_bool(io, &eeprom->write_enabled);
    state_u8(io, &eeprom->phase);
    state_require(io, eeprom->phase < MBC7_EEPROM_PHASES);
    /* Without CS it is idle. */
    state_require(io, eeprom->cs || eeprom->phase == MBC7_EEPROM_IDLE);
    state_u8(io, &eeprom->bits);

    switch (eeprom->phase) {
        case MBC7_EEPROM_COMMAND:
            state_require(io, eeprom->bits < MBC7_COMMAND_BITS);
            break;

        case MBC7_EEPROM_DATA:
        case MBC7_EEPROM_READ:
            state_require(io, eeprom->bits < MBC7_WORD_BITS);
            break;

        default:
            state_require(io, eeprom->bits == 0);
            break;
    }

    state_u16(io, &eeprom->command);
    /* While it comes in it has no more bits than were taken. */
    state_require(io, eeprom->command < 1 << MBC7_COMMAND_BITS &&
                      (eeprom->phase != MBC7_EEPROM_COMMAND ||
                       eeprom->command >> (eeprom->bits & 0x0F) == 0));
    state_u16(io, &eeprom->data);
    state_u32(io, &eeprom->busy_cycles);
    /* A busy chip takes no command, so it is idle. */
    state_require(io, eeprom->busy_cycles <= MBC7_WRITE_ALL_CYCLES &&
                      (eeprom->busy_cycles == 0 ||
                       eeprom->phase == MBC7_EEPROM_IDLE));
}

static void mbc7_sync_state(Cartridge *cartridge, StateIo *io)
{
    Mbc7State *mbc7 = &cartridge->state.mbc7;

    state_bool(io, &mbc7->enabled_low);
    state_bool(io, &mbc7->enabled_high);
    state_u8(io, &mbc7->rom_bank);
    state_require(io, mbc7->rom_bank <= MBC7_LAST_ROM_BANK);
    state_bool(io, &mbc7->latched);
    state_u16(io, &mbc7->x);
    state_u16(io, &mbc7->y);
    eeprom_sync_state(&mbc7->eeprom, io);
}

const MapperOps MAPPER_MBC7 = {
    .reset = mbc7_reset,
    .read_rom = mbc7_read_rom,
    .write_rom = mbc7_write_rom,
    .read_ram = mbc7_read_ram,
    .write_ram = mbc7_write_ram,
    .step = mbc7_step,
    .sync_state = mbc7_sync_state
};
