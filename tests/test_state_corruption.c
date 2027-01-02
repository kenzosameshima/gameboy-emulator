/*
 * Save state files that were damaged, or made to do harm. The checksum stops
 * the first kind, so these files have a correct one: every load gets as far
 * as the fields. A file must be refused without changing the machine, or give
 * a machine that runs and can be saved again. The sanitizer builds report an
 * index out of range or undefined behaviour on the way, and a run that never
 * ended would hang the test.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>
#include <state_io.h>

#include "test_util.h"

enum {
    HEADER_SIZE = 29,
    MODEL_OFFSET = 24,
    CRC_OFFSET = 25,
    MAX_STATE_SIZE = 0x40000,

    /* The registers of every component but the cartridge come first, as far
     * as the 32nd write in the PPU's log; the rest of the log is the same
     * again, then come the PPU's memories. See "Save states" in README.md. */
    REGISTERS_SIZE = 362,

    /* SVBK and FF72-FF75, ahead of the work RAM. */
    MEMORY_AT = 64306,
    MEMORY_REGISTERS_SIZE = 5,

    /* Double speed, and whether a switch is armed. */
    SPEED_AT = 97206,

    /* Source, destination, length, transfer, request, HBlank seen. */
    HDMA_AT = 97208,
    HDMA_SIZE = 8,

    CARTRIDGE_OFFSET = 97216,
    /* The most: the MBC7. A HuC3 has 10 bytes of registers and then its
     * memory, whose bytes are all alike but one. */
    CARTRIDGE_REGISTERS_SIZE = 23,
    MBC7_SIZE = 23,

    ROM_SIZE = 0x200,
    ROUNDS = 250
};

static const char *rom_path = "test_state_corruption_rom.gb";
static const char *state_path = "test_state_corruption.state";

static uint8_t good[MAX_STATE_SIZE];
static uint8_t bad[MAX_STATE_SIZE];

/* What the machine is in now, as a save of it. */
static uint8_t current[MAX_STATE_SIZE];

static size_t state_size;

/* xorshift32, so that every run tests the same files. */
static uint32_t next_random(void)
{
    static uint32_t state = 0x2545F491;

    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;

    return state;
}

static size_t read_state(const char *path, uint8_t *data)
{
    FILE *file = fopen(path, "rb");

    assert(file != NULL);

    size_t size = fread(data, 1, MAX_STATE_SIZE, file);

    assert(size < MAX_STATE_SIZE);
    assert(fclose(file) == 0);

    return size;
}

/* Saves the machine. The old file goes first: replacing one makes some file
 * systems flush it to the disk, thousands of times here. */
static void capture(Emulator *emulator, uint8_t *data)
{
    remove(state_path);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    state_size = read_state(state_path, data);
}

/*
 * A program that uses what the state holds: sprites, a window, sound on all
 * channels, a timer interrupt, DMA, cartridge RAM and bank switches.
 */
static void write_rom(uint8_t type)
{
    static uint8_t rom[ROM_SIZE];
    static const uint8_t entry[] = { 0xC3, 0x50, 0x01 };
    static const uint8_t code[] = {
        0x31, 0xFE, 0xFF,
        0x3E, 0x05, 0xE0, 0x07, 0xE0, 0xFF,     /* TAC; IE = VBlank, timer */
        0x3E, 0xF7, 0xE0, 0x40,                 /* LCDC: everything on */
        0x3E, 0x0A, 0xEA, 0x00, 0x00,
        0x3E, 0xF3, 0xE0, 0x12, 0xE0, 0x17, 0xE0, 0x21,
        0x3E, 0x80, 0xE0, 0x1A,
        /* loop: */
        0x3E, 0x87, 0xE0, 0x14, 0xE0, 0x19, 0xE0, 0x1E, 0xE0, 0x23,
        0x04, 0x78, 0xE0, 0x4B, 0xE0, 0x43,     /* WX = SCX = INC B */
        0xEA, 0x00, 0x21, 0xEA, 0x00, 0x40,
        0xEA, 0x00, 0xA0, 0xFA, 0x00, 0x41,
        0x3E, 0x81, 0xE0, 0x02,
        0x3E, 0x80, 0xE0, 0x46,
        0xF0, 0x00, 0xFB, 0x76, 0x00,
        0x18, 0xD5
    };

    memset(rom, 0, sizeof(rom));

    for (size_t vector = 0x40; vector <= 0x60; vector += 8) {
        rom[vector] = 0xD9;
    }

    memcpy(rom + 0x0100, entry, sizeof(entry));
    memcpy(rom + 0x0150, code, sizeof(code));
    rom[0x0147] = type;
    rom[0x0149] = type == 0x00 ? 0 : 0x03;
    test_write_file(rom_path, rom, sizeof(rom));
}

/* Loads `bad` with its checksum put right. */
static EmulatorStatus load_bad(Emulator *emulator)
{
    uint32_t crc = state_crc32(bad + HEADER_SIZE, state_size - HEADER_SIZE);

    for (unsigned i = 0; i < 4; i++) {
        bad[CRC_OFFSET + i] = (uint8_t)(crc >> (8 * i));
    }

    remove(state_path);
    test_write_file(state_path, bad, state_size);

    return emulator_load_state(emulator, state_path);
}

