/*
 * Two whole machines joined by a link cable in one process: the bytes both
 * ways, the M-cycle and the interrupt a transfer ends with on each side, the
 * cases a real cable can get into, and both consoles with every clock.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/emulator_internal.h"
#include "link_rom.h"
#include "test_util.h"

static const char *rom_path = "test_emulator_link.gb";

static Emulator *boot(const uint8_t *rom, EmulatorModel model)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, model);
    test_write_file(rom_path, rom, LINK_ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(remove(rom_path) == 0);

    return emulator;
}

/* A machine that runs NOPs, so that every step is one M-cycle, with its
 * counter at a multiple of 65536 and no interrupt requested. */
static Emulator *idle(EmulatorModel model)
{
    static uint8_t rom[LINK_ROM_SIZE];

    memset(rom, 0, sizeof(rom));
    rom[0x0143] = 0x80;
    memcpy(rom + 0x7FFD, (const uint8_t[]){ 0xC3, 0x50, 0x01 }, 3);

    Emulator *emulator = boot(rom, model);

    /* Out of the way of the first LCD frame's requests. */
    bus_write(&emulator->bus, PPU_LCDC_ADDRESS, 0);
    emulator->timer.divider = 0;
    emulator->interrupts.interrupt_flag = 0;

    return emulator;
}

static void send(Emulator *emulator, uint8_t byte, uint8_t control)
{
    bus_write(&emulator->bus, SERIAL_SB_ADDRESS, byte);
    bus_write(&emulator->bus, SERIAL_SC_ADDRESS, control);
}

static uint8_t sb(const Emulator *emulator)
{
    return serial_read(&emulator->serial, SERIAL_SB_ADDRESS);
}

static bool busy(const Emulator *emulator)
{
    return (serial_read(&emulator->serial, SERIAL_SC_ADDRESS) & 0x80) != 0;
}

static bool requested(const Emulator *emulator)
{
    return (emulator->interrupts.interrupt_flag & INTERRUPT_SERIAL) != 0;
}

static void run(Emulator *a, Emulator *b, uint64_t cycles)
{
    assert(emulator_run_linked(a, b, cycles) == EMULATOR_OK);
}

/* A bit goes each way every 512 T-cycles, highest first, and both sides end
 * with the 8th: SC bit 7 clear and the interrupt requested. */
static void test_exchange_bit_by_bit(void)
{
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    send(b, 0x3C, 0x80);
    send(a, 0xA5, 0x81);

    for (unsigned bit = 1; bit <= 8; bit++) {
        const unsigned given = bit - 1;

        run(a, b, 512 - 4);
        assert(sb(a) == (uint8_t)(0xA53C >> (8 - given)));
        assert(sb(b) == (uint8_t)(0x3CA5 >> (8 - given)));
        assert(busy(a) && busy(b));
        assert(!requested(a) && !requested(b));

        run(a, b, 4);
        assert(sb(a) == (uint8_t)(0xA53C >> (8 - bit)));
        assert(sb(b) == (uint8_t)(0x3CA5 >> (8 - bit)));
    }

    assert(!busy(a) && !busy(b));
    assert(requested(a) && requested(b));

    /* Nothing goes on by itself. */
    run(a, b, 8192);
    assert(sb(a) == 0x3C && sb(b) == 0xA5);

    /* And back, with the clock on the other side. */
    a->interrupts.interrupt_flag = b->interrupts.interrupt_flag = 0;
    send(a, 0x12, 0x80);
    send(b, 0xED, 0x81);
    run(a, b, SERIAL_TRANSFER_CYCLES);
    assert(sb(a) == 0xED && sb(b) == 0x12);
    assert(requested(a) && requested(b));

    emulator_destroy(a);
    emulator_destroy(b);
}

