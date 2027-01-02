/*
 * OAM DMA through the dma.h interface and the Bus: what it copies and from
 * where, when it starts and ends, and what the CPU can reach meanwhile.
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "test_util.h"

static void machine_init(TestMachine *m)
{
    test_machine_init(m);

    for (unsigned i = 0; i < 0x100; i++) {
        m->cartridge.rom[i] = (uint8_t)(0x40 + i);
    }

    /* Work RAM page C0: byte i holds 3 * i + 1. */
    for (unsigned i = 0; i < 0x100; i++) {
        bus_write(&m->bus, (uint16_t)(0xC000 + i), (uint8_t)(3 * i + 1));
        bus_write(&m->bus, (uint16_t)(0xC100 + i), (uint8_t)(0xFF - i));
    }
}

static void m_cycles(TestMachine *m, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        dma_step(&m->dma, 4);
    }
}

static void test_copies_one_byte_per_m_cycle(void)
{
    TestMachine m;

    machine_init(&m);
    assert(!dma_is_copying(&m.dma));

    bus_write(&m.bus, DMA_ADDRESS, 0xC0);

    /*
     * Counting the write as M-cycle 0: the CPU can still use the bus at
     * M = 1, the transfer takes it from M = 2, and byte 0 is copied during
     * M = 2. The machine ticks after each M-cycle, so the transfer owns the
     * bus after the second tick.
     */
    assert(!dma_is_copying(&m.dma));
    m_cycles(&m, 1);
    assert(!dma_is_copying(&m.dma));
    m_cycles(&m, 1);
    assert(dma_is_copying(&m.dma));
    assert(m.ppu.oam[0] == 0);

    m_cycles(&m, 1);
    assert(m.ppu.oam[0] == 1);
    assert(m.ppu.oam[1] == 0);

    m_cycles(&m, 79);
    for (unsigned i = 0; i < 80; i++) {
        assert(m.ppu.oam[i] == (uint8_t)(3 * i + 1));
    }
    assert(m.ppu.oam[80] == 0);
    assert(dma_is_copying(&m.dma));

    m_cycles(&m, 79);
    assert(dma_is_copying(&m.dma));
    m_cycles(&m, 1);

    /* 160 copies, one per M-cycle, and then the bus is free again. */
    assert(!dma_is_copying(&m.dma));

    for (unsigned i = 0; i < 160; i++) {
        assert(m.ppu.oam[i] == (uint8_t)(3 * i + 1));
    }

    /* Nothing more happens afterwards. */
    m.ppu.oam[0] = 0x99;
    m_cycles(&m, 10);
    assert(m.ppu.oam[0] == 0x99);

    test_machine_destroy(&m);
}

static void test_register_reads_back(void)
{
    TestMachine m;

    machine_init(&m);

    /* The boot ROM leaves FF46 at 0xFF, and nothing is copying. */
    assert(bus_read(&m.bus, DMA_ADDRESS) == 0xFF);
    assert(!dma_is_copying(&m.dma));

    bus_write(&m.bus, DMA_ADDRESS, 0xC1);
    assert(bus_read(&m.bus, DMA_ADDRESS) == 0xC1);
    assert(dma_read(&m.dma) == 0xC1);

    test_machine_destroy(&m);
}

