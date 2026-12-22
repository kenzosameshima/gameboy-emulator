/* Run the whole SDL front end on a game that needs a Game Boy Color, and look
 * at its window title and what it writes to stderr on each model. Then check
 * the colours it turns the picture into. */
#include <assert.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "../src/emulator_internal.h"
#include "test_util.h"

#define ROM "test_sdl_model.gb"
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

int sdl_frontend_main(int argc, char **argv);
#undef stderr
#define stderr messages
/* SDL's flags define main as SDL_main on Windows. */
#undef main
#define main sdl_frontend_main
#define SDL_SetWindowTitle fake_set_title
#define SDL_ShowSimpleMessageBox fake_message_box
#include "../frontend/sdl_main.c"
#undef main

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

static void write_rom(void)
{
    static uint8_t rom[0x8000];

    rom[0x0100] = 0x18;     /* spin */
    rom[0x0101] = 0xFE;
    rom[0x0143] = 0xC0;     /* for the Game Boy Color only */
    test_write_file(ROM, rom, sizeof(rom));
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

    assert(remove(ROM) == 0);
    assert(remove(messages_path) == 0);
    puts("SDL model tests passed!");
    return 0;
}
