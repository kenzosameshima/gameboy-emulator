/*
 * The CGB's VRAM DMA: HDMA1 to HDMA5, the general-purpose and the HBlank
 * transfer, and how long each holds the CPU. src/hdma.c says where each rule
 * comes from; a test names the source of the values it expects.
 *
 * The programs run on the whole machine. The tests reach into it through
 * emulator_internal.h, to start from an exact moment and see one step at a
 * time.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../src/emulator_internal.h"
#include "test_util.h"

enum {
    ROM_SIZE = 0x8000,
    CODE = 0x0150,
    NOPS = 0x1000,              /* nothing but NOPs from here on */
    ROM_DATA = 0x4000,
    SOURCE = 0xC100,
    PROGRAM = 0xC800,           /* small programs written by a test */

    FLAG_NONE = 0x00,
    FLAG_CGB = 0x80,

    KEY1 = 0xFF4D,
    VBK = 0xFF4F,
    HDMA1 = 0xFF51,
    HDMA5 = 0xFF55,
    SVBK = 0xFF70,

    BLOCK = 16,

    /*
     * What a transfer adds to the step it falls in, in real T-cycles: 32 for
     * each block at either speed (Pan Docs) and one M-cycle of the CPU for
     * the whole transfer (what mealybug's hdma_timing-C reads from DIV;
     * SameBoy and gambatte count the same).
     */
    BLOCK_CYCLES = 32,
    START_CYCLES = 4,
    START_CYCLES_DOUBLE = 2,

    MODE_HBLANK = 0,
    MODE_VBLANK = 1,
    MODE_DRAWING = 3
};

static const char *rom_path = "test_cgb_hdma_rom.gb";

static Emulator *boot_on(EmulatorModel model, uint8_t cgb_flag)
{
    static uint8_t rom[ROM_SIZE];

    memset(rom, 0, sizeof(rom));

    for (unsigned i = 0; i < 0x100; i++) {
        rom[ROM_DATA + i] = (uint8_t)(i ^ 0x5A);
    }

    rom[0x0143] = cgb_flag;
    rom[0x0147] = 0x1A;             /* MBC5 with RAM, 32 KiB of it */
    rom[0x0149] = 0x03;
    test_write_file(rom_path, rom, sizeof(rom));

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, model);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);

    /* No interrupt is enabled or waiting, and no button is selected. */
    bus_write(&emulator->bus, 0xFFFF, 0x00);
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    bus_write(&emulator->bus, JOYPAD_ADDRESS, 0x30);
    emulator->cpu.registers.pc = NOPS;

    for (unsigned i = 0; i < 0x700; i++) {
        bus_write(&emulator->bus, (uint16_t)(SOURCE + i),
                  (uint8_t)(i * 7 + (i >> 8) + 1));
    }

    return emulator;
}

static Emulator *boot(void)
{
    return boot_on(EMULATOR_MODEL_CGB, FLAG_CGB);
}

static void lcd_off(Emulator *emulator)
{
    bus_write(&emulator->bus, PPU_LCDC_ADDRESS, 0x11);
}

/* Runs one step and returns the real time it took. */
static uint64_t step(Emulator *emulator)
{
    uint64_t start = emulator_cycles(emulator);

    assert(emulator_step(emulator) == EMULATOR_OK);

    return emulator_cycles(emulator) - start;
}

static uint64_t nop(Emulator *emulator)
{
    emulator->cpu.registers.pc = NOPS;

    return step(emulator);
}

/* Runs NOPs until the PPU has got to this dot of the line. */
static void run_to(Emulator *emulator, unsigned ly, unsigned dot)
{
    const Ppu *ppu = &emulator->ppu;

    for (unsigned steps = 0; ppu->ly != ly || ppu->line_dot < dot; steps++) {
        assert(steps < 80000);
        nop(emulator);
    }
}

static unsigned mode(Emulator *emulator)
{
    return bus_read(&emulator->bus, PPU_STAT_ADDRESS) & 0x03;
}

static uint8_t hdma5(Emulator *emulator)
{
    return bus_read(&emulator->bus, HDMA5);
}

static void set_addresses(Emulator *emulator, uint16_t source, uint16_t dest)
{
    const uint8_t bytes[] = {
        (uint8_t)(source >> 8), (uint8_t)source,
        (uint8_t)(dest >> 8), (uint8_t)dest
    };

    for (unsigned i = 0; i < sizeof(bytes); i++) {
        bus_write(&emulator->bus, (uint16_t)(HDMA1 + i), bytes[i]);
    }
}

/* Writes HDMA5 and runs a NOP, in which what starts at once is done. */
static uint64_t start(Emulator *emulator, uint8_t value)
{
    bus_write(&emulator->bus, HDMA5, value);

    return nop(emulator);
}

/* VRAM at `offset`, in both banks together, holds the bytes of SOURCE. */
static bool copied(const Emulator *emulator, unsigned offset, unsigned from,
                   unsigned size)
{
    return memcmp(emulator->ppu.vram + offset,
                  emulator->memory.wram + (SOURCE - 0xC000) + from,
                  size) == 0;
}

static bool untouched(const Emulator *emulator, unsigned offset, unsigned size)
{
    for (unsigned i = 0; i < size; i++) {
        if (emulator->ppu.vram[offset + i] != 0) {
            return false;
        }
    }

    return true;
}

static void clear_vram(Emulator *emulator)
{
    memset(emulator->ppu.vram, 0, sizeof(emulator->ppu.vram));
}

static void run_program(Emulator *emulator, uint8_t first, uint8_t second)
{
    emulator->memory.wram[PROGRAM - 0xC000] = first;
    emulator->memory.wram[PROGRAM - 0xC000 + 1] = second;
    emulator->cpu.registers.pc = PROGRAM;
    step(emulator);
}

static void to_double_speed(Emulator *emulator)
{
    bus_write(&emulator->bus, PROGRAM, 0x10);
    bus_write(&emulator->bus, PROGRAM + 1, 0x00);
    bus_write(&emulator->bus, KEY1, 0x01);
    emulator->cpu.registers.pc = PROGRAM;
    step(emulator);

    while (emulator->cpu.halted) {
        step(emulator);
    }

    assert(emulator->speed.doubled);
}

/* ---- The registers ---- */

/* The addresses cannot be read, and nothing is under way after the boot ROM
 * (Pan Docs, "VRAM DMA Transfers" and "Power Up Sequence"). */
static void test_registers_read_ff(void)
{
    Emulator *emulator = boot();

    for (uint16_t address = HDMA1; address <= HDMA5; address++) {
        assert(bus_read(&emulator->bus, address) == 0xFF);
    }

    set_addresses(emulator, SOURCE, 0x8000);

    for (uint16_t address = HDMA1; address < HDMA5; address++) {
        assert(bus_read(&emulator->bus, address) == 0xFF);
    }

    emulator_destroy(emulator);
}

