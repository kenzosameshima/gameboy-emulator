/* Exercise the front end with a deterministic audio device and clock, and
 * with message boxes that only count what they would show. */
#include <assert.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "test_util.h"
#include "../src/emulator_internal.h"

static Uint32 queued;
static Uint32 ticks;
static bool draining;
static bool queue_failed;
static unsigned rises;           /* of the left side, through 0 */
static int16_t last_sample;
static SDL_AudioStatus device_status;

static Uint32 fake_queued(SDL_AudioDeviceID device)
{
    (void)device;
    return queued;
}

static Uint32 fake_ticks(void)
{
    return ticks;
}

static void fake_delay(Uint32 milliseconds)
{
    ticks += milliseconds;
    if (draining && queued >= 4) {
        queued -= 4;
    }
}

static SDL_AudioStatus fake_status(SDL_AudioDeviceID device)
{
    (void)device;
    return device_status;
}

static int fake_queue(SDL_AudioDeviceID device, const void *data, Uint32 size)
{
    (void)device;
    if (queue_failed) {
        return -1;
    }
    const int16_t *samples = data;
    for (size_t i = 0; i < size / sizeof(*samples); i += 2) {
        rises += last_sample <= 0 && samples[i] > 0;
        last_sample = samples[i];
    }
    queued += size;
    return 0;
}

static int message_boxes;
static char last_message[1024];

static int fake_message_box(Uint32 flags, const char *title,
                            const char *message, SDL_Window *window)
{
    (void)flags;
    (void)title;
    (void)window;
    message_boxes++;
    snprintf(last_message, sizeof(last_message), "%s", message);
    return 0;
}

int sdl_frontend_main(int argc, char **argv);
/* SDL's flags define main as SDL_main on Windows. */
#undef main
#define main sdl_frontend_main
#define SDL_GetQueuedAudioSize fake_queued
#define SDL_GetTicks fake_ticks
#define SDL_Delay fake_delay
#define SDL_GetAudioDeviceStatus fake_status
#define SDL_QueueAudio fake_queue
#define SDL_ShowSimpleMessageBox fake_message_box
#include "../frontend/sdl_main.c"
#undef main

static void test_stalled_cpu_produces_audio(void)
{
    static uint8_t rom[0x8000];
    rom[0x100] = 0x76; /* HALT with IE = 0 */
    const char *path = "test_sdl_audio.gb";
    test_write_file(path, rom, sizeof(rom));
    Emulator *emulator = emulator_create();
    assert(emulator != NULL);
    assert(emulator_load_rom(emulator, path) == EMULATOR_OK);
    emulator_set_audio_sample_rate(emulator, AUDIO_RATE);
    Audio audio = { .device = 1 };
    queued = 0;
    for (unsigned i = 0; i < 5; i++) {
        uint64_t before = emulator_cycles(emulator);
        assert(emulator_run_frame(emulator) == EMULATOR_STALLED);
        assert(emulator_is_stalled(emulator));
        if (i != 0) {
            assert(emulator_cycles(emulator) - before == 70224);
        }
        assert(audio_queue(&audio, emulator));
        /* More than 600 samples per frame, rather than a single M-cycle. */
        assert(queued >= 600 * AUDIO_FRAME_BYTES);
        queued = 0; /* device consumed the previous frame */
    }
    bus_write(&emulator->bus, PPU_LCDC_ADDRESS, 0);
    uint64_t before = emulator_cycles(emulator);
    assert(emulator_run_frame(emulator) == EMULATOR_STALLED);
    assert(emulator_cycles(emulator) - before == 70224);
    assert(audio_queue(&audio, emulator));
    assert(queued >= 800 * AUDIO_FRAME_BYTES);
    emulator_stop(emulator);
    before = emulator_cycles(emulator);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    assert(emulator_cycles(emulator) == before);
    queue_failed = true;
    assert(!audio_queue(&audio, emulator));
    queue_failed = false;
    emulator_destroy(emulator);
    assert(remove(path) == 0);
}

/* A silent HuC3 game that asks for one tone: 250 ms of 880 Hz. */
static void test_huc3_tone(void)
{
    static uint8_t rom[0x8000];
    /* The commands: the index to 27, a 1 there, and twice the tone. */
    static const uint8_t commands[] = { 0x47, 0x52, 0x21, 0x6E, 0x6E };
    const char *path = "test_sdl_tone.gb";

    rom[0x100] = 0x18;
    rom[0x101] = 0xFE;
    rom[0x147] = 0xFE;
    test_write_file(path, rom, sizeof(rom));

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(emulator_load_rom(emulator, path) == EMULATOR_OK);
    assert(remove(path) == 0);
    emulator_set_audio_sample_rate(emulator, AUDIO_RATE);
    bus_write(&emulator->bus, 0xFF26, 0);

    for (size_t i = 0; i < sizeof(commands); i++) {
        bus_write(&emulator->bus, 0x0000, 0x0B);
        bus_write(&emulator->bus, 0xA000, commands[i]);
        bus_write(&emulator->bus, 0x0000, 0x0D);
        bus_write(&emulator->bus, 0xA000, 0xFE);
    }

    Audio audio = { .device = 1 };

    rises = 0;
    last_sample = 0;
    for (unsigned i = 0; i < 30; i++) {
        assert(emulator_run_frame(emulator) == EMULATOR_OK);
        assert(audio_queue(&audio, emulator));
    }
    assert(audio.tone_left == 0);
    assert(rises >= 219 && rises <= 222);

    /* Dropping a ROM or loading a state ends a tone that is playing; a failed
     * drop leaves it alone. */
    const char *rom_a = "test_sdl_tone_a.gb";
    const char *rom_b = "test_sdl_tone_b.gb";
    const char *state_a = "test_sdl_tone_a.state";
    Options options = { .save = 0 };
    Game game = { .audio = &audio };

    test_write_file(rom_a, rom, sizeof(rom));
    test_write_file(rom_b, rom, sizeof(rom));
    assert(load_game(emulator, &game, rom_a, &options, NULL));
    save_state(emulator, &game, NULL);

    audio.tone_left = TONE_FRAMES;
    message_boxes = 0;
    assert(!change_game(emulator, &game, "test_sdl_tone_missing.gb", &options,
                        NULL));
    assert(message_boxes == 1);
    assert(audio.tone_left == TONE_FRAMES);

    assert(load_state(emulator, &game, NULL));
    assert(audio.tone_left == 0);

    audio.tone_left = TONE_FRAMES;
    assert(change_game(emulator, &game, rom_b, &options, NULL));
    assert(audio.tone_left == 0);

    assert(remove(state_a) == 0);
    assert(remove(rom_a) == 0);
    assert(remove(rom_b) == 0);
    emulator_destroy(emulator);
}

