/* Drive the front end's input with made-up events: controllers that exist
 * only as instance ids, a scripted event queue and a sound device that only
 * counts what it is given. */
#include <assert.h>
#include <math.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <emulator.h>
#include "test_util.h"

/* Controllers: a device index is also the instance id of what is there. */
static bool open_fails;
static int open_pads;

static SDL_GameController *fake_open(int index)
{
    static char handles[16];

    if (open_fails) {
        return NULL;
    }
    open_pads++;
    return (SDL_GameController *)(void *)&handles[index];
}

static void fake_close(SDL_GameController *controller)
{
    assert(controller != NULL);
    open_pads--;
}

static SDL_JoystickID fake_instance_id(int index)
{
    return index;
}

/* The event queue of run(): a polled batch ends each turn of its loop. */
typedef struct Step {
    unsigned turn;
    SDL_Event event;
} Step;

enum { MAX_TURNS = 32 };

static const Step *script;
static size_t script_length;
static size_t script_next;
static unsigned turn;
static uint8_t buttons_at[MAX_TURNS];
static uint64_t frames_at[MAX_TURNS];  /* emulated before each turn's */
static Uint32 sound_at[MAX_TURNS];     /* sample frames queued in it */
static double tilt_at[MAX_TURNS][2];   /* NaN where none was set */

static int fake_poll(SDL_Event *event)
{
    if (script_next < script_length && script[script_next].turn == turn) {
        *event = script[script_next++].event;
        return 1;
    }
    assert(turn < MAX_TURNS - 1);
    turn++;
    return 0;
}

static void fake_set_buttons(Emulator *emulator, uint8_t pressed)
{
    buttons_at[turn - 1] = pressed;
    frames_at[turn - 1] = emulator_frame_count(emulator);
}

static void fake_set_tilt(Emulator *emulator, double x, double y)
{
    assert(emulator_has_tilt_sensor(emulator));
    tilt_at[turn - 1][0] = x;
    tilt_at[turn - 1][1] = y;
}

/* The sound device plays everything at once, so run() never waits. */
static Uint32 fake_queued(SDL_AudioDeviceID device)
{
    (void)device;
    return 0;
}

static int fake_queue(SDL_AudioDeviceID device, const void *data, Uint32 size)
{
    (void)device;
    (void)data;
    sound_at[turn - 1] += size / (Uint32)(2 * sizeof(int16_t));
    return 0;
}

static void fake_pause(SDL_AudioDeviceID device, int pause_on)
{
    (void)device;
    (void)pause_on;
}

static void fake_close_device(SDL_AudioDeviceID device)
{
    (void)device;
}

static int fake_message_box(Uint32 flags, const char *title,
                            const char *message, SDL_Window *window)
{
    (void)flags;
    (void)title;
    (void)window;
    fprintf(stderr, "message box: %s\n", message);
    return 0;
}

int sdl_frontend_main(int argc, char **argv);
/* SDL's flags define main as SDL_main on Windows. */
#undef main
#define main sdl_frontend_main
#define SDL_GameControllerOpen fake_open
#define SDL_GameControllerClose fake_close
#define SDL_JoystickGetDeviceInstanceID fake_instance_id
#define SDL_PollEvent fake_poll
#define emulator_set_buttons fake_set_buttons
#define emulator_set_tilt fake_set_tilt
#define SDL_GetQueuedAudioSize fake_queued
#define SDL_QueueAudio fake_queue
#define SDL_PauseAudioDevice fake_pause
#define SDL_CloseAudioDevice fake_close_device
#define SDL_ShowSimpleMessageBox fake_message_box
#include "../frontend/sdl_main.c"
#undef main

static SDL_Event key(Uint32 type, SDL_Keycode code)
{
    SDL_Event event = { .key = { .type = type, .keysym = { .sym = code } } };
    return event;
}

static SDL_Event button(Uint32 type, SDL_JoystickID id,
                        SDL_GameControllerButton which)
{
    SDL_Event event = {
        .cbutton = { .type = type, .which = id, .button = (Uint8)which }
    };
    return event;
}

static SDL_Event axis(SDL_JoystickID id, SDL_GameControllerAxis which,
                      Sint16 value)
{
    SDL_Event event = {
        .caxis = {
            .type = SDL_CONTROLLERAXISMOTION, .which = id,
            .axis = (Uint8)which, .value = value
        }
    };
    return event;
}

static SDL_Event device(Uint32 type, Sint32 which)
{
    SDL_Event event = { .cdevice = { .type = type, .which = which } };
    return event;
}