/* The two things that may happen. Returns whether the state was loaded. */
static bool try_bad(Emulator *emulator, unsigned frames)
{
    static uint8_t after[MAX_STATE_SIZE];

    EmulatorStatus status = load_bad(emulator);

    if (status != EMULATOR_OK) {
        assert(status == EMULATOR_ERROR_STATE_INVALID);
        capture(emulator, after);
        assert(memcmp(current, after, state_size) == 0);

        return false;
    }

    for (unsigned frame = 0; frame < frames; frame++) {
        /* It may well run into an undefined opcode, or halt for good. */
        (void)emulator_run_frame(emulator);
    }

    const uint16_t *pixels = emulator_framebuffer(emulator);

    for (size_t i = 0; i < EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT;
         i++) {
        assert(pixels[i] <= 3);
    }

    /* A machine that broke its own rules could not be saved. */
    capture(emulator, current);

    return true;
}

static void test_random_damage(uint8_t type)
{
    unsigned loaded = 0;
    unsigned refused = 0;

    write_rom(type);

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_DMG);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    emulator_set_audio_sample_rate(emulator, 48000);

    for (unsigned round = 0; round < ROUNDS; round++) {
        if (round % 50 == 0) {
            /* A new place to start from, in the middle of a line. */
            assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
            assert(emulator_run_cycles(emulator, 100000 + round * 1237) ==
                   EMULATOR_OK);
            capture(emulator, good);
            memcpy(current, good, state_size);
        }

        memcpy(bad, good, state_size);

        /* Mostly the registers, which are few among the memories. */
        size_t payload = state_size - HEADER_SIZE;
        unsigned changes = 1 + next_random() % 3;

        for (unsigned i = 0; i < changes; i++) {
            uint32_t pick = next_random() % 8;
            size_t at = next_random() % payload;

            if (pick < 6) {
                at = next_random() % REGISTERS_SIZE;
            } else if (pick < 7 && payload > CARTRIDGE_OFFSET) {
                at = CARTRIDGE_OFFSET +
                     next_random() % CARTRIDGE_REGISTERS_SIZE;
            }

            uint8_t value = (uint8_t)next_random();

            /* Small numbers and single bits are the likelier to get past the
             * checks and be wrong in a smaller way. */
            if (next_random() % 2 == 0) {
                value = (uint8_t)(bad[HEADER_SIZE + at] ^ (1u << (value % 8)));
            }

            bad[HEADER_SIZE + at] = value;
        }

        if (try_bad(emulator, 2)) {
            loaded++;
        } else {
            refused++;
        }
    }

    /* The files must not all have gone one way. */
    assert(loaded > ROUNDS / 10 && refused > ROUNDS / 10);
    emulator_destroy(emulator);
}

/* Every byte of the registers, at the values that break limits. */
static void test_extreme_registers(void)
{
    static const uint8_t values[] = { 0x00, 0x7F, 0xFF };

    write_rom(0x00);

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(emulator_run_cycles(emulator, 123456) == EMULATOR_OK);
    capture(emulator, good);
    memcpy(current, good, state_size);

    for (size_t at = 0; at < REGISTERS_SIZE + MEMORY_REGISTERS_SIZE; at++) {
        size_t offset = at < REGISTERS_SIZE
            ? at : MEMORY_AT + (at - REGISTERS_SIZE);

        for (size_t i = 0; i < sizeof(values); i++) {
            memcpy(bad, good, state_size);
            bad[HEADER_SIZE + offset] = values[i];
            (void)try_bad(emulator, 1);
        }
    }

    emulator_destroy(emulator);
}

/* Offsets in the payload; see "File format" in README.md. */
enum {
    CPU_AT = 8,
    SPEED_WAIT_AT = 29,
    OPCODE_FETCHED_AT = 31,
    INTERRUPTS_AT = 33,
    TIMER_AT = 36,
    SERIAL_AT = 46,
    JOYPAD_AT = 50,
    DMA_AT = 52,
    APU_AT = 58,
    CHANNEL_AT = 101,
    CHANNEL_SIZE = 20,
    PPU_AT = 181,
    VBK_AT = 214,
    BCPS_AT = 215,
    OCPS_AT = 216,
    OPRI_AT = 217,
    UNSIGNED_BYTE_AT = 218,
    WINDOW_REACHED_AT = 219,
    WINDOW_CARRIED_AT = 220,
    LYC_MATCH_AT = 221,
    LYC_WAITING_AT = 222,
    HBLANK_INTERRUPT_DOT_AT = 223,
    LOG_AT = 233,
    LOG_ENTRIES = 115,
    OAM_EXTRA_AT = 17238,
    SCANNED_SPRITES_AT = 17342,
    FRAMEBUFFER_AT = 17473,
    PIXELS = EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT,
    LAST_PIXEL_AT = FRAMEBUFFER_AT + 2 * (PIXELS - 1),
    OAM_HOLDS_AT = FRAMEBUFFER_AT + 2 * PIXELS,
    OAM_HOLDS = 188
};

/* Values just past a limit, and pairs of values that do not go together. */
typedef struct BadField {
    const char *name;
    size_t at;
    uint8_t value;
    size_t also_at;         /* 0 for none */
    uint8_t also_value;
} BadField;