/* The interrupt reaches a program that waits for it in HALT. */
static void test_interrupt_wakes_the_partner(void)
{
    static uint8_t rom[LINK_ROM_SIZE];
    static const uint8_t handler[] = {
        0xF0, 0x01, 0xEA, 0x00, 0xC0,       /* SB to C000 */
        0xD9
    };
    static const uint8_t program[] = {
        0x31, 0xFE, 0xFF,
        0xAF, 0xE0, 0x0F,                   /* IF = 0 */
        0x3E, 0x08, 0xE0, 0xFF,             /* IE = serial */
        0x3E, 0x77, 0xE0, 0x01,
        0x3E, 0x80, 0xE0, 0x02,
        0xFB, 0x76, 0x00,                   /* EI, HALT */
        0x3E, 0x01, 0xEA, 0x01, 0xC0,
        0x18, 0xFE
    };

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x0058, handler, sizeof(handler));
    memcpy(rom + 0x0100, (const uint8_t[]){ 0xC3, 0x50, 0x01 }, 3);
    memcpy(rom + 0x0150, program, sizeof(program));

    for (int cgb = 0; cgb < 2; cgb++) {
        EmulatorModel model = cgb ? EMULATOR_MODEL_CGB : EMULATOR_MODEL_DMG;
        Emulator *a = idle(EMULATOR_MODEL_DMG);
        Emulator *b = boot(rom, model);

        run(a, b, 1000);
        send(a, 0x42, 0x81);
        run(a, b, SERIAL_TRANSFER_CYCLES - 1200);
        assert(bus_read(&b->bus, 0xC001) != 0x01);
        run(a, b, 1400);
        assert(bus_read(&b->bus, 0xC000) == 0x42);
        assert(bus_read(&b->bus, 0xC001) == 0x01);
        assert(sb(a) == 0x77);

        emulator_destroy(a);
        emulator_destroy(b);
    }
}

/* SameBoy, GB_serial_get_data_bit() and GB_serial_set_data_bit(): a port with
 * SC bit 7 clear keeps SB, gives zeros and requests nothing. */
static void test_partner_not_ready(void)
{
    static const uint8_t controls[] = { 0x00, 0x01 };

    for (size_t i = 0; i < sizeof(controls); i++) {
        Emulator *a = idle(EMULATOR_MODEL_DMG);
        Emulator *b = idle(EMULATOR_MODEL_DMG);

        send(b, 0xC3, controls[i]);
        send(a, 0xFF, 0x81);
        run(a, b, SERIAL_TRANSFER_CYCLES);
        assert(sb(a) == 0x00 && !busy(a) && requested(a));
        assert(sb(b) == 0xC3 && !busy(b) && !requested(b));

        emulator_destroy(a);
        emulator_destroy(b);
    }

    /* Ready after three bits: it is three behind for good, and the first
     * five bits of the next transfer end its byte. */
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    send(a, 0x1F, 0x81);
    run(a, b, 3 * 512);
    send(b, 0xF0, 0x80);
    run(a, b, 5 * 512);
    assert(!busy(a) && sb(a) == 0x1E);          /* 000, then 11110 */
    assert(busy(b) && sb(b) == 0x1F && !requested(b));
    send(a, 0xA0, 0x81);
    run(a, b, 3 * 512);
    assert(!busy(b) && sb(b) == 0xFD && requested(b));

    emulator_destroy(a);
    emulator_destroy(b);
}

/* SameBoy: a port on its own clock does not listen to the other's and gives
 * ones. Both transfers end by themselves. */
static void test_both_internal_clocks(void)
{
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    b->timer.divider = 128;                     /* no bits at the same time */
    send(a, 0x00, 0x81);
    run(a, b, 1024);
    send(b, 0x55, 0x81);
    run(a, b, 3072);
    assert(!busy(a) && sb(a) == 0x3F);          /* two zeros, then ones */
    assert(busy(b));
    run(a, b, 1024);
    assert(!busy(b) && sb(b) == 0xFC);          /* two zeros at the end */
    assert(requested(a) && requested(b));

    emulator_destroy(a);
    emulator_destroy(b);
}