static SDL_Event window_event(Uint8 what)
{
    SDL_Event event = {
        .window = { .type = SDL_WINDOWEVENT, .event = what }
    };
    return event;
}

static void send(Input *input, SDL_Event event)
{
    input_event(input, &event);
}

static void press(Input *input, SDL_JoystickID id,
                  SDL_GameControllerButton which)
{
    send(input, button(SDL_CONTROLLERBUTTONDOWN, id, which));
}

static void release(Input *input, SDL_JoystickID id,
                    SDL_GameControllerButton which)
{
    send(input, button(SDL_CONTROLLERBUTTONUP, id, which));
}

/* The face buttons sit where the Game Boy's do: A to the right of B. */
static void test_controller_buttons_map_by_position(void)
{
    static const struct {
        SDL_GameControllerButton from;
        uint8_t to;
    } map[] = {
        { SDL_CONTROLLER_BUTTON_B, EMULATOR_BUTTON_A },  /* right */
        { SDL_CONTROLLER_BUTTON_A, EMULATOR_BUTTON_B },  /* bottom */
        { SDL_CONTROLLER_BUTTON_START, EMULATOR_BUTTON_START },
        { SDL_CONTROLLER_BUTTON_BACK, EMULATOR_BUTTON_SELECT },
        { SDL_CONTROLLER_BUTTON_DPAD_UP, EMULATOR_BUTTON_UP },
        { SDL_CONTROLLER_BUTTON_DPAD_DOWN, EMULATOR_BUTTON_DOWN },
        { SDL_CONTROLLER_BUTTON_DPAD_LEFT, EMULATOR_BUTTON_LEFT },
        { SDL_CONTROLLER_BUTTON_DPAD_RIGHT, EMULATOR_BUTTON_RIGHT },
    };
    Input input = { 0 };
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));

    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        press(&input, 0, map[i].from);
        assert(input_buttons(&input) == map[i].to);
        release(&input, 0, map[i].from);
        assert(input_buttons(&input) == 0);
    }
    input_close(&input);
}

static void test_left_stick_is_a_direction_outside_the_dead_zone(void)
{
    Input input = { 0 };
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));

    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, STICK_DEAD_ZONE));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, -STICK_DEAD_ZONE));
    assert(input_buttons(&input) == 0);

    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, INT16_MAX));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, INT16_MIN));
    assert(input_buttons(&input) ==
           (EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_UP));

    /* Swinging across replaces the old direction. */
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, INT16_MIN));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, INT16_MAX));
    assert(input_buttons(&input) ==
           (EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_DOWN));

    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, 0));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, 0));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_RIGHTX, INT16_MAX));
    assert(input_buttons(&input) == 0);
    input_close(&input);
}

/* Each source holds its own buttons: letting go of one leaves the rest. */
static void test_sources_are_combined(void)
{
    Input input = { 0 };
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 1));

    send(&input, key(SDL_KEYDOWN, SDLK_LEFT));
    press(&input, 0, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, INT16_MIN));
    press(&input, 1, SDL_CONTROLLER_BUTTON_DPAD_LEFT);

    send(&input, key(SDL_KEYUP, SDLK_LEFT));
    assert(input_buttons(&input) == EMULATOR_BUTTON_LEFT);
    release(&input, 0, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    release(&input, 1, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    assert(input_buttons(&input) == EMULATOR_BUTTON_LEFT);

    send(&input, key(SDL_KEYDOWN, SDLK_LEFT));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, 0));
    assert(input_buttons(&input) == EMULATOR_BUTTON_LEFT);
    input_close(&input);
}

static void test_opposite_directions_cancel(void)
{
    Input input = { 0 };
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));

    send(&input, key(SDL_KEYDOWN, SDLK_LEFT));
    send(&input, key(SDL_KEYDOWN, SDLK_UP));
    send(&input, key(SDL_KEYDOWN, SDLK_z));
    press(&input, 0, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    assert(input_buttons(&input) ==
           (EMULATOR_BUTTON_UP | EMULATOR_BUTTON_A));
    send(&input, key(SDL_KEYDOWN, SDLK_DOWN));
    assert(input_buttons(&input) == EMULATOR_BUTTON_A);
    release(&input, 0, SDL_CONTROLLER_BUTTON_DPAD_RIGHT);
    assert(input_buttons(&input) ==
           (EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_A));
    input_close(&input);
}

