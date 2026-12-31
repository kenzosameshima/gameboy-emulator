#ifndef CARTRIDGE_H
#define CARTRIDGE_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#include <cycles.h>
#include <state_io.h>

typedef enum {
    CARTRIDGE_MAPPER_NONE,
    CARTRIDGE_MAPPER_MBC1,
    CARTRIDGE_MAPPER_MBC2,
    CARTRIDGE_MAPPER_MBC3,
    CARTRIDGE_MAPPER_MBC5,
    CARTRIDGE_MAPPER_MBC5_RUMBLE,   /* MBC5 with a rumble motor */
    CARTRIDGE_MAPPER_MBC7,
    CARTRIDGE_MAPPER_HUC1,
    CARTRIDGE_MAPPER_HUC3
} CartridgeMapper;

enum {
    CARTRIDGE_ROM_BANK_SIZE = 0x4000,
    CARTRIDGE_RAM_BANK_SIZE = 0x2000,

    CARTRIDGE_HEADER_CGB_FLAG = 0x0143,
    CARTRIDGE_HEADER_TYPE = 0x0147,
    CARTRIDGE_HEADER_RAM_SIZE = 0x0149
};

/* MBC2 registers. Private to the MBC2 mapper (src/mapper_mbc2.c). */
typedef struct Mbc2State {
    bool ram_enabled;
    uint8_t rom_bank;   /* 4 bits, written 0 is stored as 1 */
} Mbc2State;

/* MBC5 registers. Private to the MBC5 mapper (src/mapper_mbc5.c). */
typedef struct Mbc5State {
    bool ram_enabled;
    uint16_t rom_bank;  /* 9 bits; unlike the others, 0 is a real bank */
    uint8_t ram_bank;   /* 4 bits; 3 with a rumble motor */

    /* Rumble cartridges only. */
    bool motor;
    uint64_t on_cycles;     /* with the motor on, of period_cycles */
    uint64_t period_cycles; /* since cartridge_take_rumble() */
} Mbc5State;

/* One set of MBC3 real-time clock registers. */
typedef struct RtcRegisters {
    uint8_t seconds;   /* 0-59 */
    uint8_t minutes;   /* 0-59 */
    uint8_t hours;     /* 0-23 */
    uint16_t days;     /* 0-511 */
    bool halted;
    bool day_carry;    /* set when days wrap past 511; stays set until cleared */
} RtcRegisters;

/* MBC3 registers. Private to the MBC3 mapper (src/mapper_mbc3.c). */
typedef struct Mbc3State {
    bool ram_and_clock_enabled;
    uint8_t rom_bank;      /* 7 bits, written 0 is stored as 1 */
    uint8_t select;        /* last value written to 4000-5FFF */
    uint8_t latch_write;   /* last value written to 6000-7FFF */
    bool has_clock;
    uint32_t subsecond_cycles;
    RtcRegisters live;     /* keeps running */
    RtcRegisters latched;  /* what the game reads */
} Mbc3State;

/* MBC1 registers. Private to the MBC1 mapper (src/mapper_mbc1.c). */
typedef struct Mbc1State {
    bool ram_enabled;
    uint8_t bank_low;     /* 5 bits, written 0 is stored as 1 */
    uint8_t bank_high;    /* 2 bits */
    bool banking_mode;    /* false: simple, true: advanced */
    bool multicart;       /* four games in 1 MiB: 4 bank bits, game picker at bit 4 */
} Mbc1State;

/* What an MBC7's EEPROM does with the next rising edge of its clock. */
typedef enum {
    MBC7_EEPROM_IDLE,       /* waits for a start bit */
    MBC7_EEPROM_COMMAND,    /* takes 10 bits: opcode and address */
    MBC7_EEPROM_DATA,       /* takes the 16 bits to write */
    MBC7_EEPROM_READ,       /* gives data */
    MBC7_EEPROM_COMPLETE,   /* nothing; programs when CS goes low */
    MBC7_EEPROM_DONE,       /* nothing until CS goes low */
    MBC7_EEPROM_PHASES
} Mbc7EepromPhase;

/* An MBC7's EEPROM without its contents, which are the cartridge RAM. */
typedef struct Mbc7Eeprom {
    bool cs;                /* the pins, as last driven */
    bool clk;
    bool di;
    bool data_out;          /* DO while it gives data */
    bool write_enabled;
    uint8_t phase;          /* an Mbc7EepromPhase */
    uint8_t bits;           /* taken or given in this phase */
    uint16_t command;       /* 2 bits of opcode and 8 of address */
    uint16_t data;          /* the word on its way in or out */
    uint32_t busy_cycles;   /* until the program cycle ends */
} Mbc7Eeprom;

