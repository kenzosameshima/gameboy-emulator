/*
 * Save states through the emulator.h interface: a machine that is saved and
 * loaded into another emulator goes on exactly as the original does, whatever
 * it was in the middle of, and a file that cannot be loaded changes nothing.
 *
 * emulator_internal.h is used only to check that a test really reached the
 * moment it is about.
 */

#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L     /* truncate() */
#endif

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <unistd.h>
#endif

#include "../src/emulator_internal.h"
#include "test_util.h"

enum {
    AUDIO_RATE = 48000,
    AUDIO_FRAMES = 4096,
    SCREEN_SIZE = EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT,

    HEADER_SIZE = 29,
    MODEL_OFFSET = 24,
    ROM_ONLY_PAYLOAD_SIZE = 96461,
    SPEED_WAIT_AT = 29,         /* two bytes, then opcode_fetched and the opcode */
    PHASE_AT = 99,              /* then tick_waiting */
    VBK_AT = 214,               /* all of these are in the payload */
    BCPS_AT = 215,              /* then ocps and opri */
    PALETTES_AT = 17343,        /* the background's, then the sprites' */
    FRAMEBUFFER_AT = 17471,     /* two bytes a pixel */
    MEMORY_AT = 63551,
    SPEED_AT = 96451,           /* doubled, then armed */
    HDMA_AT = 96453,            /* source, destination, then 4 bytes */
    MAX_STATE_SIZE = 0x40000,

    ROM_SIZE = 0x10000,
    ROM_BANK = 0x4000,
    SMALL_ROM_SIZE = 0x200,
    HEADER_TYPE = 0x0147,
    HEADER_RAM_SIZE = 0x0149,
    RAM_CODE_32K = 0x03,

    TYPE_ROM_ONLY = 0x00,
    TYPE_MBC1_RAM_BATTERY = 0x03,
    TYPE_MBC2_BATTERY = 0x06,
    TYPE_MBC3_TIMER_RAM_BATTERY = 0x10,
    TYPE_MBC5_RAM_BATTERY = 0x1B,
    TYPE_MBC7 = 0x22,
    TYPE_HUC3 = 0xFE,
    TYPE_HUC1 = 0xFF
};

static const char *rom_path = "test_save_state_rom.gb";
static const char *state_path = "test_save_state.state";
static const char *other_path = "test_save_state_other.state";

typedef struct File {
    uint8_t data[MAX_STATE_SIZE];
    size_t size;
} File;

static void read_file(const char *path, File *out)
{
    FILE *file = fopen(path, "rb");

    assert(file != NULL);
    out->size = fread(out->data, 1, sizeof(out->data), file);
    assert(out->size < sizeof(out->data));
    assert(fclose(file) == 0);
}

static void truncate_file(const char *path, size_t size)
{
#ifdef _WIN32
    int file = _open(path, _O_RDWR | _O_BINARY);

    assert(file >= 0);
    assert(_chsize(file, (long)size) == 0);
    assert(_close(file) == 0);
#else
    assert(truncate(path, (off_t)size) == 0);
#endif
}

static bool same_file(const File *a, const File *b)
{
    return a->size == b->size && memcmp(a->data, b->data, a->size) == 0;
}

/* The machine's state as the bytes a save of it writes. */
static void capture(Emulator *emulator, File *out)
{
    remove(other_path);
    assert(emulator_save_state(emulator, other_path) == EMULATOR_OK);
    read_file(other_path, out);
}

/* The console that boot() starts. */
static EmulatorModel model = EMULATOR_MODEL_DMG;

static Emulator *boot(const char *path)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, model);
    assert(emulator_load_rom(emulator, path) == EMULATOR_OK);

    return emulator;
}

/* A HALT with no interrupt enabled is a machine to compare like any other. */
static void run_frame(Emulator *emulator)
{
    EmulatorStatus status = emulator_run_frame(emulator);

    assert(status == EMULATOR_OK || status == EMULATOR_STALLED);
}

/* Runs both machines and compares everything they put out on the way. */
static void assert_same_future(Emulator *a, Emulator *b, unsigned frames)
{
    static int16_t sound_a[AUDIO_FRAMES * 2];
    static int16_t sound_b[AUDIO_FRAMES * 2];
    static File state_a;
    static File state_b;

    for (unsigned i = 0; i < frames; i++) {
        run_frame(a);
        run_frame(b);

        assert(emulator_cycles(a) == emulator_cycles(b));
        assert(emulator_frame_count(a) == emulator_frame_count(b));
        assert(memcmp(emulator_framebuffer(a), emulator_framebuffer(b),
                      SCREEN_SIZE * sizeof(uint16_t)) == 0);

        size_t count = emulator_take_audio(a, sound_a, AUDIO_FRAMES);

        assert(count < AUDIO_FRAMES);
        assert(emulator_take_audio(b, sound_b, AUDIO_FRAMES) == count);
        assert(memcmp(sound_a, sound_b, count * 2 * sizeof(sound_a[0])) == 0);
    }

    capture(a, &state_a);
    capture(b, &state_b);
    assert(same_file(&state_a, &state_b));
}

/*
 * Saves `original`, loads it into an emulator that has already run something
 * else, and checks that both go on alike. A load starts a new audio sample,
 * so the original starts one there too.
 */
static void assert_round_trip(
    Emulator *original,
    const char *path,
    unsigned frames
)
{
    Emulator *copy = boot(path);

    emulator_set_audio_sample_rate(copy, AUDIO_RATE);
    run_frame(copy);
    run_frame(copy);

    assert(emulator_save_state(original, state_path) == EMULATOR_OK);
    emulator_set_audio_sample_rate(original, AUDIO_RATE);
    assert(emulator_load_state(copy, state_path) == EMULATOR_OK);
    assert_same_future(original, copy, frames);

    emulator_destroy(copy);
}

static void test_roms_go_on_alike(void)
{
    static const struct {
        const char *path;
        unsigned frames;    /* before each of the three saves */
    } roms[] = {
        { "roms/cpu_instrs.gb", 40 },
        { "roms/02-interrupts.gb", 5 },
        { "roms/mem_timing.gb", 15 },
        { "roms/dmg-acid2.gb", 3 },
        { "roms/dmg_sound/03-trigger.gb", 30 },
        { "roms/dmg_sound/09-wave read while on.gb", 30 }
    };

    for (size_t i = 0; i < sizeof(roms) / sizeof(roms[0]); i++) {
        Emulator *emulator = boot(roms[i].path);

        for (unsigned save = 0; save < 3; save++) {
            for (unsigned frame = 0; frame < roms[i].frames; frame++) {
                run_frame(emulator);
            }

            /* Not on a frame boundary. */
            EmulatorStatus status = emulator_run_cycles(emulator, 12345);

            assert(status == EMULATOR_OK || status == EMULATOR_STALLED);
            assert_round_trip(emulator, roms[i].path, 10);
        }

        emulator_destroy(emulator);
    }
}

/* ---- Generated ROMs ---- */

typedef struct SerialLog {
    uint8_t bytes[4096];
    size_t length;
} SerialLog;

static void log_serial(void *context, uint8_t byte)
{
    SerialLog *log = context;

    if (log->length < sizeof(log->bytes)) {
        log->bytes[log->length++] = byte;
    }
}

