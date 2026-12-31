/*
 * SDL2 front end: shows the LCD picture in a window, turns the keyboard and
 * game controllers into Game Boy buttons and runs the machine at the real
 * frame rate.
 *
 * Usage: gameboy-sdl [<rom>] [--scale N] [--gray] [--frames N] [--no-save]
 *                    [--mute] [--model auto|dmg|cgb] [--palette NAME]
 *                    [--link-listen [ADDRESS:]PORT | --link-connect [HOST:]PORT |
 *                     --infrared-listen [ADDRESS:]PORT |
 *                     --infrared-connect [HOST:]PORT |
 *                     --dmg07-listen [ADDRESS:]PORT |
 *                     --dmg07-connect [HOST:]PORT |
 *                     --printer]
 *
 * Without a ROM the window waits for one: drop a ROM file on it. A ROM
 * dropped while a game runs replaces it, after the old game's battery save
 * is written.
 *
 *   --scale N   window size as a multiple of 160x144 (default 4)
 *   --gray      grayscale instead of the classic green palette; no effect on
 *               a Game Boy Color, which has its own colours
 *   --frames N  exit after N frames (for smoke tests)
 *   --no-save   do not load or write the battery save
 *   --mute      no sound
 *   --model M   the console: dmg, cgb for a Game Boy Color, or auto (the
 *               default) for the one the ROM's header asks for
 *   --palette NAME
 *               the colours of a DMG game on a Game Boy Color, as if these
 *               buttons were held while it boots: up, down, left or right,
 *               alone or with +a or +b (up+a, left+b), or auto (the default)
 *               for those of the title; no effect otherwise
 *   --link-listen [ADDRESS:]PORT
 *               a link cable: wait for another copy of the program there. Only
 *               this computer can connect, unless ADDRESS is another one's own
 *   --link-connect [HOST:]PORT
 *               the other end of the cable; HOST is this computer if left out
 *   --infrared-listen [ADDRESS:]PORT, --infrared-connect [HOST:]PORT
 *               the same for the infrared ports of two HuC1 cartridges, instead
 *               of a cable
 *   --dmg07-listen [ADDRESS:]PORT, --dmg07-connect [HOST:]PORT
 *               the same for a 4-player adapter: player 1 listens, and up to
 *               three others connect
 *   --printer   a Game Boy Printer at the end of the link cable, instead of
 *               another console; prints are saved as PNG files next to the ROM
 *
 * Sound is played through SDL's audio queue, and the machine is paced by how
 * much is queued, so picture and sound stay together. Without an audio device
 * it falls back to pacing by the clock. The emulator's raw mix is high-pass
 * filtered here, as the hardware does, to take the DC offset out.
 *
 * A cartridge with a battery keeps its RAM (and its clock) in a .sav file
 * next to the ROM, with the same name: it is loaded at start, written every
 * 30 seconds and when the program ends.
 *
 * F5 saves the whole machine and F8 goes back to it. There is one save state
 * per game, a .state file next to the ROM. A load also brings back the old
 * cartridge RAM, which the battery save then takes on, so the first load of a
 * game keeps the .sav from before it as .sav.bak.
 *
 * Keys: arrows = D-pad, Z = A, X = B, Enter = Start, Right Shift or
 * Backspace = Select, Tab = fast-forward while held, P = pause or resume,
 * F5 = save state, F8 = load state, Escape = quit.
 *
 * A game whose cartridge has a tilt sensor (MBC7) is tilted with I, J, K and L
 * (up, left, down, right) or the left stick, which then is not the directions.
 *
 * Controllers: D-pad or left stick = directions, right face button = A, lower
 * face button = B, Start = Start, Back = Select, right shoulder =
 * fast-forward. They can be plugged in and removed at any time.
 *
 * A rumble cartridge's motor shakes the controllers that can.
 *
 * Errors go to stderr and to a message box: on Windows the front end is a
 * GUI program with no console, so stderr is lost there.
 *
 * Only the emulator.h interface is used; SDL stays out of the core. The link
 * cable is in link.c, the printer in printer.c and its files in prints.c.
 */

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <SDL.h>

#include <emulator.h>

#include "link.h"
#include "printer.h"
#include "prints.h"

enum {
    DEFAULT_SCALE = 4,
    SAVE_INTERVAL_MS = 30000,
    SAVE_PATH_CAPACITY = 1024,

    AUDIO_WAIT_TIMEOUT_MS = 250,
    AUDIO_RATE = 48000,
    AUDIO_BUFFER_FRAMES = 1024,     /* SDL's device buffer */
    AUDIO_CHUNK_FRAMES = 2048,      /* taken from the emulator per video frame */
    AUDIO_LATENCY_FRAMES = 2400,    /* 50 ms queued ahead of the speakers */
    AUDIO_FRAME_BYTES = 2 * sizeof(int16_t),

    FAST_FORWARD_SPEED = 4,         /* emulated frames per shown one */
    LINK_WAIT_MS = 10,              /* for the partner, between two looks at
                                       the window's events */

    TONE_FRAMES = 12000,            /* a HuC3's tone: 250 ms at 48 kHz */
    TONE_FREQUENCY = 880,           /* how it really sounds is not known */
    TONE_LEVEL = 4000,

    PRINTED_MS = 3000,              /* how long the title says so */

    MAX_PADS = 4,
    STICK_DEAD_ZONE = 16000,        /* of 32767: a lean is not a press */
    TILT_DEAD_ZONE = 3000,          /* the same, where a lean is a tilt */

    RUMBLE_MS = 50                  /* more than a frame: it is renewed each
                                       one, and runs out if none comes */
};

/* In g: a key leans the console 30 degrees, a stick up to its side. */
#define KEY_TILT 0.5
#define STICK_TILT 1.0

/*
 * The DMG's output capacitor keeps 0.999958 of its charge each clock. At 48 kHz
 * a sample is 4194304 / 48000 = 87.38 clocks, so it keeps 0.999958^87.38.
 */
#define HIGH_PASS_CHARGE 0.996337f

/* 4194304 Hz / 70224 cycles per frame, as nanoseconds per frame. */
#define FRAME_NANOSECONDS 16742706ull

static const uint32_t PALETTE_GREEN[4] = {
    0xFFE0F8D0, 0xFF88C070, 0xFF346856, 0xFF081820
};

static const uint32_t PALETTE_GRAY[4] = {
    0xFFFFFFFF, 0xFFAAAAAA, 0xFF555555, 0xFF000000
};

static uint8_t button_for_key(SDL_Keycode key)
{
    switch (key) {
        case SDLK_RIGHT:
            return EMULATOR_BUTTON_RIGHT;

        case SDLK_LEFT:
            return EMULATOR_BUTTON_LEFT;

        case SDLK_UP:
            return EMULATOR_BUTTON_UP;

        case SDLK_DOWN:
            return EMULATOR_BUTTON_DOWN;

        case SDLK_z:
            return EMULATOR_BUTTON_A;

        case SDLK_x:
            return EMULATOR_BUTTON_B;

        case SDLK_RETURN:
            return EMULATOR_BUTTON_START;

        case SDLK_RSHIFT:
        case SDLK_BACKSPACE:
            return EMULATOR_BUTTON_SELECT;

        default:
            return 0;
    }
}

