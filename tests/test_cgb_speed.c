/*
 * The CGB's double speed: KEY1, the STOP that switches, and which parts of
 * the machine run twice as fast. src/speed.c and cpu_stop() say where each
 * rule comes from.
 *
 * The timing of the switch is checked with the values that the AGE test ROMs
 * (github.com/c-sp/age-test-roms, src/speed-switch) read on real consoles, by
 * programs that do what those do. The rest reaches into the machine through
 * emulator_internal.h, to start from an exact moment.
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
    RESULT = 0xC000,

    FLAG_NONE = 0x00,
    FLAG_CGB = 0x80,

    TYPE_ROM_ONLY = 0x00,
    TYPE_MBC3_TIMER = 0x0F,

    KEY1 = 0xFF4D,

    /*
     * Real T-cycles from the STOP to the next instruction. The two bytes of
     * the STOP are read at the old speed, then the CPU waits 32769 M-cycles
     * of the new one: 8 + 32769 * 2, and 4 + 32769 * 4.
     */
    TO_DOUBLE_CYCLES = 65546,
    TO_NORMAL_CYCLES = 131080
};

static const char *rom_path = "test_cgb_speed_rom.gb";

static Emulator *boot_type(
    EmulatorModel model,
    uint8_t cgb_flag,
    uint8_t type,
    const uint8_t *code,
    size_t size
)
{
    static uint8_t rom[ROM_SIZE];

    memset(rom, 0, sizeof(rom));
    assert(CODE + size <= NOPS);
    memcpy(rom + CODE, code, size);
    rom[0x0143] = cgb_flag;
    rom[0x0147] = type;
    test_write_file(rom_path, rom, sizeof(rom));

    Emulator *emulator = emulator_create();

    assert(emulator != NULL);
    emulator_set_model(emulator, model);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);

    /* No interrupt is enabled or waiting, and no button is selected. */
    bus_write(&emulator->bus, 0xFFFF, 0x00);
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    bus_write(&emulator->bus, JOYPAD_ADDRESS, 0x30);
    emulator->cpu.registers.pc = CODE;

    return emulator;
}

static Emulator *boot(const uint8_t *code, size_t size)
{
    return boot_type(EMULATOR_MODEL_CGB, FLAG_CGB, TYPE_ROM_ONLY, code, size);
}

/* Runs one step and returns the real time it took. */
static uint64_t step(Emulator *emulator)
{
    uint64_t start = emulator_cycles(emulator);

    assert(emulator_step(emulator) == EMULATOR_OK);

    return emulator_cycles(emulator) - start;
}

/* Runs to the end of a HALT, or of the pause, and returns the steps taken. */
static unsigned wait_in_halt(Emulator *emulator)
{
    unsigned steps = 0;

    while (emulator->cpu.halted) {
        step(emulator);
        steps++;
        assert(steps <= 40000);
    }

    return steps;
}

/* Changes the speed with a STOP of its own and comes back to NOPs. */
static void switch_speed(Emulator *emulator, uint8_t want)
{
    bus_write(&emulator->bus, RESULT, 0x10);
    bus_write(&emulator->bus, RESULT + 1, 0x00);
    bus_write(&emulator->bus, KEY1, 0x01);
    emulator->cpu.registers.pc = RESULT;
    step(emulator);
    wait_in_halt(emulator);
    emulator->cpu.registers.pc = NOPS;
    assert(bus_read(&emulator->bus, KEY1) == want);
}

static void to_double(Emulator *emulator)
{
    switch_speed(emulator, 0xFE);
}

static void to_normal(Emulator *emulator)
{
    switch_speed(emulator, 0x7E);
}

static const uint8_t spin[] = { 0x18, 0xFE };

/* ---- KEY1 ---- */

static void test_key1(void)
{
    Emulator *emulator = boot(spin, sizeof(spin));
    Bus *bus = &emulator->bus;

    /* Only bit 0 is written; the unused bits read 1 and bit 7 is the speed. */
    assert(bus_read(bus, KEY1) == 0x7E);
    bus_write(bus, KEY1, 0xFF);
    assert(bus_read(bus, KEY1) == 0x7F);
    bus_write(bus, KEY1, 0xFE);
    assert(bus_read(bus, KEY1) == 0x7E);

    /* The switch disarms itself. */
    to_double(emulator);
    bus_write(bus, KEY1, 0x01);
    assert(bus_read(bus, KEY1) == 0xFF);
    bus_write(bus, KEY1, 0x00);
    assert(bus_read(bus, KEY1) == 0xFE);
    to_normal(emulator);

    /* Loading a ROM is a new machine. */
    to_double(emulator);
    assert(emulator_load_rom(emulator, rom_path) == EMULATOR_OK);
    assert(bus_read(bus, KEY1) == 0x7E);
    emulator_destroy(emulator);
}

/* Without CGB mode there is no KEY1, and a STOP only stops. On a CGB in CGB
 * mode so does one with nothing armed, and DIV goes on from where it was. */