/* The CGB flag of the ROMs that write_rom() makes. */
static uint8_t rom_cgb_flag = 0x00;

/*
 * Writes a ROM with `code` at 0150, a RETI at every interrupt vector and each
 * bank's number in its first byte. A ROM without a mapper is only 512 bytes
 * long: every load works out its checksum, and some tests load thousands of
 * times.
 */
static void write_rom(uint8_t type, const uint8_t *code, size_t size)
{
    static uint8_t rom[ROM_SIZE];
    static const uint8_t entry[] = { 0xC3, 0x50, 0x01 };

    memset(rom, 0, sizeof(rom));

    for (uint8_t bank = 0; bank < ROM_SIZE / ROM_BANK; bank++) {
        rom[bank * (size_t)ROM_BANK] = bank;
    }

    for (size_t vector = 0x40; vector <= 0x60; vector += 8) {
        rom[vector] = 0xD9;
    }

    memcpy(rom + 0x0100, entry, sizeof(entry));
    assert(0x0150 + size <= SMALL_ROM_SIZE);
    memcpy(rom + 0x0150, code, size);
    rom[0x0143] = rom_cgb_flag;
    rom[HEADER_TYPE] = type;
    rom[HEADER_RAM_SIZE] = type == TYPE_ROM_ONLY ? 0 : RAM_CODE_32K;
    test_write_file(rom_path, rom,
                    type == TYPE_ROM_ONLY ? SMALL_ROM_SIZE : ROM_SIZE);
}

/* The things a machine can be in the middle of between two instructions. */
typedef enum Moment {
    MOMENT_DRAWING,
    MOMENT_LOGGED_WRITE,
    MOMENT_RENDER_PENDING,
    MOMENT_LCD_OFF,
    MOMENT_FIRST_LINE,
    MOMENT_DMA_WAITING,
    MOMENT_DMA_COPYING,
    MOMENT_HALTED,
    MOMENT_HALT_BUG,
    MOMENT_EI_PENDING,
    MOMENT_SERIAL,
    MOMENT_TIMA_RELOAD,
    MOMENT_TIMA_RELOADED,
    MOMENT_LATE_INTERRUPT,
    MOMENT_COUNT
} Moment;

static bool in_moment(const Emulator *emulator, Moment moment)
{
    switch (moment) {
        case MOMENT_DRAWING:
            return emulator->ppu.mode == PPU_MODE_DRAWING;

        case MOMENT_LOGGED_WRITE:
            return emulator->ppu.mode == PPU_MODE_DRAWING &&
                   emulator->ppu.write_count > 0;

        case MOMENT_RENDER_PENDING:
            return emulator->ppu.render_pending;

        case MOMENT_LCD_OFF:
            return (emulator->ppu.lcdc & PPU_LCDC_LCD_ENABLE) == 0;

        case MOMENT_FIRST_LINE:
            return emulator->ppu.pre_draw;

        case MOMENT_DMA_WAITING:
            return emulator->dma.startup != 0;

        case MOMENT_DMA_COPYING:
            return emulator->dma.copying && emulator->dma.copied > 0;

        case MOMENT_HALTED:
            return emulator->cpu.halted;

        case MOMENT_HALT_BUG:
            return emulator->cpu.halt_bug;

        case MOMENT_EI_PENDING:
            return emulator->cpu.ime_enable_delay != 0;

        case MOMENT_SERIAL:
            return emulator->serial.transferring &&
                   emulator->serial.edges_remaining < 16;

        case MOMENT_TIMA_RELOAD:
            return emulator->timer.reload_pending;

        case MOMENT_TIMA_RELOADED:
            return emulator->timer.reload_hold != 0;

        case MOMENT_LATE_INTERRUPT:
            return emulator->interrupts.late != 0;

        case MOMENT_COUNT:
            break;
    }

    return false;
}

/*
 * Keeps every component busy: TIMA overflows every 64 cycles, SCX and BGP are
 * written mid-line, and OAM DMA, a serial transfer and a sound start on every
 * turn of the loop, which has an EI, a HALT and the HALT bug in it.
 */
static const uint8_t busy_program[] = {
    0x31, 0xFE, 0xFF,               /* LD SP,FFFE */
    0x3E, 0xFC, 0xE0, 0x06,         /* TMA = FC */
    0x3E, 0x05, 0xE0, 0x07,         /* TAC = on, every 16 cycles */
    0x3E, 0x0F, 0xE0, 0xFF,         /* IE = VBlank, STAT, timer, serial */
    0x3E, 0x08, 0xE0, 0x41,         /* STAT interrupt on HBlank */
    /* loop: */
    0x3E, 0x81, 0xE0, 0x02,         /* start a serial transfer */
    0x3E, 0x80, 0xE0, 0x46,         /* DMA from VRAM, so the ROM stays free */
    0x3E, 0xF3, 0xE0, 0x12,         /* NR12 and NR14: trigger channel 1 */
    0x3E, 0x87, 0xE0, 0x14,
    0x04, 0x78, 0xE0, 0x43,         /* INC B; SCX = B */
    0xE0, 0x47, 0xE0, 0x01,         /* BGP = SB = B */
    0xFB, 0x00, 0x00,               /* EI; NOP; NOP */
    0x76, 0x00,                     /* HALT */
    0xF3,                           /* DI */
    0xF0, 0x0F, 0xE6, 0x04,         /* wait for a timer request ... */
    0x28, 0xFA,
    0x76, 0x0C,                     /* ... HALT; INC C runs twice */
    0x18, 0xD9                      /* JR loop */
};

/* The same with the LCD switched off and on. */
static const uint8_t lcd_program[] = {
    0x3E, 0x11, 0xE0, 0x40,         /* LCD off */
    0x06, 0x20, 0x05, 0x20, 0xFD,   /* a delay */
    0x3E, 0x91, 0xE0, 0x40,         /* LCD on */
    0x06, 0xFF, 0x05, 0x20, 0xFD,
    0x18, 0xEC
};

/*
 * Runs one machine straight through and another that is saved and loaded into
 * a different emulator after every single instruction. Whatever the state
 * misses is lost at once, so the two would come apart.
 */
static void run_with_a_save_at_every_step(
    uint8_t type,
    const uint8_t *code,
    size_t size,
    unsigned steps,
    unsigned seen[MOMENT_COUNT]
)
{
    static File expected;
    static File actual;

    write_rom(type, code, size);

    Emulator *straight = boot(rom_path);
    Emulator *current = boot(rom_path);
    Emulator *next = boot(rom_path);

    for (unsigned step = 0; step < steps; step++) {
        assert(emulator_step(straight) == EMULATOR_OK);
        assert(emulator_step(current) == EMULATOR_OK);
        /* Replacing a file makes some file systems flush it to the disk. */
        remove(state_path);
        assert(emulator_save_state(current, state_path) == EMULATOR_OK);
        assert(emulator_load_state(next, state_path) == EMULATOR_OK);

        for (Moment moment = 0; moment < MOMENT_COUNT; moment++) {
            if (in_moment(straight, moment)) {
                seen[moment]++;
            }
        }

        Emulator *previous = current;

        current = next;
        next = previous;
    }

    capture(straight, &expected);
    capture(current, &actual);
    assert(same_file(&expected, &actual));
    assert_round_trip(straight, rom_path, 3);

    emulator_destroy(straight);
    emulator_destroy(current);
    emulator_destroy(next);
}

