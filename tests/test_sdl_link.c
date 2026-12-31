/*
 * The SDL front end with a link cable: two copies of the program that swap
 * bytes between two games, and one copy's loop with a partner made of a bare
 * socket. The programs are started with fork(), so on Windows this is skipped.
 */

#ifdef _WIN32

#include <SDL.h>
#include <stdio.h>

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    printf("SDL link tests skipped on Windows\n");

    return 0;
}

#else

#define _POSIX_C_SOURCE 200809L

#include <arpa/inet.h>
#include <assert.h>
#include <netinet/in.h>
#include <SDL.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <emulator.h>

#include "link_rom.h"
#include "test_util.h"

/* ---- The loop of one copy ---- */

typedef struct Step {
    unsigned turn;
    SDL_Event event;
} Step;

enum { MAX_TURNS = 400 };

static const Step *script;
static size_t script_length;
static size_t script_next;
static unsigned turn;
static uint64_t frames_at[MAX_TURNS];   /* emulated before each turn's */
static Emulator *machine;
static char window_title[256];
static char titles_at[8][256];          /* as each of the first turns begins */

static int fake_poll(SDL_Event *event)
{
    if (script_next < script_length && script[script_next].turn == turn) {
        *event = script[script_next++].event;
        return 1;
    }
    assert(turn < MAX_TURNS - 1);
    frames_at[turn] = emulator_frame_count(machine);
    if (turn < 8) {
        snprintf(titles_at[turn], sizeof(titles_at[turn]), "%s", window_title);
    }
    turn++;
    return 0;
}

static void fake_set_title(SDL_Window *window, const char *text)
{
    SDL_SetWindowTitle(window, text);
    snprintf(window_title, sizeof(window_title), "%s", text);
}

int sdl_frontend_main(int argc, char **argv);
#undef main
#define main sdl_frontend_main
#define SDL_PollEvent fake_poll
#define SDL_SetWindowTitle fake_set_title
#include "../frontend/sdl_main.c"
#undef main
#undef SDL_SetWindowTitle

static const char *const LOOP_ROM = "test_sdl_link.gb";

static SDL_Event key(Uint32 type, SDL_Keycode code)
{
    SDL_Event event = { .key = { .type = type, .keysym = { .sym = code } } };
    return event;
}

static SDL_Event focus_lost(void)
{
    SDL_Event event = {
        .window = { .type = SDL_WINDOWEVENT, .event = SDL_WINDOWEVENT_FOCUS_LOST }
    };
    return event;
}

/* Runs the loop for `frames` frames. The partner says hello and that this
 * console may run for `promise` T-cycles, and nothing more; with 0 there is no
 * partner. */
static void play(const Step *steps, size_t count, unsigned long frames,
                 uint64_t promise)
{
    static uint8_t rom[LINK_ROM_SIZE];
    rom[0x100] = 0x18; /* JR -2 */
    rom[0x101] = 0xFE;
    test_write_file(LOOP_ROM, rom, sizeof(rom));

    Options options = {
        .rom = LOOP_ROM, .scale = 1, .frames = frames, .palette = PALETTE_GRAY
    };
    Game game = { 0 };
    Audio audio = { 0 };
    char error[256];

    machine = emulator_create();
    assert(machine != NULL);
    assert(load_game(machine, &game, options.rom, &options, NULL));

    Link *link = link_open(LINK_CABLE, LINK_LISTEN, "0", machine,
                           SDL_GetTicks, error, sizeof(error));
    assert(link != NULL);

    int raw = -1;

    if (promise != 0) {
        uint8_t messages[2 * LINK_MESSAGE_SIZE] = {
            LINK_MESSAGE_HELLO, LINK_VERSION, 'G', 'B', 'L', 'I', 'N', 'K', 2
        };
        struct sockaddr_in address = {
            .sin_family = AF_INET,
            .sin_port = htons((uint16_t)link_port(link)),
            .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
        };

        messages[LINK_MESSAGE_SIZE] = LINK_MESSAGE_PROMISE;
        for (unsigned i = 0; i < 8; i++) {
            messages[LINK_MESSAGE_SIZE + 8 + i] = (uint8_t)(promise >> (8 * i));
        }
        raw = socket(AF_INET, SOCK_STREAM, 0);
        assert(raw >= 0);
        assert(connect(raw, (const struct sockaddr *)&address,
                       sizeof(address)) == 0);
        assert(send(raw, messages, sizeof(messages), MSG_NOSIGNAL) ==
               (ssize_t)sizeof(messages));
        while (!link_is_up(link)) {
            link_idle(link);
        }
    }

    script = steps;
    script_length = count;
    script_next = 0;
    turn = 0;
    window_title[0] = '\0';

    assert(run(machine, &options, &audio, &game, link) == 0);
    assert(script_next == script_length);
    frames_at[turn] = emulator_frame_count(machine);

    if (raw >= 0) {
        close(raw);
    }
    link_close(link);
    emulator_destroy(machine);
    assert(remove(LOOP_ROM) == 0);
}