/* The tilt keys, as the direction the console leans in. */
static uint8_t tilt_for_key(SDL_Keycode key)
{
    switch (key) {
        case SDLK_l:
            return EMULATOR_BUTTON_RIGHT;

        case SDLK_j:
            return EMULATOR_BUTTON_LEFT;

        case SDLK_i:
            return EMULATOR_BUTTON_UP;

        case SDLK_k:
            return EMULATOR_BUTTON_DOWN;

        default:
            return 0;
    }
}

/* By position, as on a Game Boy: the right-hand face button is A and the
 * lower one B, which SDL calls B and A. */
static uint8_t button_for_pad(Uint8 button)
{
    switch (button) {
        case SDL_CONTROLLER_BUTTON_DPAD_RIGHT:
            return EMULATOR_BUTTON_RIGHT;

        case SDL_CONTROLLER_BUTTON_DPAD_LEFT:
            return EMULATOR_BUTTON_LEFT;

        case SDL_CONTROLLER_BUTTON_DPAD_UP:
            return EMULATOR_BUTTON_UP;

        case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
            return EMULATOR_BUTTON_DOWN;

        case SDL_CONTROLLER_BUTTON_B:
            return EMULATOR_BUTTON_A;

        case SDL_CONTROLLER_BUTTON_A:
            return EMULATOR_BUTTON_B;

        case SDL_CONTROLLER_BUTTON_START:
            return EMULATOR_BUTTON_START;

        case SDL_CONTROLLER_BUTTON_BACK:
            return EMULATOR_BUTTON_SELECT;

        default:
            return 0;
    }
}

/* An open controller and what it holds. */
typedef struct Pad {
    SDL_GameController *controller;     /* NULL for a free place */
    SDL_JoystickID id;
    uint8_t buttons;
    uint8_t stick;          /* apart, so it and the D-pad do not undo
                               each other */
    Sint16 stick_x;         /* the same stick, for a game that tilts */
    Sint16 stick_y;
    bool fast;              /* right shoulder */
} Pad;

/* What the player holds, kept by source and combined when read. */
typedef struct Input {
    uint8_t keys;
    uint8_t tilt_keys;      /* as directions */
    bool tilts;             /* the game does: the sticks are not the D-pad */
    bool fast_key;          /* Tab */
    Pad pads[MAX_PADS];
    bool rumbling;          /* the controllers were last told to */
} Input;

static Pad *find_pad(Input *input, SDL_JoystickID id)
{
    for (size_t i = 0; i < MAX_PADS; i++) {
        if (input->pads[i].controller != NULL && input->pads[i].id == id) {
            return &input->pads[i];
        }
    }

    return NULL;
}

/*
 * Passes a cartridge's rumble on to every controller, 0 to
 * EMULATOR_RUMBLE_MAX, for the frame to come. A controller without a motor
 * refuses, which is fine. 0 is only said once, to end what was asked before.
 */
static void rumble(Input *input, uint16_t strength)
{
    if (strength == 0 && !input->rumbling) {
        return;
    }

    for (size_t i = 0; i < MAX_PADS; i++) {
        SDL_GameController *controller = input->pads[i].controller;

        if (controller != NULL) {
            /* One motor in the cartridge, two in most controllers. */
            SDL_GameControllerRumble(controller, strength, strength,
                                     strength != 0 ? RUMBLE_MS : 0);
        }
    }

    input->rumbling = strength != 0;
}

/* SDL reports every controller this way, also those there at the start. */
static void add_pad(Input *input, int device_index)
{
    SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(device_index);

    if (find_pad(input, id) != NULL) {
        return;
    }

    for (size_t i = 0; i < MAX_PADS; i++) {
        Pad *pad = &input->pads[i];

        if (pad->controller != NULL) {
            continue;
        }

        pad->controller = SDL_GameControllerOpen(device_index);

        if (pad->controller == NULL) {
            fprintf(stderr, "Could not open a controller: %s\n",
                    SDL_GetError());
        }

        pad->id = id;
        return;
    }
}

static void remove_pad(Input *input, SDL_JoystickID id)
{
    Pad *pad = find_pad(input, id);

    if (pad != NULL) {
        if (input->rumbling) {
            SDL_GameControllerRumble(pad->controller, 0, 0, 0);
        }

        SDL_GameControllerClose(pad->controller);
        memset(pad, 0, sizeof(*pad));
    }
}

/* `value` is a stick axis, `low` and `high` the directions at its ends. */
static void move_stick(Pad *pad, Sint16 value, uint8_t low, uint8_t high)
{
    pad->stick = (uint8_t)(pad->stick & ~(low | high));

    if (value < -STICK_DEAD_ZONE) {
        pad->stick |= low;
    } else if (value > STICK_DEAD_ZONE) {
        pad->stick |= high;
    }
}

static void key_event(Input *input, const SDL_KeyboardEvent *key)
{
    uint8_t button = button_for_key(key->keysym.sym);
    uint8_t tilt = tilt_for_key(key->keysym.sym);

    /* Alt+Tab is for switching windows. */
    if (key->keysym.sym == SDLK_TAB) {
        input->fast_key = key->type == SDL_KEYDOWN &&
                          (key->keysym.mod & KMOD_ALT) == 0;
    }

    if (key->type == SDL_KEYDOWN) {
        input->keys |= button;
        input->tilt_keys |= tilt;
    } else {
        input->keys = (uint8_t)(input->keys & ~button);
        input->tilt_keys = (uint8_t)(input->tilt_keys & ~tilt);
    }
}

/* Takes note of a key or controller event; others are ignored. */
static void input_event(Input *input, const SDL_Event *event)
{
    Pad *pad;

    switch (event->type) {
        case SDL_KEYDOWN:
        case SDL_KEYUP:
            key_event(input, &event->key);
            break;

        case SDL_CONTROLLERDEVICEADDED:
            add_pad(input, event->cdevice.which);
            break;

        case SDL_CONTROLLERDEVICEREMOVED:
            remove_pad(input, event->cdevice.which);
            break;

        case SDL_CONTROLLERBUTTONDOWN:
        case SDL_CONTROLLERBUTTONUP:
            pad = find_pad(input, event->cbutton.which);

            if (pad != NULL) {
                if (event->cbutton.button ==
                    SDL_CONTROLLER_BUTTON_RIGHTSHOULDER) {
                    pad->fast = event->type == SDL_CONTROLLERBUTTONDOWN;
                }

                uint8_t button = button_for_pad(event->cbutton.button);

                if (event->type == SDL_CONTROLLERBUTTONDOWN) {
                    pad->buttons |= button;
                } else {
                    pad->buttons = (uint8_t)(pad->buttons & ~button);
                }
            }
            break;

        case SDL_CONTROLLERAXISMOTION:
            pad = find_pad(input, event->caxis.which);

            if (pad == NULL) {
                break;
            }

            if (event->caxis.axis == SDL_CONTROLLER_AXIS_LEFTX) {
                pad->stick_x = event->caxis.value;
                move_stick(pad, event->caxis.value, EMULATOR_BUTTON_LEFT,
                           EMULATOR_BUTTON_RIGHT);
            } else if (event->caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
                pad->stick_y = event->caxis.value;
                move_stick(pad, event->caxis.value, EMULATOR_BUTTON_UP,
                           EMULATOR_BUTTON_DOWN);
            }
            break;

        default:
            break;
    }
}