static void test_every_moment(void)
{
    unsigned seen[MOMENT_COUNT] = {0};

    run_with_a_save_at_every_step(TYPE_ROM_ONLY, busy_program,
                                  sizeof(busy_program), 1500, seen);
    run_with_a_save_at_every_step(TYPE_ROM_ONLY, lcd_program,
                                  sizeof(lcd_program), 600, seen);

    for (Moment moment = 0; moment < MOMENT_COUNT; moment++) {
        if (seen[moment] == 0) {
            fprintf(stderr, "moment %d was never reached\n", (int)moment);
        }

        assert(seen[moment] > 0);
    }
}

/*
 * Drives the EEPROM of an MBC7 from a table, a byte for each bit, and leaves
 * what the pins read after it in work RAM: reads word 3, allows writes, writes
 * 5AC3 to word 3 and asks whether it is done, over and over.
 */
static const uint8_t eeprom_program[] = {
    0x3E, 0x0A, 0xEA, 0x00, 0x00,
    0x3E, 0x40, 0xEA, 0x00, 0x40,
    0x3E, 0x55, 0xEA, 0x00, 0xA0,       /* a sample of the sensor */
    0x3E, 0xAA, 0xEA, 0x10, 0xA0,
    0x0E, 0x00,                         /* LD C,0 */
    /* again: */
    0x21, 0x80, 0xA0,                   /* LD HL,A080 */
    0x11, 0x7E, 0x01,                   /* LD DE,table */
    /* loop: */
    0x1A, 0x13, 0x77,                   /* the pins with CLK low */
    0xF6, 0x40, 0x77,                   /* and high */
    0x7E, 0x06, 0xC0, 0x02, 0x0C,       /* [C000 + C++] = pins */
    0x7B, 0xFE, 0xC5, 0x20, 0xF0,       /* to the table's end */
    0x18, 0xE8,
    /* table, at 017E: */
    0x00, 0x82, 0x82, 0x80,             /* READ */
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x82, 0x82,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x00, 0x82, 0x80, 0x80, 0x82, 0x82, /* EWEN */
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80,
    0x00, 0x82, 0x80, 0x82,             /* WRITE */
    0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x82, 0x82,
    0x80, 0x82, 0x80, 0x82, 0x82, 0x80, 0x82, 0x80,
    0x82, 0x82, 0x80, 0x80, 0x80, 0x80, 0x82, 0x82,
    0x00, 0x80                          /* busy? */
};

static void test_eeprom_is_saved(void)
{
    unsigned seen[MOMENT_COUNT] = {0};

    run_with_a_save_at_every_step(TYPE_MBC7, eeprom_program,
                                  sizeof(eeprom_program), 1000, seen);

    /* That the program does what it says, so that the above means something. */
    Emulator *emulator = boot(rom_path);
    const uint8_t *pins = emulator->memory.wram;

    assert(emulator_run_cycles(emulator, 10500) == EMULATOR_OK);
    assert(emulator->cartridge.state.mbc7.latched);
    assert(emulator->cartridge.state.mbc7.eeprom.write_enabled);
    assert(emulator->cartridge.state.mbc7.eeprom.busy_cycles > 0);
    assert((pins[11] & 1) == 0 && (pins[12] & 1) == 1);
    assert((pins[70] & 1) == 0);
    assert(emulator->cartridge.ram[6] == 0x5A);
    assert(emulator->cartridge.ram[7] == 0xC3);
    emulator_destroy(emulator);
}

/* STOP is saved too, and a button still ends it. */
static void test_stop(void)
{
    static const uint8_t code[] = {
        0x3E, 0x10, 0xE0, 0x00,     /* select the buttons */
        0xAF, 0xE0, 0x0F,           /* IF = 0 */
        0x10, 0x00,                 /* STOP */
        0x3E, 0x42, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,     /* send 42 */
        0x18, 0xFE
    };
    SerialLog log = {0};

    write_rom(TYPE_ROM_ONLY, code, sizeof(code));

    Emulator *emulator = boot(rom_path);

    run_frame(emulator);
    assert(emulator->cpu.stopped);
    assert_round_trip(emulator, rom_path, 3);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_destroy(emulator);

    emulator = boot(rom_path);
    emulator_set_serial_output(emulator, log_serial, &log);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    run_frame(emulator);
    assert(log.length == 0);
    emulator_set_buttons(emulator, EMULATOR_BUTTON_A);
    run_frame(emulator);
    assert(log.length == 1 && log.bytes[0] == 0x42);
    emulator_destroy(emulator);
}

/* The APU just switched on, with its sequencer about to let a tick pass. */
static void test_skipped_sequencer_tick(void)
{
    static uint8_t rom[SMALL_ROM_SIZE];
    const uint8_t spin[] = { 0x18, 0xFE };   /* JR -2 */

    memcpy(rom + 0x0100, spin, sizeof(spin));
    test_write_file(rom_path, rom, sizeof(rom));

    Emulator *emulator = boot(rom_path);
    Bus *bus = &emulator->bus;

    emulator->timer.divider = 0x1000;
    bus_write(bus, APU_NR52_ADDRESS, 0x00);
    bus_write(bus, APU_NR52_ADDRESS, 0x80);
    bus_write(bus, APU_NR50_ADDRESS, 0x77);
    bus_write(bus, APU_NR51_ADDRESS, 0xFF);
    bus_write(bus, APU_NR22_ADDRESS, 0xF1);
    bus_write(bus, APU_NR24_ADDRESS, 0x87);
    assert(emulator->apu.frame_step == 9);
    assert_round_trip(emulator, rom_path, 10);
    emulator_destroy(emulator);
}

/* A CPU locked by an undefined opcode stays so, and still says why. */
static void test_fault(void)
{
    static const uint8_t code[] = { 0x00, 0xD3 };
    EmulatorFault fault;

    write_rom(TYPE_ROM_ONLY, code, sizeof(code));

    Emulator *emulator = boot(rom_path);

    assert(emulator_run_frame(emulator) == EMULATOR_ERROR_ILLEGAL_OPCODE);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_destroy(emulator);

    emulator = boot(rom_path);
    assert(!emulator_get_fault(emulator, &fault));
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_get_fault(emulator, &fault));
    assert(fault.pc == 0x0151 && fault.opcode == 0xD3);
    assert(emulator_run_frame(emulator) == EMULATOR_ERROR_ILLEGAL_OPCODE);
    assert(emulator_get_fault(emulator, &fault));
    emulator_destroy(emulator);
}

/* ---- Mappers ---- */

/*
 * Turns the RAM on, picks ROM bank 3 and RAM bank 2, writes 5C to A000 and
 * then, for ever, sends the byte at 4000 (the ROM bank's number) and the one
 * at A000 over serial and adds 1 to A000. The state is saved in that loop.
 */