static void test_audio_wait_is_bounded(void)
{
    Audio audio = { .device = 1 };
    Uint32 target = AUDIO_LATENCY_FRAMES * AUDIO_FRAME_BYTES;
    device_status = SDL_AUDIO_PLAYING;
    queued = target + 40;
    ticks = 0;
    draining = true;
    assert(audio_wait(&audio));
    assert(ticks == 10);

    draining = false;
    queued = target + 40;
    ticks = 0;
    assert(!audio_wait(&audio));
    assert(ticks == AUDIO_WAIT_TIMEOUT_MS);
    /* Unsigned elapsed time also handles SDL's millisecond clock wrapping. */
    ticks = UINT32_MAX - 10;
    assert(!audio_wait(&audio));
    assert(ticks == AUDIO_WAIT_TIMEOUT_MS - 11);

    device_status = SDL_AUDIO_STOPPED;
    ticks = 0;
    assert(!audio_wait(&audio));
    assert(ticks == 0);
    queued = target;
    assert(audio_wait(&audio));
}

/* A ROM dropped on the window replaces the game after the old game's
 * battery is written. One that does not load is shown in a box and leaves
 * the game as it was. */
static void test_dropped_rom_replaces_the_game(void)
{
    static uint8_t rom[0x8000];
    rom[0x100] = 0x18; /* JR -2 */
    rom[0x101] = 0xFE;
    rom[0x147] = 0x03; /* MBC1 + RAM + battery */
    rom[0x149] = 0x02; /* 8 KiB of RAM */
    test_write_file("test_sdl_drop_a.gb", rom, sizeof(rom));
    test_write_file("test_sdl_drop_b.gb", rom, sizeof(rom));

    Options options = { .save = 1 };
    Game game = { 0 };
    Emulator *emulator = emulator_create();
    assert(emulator != NULL);
    message_boxes = 0;

    assert(load_game(emulator, &game, "test_sdl_drop_a.gb", &options, NULL));
    assert(game.loaded && game.saving);

    change_game(emulator, &game, "test_sdl_drop_b.gb", &options, NULL);
    assert(strcmp(game.save_path, "test_sdl_drop_b.sav") == 0);
    assert(message_boxes == 0);
    /* The old game's save was written on the way out. */
    assert(remove("test_sdl_drop_a.sav") == 0);

    change_game(emulator, &game, "test_sdl_drop_missing.gb", &options, NULL);
    assert(message_boxes == 1);
    assert(strstr(last_message, "Failed to load ROM") != NULL);
    assert(game.saving);
    assert(strcmp(game.save_path, "test_sdl_drop_b.sav") == 0);

    emulator_destroy(emulator);
    assert(remove("test_sdl_drop_b.sav") == 0);
    assert(remove("test_sdl_drop_a.gb") == 0);
    assert(remove("test_sdl_drop_b.gb") == 0);
}

/* The pause shows in the title once, and leaving it restores the title. */
static void test_pause_marks_the_title(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    SDL_Window *window = SDL_CreateWindow("", 0, 0, 160, 144, 0);
    assert(window != NULL);

    /* The Game Boy Color note stays through a pause. */
    set_title(window, "roms/color.gbc", true);
    show_paused(window, 0, true);
    assert(strcmp(SDL_GetWindowTitle(window),
                  "Game Boy - color.gbc (needs Game Boy Color) (paused)") == 0);
    show_paused(window, 0, false);

    set_title(window, "roms/tetris.gb", false);
    show_paused(window, 0, true);
    assert(strcmp(SDL_GetWindowTitle(window),
                  "Game Boy - tetris.gb (paused)") == 0);
    show_paused(window, 0, true);
    assert(strcmp(SDL_GetWindowTitle(window),
                  "Game Boy - tetris.gb (paused)") == 0);
    show_paused(window, 0, false);
    assert(strcmp(SDL_GetWindowTitle(window), "Game Boy - tetris.gb") == 0);

    SDL_DestroyWindow(window);
    SDL_Quit();
}

int main(void)
{
    test_stalled_cpu_produces_audio();
    test_huc3_tone();
    test_audio_wait_is_bounded();
    test_dropped_rom_replaces_the_game();
    test_pause_marks_the_title();
    puts("SDL audio pacing tests passed!");
    return 0;
}