/* Without CGB mode there is no VRAM DMA (Pan Docs; Mooneye's boot_hwio-C and
 * unused_hwio-C read FF from all five in compatibility mode). */
static void test_only_in_cgb_mode(void)
{
    static const struct {
        EmulatorModel model;
        uint8_t cgb_flag;
    } machines[] = {
        { EMULATOR_MODEL_DMG, FLAG_CGB },
        { EMULATOR_MODEL_CGB, FLAG_NONE }
    };

    for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); i++) {
        Emulator *emulator = boot_on(machines[i].model, machines[i].cgb_flag);

        lcd_off(emulator);
        clear_vram(emulator);
        set_addresses(emulator, SOURCE, 0x8000);

        for (unsigned value = 0; value <= 0x80; value += 0x80) {
            assert(start(emulator, (uint8_t)value) == 4);

            for (uint16_t address = HDMA1; address <= HDMA5; address++) {
                assert(bus_read(&emulator->bus, address) == 0xFF);
            }
        }

        assert(untouched(emulator, 0, PPU_VRAM_SIZE));
        emulator_destroy(emulator);
    }
}

/* ---- The general-purpose transfer ---- */

/* The low 4 bits of both addresses are ignored, and so are the upper 3 of the
 * destination (Pan Docs; SameSuite gdma_addr_mask). */
static void test_general_transfer(void)
{
    Emulator *emulator = boot();

    lcd_off(emulator);
    clear_vram(emulator);
    set_addresses(emulator, SOURCE | 0x0F, 0x088F);
    start(emulator, 0x01);
    assert(hdma5(emulator) == 0xFF);
    assert(untouched(emulator, 0, 0x880));
    assert(copied(emulator, 0x880, 0, 2 * BLOCK));
    assert(untouched(emulator, 0x8A0, PPU_VRAM_SIZE - 0x8A0));

    /* The addresses stay where the copy ended (SameSuite gbc_dma_cont). */
    start(emulator, 0x00);
    assert(copied(emulator, 0x8A0, 2 * BLOCK, BLOCK));
    assert(untouched(emulator, 0x8B0, PPU_VRAM_SIZE - 0x8B0));

    /* One half of an address can be set on its own (Pan Docs). */
    bus_write(&emulator->bus, HDMA1 + 1, (uint8_t)SOURCE);
    bus_write(&emulator->bus, HDMA1 + 3, 0x00);
    start(emulator, 0x00);
    assert(copied(emulator, 0x800, 0, BLOCK));
    emulator_destroy(emulator);
}

/* The CPU stands still, for as long at either speed but for its own M-cycle,
 * and the rest of the machine goes on. */
static void test_general_transfer_time(void)
{
    static const unsigned blocks[] = { 1, 2, 128 };

    for (unsigned doubled = 0; doubled < 2; doubled++) {
        Emulator *emulator = boot();
        const Ppu *ppu = &emulator->ppu;
        unsigned own = doubled ? 2 + START_CYCLES_DOUBLE : 4 + START_CYCLES;

        if (doubled) {
            to_double_speed(emulator);
        }

        for (size_t i = 0; i < sizeof(blocks) / sizeof(blocks[0]); i++) {
            run_to(emulator, 144, 0);
            set_addresses(emulator, SOURCE, 0x8000);

            uint16_t divider = emulator->timer.divider;
            unsigned dots = ppu->ly * 456u + ppu->line_dot;
            uint64_t took = start(emulator, (uint8_t)(blocks[i] - 1));

            assert(took == own + blocks[i] * BLOCK_CYCLES);
            assert(emulator->cpu.registers.pc == NOPS + 1);
            assert(ppu->ly * 456u + ppu->line_dot == dots + took);
            assert((uint16_t)(emulator->timer.divider - divider) ==
                   took * (doubled ? 2 : 1));
            assert(nop(emulator) == (doubled ? 2 : 4));
        }

        emulator_destroy(emulator);
    }
}

/* An OAM DMA is not stopped, and an interrupt that comes during the copy is
 * served after the instruction the copy held up. */
static void test_the_machine_runs_on(void)
{
    Emulator *emulator = boot();

    lcd_off(emulator);
    set_addresses(emulator, SOURCE, 0x8000);
    bus_write(&emulator->bus, DMA_ADDRESS, 0xC1);
    nop(emulator);
    bus_write(&emulator->bus, 0xFF05, 0x00);            /* TIMA */
    bus_write(&emulator->bus, 0xFF07, 0x05);            /* every 16 cycles */
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_TIMER);
    emulator->cpu.ime = true;
    start(emulator, 0x7F);
    assert(!dma_is_copying(&emulator->dma));
    assert((emulator->interrupts.interrupt_flag & INTERRUPT_TIMER) != 0);
    assert(emulator->cpu.registers.pc == NOPS + 1);
    assert(step(emulator) == 20);
    assert(emulator->cpu.registers.pc == 0x0050);
    emulator_destroy(emulator);
}

enum {
    OAM_PAGE = 0xC4,            /* what the OAM DMA copies */
    OAM_BEFORE = 0xEE
};

/*
 * Starts an OAM DMA, runs `nops` M-cycles, and then a NOP with a transfer of
 * `blocks` blocks from C140 in it. Checks OAM after that and when the OAM DMA is
 * over.
 *
 * Counting from the write to FF46 as 0, the OAM DMA has a place of OAM for every
 * M-cycle from 2 to 161. The M-cycle before the first block is one like any
 * other. In those of the blocks OAM gets the last byte the VRAM DMA read, at
 * the low byte of its address, and the place the OAM DMA had come to is left
 * out. Other M-cycles copy as always.
 */
static void check_blocks_during_oam_dma(bool doubled, unsigned nops,
                                        unsigned blocks)
{
    Emulator *emulator = boot();
    uint8_t expected[DMA_BYTES];
    unsigned per_cycle = doubled ? 1 : 2;
    unsigned first = nops + 1;
    unsigned end = first + blocks * BLOCK / per_cycle;
    const uint8_t *own = emulator->memory.wram + ((OAM_PAGE << 8) - 0xC000);
    const uint8_t *block = emulator->memory.wram + (SOURCE + 0x40 - 0xC000);

    if (doubled) {
        to_double_speed(emulator);
    }

    lcd_off(emulator);
    memset(emulator->ppu.oam, OAM_BEFORE, sizeof(emulator->ppu.oam));
    memset(expected, OAM_BEFORE, sizeof(expected));
    set_addresses(emulator, SOURCE + 0x40, 0x8000);
    bus_write(&emulator->bus, DMA_ADDRESS, OAM_PAGE);

    for (unsigned i = 0; i < nops; i++) {
        nop(emulator);
    }

    start(emulator, (uint8_t)(blocks - 1));

    for (unsigned cycle = 0; cycle < DMA_BYTES + 2; cycle++) {
        if (cycle == end + 1) {
            assert(memcmp(emulator->ppu.oam, expected, DMA_BYTES) == 0);
        }

        if (cycle < 2) {
            continue;
        }

        if (cycle >= first && cycle < end) {
            unsigned byte = (cycle - first + 1) * per_cycle - 1;

            expected[0x40 + byte] = block[byte];
        } else {
            expected[cycle - 2] = own[cycle - 2];
        }
    }

    for (unsigned i = end + 1; i < DMA_BYTES + 2; i++) {
        assert(dma_is_copying(&emulator->dma));
        nop(emulator);
    }

    assert(!dma_is_copying(&emulator->dma));
    assert(memcmp(emulator->ppu.oam, expected, DMA_BYTES) == 0);

    /* The VRAM DMA has lost nothing by it. */
    assert(copied(emulator, 0, 0x40, blocks * BLOCK));
    emulator_destroy(emulator);
}