#define PLAY(steps, frames, promise) \
    play(steps, sizeof(steps) / sizeof((steps)[0]), frames, promise)

static uint64_t frames_in(unsigned which)
{
    return frames_at[which + 1] - frames_at[which];
}

static void test_window_with_a_cable(void)
{
    /* One of the two windows is always out of focus. Alone it can still hurry. */
    const Step alone[] = {
        { 1, focus_lost() },
        { 2, key(SDL_KEYDOWN, SDLK_TAB) },
        { 3, key(SDL_KEYUP, SDLK_TAB) },
    };
    PLAY(alone, 7, 0);
    assert(frames_in(1) == 1);
    assert(frames_in(2) == FAST_FORWARD_SPEED);
    assert(strstr(window_title, LINKED_MARK) == NULL);

    /* With a partner it does not, and a pause is a pause. */
    const Step linked[] = {
        { 1, focus_lost() },
        { 2, key(SDL_KEYDOWN, SDLK_TAB) },
        { 3, key(SDL_KEYUP, SDLK_TAB) },
        { 4, key(SDL_KEYDOWN, SDLK_p) },
        { 6, key(SDL_KEYDOWN, SDLK_p) },
    };
    PLAY(linked, 6, 1000000);
    assert(frames_in(1) == 1);
    assert(frames_in(2) == 1);
    assert(frames_in(4) == 0 && frames_in(5) == 0);
    assert(frames_in(6) == 1);
    assert(strcmp(titles_at[2], "Game Boy - test_sdl_link.gb (linked)") == 0);
    assert(strcmp(titles_at[5],
                  "Game Boy - test_sdl_link.gb (linked) (paused)") == 0);
    assert(strcmp(titles_at[7], "Game Boy - test_sdl_link.gb (linked)") == 0);
}

/* A partner that falls silent stops the game and not the window, whose events
 * go on being read. */
static void test_silent_partner_does_not_freeze_the_window(void)
{
    SDL_Event quit = { .type = SDL_QUIT };
    const Step steps[] = { { 50, quit } };
    uint32_t start = SDL_GetTicks();

    PLAY(steps, 0, 200000);
    assert(frames_at[turn] <= 3);
    assert(SDL_GetTicks() - start < 5000);
}

/* ---- Two copies ---- */

static const char *program;

static unsigned free_port(void)
{
    struct sockaddr_in address = {
        .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)
    };
    socklen_t size = sizeof(address);
    int probe = socket(AF_INET, SOCK_STREAM, 0);

    assert(probe >= 0);
    assert(bind(probe, (const struct sockaddr *)&address, size) == 0);
    assert(getsockname(probe, (struct sockaddr *)&address, &size) == 0);
    close(probe);

    return ntohs(address.sin_port);
}

