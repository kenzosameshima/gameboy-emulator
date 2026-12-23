/*
 * The CGB's memory banks and its small undocumented registers, through the
 * Bus, on the three machines of hardware.h. src/memory.c and src/ppu.c say
 * where each register value comes from.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "test_util.h"

enum {
    SVBK = 0xFF70,
    VBK = 0xFF4F,
    MACHINES = 3
};

static const HardwareMode machines[MACHINES] = {
    HARDWARE_DMG, HARDWARE_CGB_COMPATIBILITY, HARDWARE_CGB
};

/* The LCD goes off, so that VRAM and OAM are always open. */
static void machine_init(TestMachine *m, HardwareMode hardware)
{
    test_machine_init(m);
    m->hardware = hardware;
    bus_write(&m->bus, PPU_LCDC_ADDRESS, 0x00);
}

static uint8_t read(TestMachine *m, uint16_t address)
{
    return bus_read(&m->bus, address);
}

static void write(TestMachine *m, uint16_t address, uint8_t value)
{
    bus_write(&m->bus, address, value);
}

static void test_work_ram_banks_are_separate(void)
{
    TestMachine m;

    machine_init(&m, HARDWARE_CGB);
    write(&m, 0xC000, 0xC0);
    write(&m, 0xCFFF, 0xCF);

    for (uint8_t bank = 1; bank < 8; bank++) {
        write(&m, SVBK, bank);
        write(&m, 0xD000, (uint8_t)(0x10 + bank));
        write(&m, 0xDFFF, (uint8_t)(0x20 + bank));
    }

    for (uint8_t bank = 1; bank < 8; bank++) {
        write(&m, SVBK, bank);
        assert(read(&m, 0xD000) == 0x10 + bank);
        assert(read(&m, 0xDFFF) == 0x20 + bank);

        /* Bank 0 stays where it is. */
        assert(read(&m, 0xC000) == 0xC0);
        assert(read(&m, 0xCFFF) == 0xCF);
    }

    /* Only the low 3 bits pick the bank. */
    write(&m, SVBK, 0xFB);
    assert(read(&m, 0xD000) == 0x13);

    test_machine_destroy(&m);
}

static void test_work_ram_bank_0_selects_bank_1(void)
{
    TestMachine m;

    machine_init(&m, HARDWARE_CGB);
    write(&m, 0xC000, 0xC0);
    write(&m, SVBK, 1);
    write(&m, 0xD000, 0x11);
    write(&m, SVBK, 2);
    write(&m, 0xD000, 0x12);

    write(&m, SVBK, 0);
    assert(read(&m, SVBK) == 0xF8);
    assert(read(&m, 0xD000) == 0x11);
    write(&m, 0xD000, 0x99);
    write(&m, SVBK, 1);
    assert(read(&m, 0xD000) == 0x99);
    assert(read(&m, 0xC000) == 0xC0);

    test_machine_destroy(&m);
}

static void test_echo_follows_the_work_ram_bank(void)
{
    TestMachine m;

    machine_init(&m, HARDWARE_CGB);
    write(&m, SVBK, 3);
    write(&m, 0xD123, 0x33);
    write(&m, SVBK, 4);
    write(&m, 0xD123, 0x44);

    assert(read(&m, 0xF123) == 0x44);
    write(&m, SVBK, 3);
    assert(read(&m, 0xF123) == 0x33);
    write(&m, 0xF123, 0x55);
    assert(read(&m, 0xD123) == 0x55);

    write(&m, 0xE010, 0x66);
    assert(read(&m, 0xC010) == 0x66);

    test_machine_destroy(&m);
}

static void test_video_ram_banks_are_separate(void)
{
    TestMachine m;

    machine_init(&m, HARDWARE_CGB);
    write(&m, 0x8000, 0xA0);
    write(&m, 0x9FFF, 0xAF);
    write(&m, VBK, 1);
    assert(read(&m, 0x8000) == 0x00);
    write(&m, 0x8000, 0xB0);
    write(&m, 0x9FFF, 0xBF);
    assert(read(&m, 0x8000) == 0xB0);
    assert(read(&m, 0x9FFF) == 0xBF);

    /* Only bit 0 picks the bank. */
    write(&m, VBK, 0xFE);
    assert(read(&m, 0x8000) == 0xA0);
    assert(read(&m, 0x9FFF) == 0xAF);

    test_machine_destroy(&m);
}

/* On a DMG and in compatibility mode every access stays in the same bank. */
static void test_banks_are_locked_outside_cgb_mode(void)
{
    for (size_t i = 0; i < MACHINES - 1; i++) {
        TestMachine m;

        machine_init(&m, machines[i]);
        write(&m, 0x8000, 0x11);
        write(&m, 0xD000, 0x22);

        write(&m, VBK, 1);
        write(&m, SVBK, 3);
        assert(read(&m, 0x8000) == 0x11);
        assert(read(&m, 0xD000) == 0x22);
        assert(read(&m, 0xF000) == 0x22);

        write(&m, 0x8000, 0x33);
        write(&m, 0xD000, 0x44);
        write(&m, VBK, 0);
        write(&m, SVBK, 0);
        assert(read(&m, 0x8000) == 0x33);
        assert(read(&m, 0xD000) == 0x44);

        test_machine_destroy(&m);
    }
}