/*
 * An OAM DMA that runs meanwhile takes the VRAM DMA's bytes (the dumps that come
 * with gambatte's oamdmasrc*_gdmasrc*_oamdumper ROMs). One that begins or ends
 * between two bytes of a block takes only those of its own time (gambatte
 * oamdmasrcC000_hdmasrc0000, where it ends).
 */
static void test_oam_dma_takes_the_bytes(void)
{
    static const unsigned nops[] = {
        0, 1, 2, 3, 6, 50, 100, 151, 152, 153, 154, 157, 158, 159, 160, 161
    };

    for (unsigned blocks = 1; blocks <= 3; blocks += 2) {
        for (size_t i = 0; i < sizeof(nops) / sizeof(nops[0]); i++) {
            check_blocks_during_oam_dma(false, nops[i], blocks);
            check_blocks_during_oam_dma(true, nops[i], blocks);
        }
    }
}

/*
 * A byte from an address that ends in A0 or more is put behind OAM, where bits 3
 * and 4 of the address do not count (the same dumps, of the ROMs with _gdmalen13;
 * for double speed this is assumed). The blocks here go from xx90 to xxFF, so
 * over the end of OAM. With 144 NOPs before them, xxA0 is the last byte that the
 * OAM DMA takes at double speed.
 */
static void test_oam_dma_takes_bytes_behind_oam(void)
{
    for (unsigned variant = 0; variant < 4; variant++) {
        bool doubled = (variant & 1) != 0;
        unsigned nops = (variant & 2) != 0 ? 144 : 1;
        Emulator *emulator = boot();
        const uint8_t *page = emulator->memory.wram + (SOURCE - 0xC000);
        uint8_t oam[DMA_BYTES];
        uint8_t behind[PPU_OAM_EXTRA_SIZE];
        unsigned per_cycle = doubled ? 1 : 2;

        if (doubled) {
            to_double_speed(emulator);
        }

        lcd_off(emulator);
        memset(emulator->ppu.oam, OAM_BEFORE, sizeof(emulator->ppu.oam));
        memset(emulator->ppu.oam_extra, OAM_BEFORE,
               sizeof(emulator->ppu.oam_extra));
        memcpy(oam, emulator->ppu.oam, sizeof(oam));
        memcpy(behind, emulator->ppu.oam_extra, sizeof(behind));
        set_addresses(emulator, SOURCE + 0x90, 0x8000);
        bus_write(&emulator->bus, DMA_ADDRESS, OAM_PAGE);

        for (unsigned i = 0; i < nops; i++) {
            nop(emulator);
        }

        start(emulator, 0x06);

        for (unsigned low = 0x90 + per_cycle - 1; low <= 0xFF;
             low += per_cycle) {
            unsigned cycle = nops + 1 + (low - 0x90) / per_cycle;

            /* Those the OAM DMA copies in, counted from the write to FF46. */
            if (cycle < 2 || cycle >= DMA_BYTES + 2) {
                continue;
            }

            if (low < DMA_BYTES) {
                oam[low] = page[low];
            } else {
                behind[(low - DMA_BYTES) / 32 * 8 + low % 8] = page[low];
            }
        }

        assert(memcmp(emulator->ppu.oam + 0x90, oam + 0x90, 0x10) == 0);
        assert(memcmp(emulator->ppu.oam_extra, behind, sizeof(behind)) == 0);
        emulator_destroy(emulator);
    }
}

/* ---- Where the bytes come from and go to ---- */

static void test_sources(void)
{
    Emulator *emulator = boot();
    Bus *bus = &emulator->bus;

    lcd_off(emulator);

    /* ROM and cartridge RAM. */
    set_addresses(emulator, ROM_DATA, 0x8000);
    start(emulator, 0x00);
    assert(emulator->ppu.vram[0] == 0x5A && emulator->ppu.vram[15] == 0x55);

    bus_write(bus, 0x0000, 0x0A);
    bus_write(bus, 0xA120, 0x77);
    set_addresses(emulator, 0xA120, 0x8000);
    start(emulator, 0x00);
    assert(emulator->ppu.vram[0] == 0x77);

    /* The work RAM and VRAM banks are those selected (Pan Docs). */
    bus_write(bus, SVBK, 0x05);
    bus_write(bus, 0xD230, 0x55);
    bus_write(bus, SVBK, 0x02);
    bus_write(bus, 0xD230, 0x22);
    bus_write(bus, VBK, 0x01);
    set_addresses(emulator, 0xD230, 0x9000);
    start(emulator, 0x00);
    bus_write(bus, SVBK, 0x05);
    bus_write(bus, VBK, 0x00);
    set_addresses(emulator, 0xD230, 0x9000);
    start(emulator, 0x00);
    assert(emulator->ppu.vram[PPU_VRAM_SIZE + 0x1000] == 0x22);
    assert(emulator->ppu.vram[0x1000] == 0x55);
    emulator_destroy(emulator);
}

/*
 * VRAM and E000 and up are no source: Pan Docs calls what comes out of VRAM
 * garbage, and SameBoy and gambatte read nothing for either and take what is
 * on the bus. This machine has FF there. The address still moves on, past
 * FFFF to ROM (gambatte dma_src_wrap).
 */
static void test_sources_that_give_nothing(void)
{
    static const uint16_t sources[] = { 0x8800, 0x9FF0, 0xE100, 0xFE00, 0xFF80 };
    Emulator *emulator = boot();

    lcd_off(emulator);
    memset(emulator->ppu.vram, 0x11, sizeof(emulator->ppu.vram));

    for (size_t i = 0; i < sizeof(sources) / sizeof(sources[0]); i++) {
        memset(emulator->ppu.vram, 0x11, BLOCK);
        set_addresses(emulator, sources[i], 0x8000);
        start(emulator, 0x00);

        for (unsigned byte = 0; byte < BLOCK; byte++) {
            assert(emulator->ppu.vram[byte] == 0xFF);
        }
    }

    set_addresses(emulator, 0xFFF0, 0x8000);
    start(emulator, 0x14);
    assert(emulator->ppu.vram[0x0F] == 0xFF);

    for (unsigned i = 0; i < 0x140; i++) {
        assert(emulator->ppu.vram[BLOCK + i] == bus_read(&emulator->bus,
                                                         (uint16_t)i));
    }

    emulator_destroy(emulator);
}