static void test_stop_without_a_switch(void)
{
    static const uint8_t code[] = { 0x10, 0x00 };
    static const struct {
        EmulatorModel model;
        uint8_t cgb_flag;
        uint8_t armed;
        uint8_t key1;
    } machines[] = {
        { EMULATOR_MODEL_DMG, FLAG_CGB, 0x01, 0xFF },
        { EMULATOR_MODEL_CGB, FLAG_NONE, 0x01, 0xFF },
        { EMULATOR_MODEL_CGB, FLAG_CGB, 0x00, 0x7E }
    };

    for (size_t i = 0; i < sizeof(machines) / sizeof(machines[0]); i++) {
        Emulator *emulator = boot_type(machines[i].model, machines[i].cgb_flag,
                                       TYPE_ROM_ONLY, code, sizeof(code));

        bus_write(&emulator->bus, KEY1, machines[i].armed);
        assert(bus_read(&emulator->bus, KEY1) == machines[i].key1);
        emulator->timer.divider = 0x1230;
        assert(step(emulator) == 4);
        assert(emulator->cpu.stopped && !emulator->cpu.halted);
        assert(emulator->cpu.registers.pc == CODE + 2);
        assert(emulator->timer.divider == 0x1234);
        assert(step(emulator) == 4);
        assert(emulator->cpu.stopped);
        assert(bus_read(&emulator->bus, KEY1) == machines[i].key1);
        emulator_destroy(emulator);
    }
}

/* ---- The switch ---- */

/* The STOP, the pause and the instruction after it, in both directions. */
static void test_switch_step_by_step(void)
{
    static const uint8_t code[] = {
        0x10, 0x00, 0x00,           /* STOP, NOP */
        0x10, 0x00, 0x00
    };
    Emulator *emulator = boot(code, sizeof(code));
    const Ppu *ppu = &emulator->ppu;

    for (unsigned i = 0; i < 2; i++) {
        unsigned stop = i == 0 ? 8 : 4;
        unsigned m_cycle = i == 0 ? 2 : 4;      /* at the new speed */
        uint64_t start = emulator_cycles(emulator);
        uint64_t dot = ppu->ly * 456u + ppu->line_dot;

        bus_write(&emulator->bus, KEY1, 0x01);
        emulator->timer.divider = 0x1230;
        assert(step(emulator) == stop);
        assert(emulator->cpu.halted && !emulator->cpu.stopped);
        assert(emulator->timer.divider == 0);
        assert(bus_read(&emulator->bus, KEY1) == (i == 0 ? 0xFE : 0x7E));

        /* DIV counts through the pause, at the new speed. */
        assert(step(emulator) == m_cycle);
        assert(emulator->timer.divider == 4);
        assert(!emulator_is_stalled(emulator));
        assert(wait_in_halt(emulator) == 32768);
        assert(emulator->timer.divider == 4);

        uint64_t took = i == 0 ? TO_DOUBLE_CYCLES : TO_NORMAL_CYCLES;

        assert(emulator_cycles(emulator) - start == took);

        /* The PPU did not wait, but lost a dot going to normal speed (AGE
         * spsw-mode0). */
        assert((dot + took - i) % 70224 == ppu->ly * 456u + ppu->line_dot);

        assert(emulator->cpu.registers.pc == CODE + 3 * i + 2);
        assert(step(emulator) == m_cycle);
        assert(emulator->cpu.registers.pc == CODE + 3 * i + 3);
    }

    emulator_destroy(emulator);
}

typedef struct Program {
    uint8_t bytes[1024];
    size_t size;
} Program;

static void emit(Program *program, const uint8_t *bytes, size_t size)
{
    assert(program->size + size <= sizeof(program->bytes));
    memcpy(program->bytes + program->size, bytes, size);
    program->size += size;
}

/*
 * What a program reads from the timer register `address` after a switch and
 * `nops` NOPs, having restarted DIV and TIMA right before it.
 */
static uint8_t read_after_switch(
    bool to_normal_speed,
    uint8_t tac,
    unsigned nops,
    uint8_t address
)
{
    static const uint8_t lcd_off[] = { 0xAF, 0xE0, 0x40 };
    static const uint8_t change[] = {
        0x3E, 0x30, 0xE0, 0x00,     /* no button selected */
        0x3E, 0x01, 0xE0, 0x4D,
        0x10, 0x00
    };
    const uint8_t restart[] = {
        0xAF, 0xE0, 0x07, 0xE0, 0x05, 0xE0, 0x0F, 0xE0, 0x04,
        0x3E, tac, 0xE0, 0x07
    };
    static const uint8_t nop = 0x00;
    const uint8_t finish[] = {
        0xF0, address, 0xEA, 0x00, 0xC0, 0x18, 0xFE
    };
    Program program = {0};

    emit(&program, lcd_off, sizeof(lcd_off));

    if (to_normal_speed) {
        emit(&program, change, sizeof(change));
    }

    emit(&program, restart, sizeof(restart));
    emit(&program, change, sizeof(change));

    for (unsigned i = 0; i < nops; i++) {
        emit(&program, &nop, 1);
    }

    emit(&program, finish, sizeof(finish));

    Emulator *emulator = boot(program.bytes, program.size);

    bus_write(&emulator->bus, RESULT, 0xAA);
    /* It must not take the pause for a HALT that never ends. */
    assert(emulator_run_cycles(emulator, 200000) == EMULATOR_OK);
    assert(bus_read(&emulator->bus, KEY1) == (to_normal_speed ? 0x7E : 0xFE));

    uint8_t result = bus_read(&emulator->bus, RESULT);

    emulator_destroy(emulator);

    return result;
}

