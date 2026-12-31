/* Run the whole SDL front end on a game that needs a Game Boy Color, and look
 * at its window title and what it writes to stderr on each model. Then check
 * the colours it turns the picture into, and the names --palette takes and what
 * they give a DMG game on a Game Boy Color. */
#include <assert.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/emulator_internal.h"
#include "test_util.h"

#define ROM "test_sdl_model.gb"
#define DMG_ROM "test_sdl_model_dmg.gb"
#define NOTE "(needs Game Boy Color)"

static FILE *messages;
static unsigned boxes;
static char window_title[256];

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
    (void)message;
    (void)window;
    boxes++;
    return 0;
}

/* A ROM to drop on the next window, and what every load gave. */
static const char *rom_to_drop;
static unsigned loads;
static uint16_t loaded_colors[4];   /* colour 1 of background palette 0 */

static EmulatorStatus fake_load_rom(Emulator *emulator, const char *path)
{
    EmulatorStatus status = emulator_load_rom(emulator, path);

    assert(loads < 4);
    loaded_colors[loads++] = (uint16_t)(emulator->ppu.bg_palettes[2] |
                                        emulator->ppu.bg_palettes[3] << 8);
    return status;
}

/* Hands the loop a drop itself: one pushed on SDL's queue crashes SDL2 on top
 * of SDL3 (sdl2-compat, which MSYS2 has) when it is taken out. */
static int fake_poll_event(SDL_Event *event)
{
    if (rom_to_drop == NULL) {
        return SDL_PollEvent(event);
    }

    *event = (SDL_Event){ .drop = { .type = SDL_DROPFILE } };
    event->drop.file = SDL_strdup(rom_to_drop);     /* the loop frees it */
    assert(event->drop.file != NULL);
    rom_to_drop = NULL;
    return 1;
}

int sdl_frontend_main(int argc, char **argv);
#undef stderr
#define stderr messages
/* SDL's flags define main as SDL_main on Windows. */
#undef main
#define main sdl_frontend_main
#define SDL_SetWindowTitle fake_set_title
#define SDL_ShowSimpleMessageBox fake_message_box
#define SDL_PollEvent fake_poll_event
#define emulator_load_rom fake_load_rom
#include "../frontend/sdl_main.c"
#undef main
#undef emulator_load_rom

static const char *messages_path = "test_sdl_model_messages.txt";
static char output[1024];

/* Runs one frame, with `--model model` unless it is NULL. */
static int run_program(const char *model)
{
    char arguments[][32] = {
        "gameboy-sdl", ROM, "--frames", "1", "--no-save", "--mute",
        "--model", ""
    };
    enum { COUNT = sizeof(arguments) / sizeof(arguments[0]) };
    char *argv[COUNT + 1] = { NULL };
    int argc = model == NULL ? COUNT - 2 : COUNT;

    if (model != NULL) {
        snprintf(arguments[COUNT - 1], sizeof(arguments[0]), "%s", model);
    }
    for (int i = 0; i < argc; i++) {
        argv[i] = arguments[i];
    }

    boxes = 0;
    window_title[0] = '\0';
    messages = fopen(messages_path, "wb");
    assert(messages != NULL);
    int exit_code = sdl_frontend_main(argc, argv);
    assert(fclose(messages) == 0);

    FILE *file = fopen(messages_path, "rb");
    assert(file != NULL);
    output[fread(output, 1, sizeof(output) - 1, file)] = '\0';
    assert(fclose(file) == 0);
    return exit_code;
}

static int run_palette(const char *name)
{
    char arguments[][32] = {
        "gameboy-sdl", DMG_ROM, "--frames", "2", "--no-save", "--mute",
        "--model", "cgb", "--palette", ""
    };
    enum { COUNT = sizeof(arguments) / sizeof(arguments[0]) };
    char *argv[COUNT + 1] = { NULL };
    int argc = name == NULL ? COUNT - 2 : COUNT;

    if (name != NULL) {
        snprintf(arguments[COUNT - 1], sizeof(arguments[0]), "%s", name);
    }
    for (int i = 0; i < argc; i++) {
        argv[i] = arguments[i];
    }

    boxes = 0;
    loads = 0;
    messages = fopen(messages_path, "wb");
    assert(messages != NULL);
    int exit_code = sdl_frontend_main(argc, argv);
    assert(fclose(messages) == 0);
    return exit_code;
}

