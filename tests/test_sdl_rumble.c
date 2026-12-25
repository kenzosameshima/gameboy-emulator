/* The front end passing a cartridge's rumble motor on to the controllers:
 * made-up controllers that note what they are told, and a scripted event
 * queue that drives the loop. */
#include <assert.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <emulator.h>
#include "test_util.h"

/* Controllers: a device index is also the instance id of what is there. */
static char handles[4];
static bool rumble_fails;       /* a controller without a motor */

/* What the controllers were told, and in which turn of the loop. */
typedef struct Call {
    unsigned turn;
    int pad;
    uint16_t strength;
    uint32_t duration;
} Call;

enum { MAX_CALLS = 64, MAX_TURNS = 32 };

static Call calls[MAX_CALLS];
static size_t call_count;
static unsigned turn;
static unsigned frame_of_loop;   /* the turn under way, from 0 */
static unsigned boxes;
static size_t calls_before_box;

static SDL_GameController *fake_open(int index)
{
    return (SDL_GameController *)(void *)&handles[index];
}

static int pad_of(SDL_GameController *controller)
{
    return (int)((char *)(void *)controller - handles);
}

static int fake_rumble(SDL_GameController *controller, Uint16 low,
                       Uint16 high, Uint32 duration)
{
    assert(controller != NULL && low == high && call_count < MAX_CALLS);
    calls[call_count++] =
        (Call){ frame_of_loop, pad_of(controller), low, duration };
    return rumble_fails ? -1 : 0;
}

/* A controller is closed with its motor off. */
static void fake_close(SDL_GameController *controller)
{
    for (size_t i = call_count; i > 0; i--) {
        if (calls[i - 1].pad == pad_of(controller)) {
            assert(calls[i - 1].strength == 0);
            return;
        }
    }
}

static SDL_JoystickID fake_instance_id(int index)
{
    return index;
}

typedef struct Step {
    unsigned turn;
    SDL_Event event;
} Step;

static const Step *script;
static size_t script_length;
static size_t script_next;

static int fake_poll(SDL_Event *event)
{
    frame_of_loop = turn;

    if (script_next < script_length && script[script_next].turn == turn) {
        *event = script[script_next++].event;
        return 1;
    }
    assert(turn < MAX_TURNS - 1);
    turn++;
    return 0;
}

static int fake_message_box(Uint32 flags, const char *title,
                            const char *message, SDL_Window *window)
{
    (void)flags;
    (void)title;
    (void)message;
    (void)window;
    boxes++;
    calls_before_box = call_count;
    return 0;
}

int sdl_frontend_main(int argc, char **argv);
/* SDL's flags define main as SDL_main on Windows. */
#undef main
#define main sdl_frontend_main
#define SDL_GameControllerOpen fake_open
#define SDL_GameControllerClose fake_close
#define SDL_GameControllerRumble fake_rumble
#define SDL_JoystickGetDeviceInstanceID fake_instance_id
#define SDL_PollEvent fake_poll
#define SDL_ShowSimpleMessageBox fake_message_box
#include "../frontend/sdl_main.c"
#undef main

static SDL_Event key(Uint32 type, SDL_Keycode code)
{
    SDL_Event event = { .key = { .type = type, .keysym = { .sym = code } } };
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

static const char *const ROM = "test_sdl_rumble.gb";
static const char *const OTHER_ROM = "test_sdl_rumble_other.gb";
static const char *const STATE = "test_sdl_rumble.state";

/* The motor goes on and stays on. */
static const uint8_t MOTOR_ON[] = { 0x3E, 0x08, 0xEA, 0x00, 0x40, 0x18, 0xFE };

/* On for about a frame (2508 turns of 28 cycles), then off for good. */
static const uint8_t ONE_FRAME[] = {
    0x3E, 0x08, 0xEA, 0x00, 0x40,       /* motor on */
    0x01, 0xCC, 0x09,                   /* LD BC,2508 */
    0x0B, 0x78, 0xB1, 0x20, 0xFB,       /* DEC BC; LD A,B; OR C; JR NZ */
    0xAF, 0xEA, 0x00, 0x40,             /* motor off */
    0x18, 0xFE
};

/* The motor on, and after a frame and a half (3762 turns of 28 cycles) an
 * opcode that locks the CPU. */
static const uint8_t ON_THEN_LOCKED[] = {
    0x3E, 0x08, 0xEA, 0x00, 0x40,
    0x01, 0xB2, 0x0E,
    0x0B, 0x78, 0xB1, 0x20, 0xFB,
    0xD3
};

static void write_game(const char *path, uint8_t type, const uint8_t *code,
                       size_t size)
{
    static uint8_t rom[0x8000];

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x100, code, size);
    rom[CARTRIDGE_HEADER_TYPE] = type;
    test_write_file(path, rom, sizeof(rom));
}