/* AGE spsw-div: DIV reads 0 after 60 NOPs and 1 after 61, in both directions,
 * so it was reset 32769 M-cycles before the instruction after the STOP. */
static void test_div_after_a_switch(void)
{
    for (unsigned i = 0; i < 2; i++) {
        assert(read_after_switch(i != 0, 0x04, 60, 0x04) == 0);
        assert(read_after_switch(i != 0, 0x04, 61, 0x04) == 1);
    }
}

/* AGE spsw-tima: what TIMA has counted, and the NOPs between which it moves
 * on. It passes 256 but for the slowest rate, so the interrupt flag is set. */
static void test_tima_after_a_switch(void)
{
    static const struct {
        uint8_t tac;
        uint8_t tima;
        uint8_t flags;
        unsigned nops;          /* the last at which TIMA is the same */
    } rates[] = {
        { 0x04, 0x80, 0xE0, 252 },
        { 0x05, 0x04, 0xE4, 0 },
        { 0x06, 0x01, 0xE4, 12 },
        { 0x07, 0x00, 0xE4, 60 }
    };

    for (size_t i = 0; i < sizeof(rates) / sizeof(rates[0]); i++) {
        uint8_t tac = rates[i].tac;
        unsigned nops = rates[i].nops;
        uint8_t tima = rates[i].tima;

        assert(read_after_switch(false, tac, 0, 0x05) == tima);
        assert(read_after_switch(false, tac, 0, 0x0F) == rates[i].flags);
        assert(read_after_switch(false, tac, nops, 0x05) == tima);
        assert(read_after_switch(false, tac, nops + 1, 0x05) == tima + 1);
    }
}

/*
 * The switch resets DIV, which counts in TIMA if the bit it takes was set. The
 * slowest rate's, bit 9, has to have been set for an M-cycle; the others have
 * not (gambatte's *_tima00_* to *_tima03_* ROMs in speedchange/).
 */
static void test_reset_counts_in_tima(void)
{
    static const struct {
        uint8_t tac;
        uint16_t divider;       /* when the speed changes */
        uint8_t tima;
    } resets[] = {
        { 0x04, 0x01FC, 0 }, { 0x04, 0x0200, 0 }, { 0x04, 0x0204, 1 },
        { 0x04, 0x03FC, 1 }, { 0x00, 0x0204, 0 },
        { 0x07, 0x017C, 0 }, { 0x07, 0x0180, 1 }, { 0x07, 0x01FC, 1 },
        { 0x06, 0x0120, 1 }, { 0x05, 0x0108, 1 }
    };

    for (size_t i = 0; i < 2 * sizeof(resets) / sizeof(resets[0]); i++) {
        Emulator *emulator = boot(spin, sizeof(spin));

        if (i % 2 != 0) {
            to_double(emulator);
        }

        /* Without the STOP, whose own two M-cycles would count too. */
        emulator->timer.divider = resets[i / 2].divider;
        emulator->timer.tac = resets[i / 2].tac;
        emulator->timer.tima = 0;
        bus_switch_speed(&emulator->bus);
        assert(emulator->timer.divider == 0);
        assert(emulator->timer.tima == resets[i / 2].tima);
        emulator_destroy(emulator);
    }
}

/* A button that is held and selected: no switch and DIV goes on. The CPU goes
 * into HALT, or with an interrupt waiting does nothing at all. */
static void test_switch_with_a_button_held(void)
{
    static const uint8_t code[] = { 0x10, 0x3C, 0x00 };     /* STOP, INC A */
    Emulator *emulator = boot(code, sizeof(code));
    Bus *bus = &emulator->bus;

    bus_write(bus, JOYPAD_ADDRESS, 0x10);
    emulator_set_buttons(emulator, EMULATOR_BUTTON_A);
    bus_write(bus, 0xFF0F, 0x00);
    bus_write(bus, KEY1, 0x01);
    emulator->timer.divider = 0x1230;
    assert(step(emulator) == 8);
    assert(emulator->cpu.halted && !emulator->cpu.stopped);
    assert(emulator->cpu.registers.pc == CODE + 2);
    assert(emulator->timer.divider == 0x1238);
    assert(bus_read(bus, KEY1) == 0x7F);

    /* It is an ordinary HALT, without an end of its own. */
    assert(emulator_is_stalled(emulator));

    for (unsigned i = 0; i < 40000; i++) {
        step(emulator);
        assert(emulator->cpu.halted);
    }

    bus_write(bus, 0xFFFF, INTERRUPT_TIMER);
    bus_write(bus, 0xFF0F, INTERRUPT_TIMER);
    step(emulator);
    assert(!emulator->cpu.halted);
    assert(bus_read(bus, KEY1) == 0x7F);

    /* An interrupt is waiting now: the STOP is one byte long. */
    uint8_t a = emulator->cpu.registers.a;

    emulator->cpu.registers.pc = CODE;
    emulator->timer.divider = 0x1230;
    assert(step(emulator) == 4);
    assert(!emulator->cpu.halted && !emulator->cpu.stopped);
    assert(emulator->timer.divider == 0x1234);
    assert(bus_read(bus, KEY1) == 0x7F);
    step(emulator);
    assert(emulator->cpu.registers.a == (uint8_t)(a + 1));

    /* The same button does not count when it is not selected. */
    bus_write(bus, JOYPAD_ADDRESS, 0x30);
    bus_write(bus, 0xFF0F, 0x00);
    emulator->cpu.registers.pc = CODE;
    step(emulator);
    assert(bus_read(bus, KEY1) == 0xFE);
    emulator_destroy(emulator);
}