/* The buttons --palette `name` holds at boot, or -1 if it is refused. */
static int parsed_palette(const char *name)
{
    char program[] = "gameboy-sdl";
    char option[] = "--palette";
    char value[32];
    char *argv[] = { program, option, value, NULL };
    Options options;

    snprintf(value, sizeof(value), "%s", name);
    return parse_options(3, argv, &options) ? options.boot_buttons : -1;
}

static void test_palette_names(void)
{
    static const struct {
        const char *name;
        int buttons;
    } names[] = {
        { "auto", 0 },
        { "up", EMULATOR_BUTTON_UP },
        { "up+a", EMULATOR_BUTTON_UP | EMULATOR_BUTTON_A },
        { "up+b", EMULATOR_BUTTON_UP | EMULATOR_BUTTON_B },
        { "left", EMULATOR_BUTTON_LEFT },
        { "left+a", EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_A },
        { "left+b", EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_B },
        { "down", EMULATOR_BUTTON_DOWN },
        { "down+a", EMULATOR_BUTTON_DOWN | EMULATOR_BUTTON_A },
        { "down+b", EMULATOR_BUTTON_DOWN | EMULATOR_BUTTON_B },
        { "right", EMULATOR_BUTTON_RIGHT },
        { "right+a", EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_A },
        { "right+b", EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_B }
    };
    static const char *const wrong[] = {
        "", "a", "b", "up+", "up+c", "up+a+b", "up+left", "a+up", "Up",
        "upa", "up ", "start", "gray", "autos"
    };
    char program[] = "gameboy-sdl";
    char option[] = "--palette";
    char *argv[] = { program, option, NULL };
    Options options;

    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        assert(parsed_palette(names[i].name) == names[i].buttons);
    }

    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
        assert(parsed_palette(wrong[i]) == -1);
    }

    /* No name after it, and none given at all. */
    assert(!parse_options(2, argv, &options));
    assert(parse_options(1, argv, &options) && options.boot_buttons == 0);
}

/* The choice reaches the first game and one dropped on the window. A game the
 * boot ROM does not know has green and blue without it. */
static void test_palette_option(void)
{
    rom_to_drop = DMG_ROM;
    assert(run_palette("up") == 0);
    assert(loads == 2);
    assert(loaded_colors[0] == 0x32BF && loaded_colors[1] == 0x32BF);

    assert(run_palette("down") == 0);
    assert(loads == 1 && loaded_colors[0] == 0x4A5F);

    assert(run_palette(NULL) == 0);
    assert(loads == 1 && loaded_colors[0] == 0x1BEF);
    assert(run_palette("auto") == 0);
    assert(loads == 1 && loaded_colors[0] == 0x1BEF);

    assert(run_palette("up+c") == 1);
    assert(boxes == 1 && loads == 0);
}

static void write_rom(void)
{
    static uint8_t rom[0x8000];

    rom[0x0100] = 0x18;     /* spin */
    rom[0x0101] = 0xFE;
    rom[0x0143] = 0xC0;     /* for the Game Boy Color only */
    test_write_file(ROM, rom, sizeof(rom));
    rom[0x0143] = 0x00;
    test_write_file(DMG_ROM, rom, sizeof(rom));
}

static void assert_note(const char *model, bool expected)
{
    assert(run_program(model) == 0);
    assert(boxes == 0);
    assert(strstr(window_title, ROM) != NULL);
    assert((strstr(window_title, NOTE) != NULL) == expected);
    assert((strstr(output, "needs a Game Boy Color") != NULL) == expected);
}

/* The colour the front end shows for a framebuffer value. */
static uint32_t shown(Emulator *emulator, const uint32_t *palette,
                      uint16_t value)
{
    enum { PIXELS = EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT };
    static uint32_t pixels[PIXELS];

    emulator->ppu.framebuffer[0] = value;
    emulator->ppu.framebuffer[PIXELS - 1] = value;
    draw_frame(emulator, palette, pixels);
    assert(pixels[PIXELS - 1] == pixels[0]);
    return pixels[0];
}

static bool parse(char *first, char *second, char *third, Options *options)
{
    char program[] = "gameboy-sdl";
    static char port[] = "5000";     /* options point to it */
    char *argv[] = { program, first, port, second, third };

    return parse_options(second == NULL ? 3 : third == NULL ? 4 : 5, argv,
                         options);
}