static void test_controllers_come_and_go(void)
{
    Input input = { 0 };

    open_fails = true;
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));
    press(&input, 0, SDL_CONTROLLER_BUTTON_START);
    assert(input_buttons(&input) == 0 && open_pads == 0);
    open_fails = false;

    /* A second report of the same controller does not open it twice. */
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));
    assert(open_pads == 1);

    for (Sint32 id = 1; id <= MAX_PADS; id++) {
        send(&input, device(SDL_CONTROLLERDEVICEADDED, id));
    }
    assert(open_pads == MAX_PADS);

    press(&input, 0, SDL_CONTROLLER_BUTTON_START);
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, INT16_MAX));
    send(&input, device(SDL_CONTROLLERDEVICEREMOVED, 0));
    assert(input_buttons(&input) == 0);
    assert(open_pads == MAX_PADS - 1);

    /* The free place is taken by the next one plugged in. */
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 9));
    press(&input, 9, SDL_CONTROLLER_BUTTON_BACK);
    assert(input_buttons(&input) == EMULATOR_BUTTON_SELECT);

    input_close(&input);
    assert(open_pads == 0 && input_buttons(&input) == 0);
}

static bool near(double a, double b)
{
    return a - b < 0.0001 && b - a < 0.0001;
}

static void assert_tilt(const Input *input, double x, double y)
{
    double got_x;
    double got_y;

    input_tilt(input, &got_x, &got_y);
    assert(near(got_x, x) && near(got_y, y));
}

static void test_keys_tilt(void)
{
    static const struct {
        SDL_Keycode code;
        double x;
        double y;
    } keys[] = {
        { SDLK_l, 0.5, 0.0 },
        { SDLK_j, -0.5, 0.0 },
        { SDLK_k, 0.0, 0.5 },
        { SDLK_i, 0.0, -0.5 }
    };
    Input input = { .tilts = true };

    assert_tilt(&input, 0.0, 0.0);

    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        send(&input, key(SDL_KEYDOWN, keys[i].code));
        assert_tilt(&input, keys[i].x, keys[i].y);
        /* They press no button, and the arrows do not tilt. */
        assert(input_buttons(&input) == 0);
        send(&input, key(SDL_KEYUP, keys[i].code));
        assert_tilt(&input, 0.0, 0.0);
    }

    send(&input, key(SDL_KEYDOWN, SDLK_RIGHT));
    assert_tilt(&input, 0.0, 0.0);
    assert(input_buttons(&input) == EMULATOR_BUTTON_RIGHT);

    /* Two at a time, and opposite ones make none. */
    send(&input, key(SDL_KEYDOWN, SDLK_l));
    send(&input, key(SDL_KEYDOWN, SDLK_i));
    assert_tilt(&input, 0.5, -0.5);
    send(&input, key(SDL_KEYDOWN, SDLK_j));
    assert_tilt(&input, 0.0, -0.5);
    release_all(&input);
    assert_tilt(&input, 0.0, 0.0);
}

/* The left stick tilts with a sensor and is the D-pad without one. */
static void test_left_stick_tilts(void)
{
    Input input = { .tilts = true };

    send(&input, device(SDL_CONTROLLERDEVICEADDED, 0));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, INT16_MAX));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, INT16_MIN));
    assert_tilt(&input, 1.0, -1.0);
    assert(input_buttons(&input) == 0);

    press(&input, 0, SDL_CONTROLLER_BUTTON_DPAD_LEFT);
    assert_tilt(&input, 1.0, -1.0);
    assert(input_buttons(&input) == EMULATOR_BUTTON_LEFT);
    release(&input, 0, SDL_CONTROLLER_BUTTON_DPAD_LEFT);

    input.tilts = false;
    assert(input_buttons(&input) ==
           (EMULATOR_BUTTON_RIGHT | EMULATOR_BUTTON_UP));
    input.tilts = true;

    /* It grows evenly from the edge of a small dead zone. */
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTY, 0));
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, TILT_DEAD_ZONE));
    assert_tilt(&input, 0.0, 0.0);
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX, -TILT_DEAD_ZONE));
    assert_tilt(&input, 0.0, 0.0);
    send(&input, axis(0, SDL_CONTROLLER_AXIS_LEFTX,
                      (Sint16)-(TILT_DEAD_ZONE +
                                (INT16_MAX - TILT_DEAD_ZONE) / 4)));
    assert_tilt(&input, -0.25, 0.0);

    /* The right stick does nothing. */
    send(&input, axis(0, SDL_CONTROLLER_AXIS_RIGHTX, INT16_MAX));
    assert_tilt(&input, -0.25, 0.0);

    /* Sources add up, to no more than 1 g. */
    send(&input, key(SDL_KEYDOWN, SDLK_j));
    assert_tilt(&input, -0.75, 0.0);
    send(&input, device(SDL_CONTROLLERDEVICEADDED, 1));
    send(&input, axis(1, SDL_CONTROLLER_AXIS_LEFTX, INT16_MIN));
    assert_tilt(&input, -1.0, 0.0);
    send(&input, device(SDL_CONTROLLERDEVICEREMOVED, 1));
    assert_tilt(&input, -0.75, 0.0);
    release_pads(&input);
    assert_tilt(&input, -0.5, 0.0);
    input_close(&input);
    assert_tilt(&input, 0.0, 0.0);
}

