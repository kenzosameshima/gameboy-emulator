/* Drive the front end's save state keys through its loop, with a scripted
 * event queue, and look at the machine and the files it leaves. */
#include <assert.h>
#include <errno.h>
#include <SDL.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <emulator.h>
#include "test_util.h"

#define ROM "test_sdl_state.gb"
#define STATE "test_sdl_state.state"
#define SAV "test_sdl_state.sav"
#define BACKUP "test_sdl_state.sav.bak"
#define PROBE "test_sdl_state.probe"

enum { MAX_TURNS = 32, RAM_SIZE = 0x2000 };

/* The event queue of run(): a polled batch ends each turn of its loop. */
typedef struct Step {
    unsigned turn;
    SDL_Event event;
} Step;

static const Step *script;
static size_t script_length;
static size_t script_next;
static unsigned turn;
static bool turn_started;
static Emulator *machine;
static void (*before_turn)(unsigned which);

/* The machine as each turn found it and as its events left it. */
static uint64_t cycles_before[MAX_TURNS];
static uint64_t cycles_after[MAX_TURNS];
static long progress_before[MAX_TURNS];    /* -1 without a battery */
static long sav_after[MAX_TURNS];          /* -1 without the file */
static long backup_after[MAX_TURNS];

static unsigned messages;
static char last_message[2048];

/* How far the game has counted, as kept in a battery save. */
static long progress_in(const char *path)
{
    uint8_t ram[2];
    FILE *file = fopen(path, "rb");

    if (file == NULL) {
        return -1;
    }
    assert(fread(ram, 1, sizeof(ram), file) == sizeof(ram));
    assert(fclose(file) == 0);
    return ram[0] | (long)ram[1] << 8;
}

static int fake_poll(SDL_Event *event)
{
    assert(turn < MAX_TURNS);

    if (!turn_started) {
        turn_started = true;
        cycles_before[turn] = emulator_cycles(machine);
        progress_before[turn] = -1;
        if (emulator_has_battery(machine)) {
            assert(emulator_save_battery(machine, PROBE, 0) == EMULATOR_OK);
            progress_before[turn] = progress_in(PROBE);
        }
        if (before_turn != NULL) {
            before_turn(turn);
        }
    }
    if (script_next < script_length && script[script_next].turn == turn) {
        *event = script[script_next++].event;
        return 1;
    }
    turn++;
    turn_started = false;
    return 0;
}

static int fake_wait(SDL_Event *event)
{
    assert(event == NULL);
    return 1;
}

/* Called between a turn's events and its frame. */
static void fake_set_buttons(Emulator *emulator, uint8_t pressed)
{
    (void)pressed;
    cycles_after[turn - 1] = emulator_cycles(emulator);
    sav_after[turn - 1] = progress_in(SAV);
    backup_after[turn - 1] = progress_in(BACKUP);
}

static int fake_message_box(Uint32 flags, const char *title,
                            const char *message, SDL_Window *window)
{
    (void)flags;
    (void)title;
    (void)window;
    messages++;
    snprintf(last_message, sizeof(last_message), "%s", message);
    fprintf(stderr, "message box: %s\n", message);
    return 0;
}

/* A disk that refuses to write the battery save, or to move it. */
static bool battery_fails;
static bool rename_fails;

static EmulatorStatus fake_save_battery(const Emulator *emulator,
                                        const char *path, uint64_t unix_time)
{
    if (battery_fails) {
        return EMULATOR_ERROR_SAVE_IO;
    }
    return emulator_save_battery(emulator, path, unix_time);
}

static int fake_rename(const char *from, const char *to)
{
    if (rename_fails) {
        errno = EACCES;
        return -1;
    }
    return rename(from, to);
}

int sdl_frontend_main(int argc, char **argv);
/* SDL's flags define main as SDL_main on Windows. */
#undef main
#define main sdl_frontend_main
#define SDL_PollEvent fake_poll
#define SDL_WaitEvent fake_wait
#define emulator_set_buttons fake_set_buttons
#define SDL_ShowSimpleMessageBox fake_message_box
#define emulator_save_battery fake_save_battery
#define rename fake_rename
#include "../frontend/sdl_main.c"
#undef main
#undef emulator_save_battery
#undef rename

static SDL_Event key(Uint32 type, SDL_Keycode code)
{
    SDL_Event event = { .key = { .type = type, .keysym = { .sym = code } } };
    return event;
}

