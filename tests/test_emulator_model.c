/*
 * The console the machine is, through the emulator.h interface: which model a
 * ROM gets, and what a program finds at its entry point after the CGB boot
 * ROM, in CGB mode and in DMG compatibility mode. src/emulator_boot_cgb.c says
 * where each expected value comes from.
 *
 * emulator_internal.h is used only for palette memory, which a program cannot
 * read in compatibility mode.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "../src/emulator_internal.h"
#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    LOG_CAPACITY = 16,
    CODE_ADDRESS = 0x0150,

    HEADER_TITLE = 0x0134,
    HEADER_CGB_FLAG = 0x0143,
    HEADER_NEW_LICENSEE = 0x0144,
    HEADER_TYPE = 0x0147,
    HEADER_OLD_LICENSEE = 0x014B,

    CGB_FLAG_NONE = 0x00,
    CGB_FLAG_ENHANCED = 0x80,
    CGB_FLAG_ONLY = 0xC0,

    TYPE_UNSUPPORTED = 0x20
};

static const char *rom_path = "test_emulator_model_rom.gb";

static uint8_t rom[ROM_SIZE];

typedef struct SerialLog {
    uint8_t bytes[LOG_CAPACITY];
    size_t length;
} SerialLog;

static void log_serial(void *context, uint8_t byte)
{
    SerialLog *log = context;

    assert(log->length < LOG_CAPACITY);
    log->bytes[log->length++] = byte;
}

/* A new ROM image: NOP and JP 0150 at the entry point, as games have. */
static void clear_rom(uint8_t cgb_flag)
{
    static const uint8_t entry[] = { 0x00, 0xC3, 0x50, 0x01 };

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x0100, entry, sizeof(entry));
    rom[HEADER_CGB_FLAG] = cgb_flag;
}

static void load(Emulator *emulator, uint8_t cgb_flag)
{
    clear_rom(cgb_flag);
    test_write_file(rom_path, rom, ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
}

/* ---- Which model ---- */

/* The default goes by the header, as EMULATOR_MODEL_AUTO does. */
static void test_default_is_auto(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    assert(!emulator_is_cgb(NULL));
    assert(!emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_NONE);
    assert(!emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_ENHANCED);
    assert(emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_ONLY);
    assert(emulator_is_cgb(emulator));
    emulator_destroy(emulator);
}

static void test_model_is_used_from_the_next_load(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(NULL, EMULATOR_MODEL_CGB);
    load(emulator, CGB_FLAG_NONE);

    emulator_set_model(emulator, EMULATOR_MODEL_CGB);
    assert(!emulator_is_cgb(emulator));

    /* A load that fails starts no machine. */
    assert(emulator_load_rom(emulator, "roms/does-not-exist.gb") ==
           EMULATOR_ERROR_ROM_LOAD_FAILED);
    assert(!emulator_is_cgb(emulator));

    /* The choice stays, and does not depend on the ROM. */
    load(emulator, CGB_FLAG_NONE);
    assert(emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_ONLY);
    assert(emulator_is_cgb(emulator));

    emulator_set_model(emulator, EMULATOR_MODEL_DMG);
    assert(emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_ONLY);
    assert(!emulator_is_cgb(emulator));

    emulator_destroy(emulator);
}

static void test_auto_follows_the_header(void)
{
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_AUTO);

    load(emulator, CGB_FLAG_NONE);
    assert(!emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_ENHANCED);
    assert(emulator_is_cgb(emulator));

    /* The last letter of an old, longer title is not a flag. */
    load(emulator, 'A');
    assert(!emulator_is_cgb(emulator));
    load(emulator, CGB_FLAG_ONLY);
    assert(emulator_is_cgb(emulator));

    /* A failed load keeps the machine that runs. */
    clear_rom(CGB_FLAG_NONE);
    rom[HEADER_TYPE] = TYPE_UNSUPPORTED;
    test_write_file(rom_path, rom, ROM_SIZE);
    assert(emulator_load_rom(emulator, rom_path) ==
           EMULATOR_ERROR_UNSUPPORTED_CARTRIDGE);
    assert(emulator_is_cgb(emulator));

    /* The file ends just before the flag, then just after it. */
    clear_rom(CGB_FLAG_ONLY);
    test_write_file(rom_path, rom, HEADER_CGB_FLAG);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(!emulator_is_cgb(emulator));
    test_write_file(rom_path, rom, HEADER_CGB_FLAG + 1);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(emulator_is_cgb(emulator));

    emulator_destroy(emulator);
}