static void test_the_cpu_bus_is_taken(void)
{
    TestMachine m;

    machine_init(&m);
    bus_write(&m.bus, 0xFF80, 0x77);

    /* Before the transfer everything is reachable. */
    assert(bus_read(&m.bus, 0xC000) == 1);
    assert(bus_read(&m.bus, 0x0000) == 0x40);

    bus_write(&m.bus, DMA_ADDRESS, 0xC0);
    m_cycles(&m, 2);
    assert(dma_is_copying(&m.dma));

    /* The source is work RAM, so the external bus is taken: reads of ROM, work
     * RAM, its echo and cartridge RAM give the byte being copied, which moves
     * on with the transfer. OAM always reads FF. */
    for (unsigned i = 0; i < 3; i++) {
        assert(bus_read(&m.bus, 0x0000) == (uint8_t)(3 * i + 1));
        assert(bus_read(&m.bus, 0xC050) == (uint8_t)(3 * i + 1));
        assert(bus_read(&m.bus, 0xE050) == (uint8_t)(3 * i + 1));
        assert(bus_read(&m.bus, 0xA000) == (uint8_t)(3 * i + 1));
        assert(bus_read(&m.bus, 0xFE00) == 0xFF);
        m_cycles(&m, 1);
        assert(m.ppu.oam[i] == (uint8_t)(3 * i + 1));
    }

    /* Video RAM is on the other bus and stays reachable. */
    m.ppu.vram[0x10] = 0x6B;
    assert(bus_read(&m.bus, 0x8010) == 0x6B);

    /* High RAM and the I/O registers are not. */
    assert(bus_read(&m.bus, 0xFF80) == 0x77);
    bus_write(&m.bus, 0xFF81, 0x88);
    assert(bus_read(&m.bus, 0xFF81) == 0x88);
    bus_write(&m.bus, INTERRUPT_FLAG_ADDRESS, INTERRUPT_TIMER);
    assert(bus_read(&m.bus, INTERRUPT_FLAG_ADDRESS) == (INTERRUPT_TIMER | 0xE0));
    assert(bus_read(&m.bus, INTERRUPT_ENABLE_ADDRESS) == 0);

    /* Writes to blocked areas do not reach them. */
    bus_write(&m.bus, 0xC000, 0xEE);

    m_cycles(&m, 157);
    assert(!dma_is_copying(&m.dma));
    assert(bus_read(&m.bus, 0xC000) == 1);
    assert(bus_read(&m.bus, 0x0000) == 0x40);

    test_machine_destroy(&m);
}

static void test_sources(void)
{
    TestMachine m;

    /* ROM. */
    machine_init(&m);
    bus_write(&m.bus, DMA_ADDRESS, 0x00);
    m_cycles(&m, 162);
    for (unsigned i = 0; i < 160; i++) {
        assert(m.ppu.oam[i] == (uint8_t)(0x40 + i));
    }
    test_machine_destroy(&m);

    /* VRAM, even though the CPU cannot read it right now. */
    machine_init(&m);
    for (unsigned i = 0; i < 160; i++) {
        m.ppu.vram[0x100 + i] = (uint8_t)(0xA0 + i);
    }
    bus_write(&m.bus, PPU_LCDC_ADDRESS, 0x91);
    while (m.ppu.ly != 1 || m.ppu.mode != PPU_MODE_DRAWING) {
        ppu_step(&m.ppu, 4);
    }
    assert(bus_read(&m.bus, 0x8100) == 0xFF);
    bus_write(&m.bus, DMA_ADDRESS, 0x81);
    m_cycles(&m, 162);
    for (unsigned i = 0; i < 160; i++) {
        assert(m.ppu.oam[i] == (uint8_t)(0xA0 + i));
    }
    test_machine_destroy(&m);

    /* Pages E0 and up read the work RAM mirror: E0 is C0, FE is DE. */
    machine_init(&m);
    bus_write(&m.bus, DMA_ADDRESS, 0xE0);
    m_cycles(&m, 162);
    assert(m.ppu.oam[0] == 1);
    assert(m.ppu.oam[159] == (uint8_t)(3 * 159 + 1));
    test_machine_destroy(&m);

    machine_init(&m);
    for (unsigned i = 0; i < 160; i++) {
        bus_write(&m.bus, (uint16_t)(0xDE00 + i), (uint8_t)(0x10 + i));
    }
    bus_write(&m.bus, DMA_ADDRESS, 0xFE);
    m_cycles(&m, 162);
    for (unsigned i = 0; i < 160; i++) {
        assert(m.ppu.oam[i] == (uint8_t)(0x10 + i));
    }
    test_machine_destroy(&m);
}