static SDL_Event down(SDL_Keycode code)
{
    return key(SDL_KEYDOWN, code);
}

static SDL_Event quit(void)
{
    SDL_Event event = { .type = SDL_QUIT };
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

/* A game that counts in the first two bytes of cartridge RAM for ever. The
 * cartridge type says whether a battery keeps them. */
static void write_rom(const char *path, uint8_t type)
{
    static const uint8_t entry[] = { 0xC3, 0x50, 0x01 };    /* JP 0150 */
    static const uint8_t program[] = {
        0x3E, 0x0A, 0xEA, 0x00, 0x00,   /* enable the RAM */
        0x21, 0x00, 0xA0,               /* LD HL,A000 */
        0x34, 0x20, 0xFD,               /* INC (HL); JR NZ, back */
        0x23, 0x34, 0x2B,               /* carry into A001 */
        0x18, 0xF8                      /* JR back */
    };
    static uint8_t rom[0x8000];

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x100, entry, sizeof(entry));
    memcpy(rom + 0x150, program, sizeof(program));
    rom[0x147] = type;
    rom[0x149] = 0x02;  /* 8 KiB of RAM */
    test_write_file(path, rom, sizeof(rom));
}

enum { NO_BATTERY = 0x02, BATTERY = 0x03 };

/* A battery save that counted to `value`. */
static void write_sav(const char *path, long value)
{
    static uint8_t ram[RAM_SIZE];

    ram[0] = (uint8_t)value;
    ram[1] = (uint8_t)(value >> 8);
    test_write_file(path, ram, sizeof(ram));
}

static void remove_files(void)
{
    remove(ROM);
    remove(STATE);
    remove(SAV);
    remove(BACKUP);
    remove(PROBE);
}

/* Loads `rom` as the program does, or nothing for NULL, and runs the loop on
 * `steps`, which end it with a quit. Returns whether battery saves are still
 * on at the end. */
static bool play(const char *rom, int save, const Step *steps, size_t count)
{
    Options options = {
        .rom = rom, .scale = 1, .palette = PALETTE_GRAY, .save = save
    };
    Game game = { 0 };
    Audio audio = { 0 };

    machine = emulator_create();
    assert(machine != NULL);
    if (rom != NULL) {
        assert(load_game(machine, &game, rom, &options, NULL));
    }

    script = steps;
    script_length = count;
    script_next = 0;
    turn = 0;
    turn_started = false;
    messages = 0;
    last_message[0] = '\0';

    assert(run(machine, &options, &audio, &game, NULL) == 0);
    assert(script_next == script_length);

    emulator_destroy(machine);
    return game.saving;
}

#define PLAY(rom, save, steps) \
    play(rom, save, steps, sizeof(steps) / sizeof((steps)[0]))

static void test_load_goes_back_to_the_save(void)
{
    const Step steps[] = {
        { 2, down(SDLK_F5) },
        { 5, down(SDLK_F8) },
        { 6, quit() },
    };
    write_rom(ROM, NO_BATTERY);
    PLAY(ROM, 1, steps);
    assert(messages == 0);
    assert(cycles_before[5] > cycles_before[2]);
    assert(cycles_after[5] == cycles_before[2]);
    assert(!exists(SAV) && !exists(BACKUP));
    remove_files();
}

/* The release of a key and the repeats of one held down do nothing. */
static void test_repeats_and_releases_are_ignored(void)
{
    SDL_Event save_again = down(SDLK_F5);
    SDL_Event load_again = down(SDLK_F8);
    save_again.key.repeat = 1;
    load_again.key.repeat = 1;

    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, save_again },
        { 3, key(SDL_KEYUP, SDLK_F5) },
        { 4, load_again },
        { 4, key(SDL_KEYUP, SDLK_F8) },
        { 5, down(SDLK_F8) },
        { 6, quit() },
    };
    write_rom(ROM, NO_BATTERY);
    PLAY(ROM, 1, steps);
    assert(cycles_after[4] == cycles_before[4]);
    assert(cycles_after[5] == cycles_before[1]);
    remove_files();
}

static void test_load_without_a_state_says_so(void)
{
    const Step steps[] = {
        { 2, down(SDLK_F8) },
        { 3, quit() },
    };
    write_rom(ROM, BATTERY);
    assert(PLAY(ROM, 1, steps));
    assert(messages == 1);
    assert(strstr(last_message, "no save state yet") != NULL);
    assert(cycles_after[2] == cycles_before[2]);
    assert(progress_in(SAV) > progress_before[2]);
    assert(!exists(STATE) && !exists(BACKUP));
    remove_files();
}