static const uint8_t mapper_program[] = {
    0x3E, 0x0A, 0xEA, 0x00, 0x00,
    0x3E, 0x03, 0xEA, 0x00, 0x21,   /* 2100: MBC2 wants address bit 8 set */
    0x3E, 0x01, 0xEA, 0x00, 0x60,   /* MBC1: RAM banking on */
    0x3E, 0x02, 0xEA, 0x00, 0x40,
    0x3E, 0x5C, 0xEA, 0x00, 0xA0,
    /* loop: */
    0xFA, 0x00, 0x40, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
    0xFA, 0x00, 0xA0, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
    0xFA, 0x00, 0xA0, 0x3C, 0xEA, 0x00, 0xA0,
    0x18, 0xE5
};

static void test_mappers(void)
{
    static const uint8_t types[] = {
        TYPE_ROM_ONLY, TYPE_MBC1_RAM_BATTERY, TYPE_MBC2_BATTERY,
        TYPE_MBC3_TIMER_RAM_BATTERY, TYPE_MBC5_RAM_BATTERY,
        TYPE_HUC1, TYPE_HUC3
    };

    for (size_t i = 0; i < sizeof(types); i++) {
        write_rom(types[i], mapper_program, sizeof(mapper_program));

        Emulator *emulator = boot(rom_path);
        SerialLog before = {0};

        emulator_set_serial_output(emulator, log_serial, &before);
        assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);

        size_t sent = before.length;

        assert(sent > 8);
        assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
        assert_round_trip(emulator, rom_path, 3);
        emulator_destroy(emulator);

        /* What the loaded machine reads through its mapper. */
        SerialLog log = {0};

        emulator = boot(rom_path);
        emulator_set_serial_output(emulator, log_serial, &log);
        assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
        assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);
        assert(log.length > 8);

        size_t bank_at = sent % 2;     /* bank, RAM, bank, ... */

        for (size_t at = 0; at + 1 < log.length; at++) {
            if (at % 2 == bank_at) {
                /* The small ROM ends before 4000, and has no RAM either. */
                assert(log.bytes[at] ==
                       (types[i] == TYPE_ROM_ONLY ? 0xFF : 3));
            } else if (types[i] == TYPE_ROM_ONLY) {
                assert(log.bytes[at] == 0xFF);
            } else {
                /* The count goes on from the machine that was saved. MBC2 RAM
                 * has 4 bits, and the others read as 1. */
                size_t count = 0x5C + (sent + at) / 2;
                uint8_t want = types[i] == TYPE_MBC2_BATTERY
                    ? (uint8_t)(0xF0 | count) : (uint8_t)count;

                assert(log.bytes[at] == want);
            }
        }

        emulator_destroy(emulator);
    }
}

/*
 * Puts a different byte in each work RAM and video RAM bank, selects bank 5 and
 * bank 1 and sets the undocumented registers. Then, for ever, sends the byte at
 * D000 and, from bank 2, the one there, the byte at 8000 and, from bank 0, the
 * one there, and FF4F, FF70 and FF72-FF75.
 */
static const uint8_t bank_program[] = {
    0xAF, 0xE0, 0x40,                       /* LCD off */
    0x06, 0x01,                             /* B = 1 */
    0x78, 0xE0, 0x70, 0xEA, 0x00, 0xD0,     /* SVBK = B; [D000] = B */
    0x04, 0x78, 0xFE, 0x08, 0x20, 0xF4,     /* up to 7 */
    0xAF, 0xE0, 0x4F, 0x3E, 0xA0, 0xEA, 0x00, 0x80,
    0x3E, 0x01, 0xE0, 0x4F, 0x3E, 0xA1, 0xEA, 0x00, 0x80,
    0x3E, 0x05, 0xE0, 0x70,
    0x3E, 0x5A, 0xE0, 0x72, 0x3E, 0xC3, 0xE0, 0x73,
    0x3E, 0x3C, 0xE0, 0x74, 0x3E, 0x20, 0xE0, 0x75,
    /* loop, at 0186: */
    0xFA, 0x00, 0xD0, 0xCD, 0xC5, 0x01,
    0x3E, 0x02, 0xE0, 0x70, 0xFA, 0x00, 0xD0, 0xCD, 0xC5, 0x01,
    0x3E, 0x05, 0xE0, 0x70,
    0xFA, 0x00, 0x80, 0xCD, 0xC5, 0x01,
    0xAF, 0xE0, 0x4F, 0xFA, 0x00, 0x80, 0xCD, 0xC5, 0x01,
    0x3E, 0x01, 0xE0, 0x4F,
    0xF0, 0x4F, 0xCD, 0xC5, 0x01,
    0xF0, 0x70, 0xCD, 0xC5, 0x01,
    0x0E, 0x72,                             /* C = 72 */
    0xF2, 0xCD, 0xC5, 0x01,                 /* send [FF00 + C] */
    0x0C, 0x79, 0xFE, 0x76, 0x20, 0xF6,     /* up to 75 */
    0x18, 0xC1,                             /* JR loop */
    /* send, at 01C5: */
    0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02, 0xC9
};

/* A state made with other banks selected brings back all of them. */
static void test_selected_banks_are_saved(void)
{
    enum { SENT = 10 };
    static const struct {
        EmulatorModel model;
        uint8_t cgb_flag;
        uint8_t sent[SENT];
        uint8_t vbk;
        uint8_t memory[5];          /* SVBK and FF72-FF75 */
    } machines[] = {
        { EMULATOR_MODEL_DMG, 0x80,
          { 0x07, 0x07, 0xA1, 0xA1, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF },
          0, { 0x00, 0x00, 0x00, 0x00, 0x00 } },
        { EMULATOR_MODEL_CGB, 0x00,
          { 0x07, 0x07, 0xA1, 0xA1, 0xFE, 0xFF, 0x5A, 0xC3, 0xFF, 0xAF },
          0, { 0x00, 0x5A, 0xC3, 0x00, 0x20 } },
        { EMULATOR_MODEL_CGB, 0x80,
          { 0x05, 0x02, 0xA1, 0xA0, 0xFF, 0xFD, 0x5A, 0xC3, 0x3C, 0xAF },
          1, { 0x05, 0x5A, 0xC3, 0x3C, 0x20 } }
    };

    for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); i++) {
        static File state;
        SerialLog before = {0};

        model = machines[i].model;
        rom_cgb_flag = machines[i].cgb_flag;
        write_rom(TYPE_ROM_ONLY, bank_program, sizeof(bank_program));

        Emulator *emulator = boot(rom_path);

        emulator_set_serial_output(emulator, log_serial, &before);
        assert(emulator_run_cycles(emulator, 10000) == EMULATOR_OK);

        /* Stop where the other banks are not the ones selected. */
        while (before.length % SENT != 0) {
            assert(emulator_step(emulator) == EMULATOR_OK);
        }

        assert(before.length >= SENT);
        capture(emulator, &state);
        assert(state.data[HEADER_SIZE + VBK_AT] == machines[i].vbk);
        assert(memcmp(state.data + HEADER_SIZE + MEMORY_AT,
                      machines[i].memory, 5) == 0);
        assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
        assert_round_trip(emulator, rom_path, 3);
        emulator_destroy(emulator);

        SerialLog log = {0};

        emulator = boot(rom_path);
        emulator_set_serial_output(emulator, log_serial, &log);
        assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
        assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);
        assert(log.length >= 2 * SENT);

        for (size_t at = 0; at < log.length; at++) {
            if (log.bytes[at] != machines[i].sent[at % SENT]) {
                fprintf(stderr, "machine %zu, byte %zu: got %02X, want %02X\n",
                        i, at, log.bytes[at], machines[i].sent[at % SENT]);
            }

            assert(log.bytes[at] == machines[i].sent[at % SENT]);
        }

        emulator_destroy(emulator);
    }

    model = EMULATOR_MODEL_DMG;
    rom_cgb_flag = 0x00;
}