static void test_restart(void)
{
    TestMachine m;

    machine_init(&m);
    bus_write(&m.bus, DMA_ADDRESS, 0xC0);
    m_cycles(&m, 42);
    assert(m.ppu.oam[39] == (uint8_t)(3 * 39 + 1));

    /*
     * Writing again starts over from the new page. The old transfer is not
     * stopped at once: it keeps the bus through the two start-up M-cycles,
     * so OAM stays blocked, where a fresh transfer would leave it open.
     */
    bus_write(&m.bus, DMA_ADDRESS, 0xC1);
    assert(bus_read(&m.bus, DMA_ADDRESS) == 0xC1);
    assert(dma_is_copying(&m.dma));
    m_cycles(&m, 1);
    assert(dma_is_copying(&m.dma));

    /* The byte of the write's own M-cycle is still of the old page. In the
     * next one the CPU meets one of the new page, which OAM does not get. */
    assert(m.ppu.oam[40] == (uint8_t)(3 * 40 + 1));
    assert(bus_read(&m.bus, 0x0000) == (uint8_t)(0xFF - 41));
    m_cycles(&m, 1);
    assert(dma_is_copying(&m.dma));
    assert(m.ppu.oam[41] == 0);

    /* The new transfer then runs its full 160 M-cycles. */
    m_cycles(&m, 159);
    assert(dma_is_copying(&m.dma));
    m_cycles(&m, 1);
    assert(!dma_is_copying(&m.dma));

    for (unsigned i = 0; i < 160; i++) {
        assert(m.ppu.oam[i] == (uint8_t)(0xFF - i));
    }

    test_machine_destroy(&m);
}

/*
 * The CPU shares a bus with the transfer: the external bus (ROM, cartridge
 * RAM, work RAM and its echo) or the video bus (VRAM), depending on where
 * the source is. OAM is always taken. A VRAM source leaves code running
 * from work RAM or the echo, which the Mooneye timing ROMs rely on.
 */
static void test_vram_source_blocks_only_vram(void)
{
    TestMachine m;

    machine_init(&m);
    m.ppu.vram[0x20] = 0x3D;
    bus_write(&m.bus, DMA_ADDRESS, 0x80);
    m_cycles(&m, 2);
    assert(dma_is_copying(&m.dma));

    m.ppu.vram[0] = 0x5C;
    assert(bus_read(&m.bus, 0x8020) == 0x5C);   /* video bus: taken */
    assert(bus_read(&m.bus, 0xFE00) == 0xFF);   /* OAM: always */

    assert(bus_read(&m.bus, 0x0000) == 0x40);   /* external bus: free */
    assert(bus_read(&m.bus, 0xC000) == 1);
    assert(bus_read(&m.bus, 0xE000) == 1);      /* echo of C000 */
    bus_write(&m.bus, 0xC200, 0x99);
    bus_write(&m.bus, 0xE201, 0x98);

    m_cycles(&m, 160);
    assert(!dma_is_copying(&m.dma));
    assert(bus_read(&m.bus, 0xC200) == 0x99);
    assert(bus_read(&m.bus, 0xC201) == 0x98);
    assert(bus_read(&m.bus, 0x8020) == 0x3D);

    test_machine_destroy(&m);
}

/* A machine whose DMA is about to copy byte 0x10 of `page`. */
static void start_conflict(TestMachine *m, HardwareMode hardware, uint8_t page)
{
    machine_init(m);
    m->hardware = hardware;

    /* The byte copied is 5A for every source; C010 and D010 differ in the
     * other tests, so they get it only as a source. */
    m->cartridge.rom[0x0010] = 0x5A;
    m->cartridge.rom[0x1010] = 0x5A;
    m->ppu.vram[0x0010] = 0x5A;
    bus_write(&m->bus, 0xC010, 0x5A);

    bus_write(&m->bus, 0xC234, 0xC2);
    bus_write(&m->bus, 0xD234, 0xD2);
    m->cartridge.rom[0x0234] = 0x02;
    m->ppu.vram[0x0234] = 0x82;

    bus_write(&m->bus, DMA_ADDRESS, page);
    m_cycles(m, 2 + 0x10);
    assert(dma_is_copying(&m->dma));
}

/*
 * What a read or write of the CPU gives and what OAM gets, for each bus and
 * console (the rules of gambatte's oamdma_src*_busypop* and _busypush* ROMs).
 */