static void release_pads(Input *input)
{
    for (size_t i = 0; i < MAX_PADS; i++) {
        input->pads[i].buttons = 0;
        input->pads[i].stick = 0;
        input->pads[i].stick_x = 0;
        input->pads[i].stick_y = 0;
        input->pads[i].fast = false;
    }
}

static void release_all(Input *input)
{
    input->keys = 0;
    input->tilt_keys = 0;
    input->fast_key = false;
    release_pads(input);
}

/*
 * The mask for the machine. Opposite directions held together are dropped:
 * a real D-pad rocks on a pivot and cannot make them, games were never
 * tested against them and some misbehave, yet a keyboard, or a stick and a
 * D-pad together, can.
 */
static uint8_t input_buttons(const Input *input)
{
    const uint8_t horizontal = EMULATOR_BUTTON_LEFT | EMULATOR_BUTTON_RIGHT;
    const uint8_t vertical = EMULATOR_BUTTON_UP | EMULATOR_BUTTON_DOWN;
    uint8_t held = input->keys;

    for (size_t i = 0; i < MAX_PADS; i++) {
        held |= input->pads[i].buttons;

        if (!input->tilts) {
            held |= input->pads[i].stick;
        }
    }

    if ((held & horizontal) == horizontal) {
        held = (uint8_t)(held & ~horizontal);
    }

    if ((held & vertical) == vertical) {
        held = (uint8_t)(held & ~vertical);
    }

    return held;
}

/* How far a stick tilts the console: none in the dead zone, then evenly up to
 * STICK_TILT. */
static double stick_tilt(Sint16 value)
{
    int beyond = abs(value) - TILT_DEAD_ZONE;

    if (beyond <= 0) {
        return 0.0;
    }

    double tilt = STICK_TILT * beyond / (INT16_MAX - TILT_DEAD_ZONE);

    return value < 0 ? -tilt : tilt;
}

static double tilt_limit(double tilt)
{
    return tilt > STICK_TILT ? STICK_TILT
         : tilt < -STICK_TILT ? -STICK_TILT
         : tilt;
}

/* The tilt for emulator_set_tilt(): the keys and all sticks together. */
static void input_tilt(const Input *input, double *x, double *y)
{
    uint8_t keys = input->tilt_keys;

    *x = 0.0;
    *y = 0.0;

    if ((keys & EMULATOR_BUTTON_RIGHT) != 0) {
        *x += KEY_TILT;
    }

    if ((keys & EMULATOR_BUTTON_LEFT) != 0) {
        *x -= KEY_TILT;
    }

    if ((keys & EMULATOR_BUTTON_DOWN) != 0) {
        *y += KEY_TILT;
    }

    if ((keys & EMULATOR_BUTTON_UP) != 0) {
        *y -= KEY_TILT;
    }

    for (size_t i = 0; i < MAX_PADS; i++) {
        *x += stick_tilt(input->pads[i].stick_x);
        *y += stick_tilt(input->pads[i].stick_y);
    }

    *x = tilt_limit(*x);
    *y = tilt_limit(*y);
}

static bool input_fast(const Input *input)
{
    bool fast = input->fast_key;

    for (size_t i = 0; i < MAX_PADS; i++) {
        fast = fast || input->pads[i].fast;
    }

    return fast;
}

static void input_close(Input *input)
{
    rumble(input, 0);

    for (size_t i = 0; i < MAX_PADS; i++) {
        if (input->pads[i].controller != NULL) {
            SDL_GameControllerClose(input->pads[i].controller);
        }
    }

    memset(input, 0, sizeof(*input));
}