/*
 * Sets palette memory, its index registers and OPRI, each byte of the palettes
 * to another value, then draws with them for ever.
 */
static const uint8_t palette_program[] = {
    0xAF, 0xE0, 0x40,                       /* LCD off */
    0x3E, 0x80, 0xE0, 0x68, 0xE0, 0x6A,     /* both from 0, moving on */
    0x06, 0x40,                             /* B = 64 */
    0x78, 0xE0, 0x69,                       /* BCPD = B */
    0xC6, 0x50, 0xE0, 0x6B,                 /* OCPD = B + 50 */
    0x05, 0x20, 0xF6,                       /* down to 1 */
    0x3E, 0x93, 0xE0, 0x68,
    0x3E, 0x2A, 0xE0, 0x6A,
    0x3E, 0x01, 0xE0, 0x6C,
    0x3E, 0x91, 0xE0, 0x40,                 /* LCD on */
    0x18, 0xFE
};

/* A state brings back palette memory, its registers and the colours drawn. */
static void test_palettes_are_saved(void)
{
    static const struct {
        uint8_t cgb_flag;
        uint8_t registers[3];       /* bcps, ocps and opri */
        uint8_t palettes[4];        /* the first and last of each memory */
        uint16_t pixel;             /* the background's color 0 */
    } machines[] = {
        /* Compatibility mode keeps the boot ROM's palettes. */
        { 0x00, { 0x93, 0x2A, 0x00 }, { 0xFF, 0x7F, 0xFF, 0x00 }, 0x7FFF },
        { 0x80, { 0x93, 0x2A, 0x01 }, { 0x40, 0x01, 0x90, 0x51 }, 0x3F40 }
    };

    model = EMULATOR_MODEL_CGB;

    for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); i++) {
        static File state;

        rom_cgb_flag = machines[i].cgb_flag;
        write_rom(TYPE_ROM_ONLY, palette_program, sizeof(palette_program));

        Emulator *emulator = boot(rom_path);

        /* Into the second picture, in the middle of a line. */
        assert(emulator_run_cycles(emulator, 100001) == EMULATOR_OK);
        capture(emulator, &state);

        const uint8_t *payload = state.data + HEADER_SIZE;
        const uint8_t *palettes = payload + PALETTES_AT;

        assert(memcmp(payload + BCPS_AT, machines[i].registers, 3) == 0);
        assert(palettes[0] == machines[i].palettes[0]);
        assert(palettes[63] == machines[i].palettes[1]);
        assert(palettes[64] == machines[i].palettes[2]);
        assert(palettes[127] == machines[i].palettes[3]);
        assert(emulator_framebuffer(emulator)[0] == machines[i].pixel);
        assert_round_trip(emulator, rom_path, 3);
        emulator_destroy(emulator);
    }

    model = EMULATOR_MODEL_DMG;
    rom_cgb_flag = 0x00;
}

/* The MBC3 clock goes on from the saved second and part of a second. */
static void test_clock(void)
{
    /* Turn the clock on, select the seconds, then latch and send for ever. */
    static const uint8_t code[] = {
        0x3E, 0x0A, 0xEA, 0x00, 0x00,
        0x3E, 0x08, 0xEA, 0x00, 0x40,
        0xAF, 0xEA, 0x00, 0x60, 0x3C, 0xEA, 0x00, 0x60,
        0xFA, 0x00, 0xA0, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
        0x18, 0xED
    };
    enum { SECOND = 4194304 };
    static SerialLog log;

    write_rom(TYPE_MBC3_TIMER_RAM_BATTERY, code, sizeof(code));

    Emulator *emulator = boot(rom_path);

    assert(emulator_run_cycles(emulator, 2 * SECOND + SECOND / 2) ==
           EMULATOR_OK);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_destroy(emulator);

    emulator = boot(rom_path);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    emulator_set_serial_output(emulator, log_serial, &log);
    assert(emulator_run_cycles(emulator, 1000) == EMULATOR_OK);
    assert(log.length > 0 && log.bytes[log.length - 1] == 2);

    /* Just short of the third second, and just past it. */
    assert(emulator_run_cycles(emulator, SECOND / 2 - 5000) == EMULATOR_OK);
    log.length = 0;
    assert(emulator_run_cycles(emulator, 1000) == EMULATOR_OK);
    assert(log.length > 0 && log.bytes[log.length - 1] == 2);
    assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);
    log.length = 0;
    assert(emulator_run_cycles(emulator, 1000) == EMULATOR_OK);
    assert(log.length > 0 && log.bytes[log.length - 1] == 3);
    emulator_destroy(emulator);
}

/* A HuC3's commands, saved at many places on the way from the command to its
 * answer, and its clock, which goes on from the saved part of a minute. */
static void test_huc3(void)
{
    /* For ever, reads the low half-byte of the minutes and puts the answer in
     * C000. */
    static const uint8_t code[] = {
        0x3E, 0x51, 0xCD, 0x64, 0x01,           /* index high = 1 */
        0x3E, 0x40, 0xCD, 0x64, 0x01,           /* loop: index low = 0 */
        0x3E, 0x10, 0xCD, 0x64, 0x01,           /* read, index + 1 */
        0xEA, 0x00, 0xC0,
        0x18, 0xF1,
        /* run, at 0164: the command in A, the answer in A */
        0x21, 0x00, 0x00, 0x36, 0x0B, 0xEA, 0x00, 0xA0,
        0x36, 0x0D, 0x3E, 0xFE, 0xEA, 0x00, 0xA0,
        0x36, 0x0C, 0xFA, 0x00, 0xA0, 0xC9
    };
    enum { SECOND = 4194304 };

    write_rom(TYPE_HUC3, code, sizeof(code));

    Emulator *emulator = boot(rom_path);

    /* Two minutes and a half. */
    cartridge_step(&emulator->cartridge, 150u * SECOND);
    assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);
    assert(emulator->memory.wram[0] == 0x92);

    /* A frame and an instruction later each time. */
    for (unsigned i = 0; i < 60; i++) {
        assert_round_trip(emulator, rom_path, 1);
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    /* The half minute, and the second since, are in the state. */
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_destroy(emulator);
    emulator = boot(rom_path);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    cartridge_step(&emulator->cartridge, 28u * SECOND);
    assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);
    assert(emulator->memory.wram[0] == 0x92);
    cartridge_step(&emulator->cartridge, SECOND);
    assert(emulator_run_cycles(emulator, 5000) == EMULATOR_OK);
    assert(emulator->memory.wram[0] == 0x93);
    emulator_destroy(emulator);
}

/* ---- What a state does not hold ---- */

/* Sends P1 with the buttons selected, for ever. */
static const uint8_t joypad_program[] = {
    0x3E, 0x10, 0xE0, 0x00,
    0xAF, 0xE0, 0x0F,
    /* loop: */
    0xF0, 0x00, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
    0x18, 0xF6
};

