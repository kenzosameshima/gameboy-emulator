/* The front end with a printer: games that print, run through the program's
 * own main() or its loop, and the files, titles and messages they leave. */
#include <assert.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <emulator.h>
#include "../tools/png_read.h"
#include "printer_rom.h"
#include "test_util.h"

#define ROM "test_sdl_printer.gb"
#define OTHER_ROM "test_sdl_printer_b.gb"
#define STATE "test_sdl_printer.state"
#define SAV "test_sdl_printer.sav"
#define OTHER_SAV "test_sdl_printer_b.sav"
#define PRINT_1 "test_sdl_printer-print-001.png"
#define PRINT_2 "test_sdl_printer-print-002.png"
#define OTHER_PRINT "test_sdl_printer_b-print-001.png"

typedef struct Step {
    unsigned turn;
    SDL_Event event;
} Step;

static const Step *script;
static size_t script_length;
static size_t script_next;
static unsigned turn;
static uint32_t ticks;              /* the clock, 17 ms a turn */
static unsigned messages;
static char last_message[2048];
static char window_title[256];
static unsigned printed_title_from; /* the turns in which it said so */
static unsigned printed_title_to;

static int fake_poll(SDL_Event *event)
{
    if (script_next < script_length && script[script_next].turn == turn) {
        *event = script[script_next++].event;
        return 1;
    }
    if (strstr(window_title, "(printed)") != NULL) {
        if (printed_title_from == 0) {
            printed_title_from = turn;
        }
        printed_title_to = turn;
    }
    turn++;
    ticks += 17;
    assert(turn < 2000);
    return 0;
}

static uint32_t fake_ticks(void)
{
    return ticks;
}

/* No waiting for the real time to pass. */
static uint64_t fake_counter(void)
{
    static uint64_t counter;
    return counter += 1ull << 40;
}

static uint64_t fake_frequency(void)
{
    return 1000;
}

static void fake_set_title(SDL_Window *window, const char *text)
{
    SDL_SetWindowTitle(window, text);
    snprintf(window_title, sizeof(window_title), "%s", text);
}

static int fake_message_box(Uint32 flags, const char *box_title,
                            const char *message, SDL_Window *window)
{
    (void)flags;
    (void)box_title;
    (void)window;
    messages++;
    snprintf(last_message, sizeof(last_message), "%s", message);
    return 0;
}

int sdl_frontend_main(int argc, char **argv);
#undef main
#define main sdl_frontend_main
#define SDL_PollEvent fake_poll
#define SDL_SetWindowTitle fake_set_title
#define SDL_ShowSimpleMessageBox fake_message_box
#define SDL_GetTicks fake_ticks
#define SDL_GetPerformanceCounter fake_counter
#define SDL_GetPerformanceFrequency fake_frequency
#include "../frontend/sdl_main.c"
#undef main

enum { MAX_ARGUMENTS = 8 };

/* Runs the program with these options, the last one NULL. */
static int program(const Step *steps, size_t count, const char *const *options)
{
    static char copies[MAX_ARGUMENTS][128];
    char *argv[MAX_ARGUMENTS + 1] = { NULL };
    int argc = 1;

    snprintf(copies[0], sizeof(copies[0]), "gameboy-sdl");
    argv[0] = copies[0];
    for (; options[argc - 1] != NULL; argc++) {
        assert(argc < MAX_ARGUMENTS);
        snprintf(copies[argc], sizeof(copies[argc]), "%s", options[argc - 1]);
        argv[argc] = copies[argc];
    }

    script = steps;
    script_length = count;
    script_next = 0;
    turn = 0;
    messages = 0;
    last_message[0] = '\0';
    window_title[0] = '\0';
    printed_title_from = 0;
    printed_title_to = 0;

    int code = sdl_frontend_main(argc, argv);

    assert(script_next == script_length);
    return code;
}

#define RUN(steps, count, ...) \
    program(steps, count, (const char *const[]){ __VA_ARGS__, NULL })

static SDL_Event drop(const char *path)
{
    SDL_Event event = { .drop = { .type = SDL_DROPFILE } };
    event.drop.file = SDL_strdup(path);
    assert(event.drop.file != NULL);
    return event;
}