static const char *const LOOP_ROM = "test_sdl_input.gb";

/* The cartridge type of the game that play() runs. */
static uint8_t loop_type = 0x00;

/* Runs the front end's loop on a game that spins, with `steps` as what the
 * player does, for `frames` emulated frames. */
static void play(const Step *steps, size_t count, unsigned long frames)
{
    static uint8_t rom[0x8000];
    rom[0x147] = loop_type;
    rom[0x100] = 0x18; /* JR -2 */
    rom[0x101] = 0xFE;
    test_write_file(LOOP_ROM, rom, sizeof(rom));

    Options options = {
        .rom = LOOP_ROM, .scale = 1, .frames = frames,
        .palette = PALETTE_GRAY
    };
    Game game = { 0 };
    Emulator *emulator = emulator_create();
    assert(emulator != NULL);
    assert(load_game(emulator, &game, options.rom, &options, NULL));
    emulator_set_audio_sample_rate(emulator, AUDIO_RATE);
    Audio audio = { .device = 1 };

    script = steps;
    script_length = count;
    script_next = 0;
    turn = 0;
    memset(buttons_at, 0, sizeof(buttons_at));
    memset(frames_at, 0, sizeof(frames_at));
    memset(sound_at, 0, sizeof(sound_at));

    for (size_t i = 0; i < MAX_TURNS; i++) {
        tilt_at[i][0] = tilt_at[i][1] = (double)NAN;
    }

    assert(run(emulator, &options, &audio, &game, NULL) == 0);
    assert(script_next == script_length);
    assert(audio.device != 0); /* never gave up on the sound */
    assert(emulator_frame_count(emulator) == frames);
    frames_at[turn] = emulator_frame_count(emulator);

    emulator_destroy(emulator);
    assert(remove(LOOP_ROM) == 0);
}

#define PLAY(steps, frames) \
    play(steps, sizeof(steps) / sizeof((steps)[0]), frames)

static void test_pause_releases_the_controller(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 0, button(SDL_CONTROLLERBUTTONDOWN, 0, SDL_CONTROLLER_BUTTON_B) },
        { 0, key(SDL_KEYDOWN, SDLK_x) },
        { 1, key(SDL_KEYDOWN, SDLK_p) },
        { 2, key(SDL_KEYDOWN, SDLK_p) },
    };
    PLAY(steps, 3);
    assert(buttons_at[0] == (EMULATOR_BUTTON_A | EMULATOR_BUTTON_B));
    assert(buttons_at[1] == EMULATOR_BUTTON_B);
    assert(buttons_at[2] == EMULATOR_BUTTON_B);
    assert(open_pads == 0);
}

static void test_focus_loss_releases_everything(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 0, button(SDL_CONTROLLERBUTTONDOWN, 0, SDL_CONTROLLER_BUTTON_B) },
        { 0, key(SDL_KEYDOWN, SDLK_x) },
        { 1, window_event(SDL_WINDOWEVENT_FOCUS_LOST) },
        { 2, window_event(SDL_WINDOWEVENT_FOCUS_GAINED) },
        /* Paused by hand, then left: the key's release goes elsewhere. */
        { 3, key(SDL_KEYDOWN, SDLK_p) },
        { 3, key(SDL_KEYDOWN, SDLK_x) },
        { 4, window_event(SDL_WINDOWEVENT_FOCUS_LOST) },
        { 5, key(SDL_KEYDOWN, SDLK_p) },
    };
    PLAY(steps, 4);
    assert(buttons_at[0] == (EMULATOR_BUTTON_A | EMULATOR_BUTTON_B));
    assert(buttons_at[1] == 0);
    assert(buttons_at[2] == 0);
    assert(buttons_at[3] == EMULATOR_BUTTON_B);
    assert(buttons_at[4] == 0);
}

/* The frames emulated in one turn of the loop, and that it queued the sound
 * of one of them only, so none backs up. */
static void assert_turn(unsigned which, uint64_t frames)
{
    assert(frames_at[which + 1] - frames_at[which] == frames);
    assert(sound_at[which] > 700 && sound_at[which] < 900);
}