static void test_held_buttons_belong_to_the_host(void)
{
    static SerialLog log;

    write_rom(TYPE_ROM_ONLY, joypad_program, sizeof(joypad_program));

    /* Saved with A held. */
    Emulator *emulator = boot(rom_path);

    run_frame(emulator);
    emulator_set_buttons(emulator, EMULATOR_BUTTON_A);
    run_frame(emulator);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);

    /* Loaded with nothing held: A is not stuck. */
    emulator_set_buttons(emulator, 0);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    emulator_set_serial_output(emulator, log_serial, &log);
    run_frame(emulator);
    assert(log.length > 2 && log.bytes[log.length - 1] == 0xDF);

    /* Loaded with A still held: no new press. */
    emulator_set_buttons(emulator, EMULATOR_BUTTON_A);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    emulator->interrupts.interrupt_flag = 0;
    emulator_set_buttons(emulator, EMULATOR_BUTTON_A);
    assert((emulator->interrupts.interrupt_flag & INTERRUPT_JOYPAD) == 0);

    /* Loaded with B held: B is down, and that is a press. */
    emulator_set_buttons(emulator, 0);
    run_frame(emulator);
    emulator->interrupts.interrupt_flag = 0;
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_set_buttons(emulator, EMULATOR_BUTTON_B);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert((emulator->interrupts.interrupt_flag & INTERRUPT_JOYPAD) != 0);
    log.length = 0;
    run_frame(emulator);
    assert(log.length > 2 && log.bytes[log.length - 1] == 0xDD);

    emulator_destroy(emulator);
}

static void test_queued_sound_is_dropped(void)
{
    static int16_t samples[AUDIO_FRAMES * 2];
    Emulator *emulator = boot("roms/dmg-acid2.gb");

    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_set_audio_sample_rate(emulator, AUDIO_RATE);
    run_frame(emulator);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_take_audio(emulator, samples, AUDIO_FRAMES) == 0);

    /* The rate is kept: about 48000 / 59.7 frames per picture. */
    run_frame(emulator);
    run_frame(emulator);

    size_t count = emulator_take_audio(emulator, samples, AUDIO_FRAMES);

    assert(count > 800 && count < 2000);
    emulator_destroy(emulator);
}

/* A stop that was asked for before the load still ends the next run. */
static void test_stop_request_survives(void)
{
    Emulator *emulator = boot("roms/dmg-acid2.gb");

    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    emulator_stop(emulator);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    assert(emulator_cycles(emulator) == 0);
    emulator_destroy(emulator);
}

/* Loading an old state brings back the RAM of that time, and the next battery
 * save writes it. */
static void test_battery_ram_goes_back(void)
{
    static const char *save_path = "test_save_state.sav";
    static File save;

    write_rom(TYPE_MBC1_RAM_BATTERY, mapper_program, sizeof(mapper_program));

    Emulator *emulator = boot(rom_path);

    /* The program has written 5C and not gone round its loop yet. */
    assert(emulator_run_cycles(emulator, 200) == EMULATOR_OK);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_run_cycles(emulator, 50000) == EMULATOR_OK);
    assert(emulator_save_battery(emulator, save_path, 0) == EMULATOR_OK);
    read_file(save_path, &save);
    assert(save.data[2 * 0x2000] != 0x5C);

    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    assert(emulator_save_battery(emulator, save_path, 0) == EMULATOR_OK);
    read_file(save_path, &save);
    assert(save.data[2 * 0x2000] == 0x5C);

    emulator_destroy(emulator);
    remove(save_path);
}

/* ---- The format ---- */

/*
 * The documented layout, with values worked out by hand. If the size changes,
 * the format has: raise the version in src/emulator_state.c and update
 * README.md.
 */
static void test_format(void)
{
    static File state;
    static uint8_t rom[0x200];

    rom[0x0100] = 0x18;
    rom[0x0101] = 0xFE;
    test_write_file(rom_path, rom, sizeof(rom));

    Emulator *emulator = boot(rom_path);

    capture(emulator, &state);
    assert(state.size == HEADER_SIZE + ROM_ONLY_PAYLOAD_SIZE);
    assert(memcmp(state.data, "GBSTATE\x1A", 8) == 0);

    /* Version 18, then the ROM's size, 0x200. */
    static const uint8_t numbers[12] = { 18, 0, 0, 0, 0, 2 };

    assert(memcmp(state.data + 8, numbers, sizeof(numbers)) == 0);
    assert(state.data[MODEL_OFFSET] == 0);

    /* The cycle counter, then the CPU as the boot ROM leaves it. */
    static const uint8_t start[] = {
        0, 0, 0, 0, 0, 0, 0, 0,
        0x01, 0xB0, 0x00, 0x13, 0x00, 0xD8, 0x01, 0x4D,
        0xFE, 0xFF, 0x00, 0x01
    };

    assert(memcmp(state.data + HEADER_SIZE, start, sizeof(start)) == 0);

    /* The check value every description of CRC-32 gives. */
    assert(state_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926);

    emulator_destroy(emulator);

    /* The model is 1 for a CGB in compatibility mode, 2 in CGB mode. */
    model = EMULATOR_MODEL_CGB;
    emulator = boot(rom_path);
    capture(emulator, &state);
    assert(state.size == HEADER_SIZE + ROM_ONLY_PAYLOAD_SIZE);
    assert(state.data[MODEL_OFFSET] == 1);

    /* A pixel takes two bytes, the low one first: white is 7FFF. */
    const uint8_t *pixels = state.data + HEADER_SIZE + FRAMEBUFFER_AT;

    assert(pixels[0] == 0xFF && pixels[1] == 0x7F);
    assert(pixels[2 * SCREEN_SIZE - 2] == 0xFF);
    assert(pixels[2 * SCREEN_SIZE - 1] == 0x7F);
    emulator_destroy(emulator);

    rom[0x0143] = 0x80;
    test_write_file(rom_path, rom, sizeof(rom));
    emulator = boot(rom_path);
    capture(emulator, &state);
    assert(state.data[MODEL_OFFSET] == 2);
    emulator_destroy(emulator);
    model = EMULATOR_MODEL_DMG;
}

/* ---- Files that are refused ---- */

static void assert_refused(
    Emulator *emulator,
    const File *file,
    EmulatorStatus want
)
{
    static File before;
    static File after;

    capture(emulator, &before);
    test_write_file(state_path, file->data, file->size);
    assert(emulator_load_state(emulator, state_path) == want);
    capture(emulator, &after);
    assert(same_file(&before, &after));
}