/* A loaded machine shows white before it has drawn anything: shade 0 on a
 * DMG, RGB555 white on a CGB in either mode. */
static void test_new_machine_shows_white(void)
{
    static const struct {
        EmulatorModel model;
        uint8_t cgb_flag;
        uint16_t white;
    } machines[] = {
        { EMULATOR_MODEL_CGB, CGB_FLAG_ONLY, 0x7FFF },
        { EMULATOR_MODEL_DMG, CGB_FLAG_ONLY, 0 },
        { EMULATOR_MODEL_CGB, CGB_FLAG_NONE, 0x7FFF }
    };
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);

    for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); i++) {
        emulator_set_model(emulator, machines[i].model);
        load(emulator, machines[i].cgb_flag);

        const uint16_t *picture = emulator_framebuffer(emulator);

        for (size_t p = 0;
             p < EMULATOR_SCREEN_WIDTH * EMULATOR_SCREEN_HEIGHT; p++) {
            assert(picture[p] == machines[i].white);
        }
    }

    emulator_destroy(emulator);
}

static void test_model_names(void)
{
    EmulatorModel model = EMULATOR_MODEL_DMG;

    assert(emulator_model_from_name("auto", &model));
    assert(model == EMULATOR_MODEL_AUTO);
    assert(emulator_model_from_name("dmg", &model));
    assert(model == EMULATOR_MODEL_DMG);
    assert(emulator_model_from_name("cgb", &model));
    assert(model == EMULATOR_MODEL_CGB);

    assert(!emulator_model_from_name("CGB", &model));
    assert(!emulator_model_from_name("", &model));
    assert(!emulator_model_from_name(NULL, &model));
    assert(!emulator_model_from_name("dmg", NULL));
    assert(model == EMULATOR_MODEL_CGB);
}

/* ---- What the boot ROM leaves ---- */

/* Runs `code` in the ROM image on a CGB and returns what it sent. */
static SerialLog run_on_cgb(const uint8_t *code, size_t size)
{
    SerialLog log = {0};
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    memcpy(rom + CODE_ADDRESS, code, size);
    test_write_file(rom_path, rom, ROM_SIZE);
    emulator_set_model(emulator, EMULATOR_MODEL_CGB);
    emulator_set_serial_output(emulator, log_serial, &log);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(emulator_run_cycles(emulator, 20000) == EMULATOR_OK);
    emulator_destroy(emulator);

    return log;
}

/* Checks the registers, in the order L H E D C B F A and then SP. */
static void assert_cpu_registers(const uint8_t expected[10])
{
    static const uint8_t code[] = {
        0x08, 0x00, 0xC0,           /* LD [C000],SP */
        0xF5, 0xC5, 0xD5, 0xE5,     /* PUSH AF, BC, DE, HL */
        0x21, 0xF6, 0xFF,           /* LD HL,FFF6: where the last push went */
        0x06, 0x08,                 /* LD B,8 */
        0x2A,                       /* send: LD A,[HL+] */
        0xE0, 0x01,                 /* LDH [SB],A */
        0x3E, 0x81, 0xE0, 0x02,     /* start the transfer */
        0x05,                       /* DEC B */
        0x20, 0xF6,                 /* JR NZ,send */
        0xFA, 0x00, 0xC0, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
        0xFA, 0x01, 0xC0, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,
        0x18, 0xFE                  /* spin */
    };
    SerialLog log = run_on_cgb(code, sizeof(code));

    assert(log.length == 10);

    for (size_t i = 0; i < 10; i++) {
        if (log.bytes[i] != expected[i]) {
            fprintf(stderr, "register byte %zu: got %02X, want %02X\n", i,
                    log.bytes[i], expected[i]);
        }

        assert(log.bytes[i] == expected[i]);
    }
}

