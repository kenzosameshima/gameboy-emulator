#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <cycles.h>
#include <memory_map.h>

#include "mapper.h"

/*
 * Hudson HuC3: up to 2 MiB of ROM in 16 KiB banks, RAM in 8 KiB banks, an
 * infrared port, and a small microcontroller that keeps the time and plays
 * tones. Register writes land in 0000-5FFF:
 *
 *   0000-1FFF  selects what A000-BFFF shows (low nibble):
 *                0  the RAM, read-only
 *                A  the RAM
 *                B  the command for the microcontroller
 *                C  its answer
 *                D  the semaphore
 *                E  the infrared port
 *              Anything else shows nothing.
 *   2000-3FFF  ROM bank, 7 bits; 0 is an ordinary choice
 *   4000-5FFF  RAM bank
 *
 * The microcontroller has 256 half-bytes of memory. A command is a number in
 * bits 4-6 with an argument in bits 0-3. The game leaves one in B, clears bit
 * 0 of the semaphore to have it carried out, waits for that bit to be set
 * again and finds the answer in C:
 *
 *   0, 1  read the half-byte at the index; 1 moves the index on
 *   2, 3  write the argument there; 3 moves the index on
 *   4, 5  set the low or high half of the index
 *   6     by its argument: 0 copies the time to 00-05, 1 sets it from there,
 *         2 asks for the status, E twice plays a tone
 *
 * Here a command is finished at once, so the semaphore always reads 1. The
 * front end plays the tone, the same one whatever the game chose in 26. The
 * alarm plays it too, as the time gets to the one at 58 with a 1 in 07 and an
 * odd number in 5F.
 *
 * Sources: Pan Docs, and for how B to E share their bits, what memory can be
 * written and when the time is set, the tests on cartridges in the forum
 * thread it names (gbdev.gg8.se, "HuC-3 research").
 */

enum {
    HUC3_SELECT_END = 0x1FFF,
    HUC3_ROM_BANK_END = 0x3FFF,
    HUC3_RAM_BANK_END = 0x5FFF,

    HUC3_ROM_BANK_BITS = 0x7F,
    HUC3_RAM_BANK_BITS = 0x0F,

    HUC3_SELECT_RAM_READ_ONLY = 0x0,
    HUC3_SELECT_RAM = 0xA,
    HUC3_SELECT_COMMAND = 0xB,
    HUC3_SELECT_ANSWER = 0xC,
    HUC3_SELECT_SEMAPHORE = 0xD,
    HUC3_SELECT_INFRARED = 0xE,

    /* The chip is not connected to data bit 7, which floats high. */
    HUC3_OPEN_BIT = 0x80,
    HUC3_COMMAND_BITS = 0x7F,

    HUC3_COMMAND_READ = 0,
    HUC3_COMMAND_READ_NEXT = 1,
    HUC3_COMMAND_WRITE = 2,
    HUC3_COMMAND_WRITE_NEXT = 3,
    HUC3_COMMAND_INDEX_LOW = 4,
    HUC3_COMMAND_INDEX_HIGH = 5,
    HUC3_COMMAND_EXTENDED = 6,

    HUC3_EXTENDED_GET_TIME = 0x0,
    HUC3_EXTENDED_SET_TIME = 0x1,
    HUC3_EXTENDED_TONE = 0xE,

    /* Where the memory holds what: the copy of the time that the game reads
     * and writes, whether setting the time is allowed, and the time, 3
     * half-bytes of minutes since midnight and 3 of days, low one first. */
    HUC3_COPY = 0x00,
    HUC3_SET_ALLOWED = 0x06,
    HUC3_ALARMS_WHILE_ON = 0x07,
    HUC3_MINUTES = 0x10,
    HUC3_DAYS = 0x13,
    HUC3_TIME_SIZE = 6,
    HUC3_TONE_ON = 0x27,
    HUC3_ALARM = 0x58,          /* minutes and days, like the time */
    HUC3_ALARM_ON = 0x5F,
    HUC3_READ_ONLY_START = 0x08,
    HUC3_READ_ONLY_END = 0x1F,

    HUC3_CYCLES_PER_SECOND = 4194304,
    HUC3_CYCLES_PER_MINUTE = 60 * HUC3_CYCLES_PER_SECOND,
    HUC3_MINUTES_PER_DAY = 24 * 60
};

