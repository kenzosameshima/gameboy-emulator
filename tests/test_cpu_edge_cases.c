/*
 * CPU and interrupt edge cases found by the Mooneye acceptance ROMs, each
 * run through cpu_step() on the shared TestMachine:
 *
 *   - EI while an enable is already pending does not delay it
 *   - HALT with IME off continues at once when an interrupt is pending
 *   - the HALT bug: HALT does not halt with an enabled interrupt already
 *     pending, and the byte after it is read twice (or, after EI, the
 *     interrupt returns to the HALT)
 *   - interrupt dispatch picks its vector after the high byte of PC is
 *     pushed, so a push that lands on IE can cancel or redirect it, but
 *     goes by the requests made until the low byte has been pushed too
 *   - a dispatch pushes PC in its last two M-cycles
 *   - IF reads with its upper three bits set, and IE keeps all 8 bits
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "test_util.h"

enum {
    PROGRAM_ADDRESS = 0x0100
};

static void load(TestMachine *m, const uint8_t *program, size_t size)
{
    test_machine_load(m, PROGRAM_ADDRESS, program, size);
    test_machine_reset_cpu(m);
}

static uint16_t stack_word(TestMachine *m, uint16_t address)
{
    return (uint16_t)(bus_read(&m->bus, address) |
                      (bus_read(&m->bus, (uint16_t)(address + 1)) << 8));
}

static void test_ei_sequence(TestMachine *m)
{
    static const uint8_t program[] = { 0xFB, 0xFB, 0x00, 0x00 }; /* EI EI NOP */

    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;

    assert(cpu_step(&m->cpu) == 4);
    assert(!m->cpu.ime);

    /*
     * The enable takes effect after the instruction that follows the first
     * EI, even though that instruction is another EI: it must not push the
     * enable back.
     */
    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.ime);

    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.step_status == CPU_STEP_INTERRUPT_SERVICED);
    assert(m->cpu.registers.pc == 0x0058);
    assert(stack_word(m, m->cpu.registers.sp) == 0x0102);

    /* A single EI still waits one instruction. */
    static const uint8_t single[] = { 0xFB, 0x00, 0x00 };

    load(m, single, sizeof(single));
    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;

    assert(cpu_step(&m->cpu) == 4);
    assert(!m->cpu.ime);
    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.ime);

    /* EI while IME is already on changes nothing. */
    static const uint8_t again[] = { 0xFB, 0x00, 0xFB, 0x00 };

    load(m, again, sizeof(again));
    m->interrupts.interrupt_flag = 0;
    cpu_step(&m->cpu);
    cpu_step(&m->cpu);
    assert(m->cpu.ime);
    cpu_step(&m->cpu);
    cpu_step(&m->cpu);
    assert(m->cpu.ime);
}

static void test_halt_wakes_without_extra_cycle(TestMachine *m)
{
    static const uint8_t program[] = { 0x76, 0x00, 0x00 }; /* HALT NOP NOP */

    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_TIMER;
    m->interrupts.interrupt_flag = 0;

    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.halted);

    /* Nothing pending: one idle M-cycle at a time. */
    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.step_status == CPU_STEP_HALTED);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 1);

    /*
     * With IME off and an interrupt pending, HALT ends and the next
     * instruction runs at once, as if NOPs had been used to wait.
     */
    m->interrupts.interrupt_flag = INTERRUPT_TIMER;
    assert(cpu_step(&m->cpu) == 4);
    assert(!m->cpu.halted);
    assert(m->cpu.step_status == CPU_STEP_EXECUTED);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 2);

    /* The interrupt was not serviced: IME is off. */
    assert(m->interrupts.interrupt_flag == INTERRUPT_TIMER);
}