static void test_refusals(void)
{
    static File good;
    static File bad;

    write_rom(TYPE_MBC1_RAM_BATTERY, mapper_program, sizeof(mapper_program));

    Emulator *emulator = boot(rom_path);

    assert(emulator_run_cycles(emulator, 100000) == EMULATOR_OK);
    capture(emulator, &good);

    /* Another moment, so that a load that half worked would show. */
    assert(emulator_run_cycles(emulator, 123456) == EMULATOR_OK);

    /* No file, one that cannot be read (a directory), a path that cannot be
     * written. */
    remove(state_path);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_NO_SAVE_FILE);
    assert(emulator_load_state(emulator, "tests") == EMULATOR_ERROR_SAVE_IO);
    assert(emulator_save_state(emulator, "no-such-dir/x.state") ==
           EMULATOR_ERROR_SAVE_IO);

    /* Not a state, an unknown version, a bad checksum, too long, empty. */
    bad = good;
    bad.data[0] ^= 1;
    assert_refused(emulator, &bad, EMULATOR_ERROR_STATE_INVALID);
    bad = good;

    for (uint8_t version = 0; version <= 19; version++) {
        if (version != 18) {
            bad.data[8] = version;
            assert_refused(emulator, &bad, EMULATOR_ERROR_STATE_INVALID);
        }
    }

    bad = good;
    bad.data[good.size / 2] ^= 1;
    assert_refused(emulator, &bad, EMULATOR_ERROR_STATE_INVALID);
    bad = good;
    bad.size++;
    assert_refused(emulator, &bad, EMULATOR_ERROR_STATE_INVALID);
    bad.size = 0;
    assert_refused(emulator, &bad, EMULATOR_ERROR_STATE_INVALID);
    emulator_destroy(emulator);

    /* One byte of the ROM differs; then one with other RAM and size. */
    static uint8_t rom[ROM_SIZE];
    FILE *file = fopen(rom_path, "rb");

    assert(file != NULL);
    assert(fread(rom, 1, ROM_SIZE, file) == ROM_SIZE);
    assert(fclose(file) == 0);
    rom[ROM_SIZE - 1] ^= 1;
    test_write_file(rom_path, rom, ROM_SIZE);
    emulator = boot(rom_path);
    assert_refused(emulator, &good, EMULATOR_ERROR_STATE_WRONG_ROM);
    emulator_destroy(emulator);
    emulator = boot("roms/dmg-acid2.gb");
    assert_refused(emulator, &good, EMULATOR_ERROR_STATE_WRONG_ROM);

    /* Arguments. */
    assert(emulator_save_state(NULL, state_path) ==
           EMULATOR_ERROR_INVALID_ARGUMENT);
    assert(emulator_save_state(emulator, NULL) ==
           EMULATOR_ERROR_INVALID_ARGUMENT);
    assert(emulator_load_state(NULL, state_path) ==
           EMULATOR_ERROR_INVALID_ARGUMENT);
    assert(emulator_load_state(emulator, NULL) ==
           EMULATOR_ERROR_INVALID_ARGUMENT);
    emulator_destroy(emulator);

    emulator = emulator_create();
    assert(emulator_save_state(emulator, state_path) == EMULATOR_ERROR_NO_ROM);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_ERROR_NO_ROM);
    emulator_destroy(emulator);
}

/* A state goes on only on the model, and in the mode, it was made in. */
static void test_other_model_is_refused(void)
{
    static File dmg;
    static File cgb;
    static File bad;

    write_rom(TYPE_ROM_ONLY, busy_program, sizeof(busy_program));

    Emulator *on_dmg = boot(rom_path);

    model = EMULATOR_MODEL_CGB;

    Emulator *on_cgb = boot(rom_path);

    model = EMULATOR_MODEL_DMG;
    assert(emulator_run_cycles(on_dmg, 100000) == EMULATOR_OK);
    assert(emulator_run_cycles(on_cgb, 100000) == EMULATOR_OK);
    capture(on_dmg, &dmg);
    capture(on_cgb, &cgb);
    assert(emulator_run_cycles(on_dmg, 1234) == EMULATOR_OK);
    assert(emulator_run_cycles(on_cgb, 1234) == EMULATOR_OK);

    assert_refused(on_dmg, &cgb, EMULATOR_ERROR_STATE_WRONG_MODEL);
    assert_refused(on_cgb, &dmg, EMULATOR_ERROR_STATE_WRONG_MODEL);
    assert(!emulator_is_cgb(on_dmg) && emulator_is_cgb(on_cgb));

    /* The same console in the other mode, and a model there is not. */
    bad = cgb;
    bad.data[MODEL_OFFSET] = 2;
    assert_refused(on_cgb, &bad, EMULATOR_ERROR_STATE_WRONG_MODEL);
    bad.data[MODEL_OFFSET] = 3;
    assert_refused(on_cgb, &bad, EMULATOR_ERROR_STATE_INVALID);

    /* Asking for a model changes nothing before the next ROM. */
    emulator_set_model(on_dmg, EMULATOR_MODEL_CGB);
    test_write_file(state_path, dmg.data, dmg.size);
    assert(emulator_load_state(on_dmg, state_path) == EMULATOR_OK);
    assert(emulator_load_rom(on_dmg, rom_path) == EMULATOR_OK);
    test_write_file(state_path, cgb.data, cgb.size);
    assert(emulator_load_state(on_dmg, state_path) == EMULATOR_OK);

    /* With another ROM too, the ROM is what the player hears about. */
    emulator_destroy(on_dmg);
    on_dmg = boot("roms/dmg-acid2.gb");
    assert_refused(on_dmg, &cgb, EMULATOR_ERROR_STATE_WRONG_ROM);

    emulator_destroy(on_dmg);
    emulator_destroy(on_cgb);
}

/* A speed switch is saved with the switch armed, in the middle of its pause
 * and in double speed. */
static void test_speed_switch_is_saved(void)
{
    static const uint8_t code[] = {
        0x3E, 0x30, 0xE0, 0x00,
        /* loop: */
        0x3E, 0x01, 0xE0, 0x4D,     /* arm */
        0x00,
        0x10, 0x00,                 /* STOP */
        0x04, 0x78, 0xE0, 0x43,     /* SCX = INC B */
        0x3E, 0x81, 0xE0, 0x02,     /* a transfer */
        0x0E, 0x00,
        0x0D, 0x20, 0xFD,           /* 256 times DEC C */
        0x18, 0xEA
    };
    static File state;

    model = EMULATOR_MODEL_CGB;
    rom_cgb_flag = 0x80;
    write_rom(TYPE_ROM_ONLY, code, sizeof(code));

    Emulator *emulator = boot(rom_path);
    const uint8_t *payload = state.data + HEADER_SIZE;

    emulator->interrupts.interrupt_enable = 0;

    /* Armed at normal speed: the two loads, then the write. */
    while (emulator->cpu.registers.pc != 0x0158) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    capture(emulator, &state);
    assert(payload[SPEED_AT] == 0 && payload[SPEED_AT + 1] == 1);
    assert_round_trip(emulator, rom_path, 1);

    /* 1000 M-cycles into a pause that leads to double speed. */
    while (!emulator->speed.doubled ||
           emulator->cpu.speed_switch_wait != 31769) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    capture(emulator, &state);
    assert(payload[SPEED_AT] == 1 && payload[SPEED_AT + 1] == 0);
    assert(payload[SPEED_WAIT_AT] == (31769 & 0xFF));
    assert(payload[SPEED_WAIT_AT + 1] == 31769 >> 8);
    assert_round_trip(emulator, rom_path, 5);

    /* As it ends, with an opcode read before it: INC C, where memory has the
     * loop's INC B. */
    while (emulator->cpu.speed_switch_wait != 1) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    emulator->cpu.opcode_fetched = true;
    emulator->cpu.fetched_opcode = 0x0C;
    capture(emulator, &state);
    assert(payload[SPEED_WAIT_AT + 2] == 1);
    assert(payload[SPEED_WAIT_AT + 3] == 0x0C);
    assert_round_trip(emulator, rom_path, 3);

    /* In double speed, in the loop. */
    while (emulator->cpu.halted || !emulator->speed.doubled ||
           emulator->cpu.registers.c != 0x80) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    assert_round_trip(emulator, rom_path, 5);

    /* There, with the sequencer's late tick waiting for the next M-cycle. */
    emulator->timer.divider = 0x3FFC;

    while (!emulator->apu.tick_waiting) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    capture(emulator, &state);
    assert(payload[PHASE_AT] % 2 == 1 && payload[PHASE_AT + 1] == 1);
    assert_round_trip(emulator, rom_path, 1);
    emulator_destroy(emulator);
    rom_cgb_flag = 0x00;
    model = EMULATOR_MODEL_DMG;
}