static void test_cpu_registers_in_cgb_mode(void)
{
    static const uint8_t expected[10] = {
        0x0D, 0x00, 0x56, 0xFF, 0x00, 0x00, 0x80, 0x11, 0xFE, 0xFF
    };

    clear_rom(CGB_FLAG_ONLY);
    assert_cpu_registers(expected);

    /* The title does not matter here, not even one of Nintendo's. */
    clear_rom(CGB_FLAG_ENHANCED);
    rom[HEADER_OLD_LICENSEE] = 0x01;
    rom[HEADER_TITLE] = 0x43;
    assert_cpu_registers(expected);
}

static void test_cpu_registers_in_compatibility_mode(void)
{
    uint8_t expected[10] = {
        0x7C, 0x00, 0x08, 0x00, 0x00, 0x00, 0x80, 0x11, 0xFE, 0xFF
    };

    /* Not a Nintendo game: the title is not added up. */
    clear_rom(CGB_FLAG_NONE);
    memcpy(rom + HEADER_TITLE, "TEST", 4);
    rom[HEADER_OLD_LICENSEE] = 0x33;
    memcpy(rom + HEADER_NEW_LICENSEE, "02", 2);
    assert_cpu_registers(expected);

    /* T + E + S + T = 54 + 45 + 53 + 54 = 140, in 8 bits. Nintendo is 01 in
     * the old licensee code, or "01" in the new one if the old is 33. */
    expected[5] = 0x40;
    rom[HEADER_OLD_LICENSEE] = 0x01;
    assert_cpu_registers(expected);
    rom[HEADER_OLD_LICENSEE] = 0x33;
    memcpy(rom + HEADER_NEW_LICENSEE, "01", 2);
    assert_cpu_registers(expected);
    rom[HEADER_OLD_LICENSEE] = 0x32;
    expected[5] = 0x00;
    assert_cpu_registers(expected);

    /* All 16 bytes count, the last one too. */
    rom[HEADER_OLD_LICENSEE] = 0x01;
    rom[HEADER_CGB_FLAG] = 0x02;
    expected[5] = 0x42;
    assert_cpu_registers(expected);

    /* The two sums for which the boot ROM also puts the logo on the map. */
    expected[0] = 0x1A;
    expected[1] = 0x99;
    expected[5] = 0x43;
    rom[HEADER_CGB_FLAG] = 0x03;
    assert_cpu_registers(expected);
    expected[5] = 0x58;
    rom[HEADER_CGB_FLAG] = 0x18;
    assert_cpu_registers(expected);
}

