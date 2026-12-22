/*
 * The OAM bug end to end: a program fills OAM, switches the LCD on, runs
 * one instruction with an address in FE00-FEFF during line 1's OAM scan,
 * switches the LCD off and sends OAM over the serial port. Only the
 * emulator.h interface is used.
 *
 * Which row the scan is reading at that moment depends on timing that the
 * Blargg oam_bug ROMs check, so these tests look only at the shape of the
 * damage: how many rows changed, which row they were copied from, and what
 * word 0 became. That shape tells which instruction does what.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <emulator.h>

#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    CODE_ADDRESS = 0x0150,
    TABLE_ADDRESS = 0x0400,
    OAM_SIZE = 160,
    ROWS = 20
};

static const char *rom_path = "test_emulator_oam_bug_rom.gb";

/* The console the cases run on, and the ROM's CGB flag. */
static EmulatorModel model = EMULATOR_MODEL_DMG;
static uint8_t cgb_flag;

typedef struct SerialLog {
    uint8_t bytes[OAM_SIZE];
    size_t length;
} SerialLog;

static void log_serial(void *context, uint8_t byte)
{
    SerialLog *log = context;

    assert(log->length < OAM_SIZE);
    log->bytes[log->length++] = byte;
}

/*
 * Row k: word 0 is CCCC on even rows and AAAA on odd ones, word 2 is F0F0,
 * and words 1 and 3 name the row. Against the row before it, a write then
 * gives word 0 = E8E8 on any row, and a read EAEA or ECEC.
 */
static void make_table(uint8_t table[OAM_SIZE])
{
    for (unsigned row = 0; row < ROWS; row++) {
        uint8_t *r = table + row * 8;
        uint8_t w0 = row % 2 == 0 ? 0xCC : 0xAA;

        r[0] = w0;
        r[1] = w0;
        r[2] = (uint8_t)row;
        r[3] = (uint8_t)(0x40 + row);
        r[4] = 0xF0;
        r[5] = 0xF0;
        r[6] = (uint8_t)(0x80 + row);
        r[7] = (uint8_t)(0xC0 + row);
    }
}

/* Runs `setup`, then `trigger` early in line 1's OAM scan; returns OAM. */
static void run_case(const uint8_t *setup, size_t setup_size,
                     const uint8_t *trigger, size_t trigger_size,
                     uint8_t oam[OAM_SIZE])
{
    static uint8_t rom[ROM_SIZE];
    static const uint8_t entry[] = { 0xC3, 0x50, 0x01 };   /* JP 0x0150 */
    static const uint8_t fill[] = {
        0xF3,                       /* DI */
        0x3E, 0x00, 0xE0, 0x40,     /* LCD off */
        0x21, 0x00, 0x04,           /* LD HL,table */
        0x11, 0x00, 0xFE,           /* LD DE,OAM */
        0x06, 0xA0,                 /* LD B,160 */
        0x2A,                       /* copy: LD A,[HL+] */
        0x12,                       /* LD [DE],A */
        0x13,                       /* INC DE */
        0x05,                       /* DEC B */
        0x20, 0xFA                  /* JR NZ,copy */
    };
    static const uint8_t sync[] = {
        0x3E, 0x91, 0xE0, 0x40,     /* LCD on */
        0xF0, 0x44,                 /* wait: LDH A,[LY] */
        0xFE, 0x01,                 /* CP 1 */
        0x20, 0xFA,                 /* JR NZ,wait */
        0x00, 0x00                  /* NOP, NOP */
    };
    static const uint8_t report[] = {
        0x3E, 0x00, 0xE0, 0x40,     /* LCD off */
        0x31, 0xFE, 0xFF,           /* LD SP,0xFFFE */
        0x21, 0x00, 0xFE,           /* LD HL,OAM */
        0x06, 0xA0,                 /* LD B,160 */
        0x2A,                       /* send: LD A,[HL+] */
        0xE0, 0x01,                 /* LDH [SB],A */
        0x3E, 0x81, 0xE0, 0x02,     /* start the transfer */
        0x05,                       /* DEC B */
        0x20, 0xF6,                 /* JR NZ,send */
        0x18, 0xFE                  /* spin */
    };
    size_t n = CODE_ADDRESS;

    memset(rom, 0, sizeof(rom));
    memcpy(rom + 0x0100, entry, sizeof(entry));
    memcpy(rom + n, fill, sizeof(fill));
    n += sizeof(fill);
    memcpy(rom + n, setup, setup_size);
    n += setup_size;
    memcpy(rom + n, sync, sizeof(sync));
    n += sizeof(sync);
    memcpy(rom + n, trigger, trigger_size);
    n += trigger_size;
    memcpy(rom + n, report, sizeof(report));
    n += sizeof(report);
    assert(n <= TABLE_ADDRESS);
    make_table(rom + TABLE_ADDRESS);
    rom[0x0143] = cgb_flag;
    test_write_file(rom_path, rom, ROM_SIZE);

    SerialLog log;
    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    memset(&log, 0, sizeof(log));
    emulator_set_model(emulator, model);
    emulator_set_serial_output(emulator, log_serial, &log);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(emulator_run_cycles(emulator, 200000) == EMULATOR_OK);
    assert(log.length == OAM_SIZE);
    memcpy(oam, log.bytes, OAM_SIZE);
    emulator_destroy(emulator);
}