/* Every one must be refused: the machine need not fail at once if it is not,
 * so running it would not show that a check is missing. */
static void assert_all_refused(
    uint8_t type,
    const BadField *fields,
    size_t count
)
{
    write_rom(type);

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_DMG);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(emulator_run_cycles(emulator, 123456) == EMULATOR_OK);
    capture(emulator, good);

    for (size_t i = 0; i < count; i++) {
        const BadField *field = &fields[i];

        memcpy(bad, good, state_size);
        bad[HEADER_SIZE + field->at] = field->value;

        if (field->also_at != 0) {
            bad[HEADER_SIZE + field->also_at] = field->also_value;
        }

        if (load_bad(emulator) != EMULATOR_ERROR_STATE_INVALID) {
            fprintf(stderr, "type %02X: a bad %s was loaded\n", type,
                    field->name);
            assert(false);
        }
    }

    emulator_destroy(emulator);
}

static void test_every_limit(void)
{
    static const BadField machine[] = {
        { "halted", CPU_AT + 12, 2, 0, 0 },
        { "halt_bug", CPU_AT + 13, 2, 0, 0 },
        { "stopped", CPU_AT + 14, 2, 0, 0 },
        { "ime", CPU_AT + 15, 2, 0, 0 },
        { "ime_enable_delay", CPU_AT + 16, 3, 0, 0 },
        { "step_status", CPU_AT + 17, 6, 0, 0 },
        { "interrupt_flag", INTERRUPTS_AT, 0x20, 0, 0 },
        { "late", INTERRUPTS_AT + 2, 0x20, 0, 0 },
        { "tac", TIMER_AT + 4, 8, 0, 0 },
        { "reload_pending", TIMER_AT + 5, 2, TIMER_AT + 6, 1 },
        { "reload_delay", TIMER_AT + 5, 1, TIMER_AT + 6, 5 },
        { "reload without a delay", TIMER_AT + 5, 1, TIMER_AT + 6, 0 },
        { "delay without a reload", TIMER_AT + 5, 0, TIMER_AT + 6, 1 },
        { "reload_hold", TIMER_AT + 7, 5, 0, 0 },
        { "sc", SERIAL_AT + 1, 0x02, 0, 0 },
        { "transferring", SERIAL_AT + 2, 2, SERIAL_AT + 3, 1 },
        { "edges_remaining", SERIAL_AT + 3, 17, 0, 0 },
        { "transfer with no edges", SERIAL_AT + 2, 1, SERIAL_AT + 3, 0 },
        { "select", JOYPAD_AT, 0x40, 0, 0 },
        { "lines", JOYPAD_AT + 1, 0x10, 0, 0 },
        { "copying", DMA_AT + 1, 2, DMA_AT + 3, 0 },
        { "copied", DMA_AT + 1, 0, DMA_AT + 3, 161 },
        { "copying past the end", DMA_AT + 1, 1, DMA_AT + 3, 160 },
        { "startup", DMA_AT + 4, 3, 0, 0 },
        { "powered", APU_AT + 39, 2, 0, 0 },
        { "frame_step", APU_AT + 40, 8, 0, 0 },
        { "frame_step", APU_AT + 40, 10, 0, 0 },
        { "phase on a DMG", APU_AT + 41, 2, 0, 0 },
        { "tick_waiting on a DMG", APU_AT + 42, 1, 0, 0 },
        { "duty_high", CHANNEL_AT + 19, 2, 0, 0 },
        { "duty_high wave", CHANNEL_AT + 2 * CHANNEL_SIZE + 19, 1, 0, 0 },
        { "stat", PPU_AT + 1, 0x80, 0, 0 },
        { "ly", PPU_AT + 4, 154, 0, 0 },
        { "mode", PPU_AT + 11, 4, 0, 0 },
        { "line_dot", PPU_AT + 12, 0xC8, PPU_AT + 13, 1 },
        { "stat_line", PPU_AT + 15, 2, 0, 0 },
        { "lyc_flag", PPU_AT + 16, 2, 0, 0 },
        { "drawing_end_dot", PPU_AT + 17, 0xC8, PPU_AT + 18, 1 },
        { "lyc_flag_over", PPU_AT + 19, 2, 0, 0 },
        { "pre_draw", PPU_AT + 20, 2, 0, 0 },
        { "lcd_on_line", PPU_AT + 21, 2, 0, 0 },
        { "render_pending", PPU_AT + 22, 2, 0, 0 },
        { "oam_pulse", PPU_AT + 23, 2, 0, 0 },
        { "ly153_stage", PPU_AT + 24, 3, 0, 0 },
        /* A DMG has one bank of each, and none of the CGB's registers. */
        { "vbk on a DMG", VBK_AT, 1, 0, 0 },
        { "bcps on a DMG", BCPS_AT, 1, 0, 0 },
        { "ocps on a DMG", OCPS_AT, 1, 0, 0 },
        { "opri on a DMG", OPRI_AT, 1, 0, 0 },
        { "unsigned_tile_byte on a DMG", UNSIGNED_BYTE_AT, 1, 0, 0 },
        { "first byte behind OAM on a DMG", OAM_EXTRA_AT, 1, 0, 0 },
        { "last byte behind OAM on a DMG", OAM_EXTRA_AT + 23, 1, 0, 0 },
        { "scanned_sprites", SCANNED_SPRITES_AT, 41, 0, 0 },
        { "svbk on a DMG", MEMORY_AT, 1, 0, 0 },
        { "ff75", MEMORY_AT + 4, 0x01, 0, 0 },
        { "double speed on a DMG", SPEED_AT, 1, 0, 0 },
        { "armed switch on a DMG", SPEED_AT + 1, 1, 0, 0 },
        { "switch on a DMG", CPU_AT + 12, 1, SPEED_WAIT_AT, 1 },
        /* Nor its VRAM DMA, which reads as after a transfer. */
        { "hdma source on a DMG", HDMA_AT, 0x10, 0, 0 },
        { "hdma destination on a DMG", HDMA_AT + 3, 0x01, 0, 0 },
        { "hdma length on a DMG", HDMA_AT + 4, 0x7E, 0, 0 },
        { "hdma transfer on a DMG", HDMA_AT + 5, 1, 0, 0 },
        { "hdma request on a DMG", HDMA_AT + 6, 2, 0, 0 },
        { "hdma in HBlank on a DMG", HDMA_AT + 7, 1, 0, 0 },
        { "window_reached", WINDOW_REACHED_AT, 2, 0, 0 },
        { "window_carried", WINDOW_CARRIED_AT, 2, 0, 0 },
        { "lyc_match", LYC_MATCH_AT, 2, 0, 0 },
        { "lyc_match without lyc_flag on a DMG", LYC_MATCH_AT, 1,
          PPU_AT + 16, 0 },
        { "lyc_flag without lyc_match on a DMG", LYC_MATCH_AT, 0,
          PPU_AT + 16, 1 },
        { "lyc_waiting on a DMG", LYC_WAITING_AT, 1, 0, 0 },
        { "hblank_interrupt_dot after the drawing's end",
          HBLANK_INTERRUPT_DOT_AT + 1, 1, PPU_AT + 18, 0 },
        { "write_count", LOG_AT, LOG_ENTRIES + 1, 0, 0 },
        { "logged dot", LOG_AT + 1, 0xC8, LOG_AT + 2, 1 },
        { "logged register", LOG_AT + 3, 8, 0, 0 },
        { "last logged register", LOG_AT + 4 * LOG_ENTRIES - 1, 8, 0,
          0 },
        { "oam_hold_count", OAM_HOLDS_AT, OAM_HOLDS + 1, 0, 0 },
        { "dot of an OAM hold", OAM_HOLDS_AT + 1, 0xC8, OAM_HOLDS_AT + 2, 1 },
        { "first pixel", FRAMEBUFFER_AT, 4, 0, 0 },
        { "last pixel", LAST_PIXEL_AT, 4, 0, 0 },
        { "high byte of a pixel", LAST_PIXEL_AT + 1, 1, 0, 0 }
    };
    static const BadField mbc1[] = {
        { "ram_enabled", CARTRIDGE_OFFSET, 2, 0, 0 },
        { "bank_low 0", CARTRIDGE_OFFSET + 1, 0, 0, 0 },
        { "bank_low", CARTRIDGE_OFFSET + 1, 0x20, 0, 0 },
        { "bank_high", CARTRIDGE_OFFSET + 2, 4, 0, 0 },
        { "banking_mode", CARTRIDGE_OFFSET + 3, 2, 0, 0 }
    };
    static const BadField mbc2[] = {
        { "ram_enabled", CARTRIDGE_OFFSET, 2, 0, 0 },
        { "rom_bank 0", CARTRIDGE_OFFSET + 1, 0, 0, 0 },
        { "rom_bank", CARTRIDGE_OFFSET + 1, 0x10, 0, 0 }
    };
    static const BadField mbc3[] = {
        { "ram_and_clock_enabled", CARTRIDGE_OFFSET, 2, 0, 0 },
        { "rom_bank 0", CARTRIDGE_OFFSET + 1, 0, 0, 0 },
        { "rom_bank", CARTRIDGE_OFFSET + 1, 0x80, 0, 0 },
        { "subsecond_cycles", CARTRIDGE_OFFSET + 6, 0x40, 0, 0 },
        { "seconds", CARTRIDGE_OFFSET + 8, 0x40, 0, 0 },
        { "minutes", CARTRIDGE_OFFSET + 9, 0x40, 0, 0 },
        { "hours", CARTRIDGE_OFFSET + 10, 0x20, 0, 0 },
        { "days", CARTRIDGE_OFFSET + 12, 2, 0, 0 },
        { "halted", CARTRIDGE_OFFSET + 13, 2, 0, 0 },
        { "day_carry", CARTRIDGE_OFFSET + 14, 2, 0, 0 },
        { "latched seconds", CARTRIDGE_OFFSET + 15, 0x40, 0, 0 }
    };
    static const BadField mbc5[] = {
        { "ram_enabled", CARTRIDGE_OFFSET, 2, 0, 0 },
        { "rom_bank", CARTRIDGE_OFFSET + 2, 2, 0, 0 },
        { "ram_bank", CARTRIDGE_OFFSET + 3, 0x10, 0, 0 }
    };
    static const BadField huc1[] = {
        { "infrared_selected", CARTRIDGE_OFFSET, 2, 0, 0 },
        { "rom_bank", CARTRIDGE_OFFSET + 1, 0x40, 0, 0 },
        { "ram_bank", CARTRIDGE_OFFSET + 2, 8, 0, 0 },
        { "infrared_led", CARTRIDGE_OFFSET + 3, 2, 0, 0 }
    };
    static const BadField huc3[] = {
        { "select", CARTRIDGE_OFFSET, 0x10, 0, 0 },
        { "rom_bank", CARTRIDGE_OFFSET + 1, 0x80, 0, 0 },
        { "ram_bank", CARTRIDGE_OFFSET + 2, 0x10, 0, 0 },
        { "command", CARTRIDGE_OFFSET + 3, 0x80, 0, 0 },
        { "answer", CARTRIDGE_OFFSET + 4, 0x10, 0, 0 },
        /* A minute is 0F000000 cycles. */
        { "minute_cycles", CARTRIDGE_OFFSET + 9, 0x0F, 0, 0 },
        { "tone_armed", CARTRIDGE_OFFSET + 10, 2, 0, 0 },
        { "tone_requested", CARTRIDGE_OFFSET + 11, 2, 0, 0 },
        { "first of the memory", CARTRIDGE_OFFSET + 12, 0x10, 0, 0 },
        { "07 of the memory", CARTRIDGE_OFFSET + 19, 2, 0, 0 },
        { "last of the memory", CARTRIDGE_OFFSET + 267, 0x10, 0, 0 }
    };

    assert_all_refused(0x00, machine, sizeof(machine) / sizeof(machine[0]));
    assert_all_refused(0x03, mbc1, sizeof(mbc1) / sizeof(mbc1[0]));
    assert_all_refused(0x06, mbc2, sizeof(mbc2) / sizeof(mbc2[0]));
    assert_all_refused(0x10, mbc3, sizeof(mbc3) / sizeof(mbc3[0]));
    assert_all_refused(0x1B, mbc5, sizeof(mbc5) / sizeof(mbc5[0]));
    assert_all_refused(0xFF, huc1, sizeof(huc1) / sizeof(huc1[0]));
    assert_all_refused(0xFE, huc3, sizeof(huc3) / sizeof(huc3[0]));

    /* The channels: pulse, pulse, wave and noise. */
    for (size_t channel = 0; channel < 4; channel++) {
        size_t base = CHANNEL_AT + channel * CHANNEL_SIZE;
        bool wave = channel == 2;
        const BadField fields[] = {
            { "enabled", base, 2, 0, 0 },
            { "length", base + 1, wave ? 1 : 65, base + 2, wave ? 1 : 0 },
            { "timer", base + 5, 0x38, base + 3, 0xFF },
            { "negative timer", base + 6, 0xFF, 0, 0 },
            { "position", base + 7, wave ? 32 : 8, 0, 0 },
            { "volume", base + 8, 16, 0, 0 },
            { "envelope_timer", base + 9, 12, 0, 0 },
            { "lfsr", base + 11, 0x80, 0, 0 },
            { "shadow_frequency", base + 13, 8, 0, 0 },
            { "sweep_timer", base + 14, 10, 0, 0 },
            { "sweep_enabled", base + 15, 2, 0, 0 },
            { "sweep_negated", base + 16, 2, 0, 0 },
            { "wave_buffer", base + 17, 16, 0, 0 },
            { "wave_just_read", base + 18, 2, 0, 0 }
        };

        assert_all_refused(0x00, fields, sizeof(fields) / sizeof(fields[0]));
    }
}