/* An undefined opcode does not close the window: the player is told once, not
 * again after a pause, and the machine goes on. */
static void test_locked_cpu_is_told_once(void)
{
    static uint8_t rom[0x8000];
    const Step steps[] = {
        { 3, down(SDLK_p) },
        { 5, down(SDLK_p) },
        { 8, quit() },
    };

    memset(rom, 0, sizeof(rom));
    rom[0x100] = 0xD3;
    test_write_file(ROM, rom, sizeof(rom));
    PLAY(ROM, 1, steps);
    assert(messages == 1);
    assert(strstr(last_message, "undefined opcode 0xD3 at PC=0x0100") != NULL);
    assert(cycles_before[7] - cycles_before[6] == 70224);
    remove_files();
}

static void test_keys_do_nothing_without_a_game(void)
{
    const Step steps[] = {
        { 0, down(SDLK_F5) },
        { 1, down(SDLK_F8) },
        { 2, quit() },
    };
    PLAY(NULL, 1, steps);
    assert(messages == 0);
}

static void test_keys_work_while_paused(void)
{
    const Step steps[] = {
        { 1, down(SDLK_p) },
        { 2, down(SDLK_F5) },
        { 3, down(SDLK_p) },
        { 5, down(SDLK_p) },
        { 6, down(SDLK_F8) },
        { 8, quit() },
    };
    write_rom(ROM, NO_BATTERY);
    PLAY(ROM, 1, steps);
    assert(cycles_before[6] > cycles_before[2]);
    assert(cycles_after[6] == cycles_before[2]);
    assert(cycles_after[7] == cycles_before[2]);   /* still paused */
    remove_files();
}

/*
 * "./././game.gb" is the same file under a name too long for its states. Windows
 * opens no file by a name of more than 260 characters, so a game never gets
 * that far there.
 */
#ifndef _WIN32
static void test_path_too_long_is_reported(void)
{
    static char rom[SAVE_PATH_CAPACITY + sizeof(ROM)];
    size_t length = 0;
    while (length + 2 < SAVE_PATH_CAPACITY) {
        memcpy(rom + length, "./", 2);
        length += 2;
    }
    memcpy(rom + length, ROM, sizeof(ROM));

    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 2, down(SDLK_F8) },
        { 3, quit() },
    };
    write_rom(ROM, NO_BATTERY);
    PLAY(rom, 1, steps);
    assert(messages == 2);
    assert(strstr(last_message, "too long") != NULL);
    assert(cycles_after[2] == cycles_before[2]);
    assert(!exists(STATE));
    remove_files();
}
#endif

/* Trying a state again and again must not push the newest progress out of
 * the backup. An older backup is replaced. */
static void test_newest_progress_is_kept_in_the_backup(void)
{
    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 4, down(SDLK_F8) },
        { 6, down(SDLK_F8) },
        { 8, down(SDLK_F8) },
        { 9, quit() },
    };
    write_rom(ROM, BATTERY);
    write_sav(BACKUP, 1);
    assert(PLAY(ROM, 1, steps));
    assert(messages == 0);
    assert(progress_before[4] > progress_before[1]);
    assert(progress_before[6] != progress_before[4]);

    /* Both files are there as soon as the load is done. */
    assert(sav_after[4] == progress_before[1]);
    assert(backup_after[4] == progress_before[4]);
    assert(backup_after[6] == progress_before[4]);
    assert(backup_after[8] == progress_before[4]);
    assert(progress_in(BACKUP) == progress_before[4]);
    remove_files();
}

static SDL_Event drop(const char *path)
{
    SDL_Event event = { .drop = { .type = SDL_DROPFILE } };
    event.drop.file = SDL_strdup(path);    /* the loop frees it */
    assert(event.drop.file != NULL);
    return event;
}

static void test_loading_the_game_again_makes_a_new_backup(void)
{
    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, down(SDLK_F8) },
        { 5, drop(ROM) },
        { 8, down(SDLK_F8) },
        { 9, quit() },
    };
    write_rom(ROM, BATTERY);
    assert(PLAY(ROM, 1, steps));
    assert(messages == 0);
    assert(progress_before[8] != progress_before[3]);
    assert(backup_after[8] == progress_before[8]);
    remove_files();
}