static SDL_Event press(SDL_Keycode code)
{
    SDL_Event event = {
        .key = { .type = SDL_KEYDOWN, .keysym = { .sym = code } }
    };
    return event;
}

static bool exists(const char *path)
{
    FILE *file = fopen(path, "rb");

    if (file == NULL) {
        return false;
    }
    assert(fclose(file) == 0);
    return true;
}

/* Reads a print, removes it and checks its size and the gray of its first and
 * last lines. */
static void check_print(const char *path, unsigned lines, uint8_t first,
                        uint8_t end)
{
    uint8_t *rgb = NULL;
    unsigned width = 0;
    unsigned height = 0;

    assert(png_read_rgb(path, &rgb, &width, &height) == 0);
    assert(width == 160 && height == lines);
    assert(rgb[0] == first);
    assert(rgb[(size_t)width * height * 3 - 1] == end);
    free(rgb);
    assert(remove(path) == 0);
}

/* A game that prints a black part and a white one, with `margins` for each. */
static void write_game(const char *path, uint8_t first_margins,
                       uint8_t second_margins)
{
    static PrinterRom rom;

    printer_rom_begin(&rom, true, true, false);
    printer_rom_print(&rom, 0xFF, first_margins);
    printer_rom_wait(&rom);
    printer_rom_print(&rom, 0x00, second_margins);
    test_write_file(path, rom.bytes, sizeof(rom.bytes));
}

static void remove_files(void)
{
    static const char *const files[] = {
        ROM, OTHER_ROM, STATE, SAV, OTHER_SAV, PRINT_1, PRINT_2, OTHER_PRINT
    };

    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        remove(files[i]);
    }
}

static void test_two_prints(void)
{
    write_game(ROM, 0x13, 0x13);
    assert(RUN(NULL, 0, ROM, "--printer", "--mute", "--frames", "300",
               "--no-save") == 0);
    assert(messages == 0);

    /* The title says so for 3 s after the last, 50 frames after the first. */
    assert(printed_title_from > 0 && printed_title_from < 30);
    assert(printed_title_to > printed_title_from + 50 + 170);
    assert(printed_title_to < printed_title_from + 50 + 185);
    assert(strcmp(window_title, "Game Boy - " ROM) == 0);
    check_print(PRINT_1, 16, 0, 0);
    check_print(PRINT_2, 16, 255, 255);

    /* What is there stays. */
    test_write_file(PRINT_1, (const uint8_t[]){ 1 }, 1);
    assert(RUN(NULL, 0, ROM, "--printer", "--mute", "--frames", "20",
               "--no-save") == 0);
    check_print(PRINT_2, 16, 0, 0);
    assert(exists(PRINT_1));
    remove_files();
}

static void test_joined_prints(void)
{
    write_game(ROM, 0x10, 0x03);
    assert(RUN(NULL, 0, ROM, "--printer", "--mute", "--frames", "120",
               "--no-save") == 0);
    assert(messages == 0);
    assert(!exists(PRINT_2));
    check_print(PRINT_1, 32, 0, 255);

    /* Closed after the first part: that is kept. */
    assert(RUN(NULL, 0, ROM, "--printer", "--mute", "--frames", "20",
               "--no-save") == 0);
    check_print(PRINT_1, 16, 0, 0);
    remove_files();
}

static void test_without_the_option(void)
{
    write_game(ROM, 0x13, 0x13);
    assert(RUN(NULL, 0, ROM, "--mute", "--frames", "120", "--no-save") == 0);
    assert(!exists(PRINT_1));
    assert(printed_title_from == 0);
    remove_files();
}

/* The option, then the cable, and the other way round. */
static void test_one_cable(void)
{
    static const char *const cables[] = { "--link-listen", "--link-connect" };

    write_game(ROM, 0x13, 0x13);
    for (size_t i = 0; i < 2; i++) {
        assert(RUN(NULL, 0, ROM, "--printer", cables[i], "5000") == 1);
        assert(messages == 1 && strstr(last_message, "Usage:") != NULL);
        assert(RUN(NULL, 0, ROM, cables[i], "5000", "--printer") == 1);
        assert(messages == 1 && strstr(last_message, "--printer") != NULL);
    }
    remove_files();
}

/* Another game has its own names, and the last one's unfinished paper goes
 * under the old name. The printer still moves it, and that is no trouble. */