/* A DMG's pixel is a shade, a CGB's a colour of 15 bits: the highest of each
 * is loaded as it is, and one more is refused. */
static void test_pixel_limits(void)
{
    static const struct {
        EmulatorModel model;
        uint16_t highest;
    } consoles[] = {
        { EMULATOR_MODEL_DMG, 3 },
        { EMULATOR_MODEL_CGB, 0x7FFF }
    };

    write_rom(0x00);

    for (size_t i = 0; i < sizeof(consoles) / sizeof(consoles[0]); i++) {
        Emulator *emulator = emulator_create();

        assert(emulator != NULL);
        emulator_set_model(emulator, consoles[i].model);
        assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
        assert(emulator_run_cycles(emulator, 123456) == EMULATOR_OK);
        capture(emulator, good);

        uint16_t highest = consoles[i].highest;
        uint16_t over = (uint16_t)(highest + 1);
        static const size_t places[] = { 0, PIXELS - 1 };

        for (size_t p = 0; p < 2; p++) {
            size_t at = HEADER_SIZE + FRAMEBUFFER_AT + 2 * places[p];

            memcpy(bad, good, state_size);
            bad[at] = (uint8_t)over;
            bad[at + 1] = (uint8_t)(over >> 8);
            assert(load_bad(emulator) == EMULATOR_ERROR_STATE_INVALID);

            bad[at] = (uint8_t)highest;
            bad[at + 1] = (uint8_t)(highest >> 8);
            assert(load_bad(emulator) == EMULATOR_OK);
            assert(emulator_framebuffer(emulator)[places[p]] == highest);
        }

        emulator_destroy(emulator);
    }
}