/* The logo is in the tiles, but on the map only for those two sums. */
static void test_logo_is_seldom_on_the_map(void)
{
    static const uint8_t code[] = {
        0xAF, 0xE0, 0x40,           /* LCD off, so that VRAM can be read */
        0xFA, 0x10, 0x80, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,   /* 8010 */
        0xFA, 0x04, 0x99, 0xE0, 0x01, 0x3E, 0x81, 0xE0, 0x02,   /* 9904 */
        0x18, 0xFE
    };
    static const struct {
        uint8_t cgb_flag;
        uint8_t title;
        uint8_t map;
    } cases[] = {
        { CGB_FLAG_ONLY, 0x43, 0x00 },
        { CGB_FLAG_NONE, 0x42, 0x00 },
        { CGB_FLAG_NONE, 0x43, 0x01 },
        { CGB_FLAG_NONE, 0x58, 0x01 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        clear_rom(cases[i].cgb_flag);
        rom[0x0104] = 0xCE;
        rom[HEADER_TITLE] = cases[i].title;
        rom[HEADER_OLD_LICENSEE] = 0x01;

        SerialLog log = run_on_cgb(code, sizeof(code));

        assert(log.length == 2);
        assert(log.bytes[0] == 0xF0);
        assert(log.bytes[1] == cases[i].map);
    }
}

/* Reads FF00 + `low_address` after `nops` NOPs. */
static uint8_t read_register(uint8_t cgb_flag, uint8_t low_address,
                             size_t nops)
{
    const uint8_t read[] = {
        0xF0, low_address,          /* LDH A,[address] */
        0xE0, 0x01,                 /* LDH [SB],A */
        0x3E, 0x81, 0xE0, 0x02,     /* start the transfer */
        0x18, 0xFE                  /* spin */
    };
    static uint8_t code[1200];

    memset(code, 0, sizeof(code));
    assert(nops + sizeof(read) <= sizeof(code));
    memcpy(code + nops, read, sizeof(read));
    clear_rom(cgb_flag);

    SerialLog log = run_on_cgb(code, nops + sizeof(read));

    assert(log.length == 1);

    return log.bytes[0];
}

static void test_io_registers(void)
{
    static const struct {
        uint8_t address;
        uint8_t compatibility;
        uint8_t cgb;
    } expected[] = {
        /* What differs from the DMG. */
        { 0x00, 0xFF, 0xCF },                           /* P1 */
        { 0x02, 0x7E, 0x7C },                           /* SC */
        { 0x46, 0x00, 0x00 },                           /* DMA */
        { 0x4D, 0xFF, 0x7E },                           /* KEY1 */
        { 0x4F, 0xFE, 0xFE },                           /* VBK */
        { 0x68, 0xC8, 0xC0 }, { 0x69, 0xFF, 0xFF },     /* BCPS, BCPD */
        { 0x6A, 0xD0, 0xC1 }, { 0x6B, 0xFF, 0x00 },     /* OCPS, OCPD */
        { 0x6C, 0xFF, 0xFE },                           /* OPRI */
        { 0x70, 0xFF, 0xF8 },                           /* SVBK */
        { 0x72, 0x00, 0x00 }, { 0x73, 0x00, 0x00 },     /* undocumented */
        { 0x74, 0xFF, 0x00 }, { 0x75, 0x8F, 0x8F },
        { 0x76, 0x00, 0x00 }, { 0x77, 0x00, 0x00 },     /* PCM12, PCM34 */
        { 0x30, 0x00, 0x00 }, { 0x31, 0xFF, 0xFF },     /* wave RAM */
        { 0x3E, 0x00, 0x00 }, { 0x3F, 0xFF, 0xFF },

        /* Some of what does not. */
        { 0x07, 0xF8, 0xF8 },                           /* TAC */
        { 0x0F, 0xE1, 0xE1 },                           /* IF */
        { 0x11, 0xBF, 0xBF }, { 0x12, 0xF3, 0xF3 },     /* NR11, NR12 */
        { 0x25, 0xF3, 0xF3 }, { 0x26, 0xF1, 0xF1 },     /* NR51, NR52 */
        { 0x40, 0x91, 0x91 }, { 0x47, 0xFC, 0xFC }      /* LCDC, BGP */
    };

    for (size_t i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
        uint8_t address = expected[i].address;
        uint8_t compatibility = read_register(CGB_FLAG_NONE, address, 0);
        uint8_t cgb = read_register(CGB_FLAG_ONLY, address, 0);

        if (compatibility != expected[i].compatibility ||
            cgb != expected[i].cgb) {
            fprintf(stderr, "FF%02X: got %02X and %02X, want %02X and %02X\n",
                    address, compatibility, cgb, expected[i].compatibility,
                    expected[i].cgb);
        }

        assert(compatibility == expected[i].compatibility);
        assert(cgb == expected[i].cgb);
    }
}

/*
 * Channel 1 still plays the boot ROM's second note, at volume 0. The boot ROM
 * writes 80 to NR11, so a length of 64, then C1 to NR13 and 87 to NR14 (its
 * disassembly), a duty step of 63 * 4 cycles. Where in the waveform the
 * channel is comes from gambatte's ch1_init_pos ROMs, checked on a CPU CGB C,
 * and the sequencer's step from its ch*_init_*_counter_timing ROMs.
 */
static void test_boot_note(void)
{
    static const uint8_t flags[] = { CGB_FLAG_NONE, CGB_FLAG_ONLY };
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_CGB);

    for (size_t i = 0; i < sizeof(flags); i++) {
        load(emulator, flags[i]);

        const ApuChannel *channel = &emulator->apu.channel[0];

        assert(channel->enabled && channel->volume == 0);
        assert(channel->length == 64);
        assert(channel->position == 6);
        assert(channel->duty_high);     /* step 6 of 10000111 */
        assert(channel->timer == 148);
        assert(emulator->apu.frame_step == 0);

        /* The next duty step comes after that and lasts 252 cycles. */
        apu_step(&emulator->apu, 148, 0);
        assert(channel->position == 7);
        assert(channel->timer == 252);
    }

    emulator_destroy(emulator);
}