/*
 * Each register on each machine: what it reads after the reset, then after
 * each of three writes.
 */
static void test_register_reads(void)
{
    static const uint8_t written[3] = { 0x00, 0xFF, 0x5A };
    static const struct {
        uint16_t address;
        uint8_t reads[MACHINES][4];
    } registers[] = {
        { VBK, { { 0xFF, 0xFF, 0xFF, 0xFF },
                 { 0xFE, 0xFE, 0xFE, 0xFE },
                 { 0xFE, 0xFE, 0xFF, 0xFE } } },
        { SVBK, { { 0xFF, 0xFF, 0xFF, 0xFF },
                  { 0xFF, 0xFF, 0xFF, 0xFF },
                  { 0xF8, 0xF8, 0xFF, 0xFA } } },
        { 0xFF72, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0x00, 0x00, 0xFF, 0x5A },
                    { 0x00, 0x00, 0xFF, 0x5A } } },
        { 0xFF73, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0x00, 0x00, 0xFF, 0x5A },
                    { 0x00, 0x00, 0xFF, 0x5A } } },
        { 0xFF74, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0x00, 0x00, 0xFF, 0x5A } } },
        { 0xFF75, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0x8F, 0x8F, 0xFF, 0xDF },
                    { 0x8F, 0x8F, 0xFF, 0xDF } } },
        /* The neighbours stay unmapped. */
        { 0xFF71, { { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF },
                    { 0xFF, 0xFF, 0xFF, 0xFF } } }
    };

    for (size_t r = 0; r < sizeof(registers) / sizeof(registers[0]); r++) {
        for (size_t i = 0; i < MACHINES; i++) {
            TestMachine m;
            uint16_t address = registers[r].address;

            machine_init(&m, machines[i]);

            for (size_t step = 0; step < 4; step++) {
                if (step > 0) {
                    write(&m, address, written[step - 1]);
                }

                uint8_t got = read(&m, address);
                uint8_t want = registers[r].reads[i][step];

                if (got != want) {
                    fprintf(stderr, "%04X, machine %zu, step %zu: got %02X, "
                            "want %02X\n", (unsigned)address, i, step, got,
                            want);
                }

                assert(got == want);
            }

            test_machine_destroy(&m);
        }
    }
}

/* Each undocumented register keeps its own value. */
static void test_undocumented_registers_are_separate(void)
{
    TestMachine m;

    machine_init(&m, HARDWARE_CGB);
    write(&m, 0xFF72, 0x12);
    write(&m, 0xFF73, 0x34);
    write(&m, 0xFF74, 0x56);
    write(&m, 0xFF75, 0x20);
    assert(read(&m, 0xFF72) == 0x12);
    assert(read(&m, 0xFF73) == 0x34);
    assert(read(&m, 0xFF74) == 0x56);
    assert(read(&m, 0xFF75) == 0xAF);

    test_machine_destroy(&m);
}

/* Starts an OAM DMA from `page` and runs it to its end. */
static void run_dma(TestMachine *m, uint8_t page)
{
    write(m, DMA_ADDRESS, page);

    for (unsigned i = 0; i < DMA_BYTES + DMA_STARTUP_CYCLES; i++) {
        dma_step(&m->dma, 4);
    }
}

static void test_dma_reads_the_selected_work_ram_bank(void)
{
    static const uint8_t pages[] = { 0xD0, 0xF0 };     /* the echo, on a DMG only */

    for (size_t i = 0; i < MACHINES; i++) {
        for (size_t p = 0; p < sizeof(pages); p++) {
            TestMachine m;
            bool nothing = pages[p] == 0xF0 && hardware_is_cgb(machines[i]);

            machine_init(&m, machines[i]);
            write(&m, 0xD000, 0x11);
            write(&m, SVBK, 6);
            write(&m, 0xD000, 0x66);
            run_dma(&m, pages[p]);

            /* Outside CGB mode there is one bank, written last with 66. */
            assert(m.ppu.oam[0] == (nothing ? 0xFF : 0x66));

            write(&m, SVBK, 1);
            run_dma(&m, pages[p]);
            assert(m.ppu.oam[0] ==
                   (nothing ? 0xFF
                    : hardware_in_cgb_mode(machines[i]) ? 0x11 : 0x66));

            test_machine_destroy(&m);
        }
    }
}

static void test_dma_reads_the_selected_video_ram_bank(void)
{
    for (size_t i = 0; i < MACHINES; i++) {
        TestMachine m;

        machine_init(&m, machines[i]);
        write(&m, 0x8000, 0x11);
        write(&m, VBK, 1);
        write(&m, 0x8000, 0x22);
        run_dma(&m, 0x80);
        assert(m.ppu.oam[0] == 0x22);

        write(&m, VBK, 0);
        run_dma(&m, 0x80);
        assert(m.ppu.oam[0] ==
               (hardware_in_cgb_mode(machines[i]) ? 0x11 : 0x22));

        test_machine_destroy(&m);
    }
}