/* The longest period, 8, and the step that a trigger can add to it. */
static void test_step_timer_limits(void)
{
    static const size_t timers[] = { CHANNEL_AT + 9, CHANNEL_AT + 14 };

    write_rom(0x00);

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    capture(emulator, good);

    for (size_t i = 0; i < 2; i++) {
        memcpy(bad, good, state_size);
        bad[HEADER_SIZE + timers[i]] = 9;
        assert(load_bad(emulator) == EMULATOR_OK);
    }

    emulator_destroy(emulator);
}

/* A bank number is loaded only up to the banks the machine can select, and
 * the other registers hold only the bits that can be written. */
static void test_register_limits(void)
{
    static const struct {
        EmulatorModel model;
        uint8_t cgb_flag;
        uint8_t vbk;                /* the highest that each may hold */
        uint8_t svbk;
        uint8_t palette_index;
        uint8_t opri;
        uint8_t speed;              /* the speed, and the armed switch */
        uint8_t sc;
        uint8_t window_carried;     /* only a DMG has one */
        uint8_t lyc_waiting;        /* only a CGB does */
    } consoles[] = {
        { EMULATOR_MODEL_DMG, 0x80, 0, 0, 0x00, 0, 0, 0x81, 1, 0 },
        { EMULATOR_MODEL_CGB, 0x00, 0, 0, 0xBF, 0, 0, 0x81, 0, 1 },
        { EMULATOR_MODEL_CGB, 0x80, 1, 7, 0xBF, 1, 1, 0x83, 0, 1 }
    };

    for (size_t i = 0; i < sizeof(consoles) / sizeof(consoles[0]); i++) {
        static uint8_t rom[ROM_SIZE];
        const struct {
            size_t at;
            uint8_t highest;
        } fields[] = {
            { VBK_AT, consoles[i].vbk },
            { BCPS_AT, consoles[i].palette_index },
            { OCPS_AT, consoles[i].palette_index },
            { OPRI_AT, consoles[i].opri },
            { WINDOW_CARRIED_AT, consoles[i].window_carried },
            { LYC_WAITING_AT, consoles[i].lyc_waiting },
            { MEMORY_AT, consoles[i].svbk },
            { MEMORY_AT + 4, 0x70 },
            { SPEED_AT, consoles[i].speed },
            { SPEED_AT + 1, consoles[i].speed },
            { APU_AT + 41, 3 },                     /* phase */
            { APU_AT + 42, consoles[i].speed },     /* tick_waiting */
            { OPCODE_FETCHED_AT, consoles[i].speed },
            { SERIAL_AT + 1, consoles[i].sc }
        };

        rom[0x0100] = 0x18;
        rom[0x0101] = 0xFE;
        rom[0x0143] = consoles[i].cgb_flag;
        test_write_file(rom_path, rom, sizeof(rom));

        Emulator *emulator = emulator_create();

        assert(emulator != NULL);
        emulator_set_model(emulator, consoles[i].model);
        assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
        capture(emulator, good);
        memcpy(current, good, state_size);

        for (size_t f = 0; f < sizeof(fields) / sizeof(fields[0]); f++) {
            memcpy(bad, good, state_size);
            bad[HEADER_SIZE + fields[f].at] = (uint8_t)(fields[f].highest + 1);
            assert(load_bad(emulator) == EMULATOR_ERROR_STATE_INVALID);
            bad[HEADER_SIZE + fields[f].at] = fields[f].highest;
            assert(load_bad(emulator) == EMULATOR_OK);
        }

        /* Bit 6 of an index is not one: it always reads 1. */
        for (size_t at = BCPS_AT; at <= OCPS_AT; at++) {
            memcpy(bad, good, state_size);
            bad[HEADER_SIZE + at] = 0x40;
            assert(load_bad(emulator) == EMULATOR_ERROR_STATE_INVALID);
        }

        emulator_destroy(emulator);
    }
}