static void test_conflicts(void)
{
    static const struct {
        bool cgb;
        uint8_t page;
        uint16_t address;
        uint8_t read;           /* what the CPU reads */
        uint8_t oam_read;       /* what OAM gets then */
        uint8_t oam_written;    /* and if the CPU writes F0 instead */
        uint16_t written;       /* where the F0 went, or 0 */
    } cases[] = {
        /* DMG: the cartridge and work RAM share the external bus. */
        { false, 0x00, 0x0234, 0x5A, 0x5A, 0xF0, 0 },
        { false, 0x00, 0xC234, 0x5A, 0x5A, 0xF0, 0 },
        { false, 0x00, 0xE234, 0x5A, 0x5A, 0xF0, 0 },
        { false, 0x00, 0x8234, 0x82, 0x5A, 0x5A, 0x8234 },
        { false, 0x80, 0x8234, 0x5A, 0x5A, 0xF0, 0 },
        { false, 0x80, 0xC234, 0xC2, 0x5A, 0x5A, 0xC234 },
        { false, 0xC0, 0x0234, 0x5A, 0x5A, 0x50, 0 },
        { false, 0xC0, 0xC234, 0x5A, 0x5A, 0x50, 0 },
        { false, 0xE0, 0xC234, 0x5A, 0x5A, 0x50, 0 },

        /* CGB: work RAM has its own bus, and answers with bit 12 of the
         * source when the DMA reads the cartridge or from E000 up. */
        { true, 0x00, 0x0234, 0x5A, 0x5A, 0xF0, 0 },
        { true, 0x00, 0xC234, 0xC2, 0x5A, 0x5A, 0xC234 },
        { true, 0x00, 0xD234, 0xC2, 0x5A, 0x5A, 0xC234 },
        { true, 0x10, 0xC234, 0xD2, 0x5A, 0x5A, 0xD234 },
        { true, 0x10, 0xE234, 0xD2, 0x5A, 0x5A, 0xD234 },
        { true, 0x00, 0x8234, 0x82, 0x5A, 0x5A, 0x8234 },
        { true, 0x80, 0x8234, 0x5A, 0x00, 0x00, 0 },
        { true, 0x80, 0x0234, 0x02, 0x5A, 0x5A, 0 },
        { true, 0x80, 0xC234, 0xC2, 0x5A, 0x5A, 0xC234 },
        { true, 0xC0, 0x0234, 0x02, 0x5A, 0x5A, 0 },
        { true, 0xC0, 0xC234, 0x5A, 0x5A, 0x5A, 0 },
        { true, 0xC0, 0xF234, 0x5A, 0x5A, 0x5A, 0 },
        { true, 0xE0, 0x0234, 0xFF, 0xFF, 0xF0, 0 },
        { true, 0xE0, 0xD234, 0xC2, 0xFF, 0xFF, 0xC234 },
        { true, 0xF0, 0xC234, 0xD2, 0xFF, 0xFF, 0xD234 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        /* A CGB in compatibility mode has the same buses. */
        for (unsigned mode = 0; mode < (cases[i].cgb ? 2u : 1u); mode++) {
            HardwareMode hardware = !cases[i].cgb ? HARDWARE_DMG
                : mode == 0 ? HARDWARE_CGB : HARDWARE_CGB_COMPATIBILITY;
            TestMachine m;

            start_conflict(&m, hardware, cases[i].page);
            assert(bus_read(&m.bus, cases[i].address) == cases[i].read);
            m_cycles(&m, 1);
            assert(m.ppu.oam[0x10] == cases[i].oam_read);
            test_machine_destroy(&m);

            start_conflict(&m, hardware, cases[i].page);
            bus_write(&m.bus, cases[i].address, 0xF0);
            m_cycles(&m, 160);
            assert(!dma_is_copying(&m.dma));
            assert(m.ppu.oam[0x10] == cases[i].oam_written);
            assert(bus_read(&m.bus, 0xC234) ==
                   (cases[i].written == 0xC234 ? 0xF0 : 0xC2));
            assert(bus_read(&m.bus, 0xD234) ==
                   (cases[i].written == 0xD234 ? 0xF0 : 0xD2));
            assert(bus_read(&m.bus, 0x8234) ==
                   (cases[i].written == 0x8234 ? 0xF0 : 0x82));
            test_machine_destroy(&m);
        }
    }
}

/* A new bank comes too late for the byte of the M-cycle that selects it
 * (gambatte oamdma_src8000_vrambankchange, _srcD000_wrambankchange). */
static void test_bank_change(void)
{
    static const struct {
        uint8_t page;
        uint16_t select;
        uint16_t source;
        uint8_t first;
        uint8_t second;
    } cases[] = {
        { 0x80, PPU_VBK_ADDRESS, 0x8000, 0, 1 },
        { 0xD0, MEM_SVBK_ADDRESS, 0xD000, 2, 3 }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        TestMachine m;

        machine_init(&m);
        m.hardware = HARDWARE_CGB;

        for (uint16_t byte = 0; byte < 160; byte++) {
            uint16_t address = (uint16_t)(cases[i].source + byte);

            bus_write(&m.bus, cases[i].select, cases[i].second);
            bus_write(&m.bus, address, 0x22);
            bus_write(&m.bus, cases[i].select, cases[i].first);
            bus_write(&m.bus, address, 0x11);
        }

        bus_write(&m.bus, DMA_ADDRESS, cases[i].page);
        m_cycles(&m, 2 + 7);
        bus_write(&m.bus, cases[i].select, cases[i].second);
        m_cycles(&m, 2);
        assert(m.ppu.oam[6] == 0x11);
        assert(m.ppu.oam[7] == 0x11);
        assert(m.ppu.oam[8] == 0x22);
        test_machine_destroy(&m);
    }
}

/* ---- The PPU's OAM scan ---- */

enum {
    SCAN_LINE = 2,
    BLANK_LINE_END = 252,       /* where drawing ends on a line with no sprite */
    BLANK_PAGE = 0xC2,
    SPRITE_PAGE = 0xC3
};

/*
 * A machine at the start of line 0, whose OAM or whose SPRITE_PAGE has one
 * sprite, number `sprite`, on the first lines. A sprite makes drawing longer,
 * which tells whether the scan found it.
 */
static void scan_machine_init(TestMachine *m, unsigned sprite, bool in_oam)
{
    machine_init(m);

    for (unsigned i = 0; i < 0x100; i++) {
        bus_write(&m->bus, (uint16_t)((BLANK_PAGE << 8) + i), 0);
        bus_write(&m->bus, (uint16_t)((SPRITE_PAGE << 8) + i), 0);
    }

    bus_write(&m->bus, (uint16_t)((SPRITE_PAGE << 8) + 4 * sprite), 16);
    bus_write(&m->bus, (uint16_t)((SPRITE_PAGE << 8) + 4 * sprite + 1), 8);

    if (in_oam) {
        m->ppu.oam[4 * sprite] = 16;
        m->ppu.oam[4 * sprite + 1] = 8;
    }

    ppu_write(&m->ppu, PPU_LCDC_ADDRESS,
              PPU_LCDC_LCD_ENABLE | PPU_LCDC_OBJ_ENABLE);
}

/* Both run for `dots`, an M-cycle at a time, as in the emulator. */
static void run_dots(TestMachine *m, unsigned dots, unsigned dots_per_cycle)
{
    for (unsigned i = 0; i < dots; i += dots_per_cycle) {
        dma_step(&m->dma, CYCLES_PER_MCYCLE);
        ppu_step(&m->ppu, dots_per_cycle);
    }
}

/* Has a transfer from `page` take OAM `dot` dots after line 0 began, then goes
 * to the drawing of SCAN_LINE. True if the scan found the sprite. */
static bool scan_finds_sprite(
    TestMachine *m,
    uint8_t page,
    unsigned dot,
    unsigned dots_per_cycle
)
{
    unsigned drawing = SCAN_LINE * PPU_DOTS_PER_LINE + 80;

    dot -= DMA_STARTUP_CYCLES * dots_per_cycle;
    run_dots(m, dot, dots_per_cycle);
    bus_write(&m->bus, DMA_ADDRESS, page);
    run_dots(m, drawing - dot, dots_per_cycle);
    assert(m->ppu.ly == SCAN_LINE && m->ppu.mode == PPU_MODE_DRAWING);

    return m->ppu.drawing_end_dot > BLANK_LINE_END;
}

/*
 * The scan reads sprite n at dot 2n. While the DMA has OAM it finds none that it
 * comes to; a sprite it has read stays where it was, though the transfer writes over it.
 */
static void test_hides_sprites_from_the_scan(void)
{
    static const unsigned sprites[] = { 0, 1, 2, 17, 39 };
    unsigned line = SCAN_LINE * PPU_DOTS_PER_LINE;

    for (unsigned per_cycle = 4; per_cycle >= 2; per_cycle -= 2) {
        for (size_t i = 0; i < sizeof(sprites) / sizeof(sprites[0]); i++) {
            unsigned read = 2 * sprites[i];

            for (unsigned dot = 0; dot <= 80; dot += per_cycle) {
                TestMachine m;

                /* A transfer that begins at `dot` of the line. */
                scan_machine_init(&m, sprites[i], true);
                assert(scan_finds_sprite(&m, BLANK_PAGE, line + dot,
                                         per_cycle) == (read < dot));
                test_machine_destroy(&m);

                /* One that ends there. */
                scan_machine_init(&m, sprites[i], false);
                assert(scan_finds_sprite(&m, SPRITE_PAGE,
                                         line + dot - DMA_BYTES * per_cycle,
                                         per_cycle) == (read >= dot));
                test_machine_destroy(&m);
            }
        }
    }
}

/* Nor does it get a look in while one transfer replaces another. */
static void test_a_restart_keeps_oam(void)
{
    unsigned line = SCAN_LINE * PPU_DOTS_PER_LINE;

    for (unsigned restart = 0; restart <= 80; restart += 4) {
        TestMachine m;

        scan_machine_init(&m, 17, true);
        run_dots(&m, line - 80, 4);
        bus_write(&m.bus, DMA_ADDRESS, SPRITE_PAGE);
        run_dots(&m, 72 + restart, 4);
        assert(dma_is_copying(&m.dma));
        bus_write(&m.bus, DMA_ADDRESS, SPRITE_PAGE);

        while (m.ppu.mode != PPU_MODE_DRAWING || m.ppu.ly != SCAN_LINE) {
            run_dots(&m, 4, 4);
        }

        assert(m.ppu.oam[4 * 17] == 16);
        assert(m.ppu.drawing_end_dot == BLANK_LINE_END);
        test_machine_destroy(&m);
    }
}

/* A transfer that stands still copies nothing, but keeps OAM. */
static void test_a_paused_transfer_keeps_oam(void)
{
    TestMachine m;

    scan_machine_init(&m, 0, true);
    bus_write(&m.bus, DMA_ADDRESS, BLANK_PAGE);
    run_dots(&m, DMA_STARTUP_CYCLES * 4, 4);
    assert(dma_is_copying(&m.dma));

    while (m.ppu.ly != SCAN_LINE || m.ppu.mode != PPU_MODE_DRAWING) {
        dma_pause(&m.dma);
        ppu_step(&m.ppu, 4);
    }

    assert(m.ppu.oam[0] == 16);
    assert(m.ppu.drawing_end_dot == BLANK_LINE_END);

    /* With no transfer there is nothing to keep. */
    test_machine_destroy(&m);
    scan_machine_init(&m, 0, true);

    while (m.ppu.ly != SCAN_LINE || m.ppu.mode != PPU_MODE_DRAWING) {
        dma_pause(&m.dma);
        ppu_step(&m.ppu, 4);
    }

    assert(m.ppu.drawing_end_dot > BLANK_LINE_END);
    test_machine_destroy(&m);
}

/*
 * While the DMA copies, the scan goes on with the position it read last, here
 * sprite 39's on the line before, so it finds the ten sprites a line can have,
 * all at X 8: 11 dots for the first and 6 for each of the others.
 */
static void test_the_scan_repeats_the_last_position(void)
{
    TestMachine m;

    scan_machine_init(&m, 39, true);
    m.ppu.oam[4 * 39] = SCAN_LINE + 16;
    assert(scan_finds_sprite(&m, BLANK_PAGE,
                             SCAN_LINE * PPU_DOTS_PER_LINE - 8, 4));
    assert(m.ppu.drawing_end_dot == BLANK_LINE_END + 11 + 9 * 6);
    test_machine_destroy(&m);

    /* Drawn on the line before too, it leaves its tile number, 0, as the Y. */
    scan_machine_init(&m, 39, true);
    assert(!scan_finds_sprite(&m, BLANK_PAGE,
                              SCAN_LINE * PPU_DOTS_PER_LINE - 8, 4));
    test_machine_destroy(&m);
}

/*
 * Draws SCAN_LINE with sprite 0 at column 0, whose own tile is `tile`, and a
 * transfer whose first byte is copied in the M-cycle that starts at `dot`.
 * Every byte of it is 0 but the one at `marked`, which is 1. True if the sprite
 * shows: tile 1 is black and tile 0 blank.
 */
static bool sprite_shows(uint8_t tile, unsigned dot, unsigned marked)
{
    TestMachine m;

    scan_machine_init(&m, 0, true);
    m.ppu.oam[2] = tile;
    ppu_write(&m.ppu, PPU_OBP0_ADDRESS, 0xFC);

    for (unsigned i = 16; i < 32; i++) {
        m.ppu.vram[i] = 0xFF;
    }

    bus_write(&m.bus, (uint16_t)((BLANK_PAGE << 8) + marked), 1);

    while (m.ppu.ly != SCAN_LINE ||
           m.ppu.line_dot != dot - DMA_STARTUP_CYCLES * 4) {
        assert(m.ppu.ly <= SCAN_LINE);
        run_dots(&m, 4, 4);
    }

    bus_write(&m.bus, DMA_ADDRESS, BLANK_PAGE);

    while (m.ppu.ly == SCAN_LINE) {
        run_dots(&m, 4, 4);
    }

    bool shows = m.ppu.framebuffer[SCAN_LINE * PPU_SCREEN_WIDTH] == 3;

    test_machine_destroy(&m);

    return shows;
}

/*
 * The fetch of a sprite at column 0 begins at dot 97 and reads OAM a dot or two
 * later, so in the M-cycle from dot 96 to 99. During a transfer it gets the two
 * bytes there, an even one for the tile.
 */
static void test_a_sprite_fetch_reads_where_the_transfer_is(void)
{
    for (unsigned marked = 0; marked < 8; marked++) {
        /* At dot 96 these are at bytes 4 and 3, so in the pairs 4-5 and 2-3. */
        assert(sprite_shows(1, 80, marked) == (marked == 4));
        assert(sprite_shows(1, 84, marked) == (marked == 2));
    }

    /* A transfer that begins after the fetch does not change the sprite, though
     * it writes over its tile before the line is over. */
    assert(!sprite_shows(0, 100, 2));
    assert(sprite_shows(1, 100, 0));
}

/* Bytes of the VRAM DMA that take no time, as a speed switch begins, are gone
 * when the transfer goes on after the pause. */
static void test_a_diverted_byte_lasts_one_m_cycle(void)
{
    TestMachine m;

    machine_init(&m);
    bus_write(&m.bus, DMA_ADDRESS, 0xC0);
    m_cycles(&m, 2);
    dma_divert(&m.dma, 0x1237, 0x99);
    m_cycles(&m, 1);
    assert(m.ppu.oam[0] == 0);
    assert(m.ppu.oam[0x37] == 0x99);
    m_cycles(&m, 1);
    assert(m.ppu.oam[1] == 4);

    dma_divert(&m.dma, 0x1238, 0x77);
    dma_pause(&m.dma);
    m_cycles(&m, 1);
    assert(m.ppu.oam[2] == 7);
    assert(m.ppu.oam[0x38] == 0);
    test_machine_destroy(&m);
}

int main(void)
{
    test_copies_one_byte_per_m_cycle();
    test_register_reads_back();
    test_the_cpu_bus_is_taken();
    test_sources();
    test_restart();
    test_vram_source_blocks_only_vram();
    test_conflicts();
    test_bank_change();
    test_hides_sprites_from_the_scan();
    test_a_restart_keeps_oam();
    test_a_paused_transfer_keeps_oam();
    test_the_scan_repeats_the_last_position();
    test_a_sprite_fetch_reads_where_the_transfer_is();
    test_a_diverted_byte_lasts_one_m_cycle();

    printf("OAM DMA tests passed!\n");

    return 0;
}
