/*
 * A game that prints through the serial port, in a whole machine with a printer
 * at the end of its cable: the answers it reads, the picture that comes out and
 * how long it takes, on a DMG and on a CGB with every clock.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../frontend/printer.h"
#include "../src/emulator_internal.h"
#include "printer_rom.h"
#include "test_util.h"

enum { SECOND = 4194304 };

static const char *rom_path = "test_emulator_printer.gb";
static const char *state_path = "test_emulator_printer.state";

/* What every print of printer_rom_print() is answered. */
#define ANSWERS 0x81, 0x00, 0x81, 0x00, 0x81, 0x08, 0x81, 0x08, 0x81, 0x06,   \
                0x81, 0x04

typedef struct Console {
    Emulator *emulator;
    Printer printer;
    unsigned prints;
    unsigned lines;
    unsigned black;         /* pixels, in all the prints */
    uint8_t margins;        /* of the last */
    uint64_t printed_at;
} Console;

static void on_print(void *context, const PrinterPicture *picture)
{
    Console *console = context;

    console->prints++;
    console->lines += picture->height;
    console->margins =
        (uint8_t)(picture->margin_before << 4 | picture->margin_after);
    console->printed_at = emulator_cycles(console->emulator);
    for (size_t i = 0; i < (size_t)PRINTER_WIDTH * picture->height; i++) {
        console->black += picture->shades[i] == 3;
    }
}

static bool cable(void *context, bool bit)
{
    Console *console = context;

    return printer_clock(&console->printer, bit,
                         emulator_cycles(console->emulator));
}

static void boot(Console *console, const PrinterRom *rom, EmulatorModel model)
{
    memset(console, 0, sizeof(*console));
    console->emulator = emulator_create();
    assert(console->emulator != NULL);
    emulator_set_model(console->emulator, model);
    test_write_file(rom_path, rom->bytes, sizeof(rom->bytes));
    assert(emulator_load_rom(console->emulator, rom_path) == EMULATOR_OK);
    assert(remove(rom_path) == 0);
    printer_init(&console->printer, on_print, console);
    emulator_set_link(console->emulator, cable, console);
}

static void run_for(Console *console, uint64_t cycles)
{
    assert(emulator_run_cycles(console->emulator, cycles) == EMULATOR_OK);
}

static bool answered(const Console *console, const uint8_t *answers,
                     size_t size)
{
    const uint8_t *ram = console->emulator->cartridge.ram;

    return memcmp(ram, answers, size) == 0 && ram[size] == PRINTER_ROM_DONE;
}

static void test_every_console_and_clock(void)
{
    static const uint8_t answers[] = { ANSWERS, ANSWERS };
    static const struct {
        EmulatorModel model;
        bool cgb;
        bool fast_clock;
        bool double_speed;
    } cases[] = {
        { EMULATOR_MODEL_DMG, false, false, false },
        { EMULATOR_MODEL_CGB, false, false, false },
        { EMULATOR_MODEL_CGB, true, false, false },
        { EMULATOR_MODEL_CGB, true, false, true },
        { EMULATOR_MODEL_CGB, true, true, false },
        { EMULATOR_MODEL_CGB, true, true, true }
    };
    static PrinterRom rom;
    static Console console;

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        printer_rom_begin(&rom, cases[i].cgb, cases[i].fast_clock,
                          cases[i].double_speed);
        printer_rom_print(&rom, 0xFF, 0x10);
        printer_rom_wait(&rom);
        printer_rom_print(&rom, 0x00, 0x03);
        boot(&console, &rom, cases[i].model);

        while (console.prints < 2) {
            run_for(&console, 1000);
            assert(emulator_cycles(console.emulator) < 10ull * SECOND);
        }
        assert(console.lines == 32 && console.black == 160 * 16);
        assert(console.margins == 0x03);

        /* 16 lines take 5/6 of a second on the console's clock, whatever
         * its serial port and CPU do. */
        assert(!answered(&console, answers, sizeof(answers)));
        run_for(&console, SECOND * 10ull / 12 - 20000);
        assert(!answered(&console, answers, sizeof(answers)));
        run_for(&console, 200000);
        assert(answered(&console, answers, sizeof(answers)));

        emulator_destroy(console.emulator);
    }
}

/* Without a printer the bits that come in are ones, and the game waits. */
static void test_no_printer(void)
{
    static PrinterRom rom;
    static Console console;

    printer_rom_begin(&rom, false, false, false);
    printer_rom_print(&rom, 0xFF, 0x13);
    boot(&console, &rom, EMULATOR_MODEL_DMG);
    emulator_set_link(console.emulator, NULL, NULL);
    run_for(&console, 4ull * SECOND);
    assert(console.prints == 0);
    assert(console.emulator->cartridge.ram[0] == 0xFF);
    assert(console.emulator->cartridge.ram[1] == 0xFF);
    emulator_destroy(console.emulator);
}

/* A state from before the print, loaded while the paper moves: the printer
 * goes on where it is, and the game prints once more. */
static void test_state_during_a_print(void)
{
    static PrinterRom rom;
    static Console console;

    printer_rom_begin(&rom, true, true, false);
    printer_rom_print(&rom, 0xFF, 0x13);
    boot(&console, &rom, EMULATOR_MODEL_CGB);
    assert(emulator_save_state(console.emulator, state_path) == EMULATOR_OK);

    while (console.prints == 0) {
        run_for(&console, 1000);
    }
    assert(emulator_load_state(console.emulator, state_path) == EMULATOR_OK);
    assert(remove(state_path) == 0);
    printer_console_changed(&console.printer,
                            emulator_cycles(console.emulator));
    assert((console.printer.status & PRINTER_PRINTING) != 0);

    run_for(&console, 3ull * SECOND);
    assert(console.prints == 2 && console.lines == 32);
    assert(answered(&console, (const uint8_t[]){ ANSWERS }, 12));
    emulator_destroy(console.emulator);
}

int main(void)
{
    test_every_console_and_clock();
    test_no_printer();
    test_state_during_a_print();

    printf("Emulator printer tests passed!\n");

    return 0;
}