/* The pause of a speed switch: at most 32769 M-cycles, in a CPU that waits. */
static void test_speed_switch_limits(void)
{
    static const struct {
        uint8_t halted;
        uint16_t wait;
        EmulatorStatus want;
    } pauses[] = {
        { 0, 1, EMULATOR_ERROR_STATE_INVALID },
        { 1, 32770, EMULATOR_ERROR_STATE_INVALID },
        { 1, 0, EMULATOR_OK },
        { 1, 32769, EMULATOR_OK }
    };
    static uint8_t rom[ROM_SIZE];

    rom[0x0143] = 0x80;
    test_write_file(rom_path, rom, sizeof(rom));

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_CGB);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    capture(emulator, good);

    for (size_t i = 0; i < sizeof(pauses) / sizeof(pauses[0]); i++) {
        memcpy(bad, good, state_size);
        bad[HEADER_SIZE + CPU_AT + 12] = pauses[i].halted;
        bad[HEADER_SIZE + SPEED_WAIT_AT] = (uint8_t)pauses[i].wait;
        bad[HEADER_SIZE + SPEED_WAIT_AT + 1] = (uint8_t)(pauses[i].wait >> 8);
        assert(load_bad(emulator) == pauses[i].want);
    }

    emulator_destroy(emulator);
}