/* The colours of `count` palettes from `first` on are these four. */
static void assert_palettes(const uint8_t *memory, size_t first, size_t count,
                            const uint16_t colors[4])
{
    for (size_t i = first * 4; i < (first + count) * 4; i++) {
        unsigned got = memory[2 * i] | (unsigned)memory[2 * i + 1] << 8;

        if (got != colors[i % 4]) {
            fprintf(stderr, "palette %zu, color %zu: got %04X, want %04X\n",
                    i / 4, i % 4, got, colors[i % 4]);
        }

        assert(got == colors[i % 4]);
    }
}

/* CGB mode starts with a white background. In compatibility mode the first
 * palettes have the colours of a game the boot ROM does not know. */
static void test_palette_memory(void)
{
    static const uint16_t white[4] = { 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF };
    static const uint16_t unset[4] = { 0, 0, 0, 0 };

    /* FFFFFF, 7BFF31, 0063C6 and 000000, then FFFFFF, FF8484, 943939 and
     * 000000, in 5 bits a channel with red lowest. */
    static const uint16_t background[4] = { 0x7FFF, 0x1BEF, 0x6180, 0x0000 };
    static const uint16_t sprites[4] = { 0x7FFF, 0x421F, 0x1CF2, 0x0000 };
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, EMULATOR_MODEL_CGB);

    load(emulator, CGB_FLAG_ONLY);
    assert_palettes(emulator->ppu.bg_palettes, 0, 8, white);
    assert_palettes(emulator->ppu.obj_palettes, 0, 8, unset);

    load(emulator, CGB_FLAG_NONE);
    assert_palettes(emulator->ppu.bg_palettes, 0, 1, background);
    assert_palettes(emulator->ppu.bg_palettes, 1, 7, white);
    assert_palettes(emulator->ppu.obj_palettes, 0, 2, sprites);
    assert_palettes(emulator->ppu.obj_palettes, 2, 6, unset);

    emulator_destroy(emulator);
}

/* Mooneye's boot_div-cgbABCDE: DIV turns 27 right before a read that comes 27
 * NOPs after the jump, and a read one M-cycle earlier still gives 26. */
static void test_div(void)
{
    assert(read_register(CGB_FLAG_NONE, 0x04, 26) == 0x26);
    assert(read_register(CGB_FLAG_NONE, 0x04, 27) == 0x27);
}

/*
 * What gambatte's ROMs read at the start of CGB mode on a CPU CGB C. Theirs
 * have two jumps before the NOPs, 8 M-cycles, where the ROMs here have a NOP
 * and a jump, 5, so 3 NOPs more give the same moment.
 */
static void test_time_at_entry_in_cgb_mode(void)
{
    static const struct {
        uint8_t address;
        size_t nops;
        uint8_t value;
    } reads[] = {
        { 0x04, 13 + 3, 0x1E },         /* div/start_inc_1 */
        { 0x04, 14 + 3, 0x1F },         /* div/start_inc_2 */
        { 0x44, 0 + 3, 0x90 },          /* display_startstate/ly */
        { 0x41, 1151 + 3, 0x87 },       /* display_startstate/stat_1 */
        { 0x41, 1152 + 3, 0x84 }        /* display_startstate/stat_2 */
    };

    for (size_t i = 0; i < sizeof(reads) / sizeof(reads[0]); i++) {
        assert(read_register(CGB_FLAG_ONLY, reads[i].address, reads[i].nops)
               == reads[i].value);
    }
}

int main(void)
{
    test_default_is_auto();
    test_model_is_used_from_the_next_load();
    test_auto_follows_the_header();
    test_model_names();
    test_new_machine_shows_white();
    test_cpu_registers_in_cgb_mode();
    test_cpu_registers_in_compatibility_mode();
    test_logo_is_seldom_on_the_map();
    test_io_registers();
    test_boot_note();
    test_palette_memory();
    test_div();
    test_time_at_entry_in_cgb_mode();

    assert(remove(rom_path) == 0);
    printf("Emulator model tests passed!\n");

    return 0;
}