/* Runs the front end's loop on a game, with `steps` as what the player does,
 * for `frames` emulated frames. */
static void play(uint8_t type, const uint8_t *code, size_t size,
                 const Step *steps, size_t count, unsigned long frames)
{
    write_game(ROM, type, code, size);

    Options options = {
        .rom = ROM, .scale = 1, .frames = frames, .palette = PALETTE_GRAY
    };
    Game game = { 0 };
    Emulator *emulator = emulator_create();
    assert(emulator != NULL);
    assert(load_game(emulator, &game, options.rom, &options, NULL));
    Audio audio = { 0 };

    script = steps;
    script_length = count;
    script_next = 0;
    turn = 0;
    call_count = 0;
    boxes = 0;

    assert(run(emulator, &options, &audio, &game, NULL) == 0);
    assert(script_next == script_length);

    emulator_destroy(emulator);
    assert(remove(ROM) == 0);
}

#define PLAY(code, steps, frames) \
    play(0x1C, code, sizeof(code), steps, \
         sizeof(steps) / sizeof((steps)[0]), frames)

/* The calls made to pad 0 in one turn of the loop; the stop at the end falls
 * in the last one. */
static size_t calls_in(unsigned which, Call *out, size_t capacity)
{
    size_t found = 0;

    for (size_t i = 0; i < call_count; i++) {
        if (calls[i].turn == which && calls[i].pad == 0) {
            assert(found < capacity);
            out[found++] = calls[i];
        }
    }

    return found;
}

static void assert_on(unsigned which)
{
    Call call[2];

    assert(calls_in(which, call, 2) == 1);
    assert(call[0].strength > 0xFF00);
    /* Longer than a frame, and short enough to stop by itself. */
    assert(call[0].duration > 17 && call[0].duration <= 100);
}

static void assert_stopped(unsigned which)
{
    Call call[2];

    assert(calls_in(which, call, 2) == 1 && call[0].strength == 0);
}

static void assert_quiet(unsigned which)
{
    Call call[1];

    assert(calls_in(which, call, 1) == 0);
}

/* Once a frame, and off at the end. */
static void test_motor_reaches_the_controller(void)
{
    const Step steps[] = { { 0, device(SDL_CONTROLLERDEVICEADDED, 0) } };

    PLAY(MOTOR_ON, steps, 3);
    assert_on(0);
    assert_on(1);
    assert(call_count == 4);
    assert(calls[3].strength == 0);
}

static void test_every_controller_rumbles(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 0, device(SDL_CONTROLLERDEVICEADDED, 1) },
    };

    PLAY(MOTOR_ON, steps, 1);
    assert(call_count == 4);
    assert(calls[0].pad != calls[1].pad);
    assert(calls[0].strength > 0 && calls[1].strength > 0);
    assert(calls[2].strength == 0 && calls[3].strength == 0);
}

static void test_pause_stops_it(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 1, key(SDL_KEYDOWN, SDLK_p) },
        { 3, key(SDL_KEYDOWN, SDLK_p) },
    };

    PLAY(MOTOR_ON, steps, 3);
    assert_on(0);
    assert_stopped(1);
    assert_quiet(2);
    assert_on(3);
}