/* MBC7 registers. Private to the MBC7 mapper (src/mapper_mbc7.c). */
typedef struct Mbc7State {
    bool enabled_low;     /* 0A written to 0000-1FFF */
    bool enabled_high;    /* 40 written to 4000-5FFF */
    uint8_t rom_bank;     /* 7 bits; 0 is a real bank */
    bool latched;         /* x and y hold a sample and take no other */
    uint16_t x;
    uint16_t y;
    Mbc7Eeprom eeprom;
} Mbc7State;

/* HuC1 registers. Private to the HuC1 mapper (src/mapper_huc1.c). */
typedef struct Huc1State {
    bool infrared_selected;   /* A000-BFFF is the infrared port, not RAM */
    uint8_t rom_bank;         /* 6 bits; 0 is a real bank */
    uint8_t ram_bank;         /* 3 bits */
    bool infrared_light;      /* the receiver sees light; the host's */
    bool infrared_led;        /* the cartridge's own light is on */
} Huc1State;

enum {
    HUC3_MEMORY_SIZE = 256
};

/* HuC3 registers and the memory of its microcontroller, which has the clock.
 * Private to the HuC3 mapper (src/mapper_huc3.c). */
typedef struct Huc3State {
    uint8_t select;           /* 4 bits: what A000-BFFF shows */
    uint8_t rom_bank;         /* 7 bits; 0 is a real bank */
    uint8_t ram_bank;         /* 4 bits */
    uint8_t command;          /* 7 bits: the command and its argument */
    uint8_t answer;           /* 4 bits */
    uint8_t index;            /* into the memory */
    uint32_t minute_cycles;   /* T-cycles into the current minute */
    bool tone_armed;          /* one of the two tone commands has come */
    bool tone_requested;      /* and the front end has not taken it */
    uint8_t memory[HUC3_MEMORY_SIZE];   /* 4 bits each */
} Huc3State;

/*
 * A Cartridge initialized with cartridge_init() and given a ROM buffer
 * behaves as a ROM-only cartridge, mapped directly at 0000-7FFF.
 *
 * The mapper decides how addresses map into the ROM and RAM buffers; see
 * src/mapper.h. `state` holds that mapper's registers and is private to it.
 */
typedef struct Cartridge {
    uint8_t *rom;
    size_t rom_size;
    /* Number of 16 KiB banks rounded up to a power of two, minus one. */
    size_t rom_bank_mask;

    CartridgeMapper mapper;

    uint8_t *ram;
    size_t ram_size;
    bool has_battery;    /* the RAM (and clock) survive power off */
    bool supports_cgb;   /* the header has the CGB flag, 0x80 or 0xC0 */
    bool requires_cgb;   /* the header says it does not run on a DMG */

    /* How the player holds the console, in g; see cartridge_set_tilt(). */
    double tilt_x;
    double tilt_y;

    union {
        Mbc1State mbc1;
        Mbc2State mbc2;
        Mbc3State mbc3;
        Mbc5State mbc5;
        Mbc7State mbc7;
        Huc1State huc1;
        Huc3State huc3;
    } state;
} Cartridge;

void cartridge_init(Cartridge *cartridge);

/* Result of cartridge_load(). CARTRIDGE_LOAD_OK is zero. */
typedef enum {
    CARTRIDGE_LOAD_OK = 0,
    CARTRIDGE_LOAD_INVALID_ARGUMENT,
    /* The file cannot be opened or read, or it is empty. */
    CARTRIDGE_LOAD_IO_ERROR,
    CARTRIDGE_LOAD_OUT_OF_MEMORY,
    /* The header names a cartridge type that is not implemented. */
    CARTRIDGE_LOAD_UNSUPPORTED_TYPE
} CartridgeLoadStatus;

/*
 * Loads a ROM file and configures the mapper from the header.
 * Supported cartridge types: 00 (ROM only), 01-03 (MBC1, +RAM, +BATTERY),
 * 05-06 (MBC2, +BATTERY), 0F-13 (MBC3, +TIMER, +RAM, +BATTERY), 19-1E
 * (MBC5, +RUMBLE, +RAM, +BATTERY), 22 (MBC7, with an accelerometer and an
 * EEPROM, which is its RAM here), FE (HuC3) and FF (HuC1+RAM+BATTERY).
 * Loading a ROM does not load its battery save; see cartridge_save_battery()
 * and cartridge_load_battery(). Files too small to contain a header are loaded
 * as ROM only.
 *
 * A failed load leaves the cartridge unchanged. For
 * CARTRIDGE_LOAD_UNSUPPORTED_TYPE, `unsupported_type` (which may be NULL)
 * receives the cartridge type byte from the header (0x0147).
 */