static pid_t start(const char *rom, const char *option, unsigned port,
                   const char *frames, bool mute)
{
    char arguments[7][128];
    char *argv[8] = { NULL };
    int argc = mute ? 7 : 6;

    snprintf(arguments[0], sizeof(arguments[0]), "gameboy-sdl");
    snprintf(arguments[1], sizeof(arguments[1]), "%s", rom);
    snprintf(arguments[2], sizeof(arguments[2]), "--frames");
    snprintf(arguments[3], sizeof(arguments[3]), "%s", frames);
    snprintf(arguments[4], sizeof(arguments[4]), "%s", option);
    snprintf(arguments[5], sizeof(arguments[5]), "%u", port);
    snprintf(arguments[6], sizeof(arguments[6]), "--mute");
    for (int i = 0; i < argc; i++) {
        argv[i] = arguments[i];
    }

    fflush(NULL);
    pid_t child = fork();

    assert(child >= 0);
    if (child == 0) {
        execv(program, argv);
        perror(program);
        _exit(127);
    }

    return child;
}

static void finish(pid_t child)
{
    int status = 0;

    assert(waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static void check_save(const char *path, bool internal_clock)
{
    uint8_t ram[LINK_ROM_RAM_SIZE];
    FILE *file = fopen(path, "rb");

    assert(file != NULL);
    assert(fread(ram, 1, sizeof(ram), file) == sizeof(ram));
    assert(fclose(file) == 0);
    assert(link_rom_passed(ram, internal_clock));
}

static void test_two_programs(void)
{
    static const struct {
        LinkRom clock;
        LinkRom other;
        bool listener_first;
        bool mute;
    } pairs[] = {
        { { .internal_clock = true }, { .cgb = false }, true, true },
        { { .internal_clock = true, .cgb = true, .fast_clock = true },
          { .cgb = true, .double_speed = true }, false, false }
    };
    enum { PAIRS = sizeof(pairs) / sizeof(pairs[0]) };
    static uint8_t rom[LINK_ROM_SIZE];
    char roms[PAIRS][2][32];
    char saves[PAIRS][2][32];
    pid_t children[PAIRS][2];

    /* Both pairs at once, for they run at the speed of a console. */
    for (size_t i = 0; i < PAIRS; i++) {
        unsigned port = free_port();

        for (unsigned side = 0; side < 2; side++) {
            snprintf(roms[i][side], sizeof(roms[i][side]),
                     "test_sdl_link_%zu%u.gb", i, side);
            snprintf(saves[i][side], sizeof(saves[i][side]),
                     "test_sdl_link_%zu%u.sav", i, side);
            link_rom_build(rom, side == 0 ? pairs[i].clock : pairs[i].other);
            test_write_file(roms[i][side], rom, sizeof(rom));
            remove(saves[i][side]);

            if (side == 1 && !pairs[i].listener_first) {
                SDL_Delay(200);     /* the first call finds nobody */
            }
            children[i][side] = start(
                roms[i][side],
                (side == 0) == pairs[i].listener_first ? "--link-listen"
                                                       : "--link-connect",
                port, "150", pairs[i].mute
            );
        }
    }

    for (size_t i = 0; i < PAIRS; i++) {
        for (unsigned side = 0; side < 2; side++) {
            finish(children[i][side]);
            check_save(saves[i][side], side == 0);
            assert(remove(roms[i][side]) == 0);
            assert(remove(saves[i][side]) == 0);
        }
    }
}

int main(int argc, char **argv)
{
    static char path[1024];
    const char *slash = argc > 0 ? strrchr(argv[0], '/') : NULL;

    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    SDL_setenv("SDL_AUDIODRIVER", "dummy", 1);

    /* build/tests/test_sdl_link runs build/gameboy-sdl. */
    snprintf(path, sizeof(path), "%.*s/../gameboy-sdl",
             slash == NULL ? 1 : (int)(slash - argv[0]),
             slash == NULL ? "." : argv[0]);
    program = path;

    /* A hang is a failure. */
    alarm(60);
    test_two_programs();

    assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    test_window_with_a_cable();
    test_silent_partner_does_not_freeze_the_window();
    SDL_Quit();

    printf("SDL link tests passed!\n");

    return 0;
}

#endif