/* Where FEA0-FEFF keeps `address` on a CPU CGB C: bits 3 and 4 are ignored. */
static uint16_t first_alias(uint16_t address)
{
    return (uint16_t)(address & ~0x18);
}

/* Behind OAM a CGB has 24 bytes in both modes, a DMG nothing, which reads 0. */
static void test_memory_behind_oam(void)
{
    for (size_t i = 0; i < MACHINES; i++) {
        bool cgb = hardware_is_cgb(machines[i]);
        TestMachine m;

        machine_init(&m, machines[i]);

        for (uint16_t a = 0xFEA0; a <= 0xFEFF; a++) {
            assert(read(&m, a) == 0x00);
        }

        /* Each byte on its own, by the first of its four addresses. */
        for (uint16_t a = 0xFEA0; a <= 0xFEFF; a++) {
            if (a == first_alias(a)) {
                write(&m, a, (uint8_t)a);
            }
        }
        for (uint16_t a = 0xFEA0; a <= 0xFEFF; a++) {
            assert(read(&m, a) == (cgb ? (uint8_t)first_alias(a) : 0x00));
        }

        /* A write to the last of the four reaches the same byte. */
        write(&m, 0xFEFF, 0x5A);
        assert(read(&m, 0xFEE7) == (cgb ? 0x5A : 0x00));
        assert(read(&m, 0xFEE6) == (cgb ? 0xE6 : 0x00));

        /* None of it is OAM. */
        for (size_t at = 0; at < PPU_OAM_SIZE; at++) {
            assert(m.ppu.oam[at] == 0x00);
        }

        test_machine_destroy(&m);
    }
}

/* It is closed whenever OAM is: to the PPU's scan and drawing, and to an OAM
 * DMA, for reads and writes, on every console. */
static void test_memory_behind_oam_is_blocked_with_oam(void)
{
    for (size_t i = 0; i < MACHINES; i++) {
        uint8_t kept = hardware_is_cgb(machines[i]) ? 0x12 : 0x00;
        TestMachine m;

        machine_init(&m, machines[i]);
        write(&m, 0xFEA0, 0x12);

        bus_write(&m.bus, DMA_ADDRESS, 0xC0);
        dma_step(&m.dma, DMA_STARTUP_CYCLES * CYCLES_PER_MCYCLE);
        assert(dma_is_copying(&m.dma));
        assert(read(&m, 0xFEA0) == 0xFF);
        write(&m, 0xFEA0, 0x34);
        dma_step(&m.dma, DMA_BYTES * CYCLES_PER_MCYCLE);
        assert(!dma_is_copying(&m.dma));
        assert(read(&m, 0xFEA0) == kept);

        /* The first line after the LCD goes on has no scan. */
        write(&m, PPU_LCDC_ADDRESS, 0x80);
        assert(read(&m, 0xFEA0) == kept);
        ppu_step(&m.ppu, 100);
        assert(read(&m, 0xFEA0) == 0xFF);
        write(&m, 0xFEA0, 0x56);
        write(&m, PPU_LCDC_ADDRESS, 0x00);
        assert(read(&m, 0xFEA0) == kept);

        test_machine_destroy(&m);
    }
}

/* A reset selects the first banks and clears them all. */
static void test_reset_clears_every_bank(void)
{
    TestMachine m;

    machine_init(&m, HARDWARE_CGB);
    write(&m, VBK, 1);
    write(&m, SVBK, 7);
    write(&m, 0x8000, 0x12);
    write(&m, 0xD000, 0x34);
    write(&m, 0xFF72, 0x56);
    write(&m, 0xFF75, 0x70);
    write(&m, 0xFEA0, 0x78);

    ppu_reset(&m.ppu);
    memory_init(&m.memory, &m.hardware);
    write(&m, PPU_LCDC_ADDRESS, 0x00);

    assert(read(&m, VBK) == 0xFE);
    assert(read(&m, SVBK) == 0xF8);
    assert(read(&m, 0xFF72) == 0x00);
    assert(read(&m, 0xFF75) == 0x8F);
    assert(read(&m, 0xFEA0) == 0x00);
    write(&m, VBK, 1);
    write(&m, SVBK, 7);
    assert(read(&m, 0x8000) == 0x00);
    assert(read(&m, 0xD000) == 0x00);

    test_machine_destroy(&m);
}

int main(void)
{
    test_work_ram_banks_are_separate();
    test_work_ram_bank_0_selects_bank_1();
    test_echo_follows_the_work_ram_bank();
    test_video_ram_banks_are_separate();
    test_banks_are_locked_outside_cgb_mode();
    test_register_reads();
    test_undocumented_registers_are_separate();
    test_dma_reads_the_selected_work_ram_bank();
    test_dma_reads_the_selected_video_ram_bank();
    test_memory_behind_oam();
    test_memory_behind_oam_is_blocked_with_oam();
    test_reset_clears_every_bank();

    printf("CGB bank and register tests passed!\n");

    return 0;
}