/* Writing SC begins the count of bits again on the side that is written. */
static void test_control_written_during_a_transfer(void)
{
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    /* The clock starts over after two bits: ten reach the partner, whose byte
     * is complete with the 8th. */
    send(b, 0x00, 0x80);
    send(a, 0xFF, 0x81);
    run(a, b, 2 * 512);
    bus_write(&a->bus, SERIAL_SC_ADDRESS, 0x81);
    run(a, b, 6 * 512);
    assert(busy(a) && !busy(b) && requested(b));
    run(a, b, 2 * 512);
    assert(!busy(a) && requested(a));

    /* The partner starts over after two bits and is left waiting for two. */
    b->interrupts.interrupt_flag = 0;
    send(b, 0x00, 0x80);
    send(a, 0xFF, 0x81);
    run(a, b, 2 * 512);
    bus_write(&b->bus, SERIAL_SC_ADDRESS, 0x80);
    run(a, b, 6 * 512);
    assert(!busy(a) && busy(b) && !requested(b));
    send(a, 0xFF, 0x81);
    run(a, b, 2 * 512);
    assert(busy(a) && !busy(b) && requested(b));

    /* The clock stops: nobody ends. */
    b->interrupts.interrupt_flag = 0;
    send(b, 0x00, 0x80);
    send(a, 0xFF, 0x81);
    run(a, b, 4 * 512);
    bus_write(&a->bus, SERIAL_SC_ADDRESS, 0x00);
    run(a, b, 16 * 512);
    assert(busy(b) && !requested(b) && sb(b) == 0x0F);

    emulator_destroy(a);
    emulator_destroy(b);
}

/* With the cable out the rest of the bits are ones, as with nobody there. */
static void test_partner_goes_away(void)
{
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    send(b, 0x00, 0x80);
    send(a, 0xAA, 0x81);
    run(a, b, 3 * 512);
    assert(emulator_run_cycles(a, 5 * 512) == EMULATOR_OK);
    assert(!busy(a) && sb(a) == 0x1F && requested(a));
    assert(emulator_run_cycles(b, 16 * 512) == EMULATOR_OK);
    assert(busy(b) && sb(b) == 0x05 && !requested(b));

    /* The partner has the count of its bits still, also in a save state. */
    static const char *state = "test_emulator_link.state";

    assert(emulator_save_state(b, state) == EMULATOR_OK);
    send(b, 0x00, 0x00);
    assert(emulator_load_state(b, state) == EMULATOR_OK);
    assert(remove(state) == 0);
    send(a, 0xFF, 0x81);
    run(a, b, 5 * 512);
    assert(!busy(b) && sb(b) == 0xBF);

    emulator_destroy(a);
    emulator_destroy(b);
}

/* A new ROM in one console, and a state loaded into the other. */
static void test_reset_and_load_while_linked(void)
{
    static const char *state = "test_emulator_link.state";
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    send(b, 0x0F, 0x80);
    send(a, 0xF0, 0x81);
    run(a, b, 512);
    assert(emulator_save_state(a, state) == EMULATOR_OK);
    serial_reset(&b->serial);
    run(a, b, 7 * 512);
    assert(sb(a) == 0x00 && !busy(a));

    /* Seven bits are left in the state, and the partner takes just those. */
    send(b, 0x55, 0x80);
    assert(emulator_load_state(a, state) == EMULATOR_OK);
    assert(remove(state) == 0);
    run(a, b, 7 * 512);
    assert(!busy(a) && sb(a) == 0x2A);
    assert(busy(b) && sb(b) == 0xF0);

    emulator_destroy(a);
    emulator_destroy(b);
}