static void test_tab_fast_forwards(void)
{
    const Step steps[] = {
        { 1, key(SDL_KEYDOWN, SDLK_TAB) },
        { 3, key(SDL_KEYUP, SDLK_TAB) },
    };
    PLAY(steps, 11);
    assert_turn(0, 1);
    assert_turn(1, FAST_FORWARD_SPEED);
    assert_turn(2, FAST_FORWARD_SPEED);
    assert_turn(3, 1);
    assert_turn(4, 1);
}

static void test_right_shoulder_fast_forwards(void)
{
    const SDL_GameControllerButton shoulder =
        SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 0, button(SDL_CONTROLLERBUTTONDOWN, 0, shoulder) },
        { 0, key(SDL_KEYDOWN, SDLK_TAB) },
        { 1, key(SDL_KEYUP, SDLK_TAB) },
        { 2, button(SDL_CONTROLLERBUTTONUP, 0, shoulder) },
        { 3, button(SDL_CONTROLLERBUTTONDOWN, 0, shoulder) },
        { 4, device(SDL_CONTROLLERDEVICEREMOVED, 0) },
    };
    /* The limit counts emulated frames and is not overshot. */
    PLAY(steps, 2 * FAST_FORWARD_SPEED + 1 + FAST_FORWARD_SPEED + 1);
    assert_turn(0, FAST_FORWARD_SPEED);
    assert_turn(1, FAST_FORWARD_SPEED);
    assert_turn(2, 1);
    assert_turn(3, FAST_FORWARD_SPEED);
    assert_turn(4, 1);

    const Step held[] = {
        { 0, key(SDL_KEYDOWN, SDLK_TAB) },
    };
    PLAY(held, FAST_FORWARD_SPEED + 2);
    assert_turn(0, FAST_FORWARD_SPEED);
    assert_turn(1, 2);
}

static void test_focus_loss_ends_fast_forward(void)
{
    SDL_Event alt_tab = key(SDL_KEYDOWN, SDLK_TAB);
    alt_tab.key.keysym.mod = KMOD_LALT;
    const Step steps[] = {
        { 0, key(SDL_KEYDOWN, SDLK_TAB) },
        { 1, window_event(SDL_WINDOWEVENT_FOCUS_LOST) },
        { 2, window_event(SDL_WINDOWEVENT_FOCUS_GAINED) },
        /* Switching windows is not asking for speed. */
        { 3, alt_tab },
    };
    PLAY(steps, FAST_FORWARD_SPEED + 3);
    assert_turn(0, FAST_FORWARD_SPEED);
    assert(frames_at[2] == frames_at[1] && sound_at[1] == 0);
    assert_turn(2, 1);
    assert_turn(3, 1);
}

/* The loop passes the tilt on for a cartridge with the sensor, and for others
 * the same keys and stick do what they always did. */
static void test_only_a_sensor_gets_the_tilt(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 0, axis(0, SDL_CONTROLLER_AXIS_LEFTX, INT16_MAX) },
        { 1, key(SDL_KEYDOWN, SDLK_k) },
        { 2, window_event(SDL_WINDOWEVENT_FOCUS_LOST) },
        { 3, window_event(SDL_WINDOWEVENT_FOCUS_GAINED) },
    };

    loop_type = 0x22;
    PLAY(steps, 3);
    loop_type = 0x00;
    assert(near(tilt_at[0][0], 1.0) && near(tilt_at[0][1], 0.0));
    assert(near(tilt_at[1][0], 1.0) && near(tilt_at[1][1], 0.5));
    assert(near(tilt_at[2][0], 0.0) && near(tilt_at[2][1], 0.0));
    assert(buttons_at[0] == 0 && buttons_at[1] == 0);

    PLAY(steps, 3);
    assert(isnan(tilt_at[0][0]) && isnan(tilt_at[1][0]));
    assert(buttons_at[0] == EMULATOR_BUTTON_RIGHT);
    assert(buttons_at[1] == EMULATOR_BUTTON_RIGHT);
}

int main(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);

    test_controller_buttons_map_by_position();
    test_left_stick_is_a_direction_outside_the_dead_zone();
    test_sources_are_combined();
    test_opposite_directions_cancel();
    test_controllers_come_and_go();
    test_keys_tilt();
    test_left_stick_tilts();
    test_only_a_sensor_gets_the_tilt();
    test_pause_releases_the_controller();
    test_focus_loss_releases_everything();
    test_tab_fast_forwards();
    test_right_shoulder_fast_forwards();
    test_focus_loss_ends_fast_forward();

    SDL_Quit();
    puts("SDL input tests passed!");
    return 0;
}