/* Controllers are optional: without them there is still the keyboard. */
static void controllers_open(void)
{
    /* Without this a Nintendo pad is mapped by its printed letters, not by
     * where its buttons are. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");

    if (SDL_InitSubSystem(SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "No game controllers: %s\n", SDL_GetError());
    }
}

/*
 * The buttons a --palette name stands for: "auto" for none, or a direction,
 * alone or with "+a" or "+b".
 */
static bool boot_buttons_from_name(const char *name, uint8_t *buttons)
{
    static const struct {
        const char *name;
        uint8_t button;
    } directions[] = {
        { "up", EMULATOR_BUTTON_UP },
        { "down", EMULATOR_BUTTON_DOWN },
        { "left", EMULATOR_BUTTON_LEFT },
        { "right", EMULATOR_BUTTON_RIGHT }
    };

    if (strcmp(name, "auto") == 0) {
        *buttons = 0;
        return true;
    }

    for (size_t i = 0; i < sizeof(directions) / sizeof(directions[0]); i++) {
        size_t length = strlen(directions[i].name);

        if (strncmp(name, directions[i].name, length) != 0) {
            continue;
        }

        const char *rest = name + length;
        uint8_t button = directions[i].button;

        if (strcmp(rest, "+a") == 0) {
            *buttons = (uint8_t)(button | EMULATOR_BUTTON_A);
        } else if (strcmp(rest, "+b") == 0) {
            *buttons = (uint8_t)(button | EMULATOR_BUTTON_B);
        } else if (*rest == '\0') {
            *buttons = button;
        } else {
            return false;
        }

        return true;
    }

    return false;
}

static int parse_count(const char *text, unsigned long *value)
{
    unsigned long parsed = 0;

    if (*text == '\0') {
        return 0;
    }

    for (; *text != '\0'; text++) {
        if (*text < '0' || *text > '9') {
            return 0;
        }

        unsigned long digit = (unsigned long)(*text - '0');

        if (parsed > (ULONG_MAX - digit) / 10) {
            return 0;
        }

        parsed = parsed * 10 + digit;
    }

    if (parsed == 0) {
        return 0;
    }

    *value = parsed;

    return 1;
}

/* What the options call it, and what the user is told. */
static const struct {
    const char *listen;
    const char *connect;
    const char *name;
} link_kinds[] = {
    [LINK_CABLE] = { "--link-listen", "--link-connect", "Link cable" },
    [LINK_INFRARED] = {
        "--infrared-listen", "--infrared-connect", "Infrared"
    },
    [LINK_DMG07] = { "--dmg07-listen", "--dmg07-connect", "4-player adapter" }
};

typedef struct Options {
    const char *rom;
    unsigned long scale;
    unsigned long frames;   /* 0 means run until the window is closed */
    const uint32_t *palette;
    int save;               /* load and write the battery save */
    int audio;              /* play sound */
    EmulatorModel model;
    uint8_t boot_buttons;   /* held while a game boots, for its colours */
    LinkKind link_kind;
    LinkRole link_role;
    const char *link_address;   /* NULL for no link */
    bool printer;               /* there is one instead */
} Options;

/* Whether `name` is an option for a link, and which. */
static bool find_link(const char *name, Options *options)
{
    for (size_t i = 0; i < SDL_arraysize(link_kinds); i++) {
        bool listens = strcmp(name, link_kinds[i].listen) == 0;

        if (listens || strcmp(name, link_kinds[i].connect) == 0) {
            options->link_kind = (LinkKind)i;
            options->link_role = listens ? LINK_LISTEN : LINK_CONNECT;
            return true;
        }
    }

    return false;
}

static int parse_options(int argc, char **argv, Options *options)
{
    options->rom = NULL;
    options->scale = DEFAULT_SCALE;
    options->frames = 0;
    options->palette = PALETTE_GREEN;
    options->save = 1;
    options->audio = 1;
    options->model = EMULATOR_MODEL_AUTO;
    options->boot_buttons = 0;
    options->link_kind = LINK_CABLE;
    options->link_role = LINK_LISTEN;
    options->link_address = NULL;
    options->printer = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            if (!parse_count(argv[++i], &options->scale) ||
                options->scale >
                    (unsigned long)(INT_MAX / EMULATOR_SCREEN_WIDTH)) {
                return 0;
            }
        } else if (strcmp(argv[i], "--frames") == 0 && i + 1 < argc) {
            if (!parse_count(argv[++i], &options->frames)) {
                return 0;
            }
        } else if (strcmp(argv[i], "--gray") == 0) {
            options->palette = PALETTE_GRAY;
        } else if (strcmp(argv[i], "--no-save") == 0) {
            options->save = 0;
        } else if (strcmp(argv[i], "--mute") == 0) {
            options->audio = 0;
        } else if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
            if (!emulator_model_from_name(argv[++i], &options->model)) {
                return 0;
            }
        } else if (strcmp(argv[i], "--palette") == 0 && i + 1 < argc) {
            if (!boot_buttons_from_name(argv[++i], &options->boot_buttons)) {
                return 0;
            }
        } else if (i + 1 < argc && options->link_address == NULL &&
                   find_link(argv[i], options)) {
            options->link_address = argv[++i];
        } else if (strcmp(argv[i], "--printer") == 0) {
            options->printer = true;
        } else if (argv[i][0] != '-' && options->rom == NULL) {
            options->rom = argv[i];
        } else {
            return 0;
        }
    }

    /* There is one port, and one cable goes in it. */
    return !options->printer || options->link_address == NULL;
}

static void report(SDL_Window *window, SDL_PRINTF_FORMAT_STRING const char *format,
                   ...) SDL_PRINTF_VARARG_FUNC(2);

/* Tells the player about an error, on stderr and in a message box that
 * waits to be closed. `window` is the box's parent, or NULL. */
static void report(SDL_Window *window, const char *format, ...)
{
    char message[1024];
    va_list args;

    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);

    fprintf(stderr, "%s\n", message);
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Game Boy", message, window);
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    const char *backslash = strrchr(path, '\\');

    if (backslash != NULL && (slash == NULL || backslash > slash)) {
        slash = backslash;
    }

    return slash == NULL ? path : slash + 1;
}

/* Sleeps until `deadline` (in performance counter ticks). */
static void wait_until(uint64_t deadline)
{
    uint64_t frequency = SDL_GetPerformanceFrequency();

    for (;;) {
        uint64_t now = SDL_GetPerformanceCounter();

        if (now >= deadline) {
            return;
        }

        uint64_t remaining_ms = (deadline - now) * 1000 / frequency;

        /* Sleep most of the wait, then spin for accuracy. */
        if (remaining_ms > 2) {
            SDL_Delay((uint32_t)(remaining_ms - 1));
        }
    }
}

/* "game.gb" -> "game.sav" for ".sav": the ROM's extension, if any, is
 * replaced. */
static int save_path_for(const char *rom, const char *extension, char *out,
                         size_t capacity)
{
    const char *name = base_name(rom);
    const char *dot = strrchr(name, '.');
    size_t stem = dot != NULL ? (size_t)(dot - rom) : strlen(rom);

    size_t tail = strlen(extension) + 1;

    if (stem + tail > capacity) {
        return 0;
    }

    memcpy(out, rom, stem);
    memcpy(out + stem, extension, tail);

    return 1;
}

/*
 * Writes the battery save. A failure is shown in a box the first time, so
 * the player knows the game is not being kept, and for the last save of a
 * game, which nothing will retry. Later periodic failures go to stderr.
 */
static void save_battery(Emulator *emulator, const char *save_path,
                         SDL_Window *window, bool last)
{
    static bool warned = false;
    EmulatorStatus status = emulator_save_battery(
        emulator, save_path, (uint64_t)time(NULL)
    );

    if (status == EMULATOR_OK) {
        return;
    }

    if (last || !warned) {
        warned = true;
        report(window, "Could not write %s: %s", save_path,
               emulator_status_string(status));
    } else {
        fprintf(stderr, "Could not write %s: %s\n", save_path,
                emulator_status_string(status));
    }
}

/* A printer in the link port, and what the player is to be told of it. */
typedef struct PrinterCable {
    Printer printer;
    Prints prints;
    const Emulator *emulator;
    bool printed;               /* a file was saved: not told yet */
    bool failed;                /* one was not */
    bool told_failed;           /* once is enough */
    char failed_path[SAVE_PATH_CAPACITY + 16];
    bool marked;                /* the title says that something was printed */
    uint32_t marked_at;
} PrinterCable;

static void on_print_file(void *context, const char *path, bool saved)
{
    PrinterCable *cable = context;

    if (saved) {
        fprintf(stderr, "Printer: saved %s\n", path);
        cable->printed = true;
    } else if (!cable->failed) {
        cable->failed = true;
        snprintf(cable->failed_path, sizeof(cable->failed_path), "%s", path);
    }
}

static void on_print(void *context, const PrinterPicture *picture)
{
    PrinterCable *cable = context;

    prints_add(&cable->prints, picture);

    if (cable->prints.lines != 0) {
        fprintf(stderr, "Printer: %zu lines so far, without a margin after "
                "them; waiting for the rest\n", cable->prints.lines);
    }
}

/* Given to emulator_set_link(). */
static bool printer_cable_clock(void *context, bool bit)
{
    PrinterCable *cable = context;

    return printer_clock(&cable->printer, bit,
                         emulator_cycles(cable->emulator));
}