/* With an interrupt waiting there is no second byte and no pause. DIV is still
 * reset: at once with IME off, and after the first M-cycle of the dispatch with
 * IME on, which therefore runs at the old speed. */
static void test_switch_with_an_interrupt_waiting(void)
{
    static const uint8_t code[] = { 0xFB, 0x10, 0x3C };     /* EI, STOP */
    Emulator *emulator = boot(code, sizeof(code));
    Bus *bus = &emulator->bus;

    bus_write(bus, 0xFFFF, INTERRUPT_TIMER);
    bus_write(bus, 0xFF0F, INTERRUPT_TIMER);

    /* IME off. */
    uint8_t a = emulator->cpu.registers.a;

    emulator->cpu.registers.pc = CODE + 1;
    bus_write(bus, KEY1, 0x01);
    emulator->timer.divider = 0x1230;
    assert(step(emulator) == 4);
    assert(!emulator->cpu.halted && !emulator->cpu.stopped);
    assert(bus_read(bus, KEY1) == 0xFE);
    assert(emulator->timer.divider == 0);
    assert(step(emulator) == 2);
    assert(emulator->cpu.registers.a == (uint8_t)(a + 1));

    /* IME on, from the EI right before: the byte after the opcode is where
     * the interrupt returns to. */
    emulator->cpu.registers.pc = CODE;
    bus_write(bus, KEY1, 0x01);
    step(emulator);
    assert(step(emulator) == 2);
    assert(bus_read(bus, KEY1) == 0xFF);
    assert(step(emulator) == 2 + 4 * 4);
    assert(bus_read(bus, KEY1) == 0x7E);
    assert(emulator->timer.divider == 4 * 4);
    assert(emulator->cpu.registers.pc == 0x0050);
    assert(bus_read(bus, 0xFFFC) == ((CODE + 2) & 0xFF));
    assert(bus_read(bus, 0xFFFD) == (CODE + 2) >> 8);

    /* The other way. The next interrupt finds nothing left to switch. */
    emulator->cpu.registers.pc = CODE;
    bus_write(bus, 0xFF0F, INTERRUPT_TIMER);
    bus_write(bus, KEY1, 0x01);
    step(emulator);
    assert(step(emulator) == 4);
    assert(step(emulator) == 4 + 4 * 2);
    assert(bus_read(bus, KEY1) == 0xFE);

    bus_write(bus, 0xFF0F, INTERRUPT_TIMER);
    bus_write(bus, KEY1, 0x01);
    emulator->cpu.ime = true;
    assert(step(emulator) == 5 * 2);
    assert(bus_read(bus, KEY1) == 0xFF);
    emulator_destroy(emulator);
}

/*
 * What the handler of an interrupt that was waiting at the STOP reads from the
 * timer register `address`, `nops` NOPs after the PUSH DE and the RET that lead
 * to it in AGE's spsw-interrupts. DIV and TIMA start 31 M-cycles before the
 * end of the STOP, as in its switches to normal speed, so that the reset of DIV
 * counts in TIMA.
 */
static uint8_t read_in_handler(
    bool to_normal_speed,
    unsigned source,
    unsigned nops,
    uint8_t address
)
{
    const uint8_t code[] = {
        0xAF, 0xE0, 0x07, 0xE0, 0x05, 0xE0, 0x0F, 0xE0, 0x04,
        0x3E, 0x07, 0xE0, 0x07,                 /* TAC */
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x3E, (uint8_t)(1 << source), 0xE0, 0x0F, 0xE0, 0xFF,
        0x3E, 0x30, 0xE0, 0x00,                 /* no button selected */
        0x3E, 0x01, 0xE0, 0x4D,
        0xFB, 0x10, 0x00                        /* EI, STOP */
    };
    Emulator *emulator = boot(code, sizeof(code));

    if (to_normal_speed) {
        to_double(emulator);
        emulator->cpu.registers.pc = CODE;
    }

    while (emulator->cpu.registers.pc != 0x0040 + 8 * source) {
        assert(emulator->cpu.registers.pc < CODE + sizeof(code));
        step(emulator);
    }

    emulator->cpu.registers.pc = NOPS;

    /* PUSH DE, RET, the NOPs, and LDH up to its read. */
    for (unsigned i = 0; i < 4 + 4 + nops + 2; i++) {
        step(emulator);
    }

    uint8_t result = bus_read(&emulator->bus, (uint16_t)(0xFF00 | address));

    emulator_destroy(emulator);

    return result;
}

/* AGE spsw-interrupts-cgbBC: the NOPs between which DIV and TIMA move on, the
 * same for every interrupt and in both directions. It reads TIMA after 44 and 45
 * NOPs, but has 5 M-cycles of other code before them. */