/* The VRAM DMA of a CGB, in CGB mode and out of it. */
static void test_hdma_limits(void)
{
    /* Source, destination, length, transfer, request, HBlank seen. */
    static const struct {
        uint8_t bytes[HDMA_SIZE];
        bool good;
    } cases[] = {
        { { 0xF0, 0xFF, 0xF0, 0xFF, 0x7F, 0, 0, 0 }, true },
        { { 0x01, 0x00, 0x00, 0x00, 0x7F, 0, 0, 0 }, false },
        { { 0x00, 0x00, 0x08, 0x00, 0x7F, 0, 0, 0 }, false },
        { { 0x00, 0x00, 0x00, 0x00, 0x80, 0, 0, 0 }, false },
        { { 0x00, 0x00, 0x00, 0x00, 0x00, 1, 1, 1 }, true },
        { { 0x00, 0x00, 0x00, 0x00, 0x00, 2, 0, 0 }, false },
        { { 0x00, 0x00, 0x00, 0x00, 0x00, 0, 2, 0 }, true },
        { { 0x00, 0x00, 0x00, 0x00, 0x00, 0, 3, 0 }, false },
        { { 0x00, 0x00, 0x00, 0x00, 0x00, 1, 2, 0 }, false },
        { { 0x00, 0x00, 0x00, 0x00, 0x00, 1, 0, 2 }, false }
    };
    static uint8_t rom[ROM_SIZE];

    for (unsigned cgb_mode = 0; cgb_mode < 2; cgb_mode++) {
        rom[0x0143] = cgb_mode ? 0x80 : 0x00;
        test_write_file(rom_path, rom, sizeof(rom));

        Emulator *emulator = emulator_create();

        assert(emulator != NULL);
        emulator_set_model(emulator, EMULATOR_MODEL_CGB);
        assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
        capture(emulator, good);

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            bool want = cgb_mode && cases[i].good;

            memcpy(bad, good, state_size);
            memcpy(bad + HEADER_SIZE + HDMA_AT, cases[i].bytes, HDMA_SIZE);
            assert(load_bad(emulator) ==
                   (want ? EMULATOR_OK : EMULATOR_ERROR_STATE_INVALID));
        }

        emulator_destroy(emulator);
    }
}

/* The MBC7's registers, its sample and the EEPROM's pins and progress. */
static void test_mbc7_limits(void)
{
    static const struct {
        uint8_t bytes[MBC7_SIZE];
        bool good;
    } cases[] = {
#define MBC7(low, high, bank, latched, cs, phase, bits, command, busy, good) \
    { { low, high, bank, latched, 0xFF, 0xFF, 0xFF, 0xFF, cs, 1, 1, 1, 1, \
        phase, bits, (command) & 0xFF, (command) >> 8, 0xFF, 0xFF, \
        (busy) & 0xFF, (busy) >> 8 & 0xFF, (busy) >> 16 & 0xFF, 0 }, good }
        MBC7(1, 1, 0x00, 1, 0, 0, 0, 0x3FF, 0, true),
        MBC7(1, 1, 0x7F, 1, 1, 0, 0, 0x3FF, 67109, true),
        MBC7(1, 1, 0x80, 1, 0, 0, 0, 0x000, 0, false),
        MBC7(2, 1, 0x01, 1, 0, 0, 0, 0x000, 0, false),
        MBC7(1, 2, 0x01, 1, 0, 0, 0, 0x000, 0, false),
        MBC7(1, 1, 0x01, 2, 0, 0, 0, 0x000, 0, false),
        MBC7(1, 1, 0x01, 1, 2, 0, 0, 0x000, 0, false),
        MBC7(1, 1, 0x01, 1, 0, 0, 0, 0x000, 67110, false),
        /* Idle, it has taken no bits, and only then is it busy. */
        MBC7(1, 1, 0x01, 1, 1, 0, 1, 0x000, 0, false),
        MBC7(1, 1, 0x01, 1, 1, 3, 0, 0x000, 1, false),
        /* Without CS it is idle. */
        MBC7(1, 1, 0x01, 1, 0, 1, 0, 0x000, 0, false),
        /* A command holds the bits taken so far, 9 at most. */
        MBC7(1, 1, 0x01, 1, 1, 1, 9, 0x1FF, 0, true),
        MBC7(1, 1, 0x01, 1, 1, 1, 10, 0x1FF, 0, false),
        MBC7(1, 1, 0x01, 1, 1, 1, 9, 0x200, 0, false),
        MBC7(1, 1, 0x01, 1, 1, 1, 0, 0x001, 0, false),
        /* Data in and out. */
        MBC7(1, 1, 0x01, 1, 1, 2, 15, 0x17F, 0, true),
        MBC7(1, 1, 0x01, 1, 1, 2, 16, 0x17F, 0, false),
        MBC7(1, 1, 0x01, 1, 1, 3, 15, 0x3FF, 0, true),
        MBC7(1, 1, 0x01, 1, 1, 3, 16, 0x27F, 0, false),
        MBC7(1, 1, 0x01, 1, 1, 3, 0, 0x400, 0, false),
        /* Complete and done, and one phase too many. */
        MBC7(1, 1, 0x01, 1, 1, 4, 0, 0x3FF, 0, true),
        MBC7(1, 1, 0x01, 1, 1, 4, 1, 0x3FF, 0, false),
        MBC7(1, 1, 0x01, 1, 1, 5, 0, 0x3FF, 0, true),
        MBC7(1, 1, 0x01, 1, 1, 6, 0, 0x3FF, 0, false)
#undef MBC7
    };

    write_rom(0x22);

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    capture(emulator, good);
    assert(state_size == HEADER_SIZE + CARTRIDGE_OFFSET + MBC7_SIZE + 256);

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memcpy(bad, good, state_size);
        memcpy(bad + HEADER_SIZE + CARTRIDGE_OFFSET, cases[i].bytes,
               MBC7_SIZE);

        EmulatorStatus want = cases[i].good ? EMULATOR_OK
                                            : EMULATOR_ERROR_STATE_INVALID;

        if (load_bad(emulator) != want) {
            fprintf(stderr, "MBC7 case %zu\n", i);
            assert(false);
        }
    }

    emulator_destroy(emulator);
}