/* The time left, which a front end tells the other copy. */
static void test_transfer_cycles_left(void)
{
    Emulator *a = idle(EMULATOR_MODEL_CGB);

    assert(emulator_transfer_cycles_left(NULL) == 0);
    assert(emulator_transfer_cycles_left(a) == 0);
    send(a, 0, 0x80);
    assert(emulator_transfer_cycles_left(a) == 0);

    for (int fast = 0; fast < 2; fast++) {
        for (int doubled = 0; doubled < 2; doubled++) {
            a->speed.doubled = doubled != 0;

            for (unsigned phase = 0; phase < 520; phase += 4) {
                a->timer.divider = (uint16_t)phase;
                send(a, 0, fast != 0 ? 0x83 : 0x81);

                uint64_t left = emulator_transfer_cycles_left(a);
                uint64_t start = emulator_cycles(a);

                while (busy(a)) {
                    assert(emulator_transfer_cycles_left(a) ==
                           left - (emulator_cycles(a) - start));
                    assert(emulator_step(a) == EMULATOR_OK);
                }
                assert(emulator_cycles(a) - start == left);
                assert(emulator_transfer_cycles_left(a) == 0);
            }
        }
    }

    emulator_destroy(a);
}

static void test_arguments(void)
{
    Emulator *a = idle(EMULATOR_MODEL_DMG);
    Emulator *empty = emulator_create();

    assert(empty != NULL);
    assert(emulator_run_linked(a, NULL, 4) == EMULATOR_ERROR_INVALID_ARGUMENT);
    assert(emulator_run_linked(NULL, a, 4) == EMULATOR_ERROR_INVALID_ARGUMENT);
    assert(emulator_run_linked(a, a, 4) == EMULATOR_ERROR_INVALID_ARGUMENT);
    assert(emulator_run_linked(a, empty, 4) == EMULATOR_ERROR_NO_ROM);
    assert(!emulator_link_clock(NULL, true));
    emulator_set_link(NULL, NULL, NULL);

    /* A request to stop either ends the run, and is used up. */
    Emulator *b = idle(EMULATOR_MODEL_DMG);

    emulator_stop(b);
    run(a, b, 4096);
    assert(emulator_cycles(a) == 0 && emulator_cycles(b) == 0);
    run(a, b, 4096);
    assert(emulator_cycles(a) == 4096 && emulator_cycles(b) == 4096);

    emulator_destroy(a);
    emulator_destroy(b);
    emulator_destroy(empty);
}

/* Programs that swap a long sequence, on every pair of consoles and clocks. */
static void test_programs(void)
{
    static const struct {
        LinkRom kind;
        EmulatorModel model;
    } sides[] = {
        { { .cgb = false }, EMULATOR_MODEL_DMG },
        { { .cgb = false }, EMULATOR_MODEL_CGB },
        { { .cgb = true }, EMULATOR_MODEL_CGB },
        { { .cgb = true, .double_speed = true }, EMULATOR_MODEL_CGB },
        { { .cgb = true, .fast_clock = true }, EMULATOR_MODEL_CGB },
        { { .cgb = true, .fast_clock = true, .double_speed = true },
          EMULATOR_MODEL_CGB }
    };
    enum { SIDES = sizeof(sides) / sizeof(sides[0]) };
    static uint8_t rom[LINK_ROM_SIZE];

    for (size_t i = 0; i < SIDES * SIDES; i++) {
        LinkRom clock = sides[i / SIDES].kind;
        LinkRom other = sides[i % SIDES].kind;

        clock.internal_clock = true;
        link_rom_build(rom, clock);
        Emulator *a = boot(rom, sides[i / SIDES].model);
        link_rom_build(rom, other);
        Emulator *b = boot(rom, sides[i % SIDES].model);

        /* Alone at first: the clock side hears FF and goes on asking. */
        assert(emulator_run_cycles(a, 30000) == EMULATOR_OK);
        run(a, b, LINK_ROM_COUNT * 10000);
        assert(link_rom_passed(a->cartridge.ram, true));
        assert(link_rom_passed(b->cartridge.ram, false));

        emulator_destroy(a);
        emulator_destroy(b);
    }
}

int main(void)
{
    test_exchange_bit_by_bit();
    test_interrupt_wakes_the_partner();
    test_partner_not_ready();
    test_both_internal_clocks();
    test_control_written_during_a_transfer();
    test_partner_goes_away();
    test_reset_and_load_while_linked();
    test_transfer_cycles_left();
    test_arguments();
    test_programs();

    printf("Emulator link tests passed!\n");

    return 0;
}
