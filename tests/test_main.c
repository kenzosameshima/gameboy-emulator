/*
 * The command-line program's options for the model, and its warning about a
 * ROM that needs a Game Boy Color. main.c is run as a function, with stderr
 * going to a file.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "test_util.h"

static FILE *messages;

int cli_main(int argc, char **argv);

#undef stderr
#define stderr messages
#define main cli_main
#include "../src/main.c"
#undef main

#define ROM "test_main_rom.gb"

static const char *messages_path = "test_main_messages.txt";

/* What the last run wrote to stderr. */
static char output[1024];

static int run_program(int argc, char **argv)
{
    messages = fopen(messages_path, "wb");
    assert(messages != NULL);

    int exit_code = cli_main(argc, argv);

    assert(fclose(messages) == 0);

    FILE *file = fopen(messages_path, "rb");

    assert(file != NULL);
    output[fread(output, 1, sizeof(output) - 1, file)] = '\0';
    assert(fclose(file) == 0);

    return exit_code;
}

/* Runs the program with the arguments given, after its name. */
#define RUN(...) \
    run_program( \
        (int)(sizeof((char *[]){ __VA_ARGS__ }) / sizeof(char *)) + 1, \
        (char *[]){ program_name, __VA_ARGS__, NULL } \
    )

static char program_name[] = "gameboy";
static char rom_argument[] = ROM;
static char cycles_option[] = "-c";
static char cycles[] = "1000";
static char model_option[] = "--model";
static char model_auto[] = "auto";
static char model_dmg[] = "dmg";
static char model_cgb[] = "cgb";
static char model_unknown[] = "gba";

static void write_rom(uint8_t cgb_flag)
{
    static uint8_t rom[0x8000];

    rom[0x0100] = 0x18;     /* spin */
    rom[0x0101] = 0xFE;
    rom[0x0143] = cgb_flag;
    test_write_file(ROM, rom, sizeof(rom));
}

static bool warned(void)
{
    return strstr(output, "needs a Game Boy Color") != NULL;
}

static void test_warning_is_for_a_dmg(void)
{
    write_rom(0xC0);
    assert(RUN(rom_argument, cycles_option, cycles) == 0);
    assert(output[0] == '\0');
    assert(RUN(rom_argument, model_option, model_dmg, cycles_option,
               cycles) == 0);
    assert(warned());
    assert(RUN(rom_argument, model_option, model_cgb, cycles_option,
               cycles) == 0);
    assert(output[0] == '\0');
    assert(RUN(model_option, model_auto, cycles_option, cycles,
               rom_argument) == 0);
    assert(output[0] == '\0');

    write_rom(0x80);
    assert(RUN(rom_argument, model_option, model_dmg, cycles_option,
               cycles) == 0);
    assert(output[0] == '\0');
}

static void test_bad_options(void)
{
    assert(RUN(rom_argument, model_option, model_unknown) == 1);
    assert(strstr(output, "Usage:") != NULL);
    assert(RUN(rom_argument, model_option) == 1);
    assert(strstr(output, "Usage:") != NULL);
    assert(RUN(model_option, model_cgb) == 1);
    assert(strstr(output, "Usage:") != NULL);
    assert(RUN(rom_argument, rom_argument) == 1);
    assert(strstr(output, "Usage:") != NULL);
    assert(RUN(rom_argument, cycles_option, model_cgb) == 1);
    assert(strstr(output, "Invalid cycle count: cgb") != NULL);
}

int main(void)
{
    test_warning_is_for_a_dmg();
    test_bad_options();

    assert(remove(ROM) == 0);
    assert(remove(messages_path) == 0);
    printf("Command-line program tests passed!\n");

    return 0;
}