static void huc3_reset(Cartridge *cartridge)
{
    cartridge->state.huc3 = (Huc3State){
        .select = HUC3_SELECT_RAM_READ_ONLY,
        .rom_bank = 1,
        .ram_bank = 0,
        /* What the cartridge's reset leaves there. */
        .command = HUC3_COMMAND_BITS
    };
}

static uint8_t huc3_read_rom(const Cartridge *cartridge, uint16_t address)
{
    size_t bank = 0;

    if (address >= CARTRIDGE_ROM_BANK_SIZE) {
        bank = cartridge->state.huc3.rom_bank & cartridge->rom_bank_mask;
    }

    return cartridge_rom_byte(
        cartridge,
        bank * CARTRIDGE_ROM_BANK_SIZE +
            (address & (CARTRIDGE_ROM_BANK_SIZE - 1))
    );
}

static void huc3_write_rom(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    Huc3State *huc3 = &cartridge->state.huc3;

    if (address <= HUC3_SELECT_END) {
        huc3->select = (uint8_t)(value & 0x0F);
    } else if (address <= HUC3_ROM_BANK_END) {
        huc3->rom_bank = (uint8_t)(value & HUC3_ROM_BANK_BITS);
    } else if (address <= HUC3_RAM_BANK_END) {
        huc3->ram_bank = (uint8_t)(value & HUC3_RAM_BANK_BITS);
    }

    /* 6000-7FFF does nothing that anyone has seen. Games write 1 there. */
}

/* A number of 3 half-bytes, the low one first. */
static uint32_t huc3_number(const Huc3State *huc3, size_t at)
{
    return (uint32_t)huc3->memory[at] |
           ((uint32_t)huc3->memory[at + 1] << 4) |
           ((uint32_t)huc3->memory[at + 2] << 8);
}

static void huc3_set_number(Huc3State *huc3, size_t at, uint64_t value)
{
    for (size_t i = 0; i < 3; i++) {
        huc3->memory[at + i] = (uint8_t)((value >> (4 * i)) & 0x0F);
    }
}

/* Moves the time on. The day counter wraps after 4095. */
static void huc3_add_minutes(Huc3State *huc3, uint64_t minutes)
{
    if (minutes == 0) {
        return;
    }

    uint64_t total = huc3_number(huc3, HUC3_MINUTES) + minutes;

    huc3_set_number(huc3, HUC3_MINUTES, total % HUC3_MINUTES_PER_DAY);
    huc3_set_number(huc3, HUC3_DAYS, huc3_number(huc3, HUC3_DAYS) +
                                     total / HUC3_MINUTES_PER_DAY);
}

static void huc3_write_memory(Huc3State *huc3, uint8_t value)
{
    uint8_t index = huc3->index;

    if (index >= HUC3_READ_ONLY_START && index <= HUC3_READ_ONLY_END) {
        /* The microcontroller's own, the time among it. */
        return;
    }

    /* Only one bit of this one can be written. */
    huc3->memory[index] = index == HUC3_ALARMS_WHILE_ON
        ? (uint8_t)(value & 0x01)
        : value;
}

/*
 * The time is set only if the game has written 1 to 06, and 0 or nothing to
 * 07. The 1 is used up. Whether the minute under way starts again is not
 * known; it does here, as the second does on an MBC3.
 */
static void huc3_set_time(Huc3State *huc3)
{
    if (huc3->memory[HUC3_SET_ALLOWED] != 1 ||
        huc3->memory[HUC3_ALARMS_WHILE_ON] != 0) {
        return;
    }

    memcpy(huc3->memory + HUC3_MINUTES, huc3->memory + HUC3_COPY,
           HUC3_TIME_SIZE);
    huc3->memory[HUC3_SET_ALLOWED] = 0;
    huc3->minute_cycles = 0;
}

/* It takes the command twice, and a 1 in 27 (Pan Docs). */
static void huc3_tone(Huc3State *huc3)
{
    huc3->tone_armed = !huc3->tone_armed;

    if (!huc3->tone_armed && huc3->memory[HUC3_TONE_ON] == 1) {
        huc3->tone_requested = true;
    }
}

static bool huc3_alarm_is_due(const Huc3State *huc3)
{
    return huc3->memory[HUC3_ALARMS_WHILE_ON] == 1 &&
           (huc3->memory[HUC3_ALARM_ON] & 1) != 0 &&
           memcmp(huc3->memory + HUC3_ALARM, huc3->memory + HUC3_MINUTES,
                  HUC3_TIME_SIZE) == 0;
}