/*
 * The damage, as found by comparing OAM with the table: the changed rows
 * (which must be consecutive), the table row that words 1-3 of all of them
 * were copied from, and word 0 of the first one.
 */
typedef struct Damage {
    unsigned first;
    unsigned count;
    unsigned source;
    uint16_t word0;
} Damage;

static Damage find_damage(const uint8_t oam[OAM_SIZE])
{
    uint8_t table[OAM_SIZE];
    Damage damage = { 0, 0, ROWS, 0 };

    make_table(table);

    for (unsigned row = 0; row < ROWS; row++) {
        if (memcmp(oam + row * 8, table + row * 8, 8) == 0) {
            continue;
        }

        if (damage.count == 0) {
            damage.first = row;
            damage.word0 = (uint16_t)(oam[row * 8] | (oam[row * 8 + 1] << 8));
        }

        assert(row == damage.first + damage.count);
        damage.count++;

        for (unsigned source = 0; source < ROWS; source++) {
            if (memcmp(oam + row * 8 + 2, table + source * 8 + 2, 6) == 0) {
                assert(damage.source == ROWS || damage.source == source);
                damage.source = source;
            }
        }

        /* Every changed row is the same as the first one. */
        assert(memcmp(oam + row * 8, oam + damage.first * 8, 8) == 0);
    }

    return damage;
}

static Damage damage_of(const uint8_t *setup, size_t setup_size,
                        const uint8_t *trigger, size_t trigger_size)
{
    uint8_t oam[OAM_SIZE];

    run_case(setup, setup_size, trigger, trigger_size, oam);

    return find_damage(oam);
}

#define DAMAGE(setup, trigger) \
    damage_of(setup, sizeof(setup), trigger, sizeof(trigger))

/* One write: the row being read takes words 1-3 of the row before. */
static void assert_one_write(Damage damage)
{
    assert(damage.count == 1);
    assert(damage.first >= 1);
    assert(damage.source == damage.first - 1);
    assert(damage.word0 == 0xE8E8);
}

static void test_inc_and_dec_rr(void)
{
    static const uint8_t de_oam[] = { 0x11, 0x00, 0xFE };  /* LD DE,FE00 */
    static const uint8_t inc_de[] = { 0x13 };
    static const uint8_t dec_de[] = { 0x1B };

    assert_one_write(DAMAGE(de_oam, inc_de));
    assert_one_write(DAMAGE(de_oam, dec_de));
}

static void test_reads_and_writes(void)
{
    static const uint8_t hl_oam[] = { 0x21, 0x00, 0xFE };  /* LD HL,FE00 */
    static const uint8_t hl_unusable[] = { 0x21, 0xF0, 0xFE };
    static const uint8_t ld_a_hl[] = { 0x7E };
    static const uint8_t ld_hl_a[] = { 0x77 };
    static const uint8_t ld_hli_a[] = { 0x22 };    /* the increment adds nothing */

    Damage read = DAMAGE(hl_oam, ld_a_hl);

    assert(read.count == 1);
    assert(read.first >= 1 && read.source == read.first - 1);
    assert(read.word0 == 0xEAEA || read.word0 == 0xECEC);

    /* FEA0-FEFF is on the OAM bus too. */
    Damage unusable = DAMAGE(hl_unusable, ld_a_hl);

    assert(unusable.count == 1);
    assert(unusable.word0 == 0xEAEA || unusable.word0 == 0xECEC);

    assert_one_write(DAMAGE(hl_oam, ld_hl_a));
    assert_one_write(DAMAGE(hl_oam, ld_hli_a));
}