/*
 * The destination is a 16-bit counter of which VRAM gets the low 13 bits: it
 * goes from 9FFF on to the start of the bank, and the transfer ends when the
 * counter overflows (Pan Docs, SameBoy, gambatte). HDMA5 then has the blocks
 * that are left, with bit 7 set (SameBoy, gambatte).
 */
static void test_destination_wraps(void)
{
    Emulator *emulator = boot();

    lcd_off(emulator);
    clear_vram(emulator);
    set_addresses(emulator, SOURCE, 0x9FF0);
    start(emulator, 0x01);
    assert(hdma5(emulator) == 0xFF);
    assert(copied(emulator, 0x1FF0, 0, BLOCK));
    assert(copied(emulator, 0x0000, BLOCK, BLOCK));
    assert(untouched(emulator, PPU_VRAM_SIZE, PPU_VRAM_SIZE));

    clear_vram(emulator);
    set_addresses(emulator, SOURCE, 0xFFF0);
    assert(start(emulator, 0x04) == 4 + START_CYCLES + BLOCK_CYCLES);
    assert(hdma5(emulator) == 0x83);
    assert(copied(emulator, 0x1FF0, 0, BLOCK));
    assert(untouched(emulator, 0, 0x1FF0));

    /* An HBlank transfer ends as well. */
    set_addresses(emulator, SOURCE, 0xFFF0);
    start(emulator, 0x82);
    assert(hdma5(emulator) == 0x81);
    emulator_destroy(emulator);
}

/* VRAM takes no more from it than from the CPU while the PPU draws (Pan
 * Docs, gambatte). The addresses move on all the same. */
static void test_locked_vram(void)
{
    Emulator *emulator = boot();

    clear_vram(emulator);
    run_to(emulator, 10, 100);
    set_addresses(emulator, SOURCE, 0x8800);
    start(emulator, 0x00);
    assert(mode(emulator) == MODE_DRAWING);
    assert(hdma5(emulator) == 0xFF);
    assert(untouched(emulator, 0, PPU_VRAM_SIZE));
    run_to(emulator, 144, 0);
    start(emulator, 0x00);
    assert(untouched(emulator, 0x800, BLOCK));
    assert(copied(emulator, 0x810, BLOCK, BLOCK));
    emulator_destroy(emulator);
}

/* ---- The HBlank transfer ---- */

/* A block at each HBlank of lines 0 to 143 and none in VBlank; HDMA5 counts
 * the blocks left less one, and reads FF after the last (Pan Docs). */
static void test_block_each_hblank(void)
{
    Emulator *emulator = boot();

    clear_vram(emulator);
    run_to(emulator, 141, 100);
    set_addresses(emulator, SOURCE, 0x8800);
    assert(start(emulator, 0x84) == 4);

    static const struct {
        unsigned ly;
        unsigned blocks;        /* copied by dot 400 of the line */
    } lines[] = {
        { 141, 1 }, { 142, 2 }, { 143, 3 }, { 144, 3 }, { 150, 3 },
        { 0, 4 }
    };

    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        assert(hdma5(emulator) == 5 - (i == 0 ? 0 : lines[i - 1].blocks) - 1);
        run_to(emulator, lines[i].ly, 400);
        assert(hdma5(emulator) == 5 - lines[i].blocks - 1);
        assert(copied(emulator, 0x800, 0, lines[i].blocks * BLOCK));
        assert(untouched(emulator, 0x800 + lines[i].blocks * BLOCK, 0x100));
    }

    run_to(emulator, 1, 400);
    assert(hdma5(emulator) == 0xFF);
    run_to(emulator, 2, 400);
    assert(copied(emulator, 0x800, 0, 5 * BLOCK));
    assert(untouched(emulator, 0x850, 0x100));
    emulator_destroy(emulator);
}

/*
 * The block is copied in the first instruction that is fetched after HBlank
 * has begun, and at SCX 2 that is an M-cycle later than at SCX 1, although
 * STAT changes in the same one: what mealybug's hdma_timing-C reads on a real
 * CGB at both speeds. Drawing ends at dot 252 + SCX.
 */