static void huc3_run_command(Huc3State *huc3)
{
    uint8_t argument = (uint8_t)(huc3->command & 0x0F);

    switch (huc3->command >> 4) {
        case HUC3_COMMAND_READ:
            huc3->answer = huc3->memory[huc3->index];
            break;

        case HUC3_COMMAND_READ_NEXT:
            huc3->answer = huc3->memory[huc3->index];
            huc3->index++;
            break;

        case HUC3_COMMAND_WRITE:
            huc3_write_memory(huc3, argument);
            break;

        case HUC3_COMMAND_WRITE_NEXT:
            huc3_write_memory(huc3, argument);
            huc3->index++;
            break;

        case HUC3_COMMAND_INDEX_LOW:
            huc3->index = (uint8_t)((huc3->index & 0xF0) | argument);
            break;

        case HUC3_COMMAND_INDEX_HIGH:
            huc3->index = (uint8_t)((huc3->index & 0x0F) | (argument << 4));
            break;

        case HUC3_COMMAND_EXTENDED:
            if (argument == HUC3_EXTENDED_GET_TIME) {
                memcpy(huc3->memory + HUC3_COPY, huc3->memory + HUC3_MINUTES,
                       HUC3_TIME_SIZE);
            } else if (argument == HUC3_EXTENDED_SET_TIME) {
                huc3_set_time(huc3);
            } else if (argument == HUC3_EXTENDED_TONE) {
                huc3_tone(huc3);
            }

            /* The games wait for this answer to the status request before
             * they start. mGBA gives it to every extended command. */
            huc3->answer = 1;
            break;

        default:
            /* 7 does nothing. */
            break;
    }
}

static bool huc3_has_ram(const Cartridge *cartridge)
{
    return cartridge->ram != NULL && cartridge->ram_size != 0;
}

static size_t huc3_ram_offset(const Cartridge *cartridge, uint16_t address)
{
    size_t offset = (size_t)cartridge->state.huc3.ram_bank *
                        CARTRIDGE_RAM_BANK_SIZE +
                    (size_t)(address - MEM_CART_RAM_START);

    return offset % cartridge->ram_size;
}

/* The registers ignore the rest of the address. */
static uint8_t huc3_read_ram(const Cartridge *cartridge, uint16_t address)
{
    const Huc3State *huc3 = &cartridge->state.huc3;
    uint8_t answer = (uint8_t)((huc3->command & 0x70) | huc3->answer);

    switch (huc3->select) {
        case HUC3_SELECT_RAM_READ_ONLY:
        case HUC3_SELECT_RAM:
            return huc3_has_ram(cartridge)
                ? cartridge->ram[huc3_ram_offset(cartridge, address)]
                : 0xFF;

        case HUC3_SELECT_COMMAND:
            return (uint8_t)(HUC3_OPEN_BIT | huc3->command);

        case HUC3_SELECT_ANSWER:
            return (uint8_t)(HUC3_OPEN_BIT | answer);

        case HUC3_SELECT_SEMAPHORE:
            /* Bit 0 is the semaphore, and bit 1 is always set. */
            return (uint8_t)(HUC3_OPEN_BIT | (huc3->command & 0x7C) | 0x03);

        case HUC3_SELECT_INFRARED:
            /* Bit 0 is the light, which there is nobody to send. */
            return (uint8_t)(HUC3_OPEN_BIT | (answer & 0x7C));

        default:
            return 0xFF;
    }
}

static void huc3_write_ram(
    Cartridge *cartridge,
    uint16_t address,
    uint8_t value
)
{
    Huc3State *huc3 = &cartridge->state.huc3;

    if (huc3->select == HUC3_SELECT_RAM) {
        if (huc3_has_ram(cartridge)) {
            cartridge->ram[huc3_ram_offset(cartridge, address)] = value;
        }
    } else if (huc3->select == HUC3_SELECT_COMMAND) {
        huc3->command = (uint8_t)(value & HUC3_COMMAND_BITS);
    } else if (huc3->select == HUC3_SELECT_SEMAPHORE && (value & 0x01) == 0) {
        huc3_run_command(huc3);
    }
}

static void huc3_step(Cartridge *cartridge, CpuCycles cycles)
{
    Huc3State *huc3 = &cartridge->state.huc3;
    uint64_t total = (uint64_t)huc3->minute_cycles + cycles;

    /* One at a time, so that none is missed. */
    for (uint64_t i = total / HUC3_CYCLES_PER_MINUTE; i != 0; i--) {
        huc3_add_minutes(huc3, 1);

        if (huc3_alarm_is_due(huc3)) {
            huc3->tone_requested = true;
        }
    }

    huc3->minute_cycles = (uint32_t)(total % HUC3_CYCLES_PER_MINUTE);
}