/* A VRAM DMA goes on from every step of a loop that starts one of each kind,
 * also from the step between the write and the transfer. */
static void test_hdma_is_saved(void)
{
    static const uint8_t code[] = {
        0x3E, 0xC0, 0xE0, 0x51,     /* from C000 to 8000 */
        0xAF, 0xE0, 0x52, 0xE0, 0x53, 0xE0, 0x54,
        /* loop: */
        0x3E, 0x02, 0xE0, 0x55,     /* 3 blocks at once */
        0x3E, 0x85, 0xE0, 0x55,     /* and 6 by HBlank */
        0x04, 0x78, 0xE0, 0x43,     /* SCX = INC B */
        0xF0, 0x55, 0x3C, 0x20, 0xFB,   /* until HDMA5 reads FF */
        0x18, 0xED
    };
    static File state;

    model = EMULATOR_MODEL_CGB;
    rom_cgb_flag = 0x80;
    write_rom(TYPE_ROM_ONLY, code, sizeof(code));

    Emulator *emulator = boot(rom_path);
    const uint8_t *hdma = state.data + HEADER_SIZE + HDMA_AT;

    emulator->interrupts.interrupt_enable = 0;

    /* A general transfer is asked for by the write and not yet done. */
    while (emulator->cpu.registers.pc != 0x015F) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    static const uint8_t asked[] = { 0x00, 0xC0, 0x00, 0x00, 0x02, 0, 2, 0 };

    capture(emulator, &state);
    assert(memcmp(hdma, asked, sizeof(asked)) == 0);
    assert_round_trip(emulator, rom_path, 2);

    /* Some loops on, 2 of the 6 blocks are copied. */
    while (emulator->hdma.length != 3 || !emulator->hdma.hblank_transfer) {
        assert(emulator_step(emulator) == EMULATOR_OK);
    }

    static const uint8_t halfway[] = { 0x03, 1, 0, 1 };

    capture(emulator, &state);
    assert(memcmp(hdma + 4, halfway, sizeof(halfway)) == 0);

    for (unsigned i = 0; i < 300; i++) {
        assert(emulator_step(emulator) == EMULATOR_OK);

        if (i % 10 == 0) {
            assert_round_trip(emulator, rom_path, 1);
        }
    }

    emulator_destroy(emulator);
    rom_cgb_flag = 0x00;
    model = EMULATOR_MODEL_DMG;
}

/* A CGB goes on as exactly as a DMG, in both modes. */
static void test_cgb_goes_on_alike(void)
{
    static const char *const paths[] = {
        "roms/cpu_instrs.gb",       /* has the CGB flag */
        "roms/dmg-acid2.gb"
    };

    model = EMULATOR_MODEL_CGB;

    for (size_t i = 0; i < 2; i++) {
        Emulator *emulator = boot(paths[i]);

        assert(emulator_is_cgb(emulator));
        run_frame(emulator);

        EmulatorStatus status = emulator_run_cycles(emulator, 12345);

        assert(status == EMULATOR_OK || status == EMULATOR_STALLED);
        assert_round_trip(emulator, paths[i], 10);
        emulator_destroy(emulator);
    }

    model = EMULATOR_MODEL_DMG;
}

/* A state cut short at any length is refused, and changes nothing. */
static void test_truncation_at_every_length(void)
{
    static File good;
    static File before;
    static File after;

    write_rom(TYPE_ROM_ONLY, busy_program, sizeof(busy_program));

    Emulator *emulator = boot(rom_path);

    assert(emulator_run_cycles(emulator, 100000) == EMULATOR_OK);
    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    read_file(state_path, &good);
    assert(emulator_run_cycles(emulator, 123456) == EMULATOR_OK);
    capture(emulator, &before);

    for (size_t size = good.size; size-- > 0;) {
        truncate_file(state_path, size);
        assert(emulator_load_state(emulator, state_path) ==
               EMULATOR_ERROR_STATE_INVALID);
    }

    capture(emulator, &after);
    assert(same_file(&before, &after));

    /* The whole file still loads. */
    test_write_file(state_path, good.data, good.size);
    assert(emulator_load_state(emulator, state_path) == EMULATOR_OK);
    capture(emulator, &after);
    assert(same_file(&good, &after));
    emulator_destroy(emulator);
}

/* A save that cannot be finished leaves the state that was there. */
static void test_failed_save_keeps_the_old_file(void)
{
    static const char *temporary = "test_save_state.state.tmp";
    static File before;
    static File after;
    Emulator *emulator = boot("roms/dmg-acid2.gb");

    assert(emulator_save_state(emulator, state_path) == EMULATOR_OK);
    read_file(state_path, &before);
    run_frame(emulator);

    /* A machine that breaks its own rules is not written. */
    emulator->ppu.ly = PPU_LINES_PER_FRAME;
    assert(emulator_save_state(emulator, state_path) ==
           EMULATOR_ERROR_STATE_INVALID);
    assert(fopen(temporary, "rb") == NULL);
    read_file(state_path, &after);
    assert(same_file(&before, &after));
    emulator_destroy(emulator);
}

static void test_status_strings(void)
{
    assert(strstr(emulator_status_string(EMULATOR_ERROR_STATE_WRONG_ROM),
                  "ROM") != NULL);
    assert(strstr(emulator_status_string(EMULATOR_ERROR_STATE_WRONG_MODEL),
                  "model") != NULL);
    assert(strstr(emulator_status_string(EMULATOR_ERROR_STATE_INVALID),
                  "version") != NULL);
}

int main(void)
{
    test_format();
    test_roms_go_on_alike();
    test_every_moment();
    test_eeprom_is_saved();
    test_stop();
    test_skipped_sequencer_tick();
    test_fault();
    test_mappers();
    test_huc3();
    test_selected_banks_are_saved();
    test_palettes_are_saved();
    test_clock();
    test_held_buttons_belong_to_the_host();
    test_queued_sound_is_dropped();
    test_stop_request_survives();
    test_battery_ram_goes_back();
    test_refusals();
    test_other_model_is_refused();
    test_cgb_goes_on_alike();
    test_speed_switch_is_saved();
    test_hdma_is_saved();
    test_truncation_at_every_length();
    test_failed_save_keeps_the_old_file();
    test_status_strings();

    remove(rom_path);
    remove(state_path);
    remove(other_path);

    printf("Save state tests passed!\n");

    return 0;
}