static void test_halt_bug(TestMachine *m)
{
    /*
     * HALT with IME off while an enabled interrupt is already pending does
     * not halt: the byte after it is read twice, because PC is not
     * incremented for the next opcode fetch.
     */
    static const uint8_t inc_twice[] = { 0x76, 0x3C, 0x00 }; /* HALT INC A */

    load(m, inc_twice, sizeof(inc_twice));
    m->interrupts.interrupt_enable = INTERRUPT_TIMER;
    m->interrupts.interrupt_flag = INTERRUPT_TIMER;
    m->cpu.registers.a = 0x01;

    assert(cpu_step(&m->cpu) == 4);
    assert(!m->cpu.halted);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 1);

    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.registers.a == 0x02);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 1);

    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.registers.a == 0x03);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 2);

    /* It happens once: the next instruction is fetched normally. */
    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 3);

    /* Nothing was serviced. */
    assert(m->interrupts.interrupt_flag == INTERRUPT_TIMER);

    /*
     * With a two byte instruction after HALT the repeated opcode byte also
     * becomes its operand: LD A,n8 loads its own opcode, 0x3E, and INC B
     * then runs from the byte that was meant to be the operand.
     */
    static const uint8_t ld_a[] = { 0x76, 0x3E, 0x04 }; /* HALT LD A,04 */

    load(m, ld_a, sizeof(ld_a));
    m->interrupts.interrupt_enable = INTERRUPT_TIMER;
    m->interrupts.interrupt_flag = INTERRUPT_TIMER;
    m->cpu.registers.b = 0x10;

    cpu_step(&m->cpu);
    assert(cpu_step(&m->cpu) == 8);
    assert(m->cpu.registers.a == 0x3E);
    assert(m->cpu.registers.pc == PROGRAM_ADDRESS + 2);

    cpu_step(&m->cpu);
    assert(m->cpu.registers.b == 0x11);

    /* With nothing pending HALT halts as usual and there is no bug. */
    load(m, inc_twice, sizeof(inc_twice));
    m->interrupts.interrupt_enable = INTERRUPT_TIMER;
    m->interrupts.interrupt_flag = 0;

    cpu_step(&m->cpu);
    assert(m->cpu.halted);

    /* A pending interrupt that is not enabled does not count. */
    load(m, inc_twice, sizeof(inc_twice));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = INTERRUPT_TIMER;

    cpu_step(&m->cpu);
    assert(m->cpu.halted);
}

static void test_ei_halt_returns_to_halt(TestMachine *m)
{
    /*
     * EI right before HALT, with an interrupt pending: IME turns on as HALT
     * runs, so the interrupt is serviced at once, and the address it pushes
     * is that of the HALT, which runs again after RETI.
     */
    static const uint8_t program[] = { 0xFB, 0x76, 0x00 }; /* EI HALT NOP */

    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;

    assert(cpu_step(&m->cpu) == 4);
    assert(cpu_step(&m->cpu) == 4);
    assert(!m->cpu.halted);
    assert(m->cpu.ime);

    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.step_status == CPU_STEP_INTERRUPT_SERVICED);
    assert(m->cpu.registers.pc == 0x0058);
    assert(stack_word(m, m->cpu.registers.sp) == PROGRAM_ADDRESS + 1);

    /* Without a pending interrupt, EI HALT halts normally. */
    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = 0;

    cpu_step(&m->cpu);
    cpu_step(&m->cpu);
    assert(m->cpu.halted);
}