static void test_start_of_a_block(void)
{
    static const struct {
        bool doubled;
        uint8_t scx;
        unsigned dot;           /* where the instruction begins */
    } cases[] = {
        { false, 1, 254 }, { false, 2, 258 },
        { true, 1, 254 }, { true, 2, 256 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Emulator *emulator = boot();
        unsigned nop_cycles = cases[i].doubled ? 2 : 4;
        unsigned start_cycles = cases[i].doubled ? START_CYCLES_DOUBLE
                                                 : START_CYCLES;

        if (cases[i].doubled) {
            to_double_speed(emulator);
        }

        bus_write(&emulator->bus, PPU_SCX_ADDRESS, cases[i].scx);
        run_to(emulator, 20, 100);
        set_addresses(emulator, SOURCE, 0x8000);
        start(emulator, 0x80);

        while (emulator->ppu.line_dot < cases[i].dot) {
            assert(nop(emulator) == nop_cycles);
            assert(hdma5(emulator) == 0x00);
        }

        assert(emulator->ppu.line_dot == cases[i].dot);
        assert(mode(emulator) == MODE_HBLANK);
        assert(nop(emulator) == nop_cycles + start_cycles + BLOCK_CYCLES);
        assert(hdma5(emulator) == 0xFF);
        assert(nop(emulator) == nop_cycles);
        emulator_destroy(emulator);
    }
}

/*
 * Started in HBlank, it copies a block at once (Pan Docs, SameSuite
 * hdma_mode0), and so it does with the LCD off, where it then waits (Pan Docs,
 * SameSuite hdma_lcd_off). The two expect 02 from HDMA5 after writing 83, and
 * 80 after writing 00, which stops it: the length is the one just written.
 */
static void test_start_in_hblank_and_stop(void)
{
    for (unsigned off = 0; off < 2; off++) {
        Emulator *emulator = boot();

        if (off) {
            lcd_off(emulator);
        } else {
            run_to(emulator, 30, 300);
            assert(mode(emulator) == MODE_HBLANK);
        }

        clear_vram(emulator);
        set_addresses(emulator, SOURCE, 0x8000);
        assert(start(emulator, 0x83) == 4 + START_CYCLES + BLOCK_CYCLES);
        assert(hdma5(emulator) == 0x02);

        for (unsigned i = 0; i < (off ? 1000 : 10); i++) {
            assert(nop(emulator) == 4);
        }

        assert(hdma5(emulator) == 0x02);
        assert(start(emulator, 0x00) == 4);
        assert(hdma5(emulator) == 0x80);

        if (off) {
            bus_write(&emulator->bus, PPU_LCDC_ADDRESS, 0x91);
        }

        run_to(emulator, 33, 400);
        assert(hdma5(emulator) == 0x80);
        assert(copied(emulator, 0, 0, BLOCK));
        assert(untouched(emulator, BLOCK, 0x100));

        /* What is written to stop it is what it reads (SameSuite hdma_mode0,
         * SameBoy, gambatte). */
        run_to(emulator, 34, 100);
        start(emulator, 0x85);
        start(emulator, 0x15);
        assert(hdma5(emulator) == 0x95);

        /* The next one goes on from there. */
        run_to(emulator, 144, 0);
        start(emulator, 0x00);
        assert(copied(emulator, 0, 0, 2 * BLOCK));
        emulator_destroy(emulator);
    }
}

/*
 * The M-cycle of the write that stops or starts a transfer decides. HBlank
 * begins at dot 253 for the DMA and the line has 456 dots, so 254 is too late
 * to stop a block and 454 too late to start one. Two gambatte ROMs an M-cycle
 * apart show each limit: hdma_late_disable_1 and _2, hdma_late_enable_1 and _2.
 */
static void test_last_moment(void)
{
    static const struct {
        uint8_t before;         /* what is written to HDMA5 in mode 2 */
        uint8_t value;          /* and at the start of this dot */
        unsigned dot;
        bool copied;
    } cases[] = {
        { 0x80, 0x00, 250, false }, { 0x80, 0x00, 254, true },
        { 0x00, 0x80, 450, true }, { 0x00, 0x80, 454, false }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        Emulator *emulator = boot();

        run_to(emulator, 40, 20);
        set_addresses(emulator, SOURCE, 0x9000);
        start(emulator, cases[i].before);
        set_addresses(emulator, SOURCE, 0x8000);

        /* LDH (55),A writes in its third M-cycle. */
        run_to(emulator, 40, cases[i].dot - 8);
        assert(emulator->ppu.line_dot == cases[i].dot - 8);
        emulator->cpu.registers.a = cases[i].value;
        run_program(emulator, 0xE0, 0x55);
        nop(emulator);
        assert(copied(emulator, 0, 0, BLOCK) == cases[i].copied);
        assert(untouched(emulator, 0, BLOCK) != cases[i].copied);
        emulator_destroy(emulator);
    }
}

/* With the LCD off no line passes. The first line after it is switched on
 * reads as mode 0 but has had no HBlank, so the next block comes with that
 * line's own. */
static void test_lcd_on_again(void)
{
    Emulator *emulator = boot();

    lcd_off(emulator);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x83);
    assert(hdma5(emulator) == 0x02);
    bus_write(&emulator->bus, PPU_LCDC_ADDRESS, 0x91);
    run_to(emulator, 0, 40);
    assert(mode(emulator) == MODE_HBLANK);
    assert(hdma5(emulator) == 0x02);
    run_to(emulator, 0, 248);
    assert(hdma5(emulator) == 0x02);
    run_to(emulator, 0, 300);
    assert(hdma5(emulator) == 0x01);
    emulator_destroy(emulator);
}

/* Switching the LCD off is like the start of an HBlank (SameBoy, gambatte
 * hdma_disable_display). */
static void test_lcd_switched_off(void)
{
    Emulator *emulator = boot();

    run_to(emulator, 50, 100);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x83);
    assert(hdma5(emulator) == 0x03);
    lcd_off(emulator);

    for (unsigned i = 0; i < 200; i++) {
        nop(emulator);
    }

    assert(hdma5(emulator) == 0x02);
    emulator_destroy(emulator);
}

/* Bit 7 written while it runs gives it a new length and no block of its own
 * (gambatte). */
static void test_new_length_while_running(void)
{
    Emulator *emulator = boot();

    run_to(emulator, 60, 100);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x83);
    run_to(emulator, 60, 300);
    assert(hdma5(emulator) == 0x02);
    assert(start(emulator, 0x85) == 4);
    assert(hdma5(emulator) == 0x05);
    run_to(emulator, 61, 300);
    assert(hdma5(emulator) == 0x04);
    emulator_destroy(emulator);
}

/* ---- HALT and STOP ---- */

/* No block is copied in HALT, however many lines pass (Pan Docs, mealybug
 * hdma_during_halt-C). */
static void test_waits_in_halt(void)
{
    Emulator *emulator = boot();

    run_to(emulator, 70, 100);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x83);
    bus_write(&emulator->bus, PPU_LYC_ADDRESS, 75);
    bus_write(&emulator->bus, PPU_STAT_ADDRESS, PPU_STAT_LYC_INTERRUPT);
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_LCD_STAT);
    run_program(emulator, 0x76, 0x00);

    while (emulator->ppu.ly != 75) {
        assert(emulator->cpu.halted);
        assert(step(emulator) == 4);
        assert(hdma5(emulator) == 0x03);
    }

    run_to(emulator, 75, 200);
    assert(!emulator->cpu.halted);
    assert(hdma5(emulator) == 0x03);
    run_to(emulator, 75, 400);
    assert(hdma5(emulator) == 0x02);
    emulator_destroy(emulator);
}

/* Nor in the first M-cycle of a HALT, whichever cycle the HBlank begins in. */
static void test_not_in_the_first_cycle_of_halt(void)
{
    unsigned late = 0;

    for (unsigned dot = 200; dot < 300; dot += 4) {
        Emulator *emulator = boot();

        run_to(emulator, 70, 100);
        set_addresses(emulator, SOURCE, 0x8000);
        start(emulator, 0x83);
        run_to(emulator, 70, dot);
        run_program(emulator, 0x76, 0x00);
        assert(emulator->cpu.halted);

        uint8_t left = hdma5(emulator);

        /* The block was still to come as the CPU went into HALT. */
        late += left == 0x03;

        for (unsigned i = 0; i < 40; i++) {
            /* With IE = 0 nothing can end this HALT, which is reported. */
            emulator_step(emulator);
            assert(emulator->cpu.halted);
            assert(hdma5(emulator) == left);
        }

        emulator_destroy(emulator);
    }

    /* Both kinds were met, so the limit lies between two of the dots. */
    assert(late > 0 && late < 25);
}

/*
 * A CPU that went into HALT outside HBlank and wakes in one has the block
 * copied then; one that went in during an HBlank does not get one when it
 * wakes in a later one (SameBoy; gambatte hdma_m3halt_m0unhalt and
 * hdma_late_m0halt).
 */