static void printer_cable_open(PrinterCable *cable, Emulator *emulator)
{
    memset(cable, 0, sizeof(*cable));
    cable->emulator = emulator;
    printer_init(&cable->printer, on_print, cable);
    prints_init(&cable->prints, on_print_file, cable);
    emulator_set_link(emulator, printer_cable_clock, cable);
}

/* The speakers: SDL's audio queue and the filter state that goes with it. */
typedef struct Audio {
    SDL_AudioDeviceID device;   /* 0 when there is no sound */
    float capacitor_left;
    float capacitor_right;
    unsigned tone_left;         /* sample frames of a HuC3's tone to come */
} Audio;

/* The game in the machine, its battery save and its save state. */
typedef struct Game {
    bool loaded;
    bool saving;            /* save_path is loaded from and written to */
    char save_path[SAVE_PATH_CAPACITY];
    char state_path[SAVE_PATH_CAPACITY];    /* empty if it does not fit */
    char backup_path[SAVE_PATH_CAPACITY];   /* empty if it does not fit */
    bool backed_up;         /* backup_path has the save from before a load */
    PrinterCable *printer;  /* NULL without one; stays from game to game */
    Audio *audio;           /* NULL without one */
} Game;

/* The game is made for a Game Boy Color only, and the machine is not one. */
static bool lacks_cgb(const Emulator *emulator)
{
    return emulator_requires_cgb(emulator) && !emulator_is_cgb(emulator);
}

/*
 * Puts `rom` in the machine and picks up the battery save the last session
 * left. If the ROM does not load, the machine and `game` keep the game they
 * had.
 */
static bool load_game(Emulator *emulator, Game *game, const char *rom,
                      const Options *options, SDL_Window *window)
{
    EmulatorStatus status = emulator_load_rom(emulator, rom);

    if (status != EMULATOR_OK) {
        uint8_t type;

        if (emulator_get_unsupported_cartridge_type(emulator, &type)) {
            report(window, "Failed to load ROM %s: %s, header type 0x%02X",
                   rom, emulator_status_string(status), (unsigned)type);
        } else {
            report(window, "Failed to load ROM %s: %s", rom,
                   emulator_status_string(status));
        }

        return false;
    }

    game->loaded = true;
    game->saving = false;
    game->backed_up = false;

    if (game->audio != NULL) {
        game->audio->tone_left = 0;
    }

    /* Every game has a save state, battery or not. */
    if (!save_path_for(rom, ".state", game->state_path,
                       sizeof(game->state_path))) {
        game->state_path[0] = '\0';
    }

    if (game->printer != NULL) {
        char prefix[SAVE_PATH_CAPACITY];

        if (!save_path_for(rom, "-print-", prefix, sizeof(prefix))) {
            prefix[0] = '\0';
            report(window, "ROM path too long for prints: they will not be "
                   "saved");
        }

        prints_set_prefix(&game->printer->prints, prefix);
        printer_console_changed(&game->printer->printer,
                                emulator_cycles(emulator));
    }

    /* Not a message box: the game still runs, and a smoke test must not
     * wait for someone to close it. The window title says it too. */
    if (lacks_cgb(emulator)) {
        fprintf(stderr, "Warning: %s needs a Game Boy Color and may not work\n",
                rom);
    }

    if (!options->save || !emulator_has_battery(emulator)) {
        return true;
    }

    if (!save_path_for(rom, ".sav", game->save_path,
                       sizeof(game->save_path))) {
        report(window, "ROM path too long for a save file: the game will "
               "not be saved");
        return true;
    }

    if (!save_path_for(rom, ".sav.bak", game->backup_path,
                       sizeof(game->backup_path))) {
        game->backup_path[0] = '\0';
    }

    status = emulator_load_battery(emulator, game->save_path,
                                   (uint64_t)time(NULL));

    if (status != EMULATOR_OK && status != EMULATOR_NO_SAVE_FILE) {
        report(window, "Could not load %s: %s; not saving over it",
               game->save_path, emulator_status_string(status));
        return true;
    }

    game->saving = true;

    return true;
}

static bool has_state_path(const Game *game, SDL_Window *window)
{
    if (game->state_path[0] == '\0') {
        report(window, "ROM path too long for a save state");
        return false;
    }

    return true;
}

static void save_state(Emulator *emulator, const Game *game,
                       SDL_Window *window)
{
    if (!has_state_path(game, window)) {
        return;
    }

    EmulatorStatus status = emulator_save_state(emulator, game->state_path);

    if (status != EMULATOR_OK) {
        report(window, "Could not write %s: %s", game->state_path,
               emulator_status_string(status));
    }
}

/*
 * Moves the battery save aside, out of the way of the one written after a
 * load. Only the first load since the game was put in the machine does this:
 * pressing F8 again and again to retry would otherwise replace the newest
 * progress in the backup with the old state's.
 */
static bool back_up_battery(Game *game, SDL_Window *window)
{
    if (game->backed_up) {
        return true;
    }

    if (game->backup_path[0] == '\0') {
        report(window, "ROM path too long for a backup of %s: the game will "
               "not be saved", game->save_path);
        return false;
    }

    /* rename() does not replace an existing file on Windows. */
    remove(game->backup_path);

    if (rename(game->save_path, game->backup_path) != 0) {
        report(window, "Could not move %s to %s: %s; not saving over it",
               game->save_path, game->backup_path, strerror(errno));
        return false;
    }

    game->backed_up = true;
    return true;
}

/*
 * A state holds the cartridge RAM too, so after a load the battery save gets
 * the old contents. What the player has now is written first and then kept
 * aside. Returns whether the state was loaded.
 */
static bool load_state(Emulator *emulator, Game *game, SDL_Window *window)
{
    if (!has_state_path(game, window)) {
        return false;
    }

    if (game->saving) {
        EmulatorStatus written = emulator_save_battery(
            emulator, game->save_path, (uint64_t)time(NULL)
        );

        if (written != EMULATOR_OK) {
            report(window, "Could not write %s: %s; the save state was not "
                   "loaded", game->save_path, emulator_status_string(written));
            return false;
        }
    }

    EmulatorStatus status = emulator_load_state(emulator, game->state_path);

    if (status == EMULATOR_NO_SAVE_FILE) {
        report(window, "There is no save state yet: %s", game->state_path);
    } else if (status != EMULATOR_OK) {
        report(window, "Could not load %s: %s", game->state_path,
               emulator_status_string(status));
    } else if (game->saving) {
        if (back_up_battery(game, window)) {
            /* At once, so that there is a battery save again. */
            save_battery(emulator, game->save_path, window, true);
        } else {
            game->saving = false;
        }
    }

    if (status == EMULATOR_OK && game->audio != NULL) {
        game->audio->tone_left = 0;
    }

    if (status == EMULATOR_OK && game->printer != NULL) {
        printer_console_changed(&game->printer->printer,
                                emulator_cycles(emulator));
    }

    return status == EMULATOR_OK;
}