static void test_late_request_wakes_halt_a_cycle_later(TestMachine *m)
{
    static const uint8_t program[] = { 0x76, 0x00, 0x00 }; /* HALT NOP NOP */

    /*
     * An interrupt requested late in the M-cycle that just ended is seen at
     * once by a CPU between instructions, but a halted one samples earlier
     * in the cycle and notices it one cycle later, with IME on or off.
     */
    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = 0;
    m->cpu.ime = true;

    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.halted);
    cpu_step(&m->cpu);      /* the first M-cycle of the wait is another matter */

    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;
    m->interrupts.late = INTERRUPT_SERIAL;

    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.step_status == CPU_STEP_HALTED);
    assert(m->cpu.halted);

    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.step_status == CPU_STEP_INTERRUPT_SERVICED);
    assert(m->cpu.registers.pc == 0x0058);

    /* An early request is seen in the next cycle. */
    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = 0;
    m->cpu.ime = true;
    cpu_step(&m->cpu);
    cpu_step(&m->cpu);

    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;
    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.step_status == CPU_STEP_INTERRUPT_SERVICED);

    /* With IME off the wake-up is a cycle later too. */
    load(m, program, sizeof(program));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = 0;
    cpu_step(&m->cpu);
    cpu_step(&m->cpu);

    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;
    m->interrupts.late = INTERRUPT_SERIAL;
    assert(cpu_step(&m->cpu) == 4);
    assert(m->cpu.halted);
    assert(cpu_step(&m->cpu) == 4);
    assert(!m->cpu.halted);
    assert(m->cpu.step_status == CPU_STEP_EXECUTED);

    /* A running CPU is not held back by a late request. */
    static const uint8_t nops[] = { 0x00, 0x00 };

    load(m, nops, sizeof(nops));
    m->interrupts.interrupt_enable = INTERRUPT_SERIAL;
    m->interrupts.interrupt_flag = INTERRUPT_SERIAL;
    m->interrupts.late = INTERRUPT_SERIAL;
    m->cpu.ime = true;
    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.step_status == CPU_STEP_INTERRUPT_SERVICED);
}

/* Starts a dispatch with the stack where its pushes will hit IE (FFFF). */
static void start_dispatch(TestMachine *m, uint16_t pc, uint16_t sp,
                           uint8_t enable, uint8_t flags)
{
    static const uint8_t nop[] = { 0x00 };

    load(m, nop, sizeof(nop));
    m->cpu.registers.pc = pc;
    m->cpu.registers.sp = sp;
    m->cpu.ime = true;
    m->interrupts.interrupt_enable = enable;
    m->interrupts.interrupt_flag = flags;
}

static void test_dispatch_with_ie_push(TestMachine *m)
{
    /*
     * The high byte of PC (0x02) lands on IE, which clears the timer
     * enable: the dispatch is cancelled, PC becomes 0 and IF is untouched.
     */
    start_dispatch(m, 0x0202, 0x0000, INTERRUPT_TIMER, INTERRUPT_TIMER);
    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.registers.pc == 0x0000);
    assert(!m->cpu.ime);
    assert((m->interrupts.interrupt_flag & INTERRUPT_VALID_MASK) ==
           INTERRUPT_TIMER);
    assert(m->interrupts.interrupt_enable == 0x02);

    /*
     * The low byte (0x35) lands on IE after the vector is chosen: too late
     * to cancel, so the serial interrupt is dispatched and acknowledged.
     */
    start_dispatch(m, 0x0035, 0x0001, INTERRUPT_SERIAL, INTERRUPT_SERIAL);
    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.registers.pc == 0x0058);
    assert((m->interrupts.interrupt_flag & INTERRUPT_VALID_MASK) == 0);
    assert(m->interrupts.interrupt_enable == 0x35);

    /*
     * Two interrupts pending, and the push removes the higher priority
     * one: the other is dispatched instead.
     */
    start_dispatch(m, 0x0202, 0x0000, INTERRUPT_LCD_STAT | INTERRUPT_VBLANK,
                   INTERRUPT_LCD_STAT | INTERRUPT_VBLANK);
    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.registers.pc == 0x0048);
    assert((m->interrupts.interrupt_flag & INTERRUPT_VALID_MASK) ==
           INTERRUPT_VBLANK);

    /* Without any interference the highest priority one is dispatched. */
    start_dispatch(m, 0x0202, 0xFFFE, INTERRUPT_LCD_STAT | INTERRUPT_VBLANK,
                   INTERRUPT_LCD_STAT | INTERRUPT_VBLANK);
    assert(cpu_step(&m->cpu) == 20);
    assert(m->cpu.registers.pc == 0x0040);
    assert((m->interrupts.interrupt_flag & INTERRUPT_VALID_MASK) ==
           INTERRUPT_LCD_STAT);
    assert(stack_word(m, m->cpu.registers.sp) == 0x0202);
}

