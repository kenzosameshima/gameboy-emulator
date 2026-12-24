/*
 * The frame_dump tool's loop: how many frames it runs and which buttons it
 * holds in each, with the LCD on and off. The tool's own main() runs here,
 * with its calls into the emulator watched.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    MAX_RUNS = 16
};

static const char *rom_path = "test_frame_dump_rom.gb";
static const char *picture_path = "test_frame_dump_picture.raw";

/* The buttons held in each frame that was run. */
static uint8_t held_in[MAX_RUNS];
static size_t runs;
static uint8_t held;

static void watched_set_buttons(Emulator *emulator, uint8_t pressed)
{
    held = pressed;
    emulator_set_buttons(emulator, pressed);
}

/* Fails, rather than hangs, when the tool does not stop by itself. */
static EmulatorStatus watched_run_frame(Emulator *emulator)
{
    assert(runs < MAX_RUNS);
    held_in[runs++] = held;
    return emulator_run_frame(emulator);
}

int frame_dump_main(int argc, char **argv);

#define main frame_dump_main
#define emulator_set_buttons watched_set_buttons
#define emulator_run_frame watched_run_frame
#include "../tools/frame_dump.c"
#undef emulator_run_frame
#undef emulator_set_buttons
#undef main

static void write_rom(const uint8_t *code, size_t size)
{
    static uint8_t rom[ROM_SIZE];

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x0100, code, size);
    test_write_file(rom_path, rom, sizeof(rom));
}

/* Runs the tool for six frames with A held from frame 2 up to frame 4. */
static void dump_six_frames(void)
{
    char name[] = "frame_dump";
    char rom[64];
    char picture[64];
    char frames[] = "6";
    char scale[] = "1";
    char press[] = "--press";
    char press_a[] = "a@2-4";
    char *arguments[] = {
        name, rom, picture, frames, scale, press, press_a, NULL
    };

    snprintf(rom, sizeof(rom), "%s", rom_path);
    snprintf(picture, sizeof(picture), "%s", picture_path);
    runs = 0;
    held = 0;
    assert(frame_dump_main(7, arguments) == 0);
    assert(remove(picture_path) == 0);
}

static void check_six_frames(void)
{
    dump_six_frames();
    assert(runs == 6);
    for (size_t i = 0; i < runs; i++) {
        assert(held_in[i] == (i == 2 || i == 3 ? EMULATOR_BUTTON_A : 0));
    }
}

static void test_lcd_on(void)
{
    const uint8_t code[] = { 0x18, 0xFE };   /* JR -2 */

    write_rom(code, sizeof(code));
    check_six_frames();
}

/*
 * What gbmicrotest's toggle_lcdc.gb ends in. No frame is ever completed, so
 * emulator_frame_count() stands still and must not be what ends the loop.
 */
static void test_lcd_off(void)
{
    const uint8_t code[] = {
        0xAF,           /* XOR A */
        0xE0, 0x40,     /* LDH (40),A: LCD off */
        0x18, 0xFE      /* JR -2 */
    };

    write_rom(code, sizeof(code));
    check_six_frames();
}

/* A CPU that stopped for good ends the run: the picture stays as it is. */
static void test_stalled_cpu(void)
{
    const uint8_t code[] = { 0x76 };         /* HALT with IE = 0 */

    write_rom(code, sizeof(code));
    dump_six_frames();
    assert(runs == 1);
}

static void test_locked_cpu(void)
{
    const uint8_t code[] = { 0xFD };         /* undefined */

    write_rom(code, sizeof(code));
    dump_six_frames();
    assert(runs == 1);
}

int main(void)
{
    test_lcd_on();
    test_stalled_cpu();
    test_locked_cpu();
    test_lcd_off();

    assert(remove(rom_path) == 0);

    printf("Frame dump tests passed!\n");

    return 0;
}