/* There is one link at a time, of one kind. */
static void test_link_options(void)
{
    char cable[] = "--link-listen";
    char listen[] = "--infrared-listen";
    char connect[] = "--infrared-connect";
    char adapter[] = "--dmg07-connect";
    char printer[] = "--printer";
    char port[] = "5001";
    Options options;

    assert(parse(cable, NULL, NULL, &options));
    assert(options.link_kind == LINK_CABLE);
    assert(options.link_role == LINK_LISTEN);
    assert(strcmp(options.link_address, "5000") == 0);
    assert(parse(listen, NULL, NULL, &options));
    assert(options.link_kind == LINK_INFRARED);
    assert(options.link_role == LINK_LISTEN);
    assert(parse(connect, NULL, NULL, &options));
    assert(options.link_kind == LINK_INFRARED);
    assert(options.link_role == LINK_CONNECT);
    assert(parse(adapter, NULL, NULL, &options));
    assert(options.link_kind == LINK_DMG07);
    assert(options.link_role == LINK_CONNECT);
    assert(!parse(listen, cable, port, &options));
    assert(!parse(listen, printer, NULL, &options));
}

static void test_picture_colors(void)
{
    static const uint32_t *const palettes[] = { PALETTE_GREEN, PALETTE_GRAY };
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);

    for (size_t i = 0; i < 2; i++) {
        const uint32_t *palette = palettes[i];

        emulator_set_model(emulator, EMULATOR_MODEL_DMG);
        assert(emulator_load_rom(emulator, ROM) == EMULATOR_OK);

        for (uint16_t shade = 0; shade < 4; shade++) {
            assert(shown(emulator, palette, shade) == palette[shade]);
        }

        /* A CGB has its own colours, whatever the palette: red in the low
         * bits, 5 bits widened by repeating the top ones. */
        emulator_set_model(emulator, EMULATOR_MODEL_CGB);
        assert(emulator_load_rom(emulator, ROM) == EMULATOR_OK);
        assert(shown(emulator, palette, 0x0000) == 0xFF000000);
        assert(shown(emulator, palette, 0x001F) == 0xFFFF0000);
        assert(shown(emulator, palette, 0x03E0) == 0xFF00FF00);
        assert(shown(emulator, palette, 0x7C00) == 0xFF0000FF);
        assert(shown(emulator, palette, 0x7FFF) == 0xFFFFFFFF);
        /* Red 1, green 16, blue 21. */
        assert(shown(emulator, palette, 0x5601) == 0xFF0884AD);
    }

    emulator_destroy(emulator);
}

static void test_count_options(void)
{
    static const char *const bad[] = {
        "-1", "+1", " 2", "0", "99999999999999999999999", "12x"
    };
    char program[] = "gameboy-sdl";
    char scale[] = "--scale";
    char frames[] = "--frames";
    char too_wide[] = "20000000";
    char four[] = "4";
    char sixty[] = "60";
    Options options;

    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char value[32];
        char *scale_argv[] = { program, scale, value };
        char *frames_argv[] = { program, frames, value };

        snprintf(value, sizeof(value), "%s", bad[i]);
        assert(!parse_options(3, scale_argv, &options));
        assert(!parse_options(3, frames_argv, &options));
    }

    char *wide_argv[] = { program, scale, too_wide };
    char *good_argv[] = { program, scale, four, frames, sixty };

    assert(!parse_options(3, wide_argv, &options));
    assert(parse_options(5, good_argv, &options));
    assert(options.scale == 4 && options.frames == 60);
}

int main(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    write_rom();

    /* The note is for a machine that is not one. */
    assert_note(NULL, false);
    assert_note("dmg", true);
    assert_note("cgb", false);
    assert_note("auto", false);

    assert(run_program("gba") == 1);
    assert(boxes == 1 && strstr(output, "Usage:") != NULL);

    test_picture_colors();
    test_palette_names();
    test_palette_option();
    test_count_options();
    test_link_options();

    assert(remove(ROM) == 0);
    assert(remove(DMG_ROM) == 0);
    assert(remove(messages_path) == 0);
    puts("SDL model tests passed!");
    return 0;
}