static void test_wakes_in_hblank(void)
{
    for (unsigned in_hblank = 0; in_hblank < 2; in_hblank++) {
        Emulator *emulator = boot();

        run_to(emulator, 80, 100);
        set_addresses(emulator, SOURCE, 0x8000);
        start(emulator, 0x83);

        if (in_hblank) {
            run_to(emulator, 80, 300);
        }

        uint8_t left = hdma5(emulator);

        assert(left == (in_hblank ? 0x02 : 0x03));
        bus_write(&emulator->bus, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
        step(emulator);             /* the interrupt gets it during this */
        bus_write(&emulator->bus, 0xFF0F, 0x00);
        bus_write(&emulator->bus, 0xFFFF, INTERRUPT_LCD_STAT);
        run_program(emulator, 0x76, 0x00);
        assert(emulator->cpu.halted);

        while ((emulator->interrupts.interrupt_flag &
                INTERRUPT_LCD_STAT) == 0) {
            step(emulator);
        }

        assert(emulator->ppu.ly == 80 + in_hblank);
        assert(hdma5(emulator) == left);

        for (unsigned i = 0; i < 4; i++) {
            step(emulator);
        }

        assert(emulator->ppu.ly == 80 + in_hblank);
        assert(!emulator->cpu.halted);
        assert(mode(emulator) == MODE_HBLANK);
        assert(hdma5(emulator) == 0x02);

        /* The next HBlank is one like any other. */
        run_to(emulator, 82, 200);
        run_to(emulator, 82, 300);
        assert(hdma5(emulator) == (in_hblank ? 0x01 : 0x00));
        emulator_destroy(emulator);
    }
}

/* Nor in STOP or in the pause of a speed switch (SameBoy, gambatte). */
static void test_waits_in_stop(void)
{
    for (unsigned armed = 0; armed < 2; armed++) {
        Emulator *emulator = boot();

        run_to(emulator, 90, 100);
        set_addresses(emulator, SOURCE, 0x8000);
        start(emulator, 0x90);
        bus_write(&emulator->bus, KEY1, (uint8_t)armed);
        run_program(emulator, 0x10, 0x00);
        assert(armed ? emulator->cpu.halted : emulator->cpu.stopped);

        for (unsigned i = 0; i < 2000; i++) {
            step(emulator);
            assert(hdma5(emulator) == 0x10);
        }

        assert(armed ? emulator->cpu.halted : emulator->cpu.stopped);
        emulator_destroy(emulator);
    }
}

/* A block that falls due during an interrupt dispatch waits for the handler's
 * first instruction (SameBoy). */
static void test_block_during_a_dispatch(void)
{
    Emulator *emulator = boot();

    run_to(emulator, 100, 200);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x80);

    while (emulator->ppu.line_dot < 250) {
        nop(emulator);
    }

    assert(hdma_request(&emulator->hdma) == HDMA_REQUEST_NONE);
    emulator->cpu.ime = true;
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_TIMER);
    bus_write(&emulator->bus, 0xFF0F, INTERRUPT_TIMER);
    assert(step(emulator) == 20);
    assert(mode(emulator) == MODE_HBLANK);
    assert(hdma5(emulator) == 0x00);
    assert(step(emulator) == 4 + START_CYCLES + BLOCK_CYCLES);
    assert(emulator->cpu.registers.pc == 0x0051);
    emulator_destroy(emulator);
}

/* With an interrupt taken as HBlank begins, the block is copied in the first
 * M-cycle of the dispatch: PC, pushed into its source here, comes too late for it
 * (gambatte's hdma_vs_* and late_hdma_vs_*). */
static void test_block_before_the_interrupt(void)
{
    Emulator *emulator = boot();

    run_to(emulator, 100, 200);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x80);

    while (hdma_request(&emulator->hdma) == HDMA_REQUEST_NONE) {
        nop(emulator);
    }

    uint8_t source[BLOCK];

    memcpy(source, emulator->memory.wram + (SOURCE - 0xC000), BLOCK);
    emulator->cpu.registers.sp = SOURCE + 2;
    emulator->cpu.ime = true;
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_TIMER);
    bus_write(&emulator->bus, 0xFF0F, INTERRUPT_TIMER);
    assert(step(emulator) == 20 + START_CYCLES + BLOCK_CYCLES);
    assert(hdma5(emulator) == 0xFF);
    assert(emulator->cpu.registers.pc == 0x0050);
    assert(memcmp(emulator->ppu.vram, source, BLOCK) == 0);
    assert(!copied(emulator, 0, 0, BLOCK));
    emulator_destroy(emulator);
}

/* The same if the interrupt ends a HALT in HBlank (hdma_vs_m0_scx2_halt). */
static void test_block_before_the_interrupt_after_halt(void)
{
    Emulator *emulator = boot();

    run_to(emulator, 80, 100);
    set_addresses(emulator, SOURCE, 0x8000);
    start(emulator, 0x83);
    bus_write(&emulator->bus, PPU_STAT_ADDRESS, PPU_STAT_HBLANK_INTERRUPT);
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_LCD_STAT);
    emulator->cpu.registers.sp = 0xDFF0;
    emulator->cpu.ime = true;
    run_program(emulator, 0x76, 0x00);
    assert(emulator->cpu.halted);

    while (emulator->cpu.halted) {
        assert(hdma5(emulator) == 0x03);
        step(emulator);
    }

    assert(emulator->cpu.registers.pc == 0x0048);
    assert(hdma5(emulator) == 0x02);
    emulator_destroy(emulator);
}

/* ---- Runs with a budget ---- */

/*
 * One step can now take as long as the longest transfer, 128 blocks. A run
 * overshoots its budget by no more than that, no frame is lost, and the sound
 * of the time the CPU stood still is there.
 */
static void test_budgets_frames_and_sound(void)
{
    static const uint8_t code[] = {
        0x3E, 0x7F,                 /* LD A,7F */
        0xE0, 0x55,                 /* LDH [HDMA5],A */
        0x18, 0xFC                  /* JR to the LDH */
    };
    static int16_t samples[2 * 4096];
    Emulator *emulator = boot();
    unsigned longest = 24 + START_CYCLES + 128 * BLOCK_CYCLES;

    memcpy(emulator->memory.wram + (PROGRAM - 0xC000), code, sizeof(code));
    emulator->cpu.registers.pc = PROGRAM;
    set_addresses(emulator, SOURCE, 0x8000);

    for (unsigned i = 0; i < 20; i++) {
        uint64_t begin = emulator_cycles(emulator);

        assert(emulator_run_cycles(emulator, 100) == EMULATOR_OK);
        assert(emulator_cycles(emulator) - begin < 100 + longest);
    }

    assert(emulator_run_frame(emulator) == EMULATOR_OK);

    uint64_t frames = emulator_frame_count(emulator);
    uint64_t begin = emulator_cycles(emulator);
    uint64_t taken = 0;

    emulator_set_audio_sample_rate(emulator, 48000);

    for (unsigned i = 1; i <= 30; i++) {
        assert(emulator_run_frame(emulator) == EMULATOR_OK);
        assert(emulator_frame_count(emulator) == frames + i);
        taken += emulator_take_audio(emulator, samples, 4096);
    }

    uint64_t took = emulator_cycles(emulator) - begin;

    assert(took > 30 * 70224 - longest && took < 30 * 70224 + longest);
    assert(taken + 2 >= took * 48000 / 4194304);
    assert(taken <= took * 48000 / 4194304 + 2);
    emulator_destroy(emulator);
}