static void set_title(SDL_Window *window, const char *rom, bool needs_cgb)
{
    char title[256];

    if (rom == NULL) {
        SDL_SetWindowTitle(window, "Game Boy - drop a ROM file here");
        return;
    }

    /* The name is cut short so the note and the pause mark still fit. */
    snprintf(title, sizeof(title), "Game Boy - %.180s%s", base_name(rom),
             needs_cgb ? " (needs Game Boy Color)" : "");
    SDL_SetWindowTitle(window, title);
}

#define PAUSED_MARK " (paused)"
#define LINKED_MARK " (linked)"
#define PRINTED_MARK " (printed)"

/* Puts `mark` at the end of the title, or takes it out. */
static void mark_title(SDL_Window *window, const char *mark, bool shown)
{
    char title[256];
    snprintf(title, sizeof(title), "%s", SDL_GetWindowTitle(window));

    char *old = strstr(title, mark);
    if (old != NULL) {
        const char *rest = old + strlen(mark);
        memmove(old, rest, strlen(rest) + 1);
    }
    if (shown) {
        size_t length = strlen(title);
        snprintf(title + length, sizeof(title) - length, "%s", mark);
    }
    SDL_SetWindowTitle(window, title);
}

/* Shows the pause in the title and holds the sound queue where it is, so it
 * neither drains into an underrun nor plays out while the machine stands. */
static void show_paused(SDL_Window *window, SDL_AudioDeviceID device,
                        bool paused)
{
    mark_title(window, PAUSED_MARK, paused);

    if (device != 0) {
        SDL_PauseAudioDevice(device, paused);
    }
}

/* Shows in the title that a partner has come or gone, if one has. */
static void show_link(SDL_Window *window, const Link *link, LinkKind kind,
                      bool *shown)
{
    bool up = link != NULL && link_is_up(link);

    if (up != *shown) {
        fprintf(stderr, "%s: %s\n", link_kinds[kind].name,
                up ? "connected" : "the other side is gone");
        mark_title(window, LINKED_MARK, up);
        *shown = up;
    }
}

/* Tells of what was printed since the last call: in the title for a while, or
 * in a box the first time it could not be written. */
static void show_prints(SDL_Window *window, PrinterCable *cable)
{
    if (cable->printed) {
        cable->printed = false;
        cable->marked = true;
        cable->marked_at = SDL_GetTicks();
        mark_title(window, PRINTED_MARK, true);
    } else if (cable->marked &&
               SDL_GetTicks() - cable->marked_at >= PRINTED_MS) {
        cable->marked = false;
        mark_title(window, PRINTED_MARK, false);
    }

    if (cable->failed && !cable->told_failed) {
        cable->told_failed = true;
        report(window, "Could not write %s: the print is lost, and the next "
               "ones may be too", cable->failed_path);
    }
}

/* A ROM dropped on the window. The old game's battery is written first, so
 * its progress is kept whether or not the new ROM loads. Returns whether it
 * did. */
static bool change_game(Emulator *emulator, Game *game, const char *rom,
                        const Options *options, SDL_Window *window)
{
    if (game->saving) {
        save_battery(emulator, game->save_path, window, true);
    }

    if (!load_game(emulator, game, rom, options, window)) {
        return false;
    }

    set_title(window, rom, lacks_cgb(emulator));

    return true;
}

/* A CGB pixel, RGB555 with red lowest, as the texture's ARGB8888. */
static uint32_t argb_from_rgb555(uint16_t pixel)
{
    return 0xFF000000u |
           (uint32_t)emulator_rgb555_channel(pixel, 0) << 16 |
           (uint32_t)emulator_rgb555_channel(pixel, 5) << 8 |
           emulator_rgb555_channel(pixel, 10);
}

/* The palette is for a DMG's shades. A CGB brings its own colours. */
static void draw_frame(const Emulator *emulator, const uint32_t *palette,
                       uint32_t *pixels)
{
    const uint16_t *picture = emulator_framebuffer(emulator);
    bool cgb = emulator_is_cgb(emulator);

    for (unsigned i = 0;
         i < EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT; i++) {
        pixels[i] = cgb ? argb_from_rgb555(picture[i])
                        : palette[picture[i] & 3];
    }
}

/* Opens the default device and tells the emulator to produce for it. */
static void audio_open(Audio *audio, Emulator *emulator)
{
    SDL_AudioSpec want;

    memset(audio, 0, sizeof(*audio));
    memset(&want, 0, sizeof(want));
    want.freq = AUDIO_RATE;
    want.format = AUDIO_S16SYS;
    want.channels = 2;
    want.samples = AUDIO_BUFFER_FRAMES;

    /* Sound is optional: with no audio driver the machine runs silent. */
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
        fprintf(stderr, "No sound: %s\n", SDL_GetError());
        return;
    }

    /* No changes allowed: SDL converts if the device wants something else. */
    audio->device = SDL_OpenAudioDevice(NULL, 0, &want, NULL, 0);

    if (audio->device == 0) {
        fprintf(stderr, "No sound: %s\n", SDL_GetError());
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return;
    }

    emulator_set_audio_sample_rate(emulator, AUDIO_RATE);
    SDL_PauseAudioDevice(audio->device, 0);
}

static void audio_close(Audio *audio)
{
    if (audio->device != 0) {
        SDL_CloseAudioDevice(audio->device);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        audio->device = 0;
    }
}

/* One side of the hardware's high-pass filter: what the capacitor has not
 * yet charged to. */
static int16_t high_pass(float *capacitor, int16_t sample)
{
    float out = (float)sample - *capacitor;

    *capacitor = (float)sample - out * HIGH_PASS_CHARGE;

    if (out > INT16_MAX) {
        return INT16_MAX;
    }

    return out < INT16_MIN ? INT16_MIN : (int16_t)out;
}

static int16_t add_tone(int16_t sample, int tone)
{
    int sum = sample + tone;

    return (int16_t)(sum > INT16_MAX ? INT16_MAX
                     : sum < INT16_MIN ? INT16_MIN : sum);
}

/* Sends what the machine has produced since the last call to the speakers. */
static bool audio_queue(Audio *audio, Emulator *emulator)
{
    static int16_t chunk[2 * AUDIO_CHUNK_FRAMES];
    size_t frames = emulator_take_audio(emulator, chunk, AUDIO_CHUNK_FRAMES);

    if (emulator_take_tone(emulator)) {
        audio->tone_left = TONE_FRAMES;
    }

    for (size_t i = 0; i < frames; i++) {
        if (audio->tone_left != 0) {
            /* A square wave: two halves to a period. */
            int tone = audio->tone_left * 2 * TONE_FREQUENCY / AUDIO_RATE % 2
                       != 0 ? TONE_LEVEL : -TONE_LEVEL;

            chunk[2 * i] = add_tone(chunk[2 * i], tone);
            chunk[2 * i + 1] = add_tone(chunk[2 * i + 1], tone);
            audio->tone_left--;
        }

        chunk[2 * i] = high_pass(&audio->capacitor_left, chunk[2 * i]);
        chunk[2 * i + 1] = high_pass(&audio->capacitor_right,
                                     chunk[2 * i + 1]);
    }

    if (SDL_QueueAudio(audio->device, chunk,
                       (uint32_t)(frames * AUDIO_FRAME_BYTES)) != 0) {
        fprintf(stderr, "Could not queue sound: %s\n", SDL_GetError());
        return false;
    }
    return true;
}