static void test_handler_after_a_switch(void)
{
    for (unsigned source = 0; source < 5; source++) {
        for (unsigned i = 0; i < 2; i++) {
            assert(read_in_handler(i != 0, source, 49, 0x04) == 0);
            assert(read_in_handler(i != 0, source, 50, 0x04) == 1);
            assert(read_in_handler(i != 0, source, 49, 0x05) == 1);
            assert(read_in_handler(i != 0, source, 50, 0x05) == 2);
        }
    }
}

/*
 * An interrupt ends the pause early. Bit 3 of the counter is set after the 8
 * T-cycles of the STOP, so the reset moves TIMA from FE to FF. It overflows 4
 * M-cycles into the pause and requests the interrupt at the end of the 5th,
 * too late for a waiting CPU to see it before the end of the 6th.
 */
static void test_interrupt_ends_the_pause(void)
{
    static const uint8_t code[] = { 0x10, 0x00, 0x00 };
    Emulator *emulator = boot(code, sizeof(code));
    Bus *bus = &emulator->bus;

    bus_write(bus, 0xFFFF, INTERRUPT_TIMER);
    bus_write(bus, TIMER_TAC_ADDRESS, 0x05);
    bus_write(bus, TIMER_TIMA_ADDRESS, 0xFE);
    bus_write(bus, KEY1, 0x01);
    emulator->timer.divider = 0;

    uint64_t start = emulator_cycles(emulator);

    assert(step(emulator) == 8);
    assert(emulator->timer.tima == 0xFF);

    while (emulator->cpu.registers.pc != CODE + 3) {
        step(emulator);
    }

    assert(!emulator->cpu.halted);
    assert(emulator_cycles(emulator) - start == 8 + 6 * 2 + 2);
    assert(bus_read(bus, KEY1) == 0xFE);

    /* Nothing is left of the pause: the next HALT lasts. */
    bus_write(bus, 0xFF0F, 0x00);
    bus_write(bus, TIMER_TAC_ADDRESS, 0x00);
    bus_write(bus, RESULT, 0x76);
    emulator->cpu.registers.pc = RESULT;

    for (unsigned i = 0; i < 40000; i++) {
        step(emulator);
    }

    assert(emulator->cpu.halted);
    emulator_destroy(emulator);
}

/*
 * OAM DMA waits out the pause and then goes on. The program runs from high
 * RAM, since the DMA has the other bus. The first of its 160 bytes is copied
 * in the third M-cycle after the write, so 10 NOPs and the 2 M-cycles of the
 * STOP copy 10.
 */
static void test_dma_waits_for_the_switch(void)
{
    Emulator *emulator = boot(spin, sizeof(spin));
    Bus *bus = &emulator->bus;

    for (uint16_t i = 0xFF80; i < 0xFFF0; i++) {
        bus_write(bus, i, 0x00);
    }

    bus_write(bus, 0xFF8A, 0x10);
    bus_write(bus, KEY1, 0x01);
    bus_write(bus, DMA_ADDRESS, 0xC0);
    emulator->cpu.registers.pc = 0xFF80;

    for (unsigned i = 0; i < 11; i++) {
        step(emulator);
    }

    assert(emulator->dma.copied == 10);
    assert(emulator->cpu.halted);
    wait_in_halt(emulator);
    assert(bus_read(bus, KEY1) == 0xFE);
    assert(emulator->dma.copying && emulator->dma.copied == 10);

    /* From here on it copies at the new speed, a byte an M-cycle. */
    for (unsigned i = 0; i < 50; i++) {
        assert(step(emulator) == 2);
    }

    assert(emulator->dma.copied == 60);
    emulator_destroy(emulator);
}

/* ---- What runs twice as fast ---- */

/* The CPU, the timer and DIV do; emulator_cycles() goes on in real time. */
static void test_cpu_and_timer_rate(void)
{
    Emulator *emulator = boot(spin, sizeof(spin));

    to_double(emulator);
    emulator->timer.divider = 0;
    bus_write(&emulator->bus, TIMER_TIMA_ADDRESS, 0x00);
    bus_write(&emulator->bus, TIMER_TAC_ADDRESS, 0x05);

    for (unsigned i = 0; i < 40; i++) {
        assert(step(emulator) == 2);
    }

    /* 160 T-cycles of the CPU: TIMA counts every 16. */
    assert(emulator->timer.divider == 160);
    assert(emulator->timer.tima == 10);
    to_normal(emulator);
    assert(step(emulator) == 4);
    emulator_destroy(emulator);
}

/* Budgets and frames are real time, whatever the speed. The loop is a JR of 3
 * M-cycles, 6 real T-cycles here, by which a run can go past its budget. */
static void test_frames_and_budgets(void)
{
    Emulator *emulator = boot(spin, sizeof(spin));

    to_double(emulator);
    emulator->cpu.registers.pc = CODE;

    uint64_t start = emulator_cycles(emulator);
    uint16_t divider = emulator->timer.divider;

    assert(emulator_run_cycles(emulator, 60000) == EMULATOR_OK);

    uint64_t took = emulator_cycles(emulator) - start;

    assert(took >= 60000 && took < 60006);
    assert((uint16_t)(emulator->timer.divider - divider) ==
           (uint16_t)(2 * took));

    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    start = emulator_cycles(emulator);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    took = emulator_cycles(emulator) - start;
    assert(took > 70224 - 6 && took < 70224 + 6);

    /* With the LCD off a frame is a budget. */
    bus_write(&emulator->bus, PPU_LCDC_ADDRESS, 0x00);
    start = emulator_cycles(emulator);
    assert(emulator_run_frame(emulator) == EMULATOR_OK);
    took = emulator_cycles(emulator) - start;
    assert(took >= 70224 && took < 70224 + 6);
    emulator_destroy(emulator);
}

