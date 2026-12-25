/*
 * The rumble motor through the emulator interface: which cartridges have
 * one, the share of emulated time it was on, and what save states do to it.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "test_util.h"

enum {
    TYPE_MBC5 = 0x19,
    TYPE_MBC5_RUMBLE = 0x1C,
    FRAME_CYCLES = 70224
};

static const char *rom_path = "test_emulator_rumble.gb";
static const char *state_path = "test_emulator_rumble.state";
static const char *bad_state_path = "test_emulator_rumble_bad.state";

/* LD A,8; LD (4000),A; JR -2: the motor goes on and stays on. */
static const uint8_t MOTOR_ON[] = { 0x3E, 0x08, 0xEA, 0x00, 0x40, 0x18, 0xFE };

/*
 * On and off for the same time, over and over: each half is the write, then
 * a loop of 256 turns.
 */
static const uint8_t HALF_ON[] = {
    0x3E, 0x08,             /* LD A,8 */
    0xEA, 0x00, 0x40,       /* LD (4000),A */
    0x06, 0x00,             /* LD B,0 */
    0x05, 0x20, 0xFD,       /* DEC B; JR NZ */
    0xEE, 0x08,             /* XOR 8 */
    0x18, 0xF4              /* JR to the write */
};

static void load(Emulator *emulator, uint8_t type, const uint8_t *code,
                 size_t size)
{
    static uint8_t rom[0x8000];

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x100, code, size);
    rom[CARTRIDGE_HEADER_TYPE] = type;
    test_write_file(rom_path, rom, sizeof(rom));
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(remove(rom_path) == 0);
}

static void test_which_cartridges_have_a_motor(Emulator *emulator)
{
    assert(!emulator_has_rumble(NULL));
    assert(emulator_take_rumble(NULL) == 0);
    assert(!emulator_has_rumble(emulator));
    assert(emulator_take_rumble(emulator) == 0);

    /* The same program on a cartridge without one. */
    load(emulator, TYPE_MBC5, MOTOR_ON, sizeof(MOTOR_ON));
    assert(!emulator_has_rumble(emulator));
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    assert(emulator_take_rumble(emulator) == 0);

    for (uint8_t type = TYPE_MBC5_RUMBLE; type <= 0x1E; type++) {
        load(emulator, type, MOTOR_ON, sizeof(MOTOR_ON));
        assert(emulator_has_rumble(emulator));
        assert(emulator_take_rumble(emulator) == 0);
    }
}

static void test_share_of_time_on(Emulator *emulator)
{
    load(emulator, TYPE_MBC5_RUMBLE, MOTOR_ON, sizeof(MOTOR_ON));

    /* No time has passed. */
    assert(emulator_take_rumble(emulator) == 0);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);

    uint16_t first = emulator_take_rumble(emulator);

    /* All but the two instructions before the write. */
    assert(first > EMULATOR_RUMBLE_MAX - EMULATOR_RUMBLE_MAX / 100);
    assert(first < EMULATOR_RUMBLE_MAX);

    /* A new period began, in which it was on throughout. */
    assert(emulator_take_rumble(emulator) == 0);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    assert(emulator_take_rumble(emulator) == EMULATOR_RUMBLE_MAX);

    load(emulator, TYPE_MBC5_RUMBLE, HALF_ON, sizeof(HALF_ON));
    assert(emulator_run_cycles(emulator, 4 * FRAME_CYCLES) == EMULATOR_OK);

    uint16_t half = emulator_take_rumble(emulator);

    assert(half > EMULATOR_RUMBLE_MAX * 45 / 100);
    assert(half < EMULATOR_RUMBLE_MAX * 55 / 100);
}

static void test_save_states(Emulator *emulator)
{
    load(emulator, TYPE_MBC5_RUMBLE, MOTOR_ON, sizeof(MOTOR_ON));
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);

    /* A refused load leaves the period as it was. */
    test_write_file(bad_state_path, (const uint8_t *)"no", 2);
    assert(emulator_load_state(emulator, bad_state_path) ==
           EMULATOR_ERROR_STATE_INVALID);
    assert(emulator_take_rumble(emulator) > 0);

    /* A loaded one starts a new period: what was measured belongs to the
     * machine that was replaced. The motor is as the state has it, off. */
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_take_rumble(emulator) == 0);
    assert(emulator_step(emulator) == EMULATOR_OK);
    assert(emulator_take_rumble(emulator) == 0);

    /* And on: saved with the motor running, loaded into a new machine that
     * only runs the loop's jump, which writes nothing. */
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    load(emulator, TYPE_MBC5_RUMBLE, MOTOR_ON, sizeof(MOTOR_ON));
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_step(emulator) == EMULATOR_OK);
    assert(emulator_take_rumble(emulator) == EMULATOR_RUMBLE_MAX);

    assert(remove(state_path) == 0);
    assert(remove(bad_state_path) == 0);
}

int main(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);

    test_which_cartridges_have_a_motor(emulator);
    test_share_of_time_on(emulator);
    test_save_states(emulator);

    emulator_destroy(emulator);
    printf("Emulator rumble tests passed!\n");

    return 0;
}