static void damage_the_state(unsigned which)
{
    static const uint8_t junk[] = "not a save state";

    if (which == 3) {
        test_write_file(STATE, junk, sizeof(junk));
    }
}

static void test_damaged_state_changes_nothing(void)
{
    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, down(SDLK_F8) },
        { 4, quit() },
    };
    write_rom(ROM, BATTERY);
    write_sav(BACKUP, 1);
    before_turn = damage_the_state;
    assert(PLAY(ROM, 1, steps));
    before_turn = NULL;
    assert(messages == 1);
    assert(cycles_after[3] == cycles_before[3]);
    assert(sav_after[3] == progress_before[3]);
    assert(backup_after[3] == 1);
    remove_files();
}

static void test_no_save_leaves_the_battery_save_alone(void)
{
    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, down(SDLK_F8) },
        { 4, quit() },
    };
    write_rom(ROM, BATTERY);
    write_sav(SAV, 1);
    assert(!PLAY(ROM, 0, steps));
    assert(messages == 0);
    assert(cycles_after[3] == cycles_before[1]);
    assert(progress_in(SAV) == 1);
    assert(!exists(BACKUP));
    remove_files();
}

static void refuse_the_battery_at_turn_3(unsigned which)
{
    battery_fails = which == 3;
}

/* Without a fresh battery save there would be nothing to back up. */
static void test_no_load_when_the_battery_cannot_be_written(void)
{
    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, down(SDLK_F8) },
        { 4, quit() },
    };
    write_rom(ROM, BATTERY);
    before_turn = refuse_the_battery_at_turn_3;
    assert(PLAY(ROM, 1, steps));
    before_turn = NULL;
    assert(messages == 1);
    assert(strstr(last_message, SAV) != NULL);
    assert(cycles_after[3] == cycles_before[3]);
    assert(!exists(BACKUP));
    remove_files();
}

static void test_failed_backup_stops_battery_saves(void)
{
    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, down(SDLK_F8) },
        { 6, down(SDLK_F8) },
        { 8, quit() },
    };
    write_rom(ROM, BATTERY);
    rename_fails = true;
    assert(!PLAY(ROM, 1, steps));
    rename_fails = false;
    assert(messages == 1);
    assert(strstr(last_message, BACKUP) != NULL);
    assert(cycles_after[3] == cycles_before[1]);   /* the state did load */
    assert(progress_in(SAV) == progress_before[3]);
    assert(!exists(BACKUP));
    remove_files();
}

/* A name with room for ".sav" and ".state" but not for ".sav.bak". */
#ifndef _WIN32
static void test_no_room_for_the_backup_name_stops_battery_saves(void)
{
    static char rom[SAVE_PATH_CAPACITY + sizeof(ROM)];
    const size_t stem = SAVE_PATH_CAPACITY - sizeof(".state") - 1;
    const size_t prefix = stem - (sizeof(ROM) - sizeof(".gb"));

    for (size_t i = 0; i < prefix; i += 2) {
        memcpy(rom + i, "./", 2);
    }
    assert(prefix % 2 == 0);
    memcpy(rom + prefix, ROM, sizeof(ROM));

    const Step steps[] = {
        { 1, down(SDLK_F5) },
        { 3, down(SDLK_F8) },
        { 4, quit() },
    };
    write_rom(ROM, BATTERY);
    assert(!PLAY(rom, 1, steps));
    assert(messages == 1);
    assert(strstr(last_message, "too long") != NULL);
    assert(progress_in(SAV) == progress_before[3]);
    assert(!exists(BACKUP));
    remove_files();
}
#endif

int main(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    assert(SDL_Init(SDL_INIT_VIDEO) == 0);
    remove_files();

    test_load_goes_back_to_the_save();
    test_repeats_and_releases_are_ignored();
    test_load_without_a_state_says_so();
    test_locked_cpu_is_told_once();
    test_keys_do_nothing_without_a_game();
    test_keys_work_while_paused();
#ifndef _WIN32
    test_path_too_long_is_reported();
    test_no_room_for_the_backup_name_stops_battery_saves();
#endif
    test_newest_progress_is_kept_in_the_backup();
    test_loading_the_game_again_makes_a_new_backup();
    test_damaged_state_changes_nothing();
    test_no_save_leaves_the_battery_save_alone();
    test_no_load_when_the_battery_cannot_be_written();
    test_failed_backup_stops_battery_saves();

    SDL_Quit();
    puts("SDL save state tests passed!");
    return 0;
}