/*
 * Runs the emulated frames behind one shown frame: several when
 * fast-forwarding. Only the last one's sound is left to be queued, so the
 * queue fills as at normal speed. The pacing stays as it is, nothing backs
 * up, and letting go brings no burst or silence.
 *
 * Returns how many frames were completed. With a link cable (`link` is not
 * NULL) that is fewer than `count` when the partner is not as far yet; the rest
 * of the frame then comes with the next call.
 */
static unsigned long run_frames(Emulator *emulator, Link *link,
                                unsigned long count, EmulatorStatus *status)
{
    static int16_t skipped[2 * AUDIO_CHUNK_FRAMES];

    *status = EMULATOR_OK;

    for (unsigned long i = 0; i < count; i++) {
        if (i != 0) {
            emulator_take_audio(emulator, skipped, AUDIO_CHUNK_FRAMES);
        }

        if (link == NULL) {
            *status = emulator_run_frame(emulator);
        } else if (!link_run_frame(link, LINK_WAIT_MS, status)) {
            return i;
        }

        /* A stalled or locked CPU still clocks the frame; anything else ends
         * it. */
        if (*status != EMULATOR_OK && !emulator_is_stalled(emulator)) {
            return i;
        }
    }

    return count;
}

/* Waits until the speakers have played the queue down to the latency
 * target. This is what keeps the machine at the real speed. */
static bool audio_wait(const Audio *audio)
{
    uint32_t start = SDL_GetTicks();
    while (SDL_GetQueuedAudioSize(audio->device) >
           AUDIO_LATENCY_FRAMES * AUDIO_FRAME_BYTES) {
        if (SDL_GetAudioDeviceStatus(audio->device) != SDL_AUDIO_PLAYING ||
            SDL_GetTicks() - start >= AUDIO_WAIT_TIMEOUT_MS) {
            return false;
        }
        SDL_Delay(1);
    }
    return true;
}

/* `link` is NULL without a link cable. */
static int run(
    Emulator *emulator,
    const Options *options,
    Audio *audio,
    Game *game,
    Link *link
)
{
    SDL_Window *window = SDL_CreateWindow(
        "Game Boy", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        (int)(EMULATOR_SCREEN_WIDTH * options->scale),
        (int)(EMULATOR_SCREEN_HEIGHT * options->scale),
        SDL_WINDOW_RESIZABLE
    );

    if (window == NULL) {
        report(NULL, "Could not create a window: %s", SDL_GetError());
        return 1;
    }

    set_title(window, game->loaded ? options->rom : NULL,
              lacks_cgb(emulator));

    SDL_Renderer *renderer = SDL_CreateRenderer(
        window, -1, SDL_RENDERER_ACCELERATED
    );

    if (renderer == NULL) {
        /* No accelerated renderer (headless, remote): fall back. */
        renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_SOFTWARE);
    }

    if (renderer == NULL) {
        report(window, "Could not create a renderer: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        return 1;
    }

    /* Sharp pixels, and the picture keeps its shape when the window is
     * resized. It grows in whole steps, so every Game Boy pixel is the same
     * size; the rest of the window is a border. */
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");
    SDL_RenderSetLogicalSize(renderer, EMULATOR_SCREEN_WIDTH,
                             EMULATOR_SCREEN_HEIGHT);
    SDL_RenderSetIntegerScale(renderer, SDL_TRUE);

    SDL_Texture *texture = SDL_CreateTexture(
        renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING,
        EMULATOR_SCREEN_WIDTH, EMULATOR_SCREEN_HEIGHT
    );

    if (texture == NULL) {
        report(window, "Could not create a texture: %s", SDL_GetError());
        SDL_DestroyRenderer(renderer);
        SDL_DestroyWindow(window);
        return 1;
    }

    static uint32_t pixels[EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT];
    Input input = { 0 };
    int exit_code = 0;
    int running = 1;
    bool paused = false;
    bool paused_by_focus = false;   /* resumes when the window is back */
    bool told_locked = false;       /* about the lock the CPU is in */
    bool shown_linked = false;
    unsigned long frame = 0;
    uint64_t frame_ticks =
        SDL_GetPerformanceFrequency() * FRAME_NANOSECONDS / 1000000000ull;
    uint64_t next_frame = SDL_GetPerformanceCounter();
    uint32_t last_save = SDL_GetTicks();

    while (running) {
        SDL_Event event;

        /* With no game there is nothing to run: sleep until an event. */
        if (!game->loaded) {
            SDL_WaitEvent(NULL);
        }

        while (SDL_PollEvent(&event)) {
            if (event.type == SDL_QUIT) {
                running = 0;
            } else if (event.type == SDL_DROPFILE) {
                /* A message box may hold up the loop. */
                rumble(&input, 0);
                if (change_game(emulator, game, event.drop.file, options,
                                window) && link != NULL) {
                    link_machine_changed(link);
                }
                told_locked = false;
                SDL_free(event.drop.file);
                show_paused(window, audio->device, paused);
                mark_title(window, LINKED_MARK, shown_linked);
            } else if (event.type == SDL_WINDOWEVENT) {
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST) {
                    /* Releases go elsewhere while unfocused. */
                    release_all(&input);
                }

                /* Of two linked windows one is always out of focus. */
                if (event.window.event == SDL_WINDOWEVENT_FOCUS_LOST &&
                    game->loaded && !paused && link == NULL) {
                    paused = paused_by_focus = true;
                    show_paused(window, audio->device, paused);
                } else if (event.window.event ==
                               SDL_WINDOWEVENT_FOCUS_GAINED &&
                           paused_by_focus) {
                    paused = paused_by_focus = false;
                    show_paused(window, audio->device, paused);
                }
            } else if (event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) {
                if (event.key.keysym.sym == SDLK_ESCAPE) {
                    running = 0;
                    continue;
                }

                if (event.key.keysym.sym == SDLK_p) {
                    if (event.type == SDL_KEYDOWN && !event.key.repeat &&
                        game->loaded) {
                        paused = !paused;
                        paused_by_focus = false;
                        show_paused(window, audio->device, paused);
                        release_pads(&input);
                    }
                    continue;
                }

                if (event.key.keysym.sym == SDLK_F5 ||
                    event.key.keysym.sym == SDLK_F8) {
                    if (event.type == SDL_KEYDOWN && !event.key.repeat &&
                        game->loaded) {
                        rumble(&input, 0);     /* as for a dropped ROM */

                        if (event.key.keysym.sym == SDLK_F5) {
                            save_state(emulator, game, window);
                        } else if (load_state(emulator, game, window) &&
                                   link != NULL) {
                            link_machine_changed(link);
                        }
                    }
                    continue;
                }

                input_event(&input, &event);
            } else {
                input_event(&input, &event);
            }
        }

        if (!game->loaded) {
            SDL_RenderClear(renderer);
            SDL_RenderPresent(renderer);
            continue;
        }

        /* A dropped ROM can change this. */
        input.tilts = emulator_has_tilt_sensor(emulator);
        emulator_set_buttons(emulator, input_buttons(&input));

        if (input.tilts) {
            double x;
            double y;

            input_tilt(&input, &x, &y);
            emulator_set_tilt(emulator, x, y);
        }

        unsigned long frames_now = 0;

        if (!paused) {
            /* A partner at the usual speed would only be waited for. */
            frames_now = input_fast(&input) && !shown_linked
                ? FAST_FORWARD_SPEED : 1;

            if (options->frames != 0 && frames_now > options->frames - frame) {
                frames_now = options->frames - frame;
            }
        }

        EmulatorStatus status;
        unsigned long frames_done = run_frames(emulator, link, frames_now,
                                               &status);

        /* One strength for all the frames behind the shown one. */
        rumble(&input, paused ? 0 : emulator_take_rumble(emulator));

        if (link != NULL) {
            if (paused) {
                link_idle(link);
            }
            show_link(window, link, options->link_kind, &shown_linked);
        }

        if (game->printer != NULL) {
            show_prints(window, game->printer);
        }

        /* A CPU that never runs again just leaves the picture as it is. */
        if (status != EMULATOR_OK && !emulator_is_stalled(emulator)) {
            report(window, "Emulation stopped: %s",
                   emulator_status_string(status));
            exit_code = 1;
            break;
        }

        /* The player is told once why the game hangs, as it would on a
         * console. */
        if (frames_done != 0) {
            EmulatorFault fault;
            bool locked = emulator_get_fault(emulator, &fault);

            if (locked && !told_locked) {
                rumble(&input, 0);
                report(window, "The game has hung: %s 0x%02X at PC=0x%04X",
                       emulator_status_string(status),
                       (unsigned)fault.opcode, (unsigned)fault.pc);
            }

            told_locked = locked;
        }

        if (game->saving &&
            SDL_GetTicks() - last_save >= SAVE_INTERVAL_MS) {
            rumble(&input, 0);
            save_battery(emulator, game->save_path, window, false);
            last_save = SDL_GetTicks();
        }

        if (audio->device != 0 && !paused && !audio_queue(audio, emulator)) {
            audio_close(audio);
            emulator_set_audio_sample_rate(emulator, 0);
        }

        draw_frame(emulator, options->palette, pixels);
        SDL_UpdateTexture(texture, NULL, pixels,
                          EMULATOR_SCREEN_WIDTH * (int)sizeof(uint32_t));
        SDL_RenderClear(renderer);
        SDL_RenderCopy(renderer, texture, NULL, NULL);
        SDL_RenderPresent(renderer);

        frame += frames_done;

        if (options->frames != 0 && frame >= options->frames) {
            break;
        }

        /* The wait for the partner was in place of the one below. */
        if (frames_done < frames_now) {
            continue;
        }

        /* A paused device does not drain, so a pause paces by the clock. */
        if (audio->device != 0 && !paused) {
            if (audio_wait(audio)) {
                next_frame = SDL_GetPerformanceCounter();
                continue;
            }
            fprintf(stderr, "Sound stopped draining; using clock pacing\n");
            audio_close(audio);
            emulator_set_audio_sample_rate(emulator, 0);
        }

        /* No sound to pace by: keep the real frame rate with the clock. If we
         * fall behind, do not try to catch up with a burst. */
        next_frame += frame_ticks;

        uint64_t now = SDL_GetPerformanceCounter();

        if (now > next_frame + frame_ticks * 5) {
            next_frame = now;
        }

        wait_until(next_frame);
    }

    /* Before the last save, which may show a box. */
    rumble(&input, 0);

    if (game->printer != NULL) {
        prints_finish(&game->printer->prints);
        show_prints(window, game->printer);
    }

    if (game->saving) {
        save_battery(emulator, game->save_path, window, true);
    }

    input_close(&input);
    SDL_DestroyTexture(texture);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);

    return exit_code;
}