CartridgeLoadStatus cartridge_load(
    Cartridge *cartridge,
    const char *path,
    uint8_t *unsupported_type
);
void cartridge_destroy(Cartridge *cartridge);

/* Result of cartridge_save_battery() and cartridge_load_battery(). */
typedef enum {
    CARTRIDGE_SAVE_OK = 0,
    /* The cartridge has no battery, so there is nothing to keep. */
    CARTRIDGE_SAVE_NOT_BATTERY_BACKED,
    /* Loading only: no file yet, which is normal the first time. */
    CARTRIDGE_SAVE_NO_FILE,
    CARTRIDGE_SAVE_IO_ERROR,
    /* Loading only: the file is not the size this cartridge saves. */
    CARTRIDGE_SAVE_BAD_SIZE
} CartridgeSaveStatus;

/*
 * Battery saves. The file is a raw dump of the cartridge RAM, which other
 * emulators read too. An MBC3 cartridge with a timer adds the 48-byte clock
 * footer that BGB and VBA-M write: the running and the latched clock as
 * 32-bit words (seconds, minutes, hours, day low, day high), then the time
 * of the save as a 64-bit value. Loading adds the time that has passed since
 * then to the running clock, unless it is halted. An MBC7 cartridge saves its
 * EEPROM, 256 bytes, each 16-bit word with its high byte first.
 * A HuC3 cartridge adds the 136 bytes that mGBA writes: the memory of its
 * microcontroller, two half-bytes to a byte, and the time at which the minute
 * in it began.
 *
 * The core has no clock of its own: the caller passes `unix_time` (seconds
 * since 1970). A save is written to a temporary file and renamed into place,
 * and a load that fails changes nothing.
 */
CartridgeSaveStatus cartridge_save_battery(
    const Cartridge *cartridge,
    const char *path,
    uint64_t unix_time
);
CartridgeSaveStatus cartridge_load_battery(
    Cartridge *cartridge,
    const char *path,
    uint64_t unix_time
);

/* 0000-7FFF, through the mapper. */
uint8_t cartridge_read(const Cartridge *cartridge, uint16_t address);

/* Writes to 0000-7FFF program the mapper registers. */
void cartridge_write(Cartridge *cartridge, uint16_t address, uint8_t value);

/*
 * Advances what takes time in the cartridge by `cycles` T-cycles: the MBC3 or
 * HuC3 clock, a rumble motor and the MBC7's EEPROM. Others ignore it.
 */
void cartridge_step(Cartridge *cartridge, CpuCycles cycles);

/* Whether there is a rumble motor. */
bool cartridge_has_rumble(const Cartridge *cartridge);

/*
 * The share of the time stepped since the last call that the motor was on,
 * from 0 to 65535 for all of it, and starts a new period. 0 when no time was
 * stepped and for a cartridge without a motor.
 */
uint16_t cartridge_take_rumble(Cartridge *cartridge);

/*
 * Whether a HuC3 has started its tone since the last call: the game asked for
 * it or the alarm went off. How it sounds is up to the caller. False for other
 * cartridges.
 */
bool cartridge_take_tone(Cartridge *cartridge);

/*
 * The infrared port of a HuC1: the light its receiver sees, which stays until
 * the next call, and whether its own is on. Other cartridges see none and are
 * always off.
 */
void cartridge_set_infrared_light(Cartridge *cartridge, bool light);
bool cartridge_infrared_led(const Cartridge *cartridge);

/* Whether the cartridge has an accelerometer (MBC7). */
bool cartridge_has_tilt_sensor(const Cartridge *cartridge);

/*
 * The acceleration an MBC7's accelerometer feels, in g: `x` is positive with
 * the right side of the console down, `y` with the bottom edge down. Kept
 * within the sensor's range of 2 g, and 0 for a NaN. A console that lies flat,
 * as after every load, has 0 and 0. Other cartridges ignore it.
 */
void cartridge_set_tilt(Cartridge *cartridge, double x, double y);

/* A000-BFFF. Reads 0xFF and ignores writes without enabled RAM. */
uint8_t cartridge_read_ram(const Cartridge *cartridge, uint16_t address);
void cartridge_write_ram(Cartridge *cartridge, uint16_t address, uint8_t value);

/*
 * The mapper registers, the clock and the RAM. The rest of a Cartridge
 * follows from its ROM, which must be the one the state was saved with.
 */
void cartridge_sync_state(Cartridge *cartridge, StateIo *io);

#endif