/* Real time from the write of SC until the transfer is over. It starts with
 * the counter at 0, so 8 bits are 8 whole periods of the serial clock. */
static uint64_t transfer_time(Emulator *emulator, uint8_t control)
{
    bus_write(&emulator->bus, 0xFF0F, 0x00);
    emulator->timer.divider = 0;
    emulator->cpu.registers.pc = NOPS;
    bus_write(&emulator->bus, SERIAL_SC_ADDRESS, control);

    uint64_t time = 0;

    while ((emulator->interrupts.interrupt_flag & INTERRUPT_SERIAL) == 0) {
        time += step(emulator);
        assert(time <= 5000);
    }

    return time;
}

/* The four clocks of Pan Docs' table: 8192 and 262144 Hz, and twice those in
 * double speed. A bit takes 512, 16, 256 and 8 T-cycles. */
static void test_serial_clocks(void)
{
    Emulator *emulator = boot(spin, sizeof(spin));

    assert(transfer_time(emulator, 0x81) == 8 * 512);
    assert(transfer_time(emulator, 0x83) == 8 * 16);
    to_double(emulator);
    assert(transfer_time(emulator, 0x81) == 8 * 256);
    assert(transfer_time(emulator, 0x83) == 8 * 8);
    emulator_destroy(emulator);
}

/* ---- What does not ---- */

/* A second of an MBC3's clock and a period of a sound channel are as long as
 * before, and so is a sample: 41943 T-cycles are 480 at 48000 Hz. */
static void test_sound_and_clock_rate(void)
{
    static int16_t samples[2 * 1024];
    Emulator *emulator = boot_type(EMULATOR_MODEL_CGB, FLAG_CGB,
                                   TYPE_MBC3_TIMER, spin, sizeof(spin));
    Bus *bus = &emulator->bus;

    to_double(emulator);
    bus_write(bus, APU_NR52_ADDRESS, 0x80);
    bus_write(bus, APU_NR22_ADDRESS, 0xF0);
    bus_write(bus, APU_NR24_ADDRESS, 0x80);

    int32_t timer = emulator->apu.channel[1].timer;
    uint32_t clock = emulator->cartridge.state.mbc3.subsecond_cycles;

    for (unsigned i = 0; i < 10; i++) {
        step(emulator);
    }

    assert(emulator->apu.channel[1].timer == timer - 20);
    assert(emulator->cartridge.state.mbc3.subsecond_cycles == clock + 20);

    emulator_set_audio_sample_rate(emulator, 48000);
    emulator->cpu.registers.pc = CODE;
    assert(emulator_run_cycles(emulator, 41943) == EMULATOR_OK);
    assert(emulator_take_audio(emulator, samples, 1024) == 480);
    emulator_destroy(emulator);
}

/* Starts channel 2 so that the sequencer's next tick turns it off. */
static void start_short_sound(Emulator *emulator)
{
    Bus *bus = &emulator->bus;

    emulator->timer.divider = 0;                  /* no tick is skipped */
    bus_write(bus, APU_NR52_ADDRESS, 0x00);       /* sequencer at step 0 */
    bus_write(bus, APU_NR52_ADDRESS, 0x80);
    bus_write(bus, APU_NR22_ADDRESS, 0xF0);
    bus_write(bus, APU_NR21_ADDRESS, 0x3F);       /* length 1 */
    bus_write(bus, APU_NR24_ADDRESS, 0xC0);
    assert((bus_read(bus, APU_NR52_ADDRESS) & 0x02) != 0);
}

static bool sound_is_on(Emulator *emulator)
{
    return (bus_read(&emulator->bus, APU_NR52_ADDRESS) & 0x02) != 0;
}

/* The sequencer takes bit 13 of the counter in double speed, not bit 12, when
 * the counter counts and when a write resets it. */
static void test_sequencer_bit(void)
{
    static const struct {
        uint16_t divider;       /* 4 before a bit falls */
        bool ticks;
    } counts[] = {
        { 0x1FFC, false },      /* bit 12 falls, 13 rises */
        { 0x3FFC, true },       /* both fall */
        { 0x7FFC, true },
        { 0x9FFC, false }
    };
    Emulator *emulator = boot(spin, sizeof(spin));

    to_double(emulator);

    for (size_t i = 0; i < sizeof(counts) / sizeof(counts[0]); i++) {
        start_short_sound(emulator);
        emulator->timer.divider = counts[i].divider;
        step(emulator);
        assert(sound_is_on(emulator) == !counts[i].ticks);
    }

    static const struct {
        uint16_t divider;
        bool ticks;
    } resets[] = {
        { 0x1000, false }, { 0x2000, true }, { 0x3000, true }, { 0x4000, false }
    };

    for (size_t i = 0; i < sizeof(resets) / sizeof(resets[0]); i++) {
        start_short_sound(emulator);
        emulator->timer.divider = resets[i].divider;
        bus_write(&emulator->bus, TIMER_DIV_ADDRESS, 0x00);
        step(emulator);
        assert(sound_is_on(emulator) == !resets[i].ticks);
    }

    emulator_destroy(emulator);
}