/*
 * A machine in line 2 with an HBlank transfer of two blocks under way, `early`
 * M-cycles before the one in which HBlank begins, and a STOP that switches the
 * speed next, with INC A behind it. The HBlank is found by running NOPs, so the
 * dots, which another test has, do not matter here.
 */
static Emulator *before_hblank(bool doubled, unsigned early)
{
    unsigned nops = 0;
    Emulator *emulator;

    for (unsigned pass = 0; ; pass++) {
        emulator = boot();

        if (doubled) {
            to_double_speed(emulator);
        }

        run_to(emulator, 1, 0);
        run_to(emulator, 2, 100);
        clear_vram(emulator);
        set_addresses(emulator, SOURCE, 0x8000);
        bus_write(&emulator->bus, HDMA5, 0x81);

        if (pass == 1) {
            break;
        }

        while (hdma_request(&emulator->hdma) == HDMA_REQUEST_NONE) {
            nop(emulator);
            nops++;
        }

        emulator_destroy(emulator);
    }

    for (unsigned i = early; i < nops; i++) {
        nop(emulator);
    }

    assert(hdma5(emulator) == 0x01);
    assert(untouched(emulator, 0, 2 * BLOCK));
    bus_write(&emulator->bus, PROGRAM, 0x10);
    bus_write(&emulator->bus, PROGRAM + 1, 0x3C);
    bus_write(&emulator->bus, PROGRAM + 2, 0x00);
    bus_write(&emulator->bus, KEY1, 0x01);
    emulator->cpu.registers.a = 0x10;
    emulator->cpu.registers.pc = PROGRAM;

    return emulator;
}

static void wait_out_the_pause(Emulator *emulator)
{
    while (emulator->cpu.halted) {
        step(emulator);
    }
}

/*
 * HBlank begins in the second M-cycle of the STOP: the CPU waits already, so
 * there is no block, not after the pause either (gambatte's
 * hdma_late_m3speedchange_*_scx1_1 and *_ds_1).
 */
static void test_hblank_as_the_pause_begins(void)
{
    for (unsigned doubled = 0; doubled < 2; doubled++) {
        Emulator *emulator = before_hblank(doubled != 0, 2);

        step(emulator);
        assert(emulator->cpu.halted);
        assert(ppu_hblank_for_dma(&emulator->ppu));
        wait_out_the_pause(emulator);
        assert(!ppu_hblank_for_dma(&emulator->ppu));
        assert(emulator->cpu.registers.pc == PROGRAM + 2);
        step(emulator);
        assert(hdma5(emulator) == 0x01);
        assert(untouched(emulator, 0, 2 * BLOCK));
        assert(emulator->cpu.registers.a == 0x10);
        emulator_destroy(emulator);
    }
}

/*
 * HBlank begins in the first M-cycle of the STOP. The byte behind it is the
 * next instruction, as it was before the pause. Going to double speed the block
 * takes no time and ends the transfer uncounted; going back it comes after the
 * pause, without the M-cycle a transfer takes otherwise (gambatte's
 * hdma_transition_speedchange_* and hdma_late_*speedchange_*_scx1_2 and
 * *_ds_2, _ds_3 and _ds_4).
 */
static void test_block_as_the_speed_changes(void)
{
    for (unsigned doubled = 0; doubled < 2; doubled++) {
        Emulator *emulator = before_hblank(doubled != 0, 1);

        step(emulator);
        assert(emulator->cpu.halted);
        wait_out_the_pause(emulator);
        assert(emulator->speed.doubled == (doubled == 0));
        assert(emulator->cpu.registers.pc == PROGRAM + 1);

        /* DEC A, which is not read. */
        bus_write(&emulator->bus, PROGRAM + 1, 0x3D);

        uint64_t took = step(emulator);

        assert(emulator->cpu.registers.a == 0x11);
        assert(emulator->cpu.registers.pc == PROGRAM + 2);
        assert(took == (doubled ? 4 + BLOCK_CYCLES : 2));
        assert(hdma5(emulator) == (doubled ? 0x00 : 0x81));
        assert(copied(emulator, 0, 0, BLOCK));
        assert(untouched(emulator, BLOCK, BLOCK));

        /* The one after it is read again, and takes its own time. */
        bus_write(&emulator->bus, PROGRAM + 2, 0x3D);
        assert(step(emulator) == (doubled ? 4 : 2));
        assert(emulator->cpu.registers.a == 0x10);
        emulator_destroy(emulator);
    }
}

/* HBlank begins right before the STOP: the block comes first, and is one like
 * any other (gambatte's hdma_late_m3speedchange_*_scx1_3 and *_ds_5). */
static void test_block_before_the_switch(void)
{
    for (unsigned doubled = 0; doubled < 2; doubled++) {
        Emulator *emulator = before_hblank(doubled != 0, 0);

        assert(hdma_request(&emulator->hdma) == HDMA_REQUEST_BLOCK);
        step(emulator);
        assert(hdma5(emulator) == 0x00);
        assert(copied(emulator, 0, 0, BLOCK));
        wait_out_the_pause(emulator);
        assert(emulator->cpu.registers.pc == PROGRAM + 2);
        emulator_destroy(emulator);
    }
}

/* With a button held the STOP switches nothing and is a HALT of two bytes: the
 * block waits like in any other. No ROM shows it. */
static void test_block_in_a_stop_with_a_button_held(void)
{
    Emulator *emulator = before_hblank(false, 1);

    bus_write(&emulator->bus, JOYPAD_ADDRESS, 0x10);
    emulator_set_buttons(emulator, EMULATOR_BUTTON_A);
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    step(emulator);
    assert(emulator->cpu.halted && !emulator->speed.doubled);
    assert(emulator->cpu.registers.pc == PROGRAM + 2);
    assert(!emulator->cpu.opcode_fetched);
    assert(hdma_request(&emulator->hdma) == HDMA_REQUEST_BLOCK);
    assert(hdma5(emulator) == 0x01);
    emulator_destroy(emulator);
}