static void test_if_and_ie_bits(TestMachine *m)
{
    test_machine_reset_cpu(m);
    m->interrupts.interrupt_flag = 0;
    m->interrupts.interrupt_enable = 0;

    /* IF reads with its upper three bits set. */
    assert(bus_read(&m->bus, INTERRUPT_FLAG_ADDRESS) == 0xE0);
    interrupts_request(&m->interrupts, INTERRUPT_SERIAL);
    assert(bus_read(&m->bus, INTERRUPT_FLAG_ADDRESS) == 0xE8);

    bus_write(&m->bus, INTERRUPT_FLAG_ADDRESS, 0xFF);
    assert(m->interrupts.interrupt_flag == INTERRUPT_VALID_MASK);
    assert(bus_read(&m->bus, INTERRUPT_FLAG_ADDRESS) == 0xFF);

    /* IE keeps all 8 bits, but only the low five are interrupt sources. */
    bus_write(&m->bus, INTERRUPT_ENABLE_ADDRESS, 0xE5);
    assert(bus_read(&m->bus, INTERRUPT_ENABLE_ADDRESS) == 0xE5);
    assert(interrupts_pending(&m->interrupts) == 0x05);

    bus_write(&m->bus, INTERRUPT_ENABLE_ADDRESS, 0xE0);
    assert(interrupts_pending(&m->interrupts) == 0x00);
}

/* Requests a source in one M-cycle of what the CPU does. */
typedef struct Request {
    InterruptRegisters *interrupts;
    unsigned in_cycle;
    unsigned cycle;
    uint8_t source;
    bool late;
} Request;

static void request_in_cycle(void *context, CpuCycles cycles)
{
    Request *request = context;

    (void)cycles;
    request->cycle++;

    if (request->cycle == request->in_cycle) {
        if (request->late) {
            interrupts_request_late(request->interrupts, request->source);
        } else {
            interrupts_request(request->interrupts, request->source);
        }
    }
}

/*
 * The source being dispatched can be requested again before the handler runs.
 * That is lost up to the first half of the fifth and last M-cycle, and in the
 * second half it is kept. Other sources are always kept.
 */
static void test_request_during_a_dispatch(TestMachine *m)
{
    static const uint8_t program[] = { 0x00 };

    for (unsigned variant = 0; variant < 5 * 2 * 2 * 2; variant++) {
        bool same = (variant & 1) != 0;
        bool late = (variant & 2) != 0;
        bool cgb = (variant & 4) != 0;
        unsigned cycle = 1 + variant / 8;
        uint8_t source = same ? INTERRUPT_TIMER : INTERRUPT_SERIAL;
        Request request = { &m->interrupts, cycle, 0, source, late };

        load(m, program, sizeof(program));
        m->cpu.ime = true;
        m->interrupts.all_late = cgb;
        m->interrupts.interrupt_enable = INTERRUPT_TIMER;
        m->interrupts.interrupt_flag = INTERRUPT_TIMER;
        cpu_set_tick_handler(&m->cpu, request_in_cycle, &request);

        assert(cpu_step(&m->cpu) == 20);
        assert(m->cpu.registers.pc == 0x0050);

        bool kept = !same || (cycle == 5 && late);

        assert(m->interrupts.interrupt_flag == (kept ? source : 0));
    }

    m->interrupts.all_late = false;
    m->interrupts.interrupt_flag = 0;
    load(m, program, sizeof(program));
}

/* Marks LCD STAT as requested in the M-cycle of a write to IF. */
static void request_in_first_dot(void *context, CpuCycles cycles)
{
    Request *request = context;

    request_in_cycle(request, cycles);

    if (request->cycle == request->in_cycle && request->late) {
        request->interrupts->first_dot |= request->source;
    }
}