/* Random registers that pass the checks, then random pins: whatever a state
 * brings, the EEPROM goes on by its own rules and can be saved again. */
static void test_mbc7_damage(void)
{
    Cartridge cartridge;
    unsigned loaded = 0;

    write_rom(0x22);
    cartridge_init(&cartridge);
    assert(cartridge_load(&cartridge, rom_path, NULL) == CARTRIDGE_LOAD_OK);

    for (unsigned round = 0; round < 200000; round++) {
        uint8_t bytes[MBC7_SIZE + 256];

        for (size_t i = 0; i < sizeof(bytes); i++) {
            bytes[i] = (uint8_t)next_random();
        }

        /* Within reach of the limits, so that many get through. */
        bytes[0] = bytes[1] = 1;
        bytes[2] &= 0x7F;
        bytes[3] &= 1;

        for (size_t i = 8; i <= 12; i++) {
            bytes[i] &= 1;
        }

        bytes[13] %= 7;
        bytes[14] = bytes[14] % 4 == 0 ? 0 : bytes[14] % 18;
        bytes[16] %= 5;
        bytes[20] = bytes[21] = bytes[22] = 0;
        bytes[19] = bytes[19] % 4 == 0 ? bytes[19] : 0;

        StateIo io = state_io_reader(bytes, sizeof(bytes));

        cartridge_sync_state(&cartridge, &io);

        if (!io.ok) {
            continue;
        }

        loaded++;

        for (unsigned i = 0; i < 40; i++) {
            cartridge_write_ram(&cartridge, 0xA080,
                                (uint8_t)(next_random() | (i % 16 ? 0x80 : 0)));
            (void)cartridge_read_ram(&cartridge, 0xA080);
            cartridge_step(&cartridge, next_random() % 5000);
            io = state_io_writer(bytes, sizeof(bytes));
            cartridge_sync_state(&cartridge, &io);
            assert(io.ok && io.at == sizeof(bytes));
        }
    }

    assert(loaded > 10000);
    cartridge_destroy(&cartridge);
}

/* The model is in the header, outside the checksum: of all values only the
 * machine's own is loaded, and only the three there are can be another's. */
static void test_every_model(void)
{
    static uint8_t after[MAX_STATE_SIZE];
    static const EmulatorModel models[] = {
        EMULATOR_MODEL_DMG, EMULATOR_MODEL_CGB
    };

    write_rom(0x00);

    for (size_t i = 0; i < sizeof(models) / sizeof(models[0]); i++) {
        Emulator *emulator = emulator_create();

        assert(emulator != NULL);
        emulator_set_model(emulator, models[i]);
        assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
        assert(emulator_run_cycles(emulator, 123456) == EMULATOR_OK);
        capture(emulator, good);

        for (unsigned value = 0; value <= 0xFF; value++) {
            EmulatorStatus want = value > 2
                ? EMULATOR_ERROR_STATE_INVALID
                : EMULATOR_ERROR_STATE_WRONG_MODEL;

            if (value == good[MODEL_OFFSET]) {
                want = EMULATOR_OK;
            }

            memcpy(bad, good, state_size);
            bad[MODEL_OFFSET] = (uint8_t)value;
            assert(load_bad(emulator) == want);
            capture(emulator, after);
            assert(memcmp(good, after, state_size) == 0);
        }

        emulator_destroy(emulator);
    }
}

int main(void)
{
    test_every_model();
    test_every_limit();
    test_pixel_limits();
    test_step_timer_limits();
    test_register_limits();
    test_speed_switch_limits();
    test_hdma_limits();
    test_mbc7_limits();
    test_mbc7_damage();
    test_extreme_registers();
    test_random_damage(0x00);
    test_random_damage(0x03);
    test_random_damage(0x10);
    test_random_damage(0x1B);
    test_random_damage(0x22);
    test_random_damage(0xFF);
    test_random_damage(0xFE);

    remove(rom_path);
    remove(state_path);

    printf("Save state corruption tests passed!\n");

    return 0;
}