/*
 * Battery save of the microcontroller: 136 bytes after the RAM, as mGBA
 * writes them. First the memory, two half-bytes to a byte with the lower
 * index in the low half, then as a 64-bit little-endian value the unix time
 * at which the minute in it began.
 */
enum {
    HUC3_FOOTER_MEMORY = HUC3_MEMORY_SIZE / 2,
    HUC3_FOOTER_SIZE = HUC3_FOOTER_MEMORY + 8
};

static size_t huc3_save_extra_size(const Cartridge *cartridge)
{
    (void)cartridge;

    return HUC3_FOOTER_SIZE;
}

static void huc3_save_extra(
    const Cartridge *cartridge,
    uint8_t *out,
    uint64_t unix_time
)
{
    const Huc3State *huc3 = &cartridge->state.huc3;
    uint64_t seconds = huc3->minute_cycles / HUC3_CYCLES_PER_SECOND;
    uint64_t minute_start = unix_time > seconds ? unix_time - seconds : 0;

    for (size_t i = 0; i < HUC3_FOOTER_MEMORY; i++) {
        out[i] = (uint8_t)(huc3->memory[2 * i] |
                           (huc3->memory[2 * i + 1] << 4));
    }

    for (unsigned i = 0; i < 8; i++) {
        out[HUC3_FOOTER_MEMORY + i] = (uint8_t)(minute_start >> (8 * i));
    }
}

static void huc3_load_extra(
    Cartridge *cartridge,
    const uint8_t *in,
    uint64_t unix_time
)
{
    Huc3State *huc3 = &cartridge->state.huc3;
    uint64_t minute_start = 0;

    for (size_t i = 0; i < HUC3_FOOTER_MEMORY; i++) {
        huc3->memory[2 * i] = (uint8_t)(in[i] & 0x0F);
        huc3->memory[2 * i + 1] = (uint8_t)(in[i] >> 4);
    }

    /* mGBA lets a game write all of it. */
    huc3->memory[HUC3_ALARMS_WHILE_ON] &= 0x01;

    for (unsigned i = 0; i < 8; i++) {
        minute_start |= (uint64_t)in[HUC3_FOOTER_MEMORY + i] << (8 * i);
    }

    /* The clock kept running while the console was off. */
    uint64_t seconds = unix_time > minute_start ? unix_time - minute_start : 0;

    huc3_add_minutes(huc3, seconds / 60);
    huc3->minute_cycles = (uint32_t)(seconds % 60) * HUC3_CYCLES_PER_SECOND;
}

static void huc3_sync_state(Cartridge *cartridge, StateIo *io)
{
    Huc3State *huc3 = &cartridge->state.huc3;

    state_u8(io, &huc3->select);
    state_require(io, huc3->select <= 0x0F);
    state_u8(io, &huc3->rom_bank);
    state_require(io, huc3->rom_bank <= HUC3_ROM_BANK_BITS);
    state_u8(io, &huc3->ram_bank);
    state_require(io, huc3->ram_bank <= HUC3_RAM_BANK_BITS);
    state_u8(io, &huc3->command);
    state_require(io, huc3->command <= HUC3_COMMAND_BITS);
    state_u8(io, &huc3->answer);
    state_require(io, huc3->answer <= 0x0F);
    state_u8(io, &huc3->index);
    state_u32(io, &huc3->minute_cycles);
    state_require(io, huc3->minute_cycles < HUC3_CYCLES_PER_MINUTE);
    state_bool(io, &huc3->tone_armed);
    state_bool(io, &huc3->tone_requested);
    state_bytes(io, huc3->memory, sizeof(huc3->memory));

    for (size_t i = 0; i < sizeof(huc3->memory); i++) {
        state_require(io, huc3->memory[i] <= 0x0F);
    }

    state_require(io, huc3->memory[HUC3_ALARMS_WHILE_ON] <= 1);
}

const MapperOps MAPPER_HUC3 = {
    .reset = huc3_reset,
    .read_rom = huc3_read_rom,
    .write_rom = huc3_write_rom,
    .read_ram = huc3_read_ram,
    .write_ram = huc3_write_ram,
    .step = huc3_step,
    .save_extra_size = huc3_save_extra_size,
    .save_extra = huc3_save_extra,
    .load_extra = huc3_load_extra,
    .sync_state = huc3_sync_state
};