static void test_focus_loss_stops_it(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 1, window_event(SDL_WINDOWEVENT_FOCUS_LOST) },
        { 3, window_event(SDL_WINDOWEVENT_FOCUS_GAINED) },
    };

    PLAY(MOTOR_ON, steps, 3);
    assert_stopped(1);
    assert_quiet(2);
    assert_on(3);
}

/* fake_close() checks that it was stopped first. */
static void test_removal_stops_it(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 2, device(SDL_CONTROLLERDEVICEREMOVED, 0) },
    };

    PLAY(MOTOR_ON, steps, 4);
    assert_on(1);
    assert_stopped(2);
    assert_quiet(3);
}

static void test_game_change_stops_it(void)
{
    SDL_Event drop = { .drop = { .type = SDL_DROPFILE } };

    write_game(OTHER_ROM, 0x1C, MOTOR_ON, sizeof(MOTOR_ON));
    drop.drop.file = SDL_strdup(OTHER_ROM);

    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 2, drop },
    };

    PLAY(MOTOR_ON, steps, 5);
    assert_on(1);
    /* Before the new game, which has a motor too, starts its own. */
    Call call[2];

    assert(calls_in(2, call, 2) == 2);
    assert(call[0].strength == 0 && call[1].strength > 0);
    assert_on(3);
    assert(remove(OTHER_ROM) == 0);
}

/* Saving or loading a state may show a box, which stops the loop. */
static void test_save_state_keys_stop_it(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 1, key(SDL_KEYDOWN, SDLK_F5) },
        { 2, key(SDL_KEYDOWN, SDLK_F8) },
    };

    PLAY(MOTOR_ON, steps, 4);

    for (unsigned which = 1; which <= 2; which++) {
        Call call[2];

        assert(calls_in(which, call, 2) == 2);
        assert(call[0].strength == 0 && call[1].strength > 0);
    }

    assert(remove(STATE) == 0);
}

static void test_stopped_before_the_hang_is_told(void)
{
    const Step steps[] = { { 0, device(SDL_CONTROLLERDEVICEADDED, 0) } };

    PLAY(ON_THEN_LOCKED, steps, 4);
    assert(boxes == 1);
    /* The box waits and SDL cannot time the rumble out meanwhile. */
    assert(calls_before_box == 3 && calls[2].strength == 0);
    /* The motor is still on in the cartridge. */
    assert_on(2);
}

/* One query per shown frame, over all the frames emulated for it. */
static void test_fast_forward_averages(void)
{
    const Step steps[] = {
        { 0, device(SDL_CONTROLLERDEVICEADDED, 0) },
        { 0, key(SDL_KEYDOWN, SDLK_TAB) },
    };
    Call call[2];

    PLAY(ONE_FRAME, steps, 2 * FAST_FORWARD_SPEED);
    assert(calls_in(0, call, 2) == 1);
    assert(call[0].strength > 0xFFFF * 15 / 100);
    assert(call[0].strength < 0xFFFF * 35 / 100);
    assert_stopped(1);
}

static void test_without_a_motor_or_a_controller(void)
{
    const Step plugged[] = { { 0, device(SDL_CONTROLLERDEVICEADDED, 0) } };
    const Step none[] = { { 0, key(SDL_KEYDOWN, SDLK_z) } };

    /* A cartridge without a motor leaves the controller alone. */
    play(0x19, MOTOR_ON, sizeof(MOTOR_ON), plugged, 1, 3);
    assert(call_count == 0);

    PLAY(MOTOR_ON, none, 3);
    assert(call_count == 0);

    /* A controller that cannot rumble is not an error. */
    rumble_fails = true;
    PLAY(MOTOR_ON, plugged, 3);
    assert(call_count == 4 && boxes == 0);
    rumble_fails = false;
}

int main(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);

    test_motor_reaches_the_controller();
    test_every_controller_rumbles();
    test_pause_stops_it();
    test_focus_loss_stops_it();
    test_removal_stops_it();
    test_game_change_stops_it();
    test_save_state_keys_stop_it();
    test_stopped_before_the_hang_is_told();
    test_fast_forward_averages();
    test_without_a_motor_or_a_controller();

    SDL_Quit();
    puts("SDL rumble tests passed!");
    return 0;
}