/*
 * The switch resets DIV too, and ticks the sequencer if the bit it takes was
 * set for an M-cycle (AGE spsw-ch2-lc-delay). The bit is that of the speed
 * being left.
 */
static void test_switch_ticks_the_sequencer(void)
{
    static const uint8_t code[] = { 0x10, 0x00 };
    static const struct {
        bool from_double;
        uint16_t divider;
        bool ticks;
    } switches[] = {
        { false, 0x1000, true }, { false, 0x2000, false },
        { true, 0x1000, false }, { true, 0x2000, true },

        /* The STOP's two bytes take 8, so here the bit has just risen or been
         * set for an M-cycle when the speed changes. */
        { false, 0x0FF8, false }, { false, 0x0FFC, true },
        { true, 0x1FF8, false }, { true, 0x1FFC, true }
    };

    for (size_t i = 0; i < sizeof(switches) / sizeof(switches[0]); i++) {
        Emulator *emulator = boot(code, sizeof(code));

        if (switches[i].from_double) {
            to_double(emulator);
        }

        start_short_sound(emulator);
        bus_write(&emulator->bus, KEY1, 0x01);
        emulator->cpu.registers.pc = CODE;
        emulator->timer.divider = switches[i].divider;
        step(emulator);
        assert(emulator->timer.divider == 0);
        assert(sound_is_on(emulator) == !switches[i].ticks);

        /* Only once: the pause's first M-cycle does not see it again. */
        assert(emulator->timer.falling_edges == 0);
        emulator_destroy(emulator);
    }
}

/* A sound that the next tick turns off, with the APU left on. */
static void restart_short_sound(Emulator *emulator)
{
    Bus *bus = &emulator->bus;

    emulator->apu.frame_step = 0;                 /* the next clocks lengths */
    bus_write(bus, APU_NR22_ADDRESS, 0xF0);
    bus_write(bus, APU_NR21_ADDRESS, 0x3F);       /* length 1 */
    bus_write(bus, APU_NR24_ADDRESS, 0xC0);
}

/* How many M-cycles a tick takes to turn a sound off, from the one in which
 * the counter's bit falls. */
static unsigned tick_time(Emulator *emulator)
{
    unsigned steps = 0;

    restart_short_sound(emulator);
    emulator->timer.divider = 0x3FFC;
    emulator->cpu.registers.pc = NOPS;

    while (sound_is_on(emulator)) {
        step(emulator);
        steps++;
        assert(steps < 10);
    }

    return steps;
}

/*
 * In double speed the sequencer's ticks are an M-cycle late the first time
 * after the APU was switched on, not the second, and late again the third
 * (gambatte's speedchange/speedchange*_ch2_nr52_* ROMs).
 */
static void test_late_sequencer(void)
{
    Emulator *emulator = boot(spin, sizeof(spin));
    Bus *bus = &emulator->bus;

    bus_write(bus, APU_NR52_ADDRESS, 0x00);
    bus_write(bus, APU_NR52_ADDRESS, 0x80);

    for (unsigned i = 0; i < 4; i++) {
        assert(tick_time(emulator) == 1);
        to_double(emulator);
        assert(tick_time(emulator) == (i % 2 == 0 ? 2 : 1));
        assert(tick_time(emulator) == (i % 2 == 0 ? 2 : 1));
        to_normal(emulator);
    }

    /* Switched on in double speed it is on time, and late the next time. */
    to_double(emulator);
    assert(tick_time(emulator) == 2);
    bus_write(bus, APU_NR52_ADDRESS, 0x00);
    bus_write(bus, APU_NR52_ADDRESS, 0x80);
    assert(tick_time(emulator) == 1);
    to_normal(emulator);
    to_double(emulator);
    assert(tick_time(emulator) == 2);

    /* Switches while it is off do not count. */
    bus_write(bus, APU_NR52_ADDRESS, 0x00);
    to_normal(emulator);
    to_double(emulator);
    bus_write(bus, APU_NR52_ADDRESS, 0x80);
    assert(tick_time(emulator) == 1);

    /* A late tick that waits as the speed changes is not lost: the bit falls
     * in the second M-cycle of the STOP. */
    to_normal(emulator);
    to_double(emulator);
    assert(tick_time(emulator) == 2);
    restart_short_sound(emulator);
    bus_write(bus, RESULT, 0x10);
    bus_write(bus, RESULT + 1, 0x00);
    bus_write(bus, KEY1, 0x01);
    emulator->cpu.registers.pc = RESULT;
    emulator->timer.divider = 0x3FF8;
    step(emulator);
    assert(bus_read(bus, KEY1) == 0x7E);
    assert(!sound_is_on(emulator));
    emulator_destroy(emulator);
}

/* ---- The log of a line's register writes ---- */

static Ppu ppu;
static InterruptRegisters interrupts;
static HardwareMode hardware;
static SpeedSwitch speed;