/*
 * A write to IF clears what is requested in the first dot of its M-cycle, unless
 * it sets the bit itself, and nothing that comes later or in another M-cycle.
 */
static void test_if_write_and_the_first_dot(TestMachine *m)
{
    static const uint8_t program[] = {
        0xE0, 0x0F,         /* LDH (0F),A : the write is its third M-cycle */
        0x00
    };

    for (unsigned variant = 0; variant < 4 * 2 * 2; variant++) {
        unsigned cycle = 1 + variant / 4;
        bool first_dot = (variant & 1) != 0;
        uint8_t value = (variant & 2) != 0
            ? INTERRUPT_LCD_STAT | INTERRUPT_TIMER : INTERRUPT_TIMER;
        Request request = {
            &m->interrupts, cycle, 0, INTERRUPT_LCD_STAT, first_dot
        };

        load(m, program, sizeof(program));
        m->cpu.registers.a = value;
        m->interrupts.interrupt_enable = 0;
        m->interrupts.interrupt_flag = 0;
        cpu_set_tick_handler(&m->cpu, request_in_first_dot, &request);
        cpu_step(&m->cpu);
        cpu_step(&m->cpu);

        bool kept = cycle > 3 || (cycle == 3 && !first_dot) ||
                    (value & INTERRUPT_LCD_STAT) != 0;

        assert(m->interrupts.interrupt_flag ==
               (INTERRUPT_TIMER | (kept ? INTERRUPT_LCD_STAT : 0)));
    }

    m->interrupts.interrupt_flag = 0;
    load(m, program, sizeof(program));
}

/*
 * A source of higher priority takes over the dispatch if it is requested in any
 * of the first four M-cycles, in either half. After that it waits its turn.
 */
static void test_choice_during_a_dispatch(TestMachine *m)
{
    static const uint8_t program[] = { 0x00 };

    for (unsigned variant = 0; variant < 5 * 2 * 2 * 2; variant++) {
        bool higher = (variant & 1) != 0;
        bool late = (variant & 2) != 0;
        bool enabled = (variant & 4) != 0;
        unsigned cycle = 1 + variant / 8;
        uint8_t source = higher ? INTERRUPT_LCD_STAT : INTERRUPT_SERIAL;
        Request request = { &m->interrupts, cycle, 0, source, late };

        load(m, program, sizeof(program));
        m->cpu.ime = true;
        m->interrupts.interrupt_enable =
            (uint8_t)(INTERRUPT_TIMER | (enabled ? source : 0));
        m->interrupts.interrupt_flag = INTERRUPT_TIMER;
        cpu_set_tick_handler(&m->cpu, request_in_cycle, &request);

        assert(cpu_step(&m->cpu) == 20);

        bool taken = higher && enabled && cycle <= 4;

        assert(m->cpu.registers.pc == (taken ? 0x0048 : 0x0050));
        assert(m->interrupts.interrupt_flag ==
               (taken ? INTERRUPT_TIMER : source));
    }

    /*
     * The high byte (0x02) on IE leaves only LCD STAT enabled, which is not
     * requested. The dispatch is cancelled unless that comes in time.
     */
    for (unsigned cycle = 4; cycle <= 5; cycle++) {
        Request request = { &m->interrupts, cycle, 0, INTERRUPT_LCD_STAT, true };

        start_dispatch(m, 0x0202, 0x0000, INTERRUPT_TIMER, INTERRUPT_TIMER);
        cpu_set_tick_handler(&m->cpu, request_in_cycle, &request);
        assert(cpu_step(&m->cpu) == 20);
        assert(m->cpu.registers.pc == (cycle == 4 ? 0x0048 : 0x0000));
        assert(m->interrupts.interrupt_flag ==
               (cycle == 4 ? INTERRUPT_TIMER
                           : INTERRUPT_TIMER | INTERRUPT_LCD_STAT));
    }

    /*
     * The low byte on IF comes too late for the choice: 0x80 clears the
     * request being dispatched, and 0x81 makes one of higher priority.
     */
    for (uint8_t low = 0x80; low <= 0x81; low++) {
        start_dispatch(m, (uint16_t)(0x0100 | low), 0xFF11,
                       INTERRUPT_TIMER | INTERRUPT_VBLANK, INTERRUPT_TIMER);
        assert(cpu_step(&m->cpu) == 20);
        assert(m->cpu.registers.sp == INTERRUPT_FLAG_ADDRESS);
        assert(m->cpu.registers.pc == 0x0050);
        assert(m->interrupts.interrupt_flag == (low & INTERRUPT_VALID_MASK));
    }

    m->interrupts.interrupt_flag = 0;
    load(m, program, sizeof(program));
}