/* An interrupt that ends the pause waits for the opcode read before it, as one
 * that ends a HALT does. No ROM shows it for the pause. */
static void test_opcode_before_the_interrupt(void)
{
    Emulator *emulator = before_hblank(false, 1);

    step(emulator);
    assert(emulator->cpu.opcode_fetched);
    emulator->cpu.registers.sp = 0xDFF0;
    emulator->cpu.ime = true;
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_TIMER);
    interrupts_request(&emulator->interrupts, INTERRUPT_TIMER);
    wait_out_the_pause(emulator);
    assert(emulator->cpu.speed_switch_wait == 0);
    assert(emulator->cpu.registers.a == 0x11);
    assert(emulator->cpu.registers.pc == PROGRAM + 2);
    step(emulator);
    assert(emulator->cpu.registers.pc == 0x0050);
    assert(emulator->memory.wram[0x1FEE] == (uint8_t)(PROGRAM + 2));
    emulator_destroy(emulator);
}

/* The machine of before_hblank() with a HALT in the place of the STOP, run. */
static Emulator *halt_near_hblank(bool doubled, unsigned early)
{
    Emulator *emulator = before_hblank(doubled, early);

    bus_write(&emulator->bus, PROGRAM, 0x76);
    bus_write(&emulator->bus, KEY1, 0x00);
    bus_write(&emulator->bus, 0xFFFF, INTERRUPT_TIMER);
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    emulator->cpu.registers.sp = 0xDFF0;
    step(emulator);
    assert(emulator->cpu.halted);

    return emulator;
}

/* Lets it wait until `dot` of line 3, where an interrupt wakes it with the next
 * step. */
static void wake_in_line_3(Emulator *emulator, unsigned dot)
{
    while (emulator->ppu.ly != 3 || emulator->ppu.line_dot < dot) {
        step(emulator);
        assert(emulator->cpu.halted);
    }

    interrupts_request(&emulator->interrupts, INTERRUPT_TIMER);
    emulator->interrupts.late = 0;
}

/*
 * HBlank begins in the M-cycle of the HALT: the byte behind it is read before
 * the wait and again after it. The block comes between the two, in the step of
 * the first and without the M-cycle a transfer takes otherwise, and an interrupt
 * after the first.
 */
static void test_block_as_halt_begins(void)
{
    for (unsigned variant = 0; variant < 4; variant++) {
        bool doubled = (variant & 1) != 0;
        bool ime = (variant & 2) != 0;
        Emulator *emulator = halt_near_hblank(doubled, 1);

        emulator->cpu.ime = ime;
        assert(emulator->cpu.registers.pc == PROGRAM + 1);
        wake_in_line_3(emulator, 100);
        assert(hdma5(emulator) == 0x01);
        assert(untouched(emulator, 0, 2 * BLOCK));

        /* DEC A, which only the second reading finds. Mode 3 locks VRAM, so
         * what the block copies is lost, but not that it was one. */
        bus_write(&emulator->bus, PROGRAM + 1, 0x3D);
        assert(step(emulator) == BLOCK_CYCLES + (doubled ? 2 : 4));
        assert(emulator->cpu.registers.a == 0x11);
        assert(emulator->cpu.registers.pc == PROGRAM + 1);
        assert(hdma5(emulator) == 0x00);

        if (ime) {
            assert(step(emulator) == (doubled ? 10 : 20));
            assert(emulator->cpu.registers.pc == 0x0050);
            assert(emulator->memory.wram[0x1FEE] == (uint8_t)(PROGRAM + 1));
        } else {
            assert(step(emulator) == (doubled ? 2 : 4));
            assert(emulator->cpu.registers.a == 0x10);
            assert(emulator->cpu.registers.pc == PROGRAM + 2);
        }

        emulator_destroy(emulator);
    }
}

/* One M-cycle sooner or later there is nothing special: the byte is read once,
 * after the wait. */
static void test_block_next_to_the_halt(void)
{
    for (unsigned early = 0; early <= 2; early += 2) {
        Emulator *emulator = halt_near_hblank(false, early);

        /* Copied right before the HALT, or still to come. */
        assert(hdma5(emulator) == (early == 0 ? 0x00 : 0x01));
        wake_in_line_3(emulator, 100);
        bus_write(&emulator->bus, PROGRAM + 1, 0x3D);
        assert(step(emulator) == 4);
        assert(emulator->cpu.registers.a == 0x0F);
        assert(emulator->cpu.registers.pc == PROGRAM + 2);
        assert(hdma5(emulator) == (early == 0 ? 0x00 : 0x01));
        emulator_destroy(emulator);
    }
}

/* The block a HALT held back is copied right before an HBlank. If that begins
 * while the bytes move it gets no block of its own; if it begins in the M-cycle
 * after them it does. */
static void test_hblank_during_a_held_block(void)
{
    Emulator *emulator = before_hblank(false, 0);
    unsigned hblank = emulator->ppu.line_dot;

    emulator_destroy(emulator);

    for (unsigned sooner = 0; sooner < 2; sooner++) {
        emulator = halt_near_hblank(false, 1);
        wake_in_line_3(emulator, hblank - BLOCK_CYCLES - 4 * sooner);
        step(emulator);
        assert(emulator->ppu.ly == 3);
        assert(ppu_hblank_for_dma(&emulator->ppu));
        assert(hdma5(emulator) == 0x00);
        step(emulator);
        assert(hdma5(emulator) == (sooner ? 0xFF : 0x00));
        emulator_destroy(emulator);
    }
}

int main(void)
{
    test_registers_read_ff();
    test_only_in_cgb_mode();
    test_general_transfer();
    test_general_transfer_time();
    test_the_machine_runs_on();
    test_oam_dma_takes_the_bytes();
    test_oam_dma_takes_bytes_behind_oam();
    test_sources();
    test_sources_that_give_nothing();
    test_destination_wraps();
    test_locked_vram();
    test_block_each_hblank();
    test_start_of_a_block();
    test_start_in_hblank_and_stop();
    test_last_moment();
    test_lcd_on_again();
    test_lcd_switched_off();
    test_new_length_while_running();
    test_waits_in_halt();
    test_not_in_the_first_cycle_of_halt();
    test_wakes_in_hblank();
    test_waits_in_stop();
    test_block_during_a_dispatch();
    test_block_before_the_interrupt();
    test_block_before_the_interrupt_after_halt();
    test_hblank_as_the_pause_begins();
    test_block_as_the_speed_changes();
    test_block_before_the_switch();
    test_block_in_a_stop_with_a_button_held();
    test_opcode_before_the_interrupt();
    test_block_as_halt_begins();
    test_block_next_to_the_halt();
    test_hblank_during_a_held_block();
    test_budgets_frames_and_sound();

    remove(rom_path);

    printf("CGB VRAM DMA tests passed!\n");

    return 0;
}
