/*
 * The tilt sensor of an MBC7 cartridge through the emulator.h interface: a
 * program latches a sample and sends X and Y over serial, high byte first.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    HEADER_TYPE = 0x0147,
    TYPE_ROM_ONLY = 0x00,
    TYPE_MBC3_TIMER_RAM_BATTERY = 0x10,
    TYPE_MBC7 = 0x22
};

static const char *rom_path = "test_emulator_tilt_rom.gb";
static const char *state_path = "test_emulator_tilt.state";

typedef struct SerialLog {
    uint32_t last;      /* four bytes, the newest lowest */
    unsigned count;
} SerialLog;

static void log_serial(void *context, uint8_t byte)
{
    SerialLog *log = context;

    log->last = log->last << 8 | byte;
    log->count++;
}

static void write_rom(uint8_t type)
{
    static const uint8_t entry[] = { 0xC3, 0x50, 0x01 };
    static const uint8_t code[] = {
        0x3E, 0x0A, 0xEA, 0x00, 0x00,
        0x3E, 0x40, 0xEA, 0x00, 0x40,
        /* loop, at 015A: */
        0x3E, 0x55, 0xEA, 0x00, 0xA0,
        0x3E, 0xAA, 0xEA, 0x10, 0xA0,
        0xFA, 0x30, 0xA0, 0xCD, 0x7E, 0x01,
        0xFA, 0x20, 0xA0, 0xCD, 0x7E, 0x01,
        0xFA, 0x50, 0xA0, 0xCD, 0x7E, 0x01,
        0xFA, 0x40, 0xA0, 0xCD, 0x7E, 0x01,
        0x18, 0xDC,
        /* send, at 017E: */
        0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
        0xF0, 0x02, 0xCB, 0x7F, 0x20, 0xFA, /* until bit 7 of SC is clear */
        0xC9
    };
    static uint8_t rom[ROM_SIZE];

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x0100, entry, sizeof(entry));
    memcpy(rom + 0x0150, code, sizeof(code));
    rom[HEADER_TYPE] = type;
    test_write_file(rom_path, rom, sizeof(rom));
}

static Emulator *boot(uint8_t type, SerialLog *log)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    memset(log, 0, sizeof(*log));
    write_rom(type);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    emulator_set_serial_output(emulator, log_serial, log);

    return emulator;
}

/* The next sample of the program, X in the high half. It takes one after every
 * fourth byte, so this has to be called between two of them, as it leaves it. */
static uint32_t next_sample(Emulator *emulator, SerialLog *log)
{
    unsigned end = log->count + 4;

    assert(log->count % 4 == 0);

    for (unsigned steps = 0; log->count < end; steps++) {
        assert(steps < 100000);
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    return log->last;
}

static void test_tilt_reaches_the_program(void)
{
    SerialLog log;
    Emulator *emulator = boot(TYPE_MBC7, &log);

    /* Flat at first. The right and the bottom edge down count downwards. */
    assert(emulator_has_tilt_sensor(emulator));
    assert(next_sample(emulator, &log) == 0x81D081D0);
    emulator_set_tilt(emulator, 1.0, -0.5);
    assert(next_sample(emulator, &log) == 0x81608208);

    /* It lasts until it is set again. */
    assert(next_sample(emulator, &log) == 0x81608208);
    emulator_set_tilt(emulator, -100.0, 0.5);
    assert(next_sample(emulator, &log) == 0x82B08198);

    /* How the console is held is the host's: a state does not change it. */
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_set_tilt(emulator, 0.0, 1.0);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(next_sample(emulator, &log) == 0x81D08160);

    /* A ROM load lays it flat. */
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(next_sample(emulator, &log) == 0x81D081D0);
    emulator_destroy(emulator);
}

/* Two machines, one of them tilted, are the same to the last byte. */
static void test_other_cartridges_ignore_it(void)
{
    static const uint8_t types[] = {
        TYPE_ROM_ONLY, TYPE_MBC3_TIMER_RAM_BATTERY
    };

    for (size_t i = 0; i < sizeof(types); i++) {
        static uint8_t states[2][0x40000];
        size_t sizes[2];

        for (unsigned tilted = 0; tilted < 2; tilted++) {
            SerialLog log;
            Emulator *emulator = boot(types[i], &log);

            assert(!emulator_has_tilt_sensor(emulator));

            if (tilted) {
                emulator_set_tilt(emulator, 1.0, 1.0);
            }

            assert(emulator_run_cycles(emulator, 50000) == EMULATOR_OK);
            assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);

            FILE *file = fopen(state_path, "rb");

            assert(file != NULL);
            sizes[tilted] = fread(states[tilted], 1, sizeof(states[0]), file);
            assert(fclose(file) == 0);
            emulator_destroy(emulator);
        }

        assert(sizes[0] == sizes[1] && sizes[0] < sizeof(states[0]));
        assert(memcmp(states[0], states[1], sizes[0]) == 0);
    }
}

static void test_without_a_rom(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(!emulator_has_tilt_sensor(emulator));
    emulator_set_tilt(emulator, 1.0, 1.0);
    emulator_destroy(emulator);

    assert(!emulator_has_tilt_sensor(NULL));
    emulator_set_tilt(NULL, 1.0, 1.0);
}

int main(void)
{
    test_tilt_reaches_the_program();
    test_other_cartridges_ignore_it();
    test_without_a_rom();

    assert(remove(rom_path) == 0);
    assert(remove(state_path) == 0);
    printf("Emulator tilt tests passed!\n");

    return 0;
}