static void test_dropped_game(void)
{
    const Step steps[] = { { 20, drop(OTHER_ROM) } };

    write_game(ROM, 0x10, 0x03);
    write_game(OTHER_ROM, 0x03, 0x10);
    assert(RUN(steps, 1, ROM, "--printer", "--mute", "--frames", "45",
               "--no-save") == 0);
    assert(messages == 0);
    check_print(PRINT_1, 16, 0, 0);
    check_print(OTHER_PRINT, 16, 0, 0);
    remove_files();
}

/* Another game in the middle of a packet: its first packet is not taken for the
 * rest of that one. */
static void test_dropped_in_a_packet(void)
{
    const Step steps[] = { { 3, drop(OTHER_ROM) } };
    static PrinterRom rom;

    printer_rom_begin(&rom, false, false, false);
    printer_rom_print(&rom, 0xFF, 0x13);
    test_write_file(ROM, rom.bytes, sizeof(rom.bytes));
    test_write_file(OTHER_ROM, rom.bytes, sizeof(rom.bytes));
    assert(RUN(steps, 1, ROM, "--printer", "--mute", "--frames", "60",
               "--no-save") == 0);
    assert(messages == 0);
    assert(!exists(PRINT_1));
    check_print(OTHER_PRINT, 16, 0, 0);
    remove_files();
}

/* Back to before the print: the game prints again, and gets a new file. */
static void test_loaded_state(void)
{
    const Step steps[] = {
        { 0, press(SDLK_F5) },
        { 20, press(SDLK_F8) }
    };

    write_game(ROM, 0x13, 0x13);
    assert(RUN(steps, 2, ROM, "--printer", "--mute", "--frames", "40",
               "--no-save") == 0);
    assert(messages == 0);
    check_print(PRINT_1, 16, 0, 0);
    check_print(PRINT_2, 16, 0, 0);
    remove_files();
}

/* A state from the middle of a packet: the printer has not heard its beginning
 * and does not take the rest for more of another one. */
static void test_state_in_a_packet(void)
{
    const Step steps[] = {
        { 1, press(SDLK_F5) },
        { 2, press(SDLK_F8) },
        { 3, press(SDLK_F8) }
    };
    static PrinterRom rom;

    printer_rom_begin(&rom, false, false, false);
    printer_rom_print(&rom, 0xFF, 0x13);
    printer_rom_print(&rom, 0xFF, 0x13);
    test_write_file(ROM, rom.bytes, sizeof(rom.bytes));
    assert(RUN(steps, 3, ROM, "--printer", "--mute", "--frames", "400",
               "--no-save") == 0);
    assert(messages == 0);
    /* The first print has lost its data. */
    check_print(PRINT_1, 16, 0, 0);
    assert(!exists(PRINT_2));
    remove_files();
}

/* A failure is told once, and the game goes on. */
static void test_failure_is_told_once(void)
{
    static PrinterCable cable;
    Options options = {
        .rom = ROM, .scale = 1, .frames = 100, .palette = PALETTE_GRAY
    };
    Game game = { .printer = &cable };
    Audio audio = { 0 };
    Emulator *machine = emulator_create();

    assert(machine != NULL);
    write_game(ROM, 0x13, 0x13);
    printer_cable_open(&cable, machine);
    assert(load_game(machine, &game, ROM, &options, NULL));
    prints_set_prefix(&cable.prints, "test_sdl_printer_nowhere/print-");
    script_length = 0;
    script_next = 0;
    turn = 0;
    messages = 0;
    assert(run(machine, &options, &audio, &game, NULL) == 0);
    assert(emulator_frame_count(machine) >= 99);
    assert(messages == 1);
    assert(strstr(last_message, "nowhere/print-001.png") != NULL);
    assert(cable.prints.lines == 0);
    prints_close(&cable.prints);
    emulator_destroy(machine);
    remove_files();
}

int main(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    remove_files();

    test_two_prints();
    test_joined_prints();
    test_without_the_option();
    test_one_cable();
    test_dropped_game();
    test_dropped_in_a_packet();
    test_loaded_state();
    test_state_in_a_packet();
    test_failure_is_told_once();

    SDL_Quit();
    puts("SDL printer tests passed!");
    return 0;
}