static void begin_ppu(HardwareMode mode)
{
    hardware = mode;
    interrupts_init(&interrupts);
    speed_init(&speed, &hardware);
    speed.doubled = mode == HARDWARE_CGB;
    ppu_init(&ppu, &interrupts, &hardware, &speed);
}

static void run_ppu_to(unsigned ly, unsigned dot)
{
    while (ppu.ly != ly || ppu.line_dot != dot) {
        ppu_step(&ppu, 2);
    }
}

/*
 * The dots at which LY moves on and the mode 2 interrupt for the next line
 * comes, a dot at a time. Both keep their distance from the line's end, also on
 * the line after the LCD is switched on, which is 2 dots short (gambatte's
 * enable_display/frame0_ly_count_ds_2 for LY).
 */
static void test_dots_before_a_line(void)
{
    static const struct {
        bool doubled;
        bool lcd_on_line;
        unsigned ly_dot;
        unsigned interrupt_dot;
    } lines[] = {
        { false, false, 454, 454 }, { false, true, 452, 452 },
        { true, false, 454, 454 }, { true, true, 452, 452 }
    };

    for (size_t i = 0; i < sizeof(lines) / sizeof(lines[0]); i++) {
        begin_ppu(HARDWARE_CGB);
        speed.doubled = lines[i].doubled;
        ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x00);
        ppu_write(&ppu, PPU_LCDC_ADDRESS, 0x91);
        ppu_write(&ppu, PPU_STAT_ADDRESS, 0x20);

        unsigned ly = lines[i].lcd_on_line ? 0 : 5;
        unsigned ly_dot = 0;
        unsigned interrupt_dot = 0;

        while (ppu.ly != ly) {
            ppu_step(&ppu, 1);
        }

        interrupts.interrupt_flag = 0;

        while (ppu.ly == ly) {
            if (ly_dot == 0 && ppu_read(&ppu, PPU_LY_ADDRESS) == ly + 1) {
                ly_dot = ppu.line_dot;
            }

            if (interrupt_dot == 0 && interrupts.interrupt_flag != 0) {
                interrupt_dot = ppu.line_dot;
            }

            ppu_step(&ppu, 1);
        }

        assert(ly_dot == lines[i].ly_dot);
        assert(interrupt_dot == lines[i].interrupt_dot);
    }
}

/*
 * The most writes a line can take. One instruction writes every 2 M-cycles at
 * best, here 4 dots, but LD [a16],SP writes in two M-cycles running: a line
 * that starts with those has 2 writes and then 113 more in its other 226
 * M-cycles.
 */
static void test_log_holds_a_line_of_writes(void)
{
    begin_ppu(HARDWARE_CGB);
    run_ppu_to(1, 0);
    ppu_write(&ppu, PPU_BGP_ADDRESS, 0x00);
    ppu_step(&ppu, 2);

    for (unsigned i = 0; i < 114; i++) {
        ppu_write(&ppu, PPU_OBP0_ADDRESS, (uint8_t)i);

        if (i < 113) {
            ppu_step(&ppu, 4);
        }
    }

    assert(ppu.ly == 1 && ppu.line_dot == 454);
    assert(ppu.write_count == 115);
    assert(ppu.writes[115 - 1].dot == 454);
    assert(ppu.writes[115 - 1].value == 113);
}

/* 42 palette writes on a line, and then one that shows: SCY moves the rest of
 * the line to a row of other tiles. */
static void test_write_after_many_shows(void)
{
    begin_ppu(HARDWARE_CGB);
    memset(ppu.vram + 16, 0xFF, 16);            /* tile 1: colour 3 */
    memset(ppu.vram + 0x1820, 1, 32);           /* the map's second row */
    ppu.bg_palettes[0] = 0x11;                  /* colour 0 */
    ppu.bg_palettes[6] = 0x33;                  /* colour 3 */
    run_ppu_to(1, 0);

    for (unsigned i = 0; i < 42; i++) {
        ppu_write(&ppu, PPU_OBP0_ADDRESS, (uint8_t)i);
        ppu_step(&ppu, 4);
    }

    assert(ppu.line_dot == 168);
    ppu_write(&ppu, PPU_SCY_ADDRESS, 8);
    run_ppu_to(2, 0);

    const uint16_t *line = &ppu.framebuffer[PPU_SCREEN_WIDTH];

    assert(line[0] == 0x11);
    assert(line[PPU_SCREEN_WIDTH - 1] == 0x33);
}

int main(void)
{
    test_key1();
    test_stop_without_a_switch();
    test_switch_step_by_step();
    test_div_after_a_switch();
    test_tima_after_a_switch();
    test_reset_counts_in_tima();
    test_switch_with_a_button_held();
    test_switch_with_an_interrupt_waiting();
    test_handler_after_a_switch();
    test_interrupt_ends_the_pause();
    test_dma_waits_for_the_switch();
    test_cpu_and_timer_rate();
    test_frames_and_budgets();
    test_serial_clocks();
    test_sound_and_clock_rate();
    test_sequencer_bit();
    test_switch_ticks_the_sequencer();
    test_late_sequencer();
    test_dots_before_a_line();
    test_log_holds_a_line_of_writes();
    test_write_after_many_shows();

    remove(rom_path);

    printf("CGB double speed tests passed!\n");

    return 0;
}