int main(int argc, char **argv)
{
    Options options;

    if (!parse_options(argc, argv, &options)) {
        report(NULL, "Usage: %s [<rom>] [--scale N] [--gray] [--frames N] "
               "[--no-save] [--mute] [--model auto|dmg|cgb] "
               "[--palette auto|up|down|left|right[+a|+b]] "
               "[--link-listen [ADDRESS:]PORT | --link-connect [HOST:]PORT | "
               "--infrared-listen [ADDRESS:]PORT | "
               "--infrared-connect [HOST:]PORT | "
               "--dmg07-listen [ADDRESS:]PORT | "
               "--dmg07-connect [HOST:]PORT | "
               "--printer]",
               argv[0]);
        return 1;
    }

    Emulator *emulator = emulator_create();

    if (emulator == NULL) {
        report(NULL, "Failed to create emulator");
        return 1;
    }

    /* For every game, also those dropped on the window later. */
    emulator_set_model(emulator, options.model);
    emulator_set_boot_buttons(emulator, options.boot_buttons);

    Game game = { 0 };
    static PrinterCable printer;

    if (options.printer) {
        printer_cable_open(&printer, emulator);
        game.printer = &printer;
    }

    if (options.rom != NULL &&
        !load_game(emulator, &game, options.rom, &options, NULL)) {
        emulator_destroy(emulator);
        return 1;
    }

    /* Windows stretches the window of a program that does not handle display
     * scaling itself, which blurs the picture at 125% or 150%. This makes
     * SDL handle it, with window sizes in scaled points, so the window
     * still has the same size on the screen. */
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_SCALING, "1");

    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        report(NULL, "Could not start SDL: %s", SDL_GetError());
        emulator_destroy(emulator);
        return 1;
    }

    Link *link = NULL;

    if (options.link_address != NULL) {
        char error[256];

        link = link_open(options.link_kind, options.link_role,
                         options.link_address, emulator, SDL_GetTicks, error, sizeof(error));

        if (link == NULL) {
            report(NULL, "%s: %s", link_kinds[options.link_kind].name, error);
            SDL_Quit();
            emulator_destroy(emulator);
            return 1;
        }

        fprintf(stderr, "%s: %s port %u\n", link_kinds[options.link_kind].name,
                options.link_role == LINK_LISTEN ? "listening on"
                                                 : "connecting to",
                link_port(link));
    }

    controllers_open();

    Audio audio = { 0 };

    if (options.audio) {
        audio_open(&audio, emulator);
    }

    game.audio = &audio;

    int exit_code = run(emulator, &options, &audio, &game, link);

    link_close(link);
    prints_close(&printer.prints);
    audio_close(&audio);
    SDL_Quit();
    emulator_destroy(emulator);

    return exit_code;
}