/*
 * A read and an increment in the same M-cycle (LD A,[HL+], and the first
 * read of POP): the row before the one being read is copied over it and
 * over the row two before, so three rows match the middle one, then a pop's
 * second read copies them into the next row too.
 */
static void test_read_with_increment(void)
{
    static const uint8_t hl_oam[] = { 0x21, 0x00, 0xFE };
    static const uint8_t sp_oam[] = { 0x31, 0x00, 0xFE };  /* LD SP,FE00 */
    static const uint8_t ld_a_hli[] = { 0x2A };
    static const uint8_t ld_a_hld[] = { 0x3A };
    static const uint8_t pop_de[] = { 0xD1 };

    static const uint8_t *const loads[] = { ld_a_hli, ld_a_hld };

    for (size_t i = 0; i < 2; i++) {
        Damage damage = damage_of(hl_oam, sizeof(hl_oam), loads[i], 1);

        assert(damage.count == 3);
        assert(damage.source == damage.first + 1);
        assert(damage.word0 == 0xE8E8);
    }

    Damage pop = DAMAGE(sp_oam, pop_de);

    assert(pop.count == 4);
    assert(pop.source == pop.first + 1);
    assert(pop.word0 == 0xE8E8);
}

/*
 * PUSH: SP on the bus as it is decremented, then the two writes, each a
 * write on the next row, so three rows take words 1-3 of the row before
 * the first.
 */
static void test_push(void)
{
    static const uint8_t sp_oam[] = { 0x31, 0x20, 0xFE };  /* LD SP,FE20 */
    static const uint8_t push_de[] = { 0xD5 };

    Damage push = DAMAGE(sp_oam, push_de);

    assert(push.count == 3);
    assert(push.first >= 1 && push.source == push.first - 1);
    assert(push.word0 == 0xE8E8);
}

/* Only the value before the increment or decrement counts. */
static void test_non_causes(void)
{
    static const uint8_t de_below[] = { 0x11, 0xFF, 0xFD };    /* FDFF */
    static const uint8_t de_above[] = { 0x11, 0x00, 0xFF };    /* FF00 */
    static const uint8_t inc_de[] = { 0x13 };
    static const uint8_t dec_de[] = { 0x1B };

    assert(DAMAGE(de_below, inc_de).count == 0);
    assert(DAMAGE(de_above, dec_de).count == 0);
}

/* The CGB does not have the bug, whatever it runs. */
static void test_not_on_a_cgb(void)
{
    static const uint8_t flags[] = { 0x00, 0xC0 };
    static const uint8_t hl_oam[] = { 0x21, 0x00, 0xFE };
    static const uint8_t de_oam[] = { 0x11, 0x00, 0xFE };
    static const uint8_t ld_a_hl[] = { 0x7E };
    static const uint8_t ld_a_hli[] = { 0x2A };
    static const uint8_t ld_hl_a[] = { 0x77 };
    static const uint8_t inc_de[] = { 0x13 };

    model = EMULATOR_MODEL_CGB;

    for (size_t i = 0; i < sizeof(flags); i++) {
        cgb_flag = flags[i];
        assert(DAMAGE(hl_oam, ld_a_hl).count == 0);
        assert(DAMAGE(hl_oam, ld_a_hli).count == 0);
        assert(DAMAGE(hl_oam, ld_hl_a).count == 0);
        assert(DAMAGE(de_oam, inc_de).count == 0);
    }

    model = EMULATOR_MODEL_DMG;
    cgb_flag = 0;
}

int main(void)
{
    test_inc_and_dec_rr();
    test_reads_and_writes();
    test_read_with_increment();
    test_push();
    test_non_causes();
    test_not_on_a_cgb();
    remove(rom_path);

    printf("OAM bug tests passed!\n");

    return 0;
}