/* What the stack holds as each M-cycle of a dispatch ends. */
typedef struct StackWatch {
    TestMachine *machine;
    unsigned cycle;
} StackWatch;

static void watch_stack(void *context, CpuCycles cycles)
{
    StackWatch *watch = context;
    const uint8_t *top = watch->machine->memory.wram + 0x1F0;

    (void)cycles;
    watch->cycle++;
    assert(top[-1] == (watch->cycle >= 4 ? 0x01 : 0xEE));
    assert(top[-2] == (watch->cycle >= 5 ? 0x23 : 0xEE));
}

static void step_dma(void *context, CpuCycles cycles)
{
    dma_step(context, cycles);
}

/*
 * The high byte is pushed in the fourth M-cycle and the low byte in the fifth.
 * With SP in ROM and an OAM DMA from there, OAM gets them, as in gambatte's
 * oamdma_src0000_busyint0002: a dispatch that ends with the transfer leaves them
 * in its last two bytes.
 */
static void test_dispatch_pushes_last(TestMachine *m)
{
    StackWatch watch = { m, 0 };

    m->memory.wram[0x1EF] = 0xEE;
    m->memory.wram[0x1EE] = 0xEE;
    start_dispatch(m, 0x0123, 0xC1F0, INTERRUPT_TIMER, INTERRUPT_TIMER);
    cpu_set_tick_handler(&m->cpu, watch_stack, &watch);
    assert(cpu_step(&m->cpu) == 20);
    assert(watch.cycle == 5);

    start_dispatch(m, 0x0123, 0x0002, INTERRUPT_TIMER, INTERRUPT_TIMER);
    bus_write(&m->bus, DMA_ADDRESS, 0x00);
    dma_step(&m->dma, (DMA_STARTUP_CYCLES + DMA_BYTES - 5) * 4);
    cpu_set_tick_handler(&m->cpu, step_dma, &m->dma);
    assert(cpu_step(&m->cpu) == 20);
    assert(!dma_is_copying(&m->dma));
    assert(m->ppu.oam[DMA_BYTES - 3] == m->cartridge.rom[DMA_BYTES - 3]);
    assert(m->ppu.oam[DMA_BYTES - 2] == 0x01);
    assert(m->ppu.oam[DMA_BYTES - 1] == 0x23);
    assert(m->cpu.registers.pc == 0x0050);
}

int main(void)
{
    TestMachine machine;

    test_machine_init(&machine);

    test_ei_sequence(&machine);
    test_halt_wakes_without_extra_cycle(&machine);
    test_halt_bug(&machine);
    test_ei_halt_returns_to_halt(&machine);
    test_late_request_wakes_halt_a_cycle_later(&machine);
    test_request_during_a_dispatch(&machine);
    test_choice_during_a_dispatch(&machine);
    test_if_write_and_the_first_dot(&machine);
    test_dispatch_with_ie_push(&machine);
    test_dispatch_pushes_last(&machine);
    test_if_and_ie_bits(&machine);

    test_machine_destroy(&machine);

    printf("CPU edge case tests passed!\n");

    return 0;
}
