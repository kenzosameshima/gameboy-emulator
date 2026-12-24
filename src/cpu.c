#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <bus.h>
#include <cpu.h>
#include <interrupts.h>
#include <joypad.h>

#include "cpu_internal.h"

/*
 * Private helpers
 */

static void cpu_normalize_flags(CPU *cpu);
static void cpu_advance_ime_delay(CPU *cpu);
static void cpu_service_interrupt(CPU *cpu);
static void cpu_advance_speed_switch(CPU *cpu);


/*
 * CPU
 */

void cpu_init(CPU *cpu, Bus *bus, InterruptRegisters *interrupts)
{
    cpu->registers.a = 0x01;
    cpu->registers.f = 0xB0;

    cpu->registers.b = 0x00;
    cpu->registers.c = 0x13;

    cpu->registers.d = 0x00;
    cpu->registers.e = 0xD8;

    cpu->registers.h = 0x01;
    cpu->registers.l = 0x4D;

    cpu->registers.sp = 0xFFFE;
    cpu->registers.pc = 0x0100;

    cpu->bus = bus;
    cpu->interrupts = interrupts;

    cpu->halted = false;
    cpu->halt_bug = false;
    cpu->stopped = false;
    cpu->ime = false;
    cpu->ime_enable_delay = 0;
    cpu->step_status = CPU_STEP_EXECUTED;
    cpu->step_cycles = 0;
    cpu->speed_switch_wait = 0;
    cpu->opcode_fetched = false;
    cpu->fetched_opcode = 0;

    cpu->tick = NULL;
    cpu->tick_context = NULL;

    cpu->fault_pc = 0;
    cpu->fault_opcode = 0;
}

void cpu_set_tick_handler(CPU *cpu, CpuTickFn tick, void *context)
{
    cpu->tick = tick;
    cpu->tick_context = context;
}


/*
 * Machine timing and memory access
 */

void cpu_tick(CPU *cpu, CpuCycles cycles)
{
    cpu->step_cycles = (CpuCycles)(cpu->step_cycles + cycles);

    /* Only requests made in this M-cycle can be late for it. */
    interrupts_begin_cycle(cpu->interrupts);

    if (cpu->tick != NULL) {
        cpu->tick(cpu->tick_context, cycles);
    }
}

void cpu_idle(CPU *cpu)
{
    cpu_tick(cpu, CYCLES_PER_MCYCLE);
}

void cpu_idle_increment(CPU *cpu, uint16_t address)
{
    bus_increment(cpu->bus, address);
    cpu_tick(cpu, CYCLES_PER_MCYCLE);
}

uint8_t cpu_read8(CPU *cpu, uint16_t address)
{
    uint8_t value = bus_read(cpu->bus, address);

    cpu_tick(cpu, CYCLES_PER_MCYCLE);

    return value;
}

uint8_t cpu_read8_increment(CPU *cpu, uint16_t address)
{
    uint8_t value = bus_read_increment(cpu->bus, address);

    cpu_tick(cpu, CYCLES_PER_MCYCLE);

    return value;
}

void cpu_write8(CPU *cpu, uint16_t address, uint8_t value)
{
    bus_write(cpu->bus, address, value);

    cpu_tick(cpu, CYCLES_PER_MCYCLE);

    /* The write to IF also clears what comes right after it: see first_dot. */
    if (address == INTERRUPT_FLAG_ADDRESS) {
        interrupts_acknowledge(
            cpu->interrupts,
            (uint8_t)(cpu->interrupts->first_dot & ~value)
        );
    }
}

uint8_t cpu_fetch8(CPU *cpu)
{
    uint8_t value = cpu_read8(cpu, cpu->registers.pc);

    cpu->registers.pc++;

    return value;
}

uint16_t cpu_fetch16(CPU *cpu)
{
    uint8_t low = cpu_fetch8(cpu);
    uint8_t high = cpu_fetch8(cpu);

    return (uint16_t)(((uint16_t)high << 8) | low);
}

void cpu_push16(CPU *cpu, uint16_t value)
{
    cpu_idle_increment(cpu, cpu->registers.sp);

    cpu->registers.sp--;
    cpu_write8(cpu, cpu->registers.sp, (uint8_t)(value >> 8));

    cpu->registers.sp--;
    cpu_write8(cpu, cpu->registers.sp, (uint8_t)(value & 0xFF));
}

uint16_t cpu_pop16(CPU *cpu)
{
    uint8_t low = cpu_read8_increment(cpu, cpu->registers.sp);
    cpu->registers.sp++;

    uint8_t high = cpu_read8(cpu, cpu->registers.sp);
    cpu->registers.sp++;

    return (uint16_t)(((uint16_t)high << 8) | low);
}


/*
 * Instruction execution
 */

CpuCycles cpu_step(CPU *cpu)
{
    cpu_normalize_flags(cpu);

    cpu->step_cycles = 0;

    if (cpu->step_status == CPU_STEP_LOCKED) {
        cpu_idle(cpu);
        return cpu->step_cycles;
    }

    uint8_t pending = interrupts_pending(cpu->interrupts);

    /*
     * An opcode read before the wait runs before any interrupt.
     *
     * A CPU waiting in HALT samples earlier in the M-cycle than one between
     * instructions, so it does not yet see a request made late in the cycle
     * that just ended: it notices it one cycle later.
     */
    uint8_t awake = (uint8_t)(pending & ~cpu->interrupts->late);

    if (cpu->ime && !cpu->opcode_fetched &&
        (cpu->halted ? awake : pending) != 0) {
        cpu_service_interrupt(cpu);
        return cpu->step_cycles;
    }

    if (cpu->halted) {
        if (awake == 0) {
            cpu_idle(cpu);

            /* In its first M-cycle HALT does not notice any request before the
             * next one (gambatte's halt/late_m0irq_halt_m0stat_scx3_2b and
             * late_m0int_.., against _1b, where HALT begins a cycle sooner). */
            if (!cpu_is_deep_in_halt(cpu)) {
                cpu->interrupts->late |= interrupts_pending(cpu->interrupts);
            }

            /* After the tick: see cpu_is_deep_in_halt(). */
            cpu->step_status = CPU_STEP_HALTED;
            cpu_advance_speed_switch(cpu);
            return cpu->step_cycles;
        }

        /* HALT ends with no delay of its own: the next instruction runs
         * in this step, as if NOPs had been used to wait. */
        cpu->halted = false;
        cpu->speed_switch_wait = 0;
    }

    if (cpu->stopped) {
        /* Only a joypad line going low ends STOP. */
        if ((cpu->interrupts->interrupt_flag & INTERRUPT_JOYPAD) != 0) {
            cpu->stopped = false;
        } else {
            cpu->step_status = CPU_STEP_STOPPED;
            cpu_idle(cpu);
            return cpu->step_cycles;
        }
    }

    cpu->step_status = CPU_STEP_EXECUTED;

    uint8_t opcode = cpu->opcode_fetched
        ? cpu->fetched_opcode
        : bus_read(cpu->bus, cpu->registers.pc);

    /*
     * An undefined opcode locks the CPU once it is read. An interrupt that is
     * requested later no longer gets it out (gambatte's undef_ops, checked on a
     * DMG and on a CPU CGB C), and everything else goes on. PC keeps pointing at
     * the opcode.
     */
    if (cpu_opcode_is_illegal(opcode)) {
        cpu->fault_pc = cpu->registers.pc;
        cpu->fault_opcode = opcode;
        cpu_idle(cpu);
        cpu->step_status = CPU_STEP_LOCKED;
        return cpu->step_cycles;
    }

    if (cpu->halt_bug) {
        /* The byte after a bugged HALT is read twice. */
        cpu->halt_bug = false;
    } else {
        cpu->registers.pc++;
    }

    cpu_idle(cpu);
    cpu->opcode_fetched = false;

    cpu_execute_opcode(cpu, opcode);

    if (cpu->step_status == CPU_STEP_EXECUTED ||
        cpu->step_status == CPU_STEP_SWITCHING) {
        cpu_advance_ime_delay(cpu);
    }

    return cpu->step_cycles;
}

bool cpu_is_stalled(const CPU *cpu)
{
    if (cpu->step_status == CPU_STEP_LOCKED) {
        return true;
    }

    if (cpu->speed_switch_wait != 0) {
        return false;
    }

    if (cpu->halted) {
        /* HALT only ends when IF & IE is non-zero. */
        return (cpu->interrupts->interrupt_enable &
                INTERRUPT_VALID_MASK) == 0;
    }

    /* STOP ends on a button press, which the front end can make any time. */
    return false;
}

/*
 * HALT. With no enabled interrupt pending the CPU halts. With one pending it
 * does not, and the HALT bug follows:
 *
 *  - IME is, or is about to be, on (an EI right before): the interrupt is
 *    dispatched next and the address it pushes is the HALT's own, so the
 *    HALT runs again after RETI.
 *  - IME is off: the byte after the HALT is read twice.
 *
 * The pending set is read after the HALT's own opcode fetch cycle, which is
 * where this runs.
 *
 * If a block of the VRAM DMA fell due in that cycle, a CGB halts with the next
 * opcode already read and PC not moved past it. The byte is so read twice, as in
 * the HALT bug, and the first of the two runs before the interrupt that ended
 * the HALT. The block itself is copied then. gambatte's ROMs in dma show it:
 * hdma_late_m3halt_m2unhalt_inc_*_2 the second reading, hdma_transition_halt_
 * hdmadst_unhalt that the first comes before the block, and
 * hdma_transition_ei_halt_late_unhalt_ldaaimm_* the interrupt.
 */
void cpu_halt(CPU *cpu)
{
    if (interrupts_pending(cpu->interrupts) == 0) {
        cpu->halted = true;

        if (bus_vram_dma_block_is_due(cpu->bus)) {
            cpu->opcode_fetched = true;
            cpu->fetched_opcode = bus_read(cpu->bus, cpu->registers.pc);
            cpu->halt_bug = true;
        }
    } else if (cpu->ime || cpu->ime_enable_delay == 1) {
        cpu->registers.pc--;
    } else {
        cpu->halt_bug = true;
    }
}

/*
 * STOP. With no speed switch armed the byte after the opcode is skipped and
 * the CPU stops, whatever else is going on.
 *
 * With one armed it follows the flowchart in Pan Docs, "Reducing Power
 * Consumption" (SameBoy's stop() does the same). Two questions decide:
 *
 *  - Is an enabled interrupt pending? Then the STOP is one byte long and the
 *    CPU goes on at once. Otherwise it reads a second byte and waits in HALT.
 *  - Is a button held that P1 selects? Then the speed does not change, the
 *    switch stays armed (SameBoy) and DIV is not reset, so that a wait has no
 *    end but an interrupt.
 *
 * A block of the VRAM DMA that falls due in the first M-cycle makes the STOP one
 * byte long too: what the second reads is the next opcode, which runs after the
 * pause without being read again. gambatte's hdma_late_*speedchange_inc and
 * hdma_transition_speedchange_7fffstop_inc show it, the latter with an opcode in
 * VRAM that the PPU has locked by then. A block that would fall due in the
 * second M-cycle does not: the CPU waits already. An interrupt that ends the
 * pause is dispatched after the opcode, as at the end of a HALT, which is
 * assumed.
 *
 * The speed changes, and DIV is reset, at the end of the second M-cycle. With an
 * interrupt pending that is the first of the dispatch, so the handler comes 4
 * M-cycles after the reset. AGE's spsw-interrupts-cgbBC shows that on a CPU CGB C
 * with DIV and TIMA, for all five interrupts and in both directions; a CPU CGB E
 * takes 5. No ROM shows the M-cycle by another clock than those two, so that it
 * runs at the old speed is assumed.
 *
 * With an interrupt pending and IME off the real CPU "glitches in a
 * non-deterministic fashion"; like SameBoy, this goes on with the next
 * instruction, at the new speed from its first M-cycle.
 *
 * Not modelled: Pan Docs says that the PPU cannot reach VRAM or OAM during the
 * wait if the STOP came at a time when the CPU could, which spoils the picture;
 * here the PPU draws as always. AGE warns that an interrupt which cuts the wait
 * short can make a real CGB unstable.
 */
void cpu_stop(CPU *cpu)
{
    if (!bus_speed_switch_armed(cpu->bus)) {
        cpu->registers.pc++;
        cpu->stopped = true;
        return;
    }

    bool button = (bus_read(cpu->bus, JOYPAD_ADDRESS) & 0x0F) != 0x0F;
    bool pending = interrupts_pending(cpu->interrupts) != 0;

    if (!pending) {
        cpu->halted = true;

        uint8_t second = cpu_read8(cpu, cpu->registers.pc);

        if (!button && bus_vram_dma_meets_switch(cpu->bus)) {
            cpu->opcode_fetched = true;
            cpu->fetched_opcode = second;
        } else {
            cpu->registers.pc++;
        }
    }

    if (button) {
        return;
    }

    if (pending && (cpu->ime || cpu->ime_enable_delay == 1)) {
        cpu->step_status = CPU_STEP_SWITCHING;
        return;
    }

    bus_switch_speed(cpu->bus);

    if (!pending) {
        cpu->speed_switch_wait = CPU_SPEED_SWITCH_MCYCLES;
    }
}

/* One M-cycle in HALT has passed; the wait for a speed switch ends it. */
static void cpu_advance_speed_switch(CPU *cpu)
{
    if (cpu->speed_switch_wait == 0) {
        return;
    }

    cpu->speed_switch_wait--;

    if (cpu->speed_switch_wait == 0) {
        cpu->halted = false;
    }
}

static void cpu_advance_ime_delay(CPU *cpu)
{
    if (cpu->ime_enable_delay == 0) {
        return;
    }

    cpu->ime_enable_delay--;

    if (cpu->ime_enable_delay == 0) {
        cpu->ime = true;
    }
}

/*
 * Interrupt dispatch takes 5 M-cycles: three without a stack access, then the two
 * stack writes. gambatte's oamdma/oamdma_src0000_busyint0002, checked on a DMG
 * and on a CPU CGB C, shows where the writes are: they land in the last two bytes
 * of an OAM DMA that ends with the dispatch. SameBoy has them there too.
 */
static void cpu_service_interrupt(CPU *cpu)
{
    bool switching = cpu->step_status == CPU_STEP_SWITCHING;

    cpu->step_status = CPU_STEP_INTERRUPT_SERVICED;
    cpu->ime = false;
    cpu->ime_enable_delay = 0;
    cpu->halted = false;
    cpu->speed_switch_wait = 0;

    cpu_idle(cpu);

    /* Always armed here, but for a save state that is not from a real run. */
    if (switching && bus_speed_switch_armed(cpu->bus)) {
        bus_switch_speed(cpu->bus);
    }

    cpu_idle_increment(cpu, cpu->registers.sp);
    cpu_idle(cpu);

    cpu->registers.sp--;
    cpu_write8(cpu, cpu->registers.sp, (uint8_t)(cpu->registers.pc >> 8));

    /*
     * The interrupt is chosen only now. IE counts as it is after the high byte
     * has been pushed. If that push landed on IE it can have removed the
     * interrupt, which cancels the dispatch (PC becomes 0 and IF is left alone),
     * or have removed the highest priority one, so another is dispatched.
     *
     * IF counts as the low byte is about to be pushed, so one of higher priority
     * requested while the high byte is pushed still goes first (gambatte's
     * irq_precedence/late_m0irq_vs_tima_*, on both consoles). A push that lands
     * on IF is too late to change the choice (if_and_ie_0_vector_4 there).
     */
    uint8_t interrupt_mask = interrupts_highest_priority(
        interrupts_pending(cpu->interrupts)
    );

    cpu->registers.sp--;
    cpu_write8(cpu, cpu->registers.sp, (uint8_t)(cpu->registers.pc & 0xFF));
    cpu->registers.pc =
        interrupt_mask == 0 ? 0x0000 : interrupts_vector(interrupt_mask);

    /*
     * IF is still being cleared in the first half of this M-cycle, and what is
     * requested there is lost. gambatte's *_late_retrigger_* ROMs show the limit
     * with every source but the joypad, on a DMG and on a CPU CGB C at both
     * speeds.
     */
    interrupts_acknowledge(
        cpu->interrupts,
        (uint8_t)(interrupt_mask & ~cpu->interrupts->second_half)
    );
}


/*
 * Register pairs
 */

static uint16_t cpu_get_bc(const CPU *cpu)
{
    return (uint16_t)(
        ((uint16_t)cpu->registers.b << 8) | cpu->registers.c
    );
}

static uint16_t cpu_get_de(const CPU *cpu)
{
    return (uint16_t)(
        ((uint16_t)cpu->registers.d << 8) | cpu->registers.e
    );
}

static uint16_t cpu_get_af(const CPU *cpu)
{
    return (uint16_t)(
        ((uint16_t)cpu->registers.a << 8) | cpu->registers.f
    );
}

uint16_t cpu_get_hl(const CPU *cpu)
{
    return (uint16_t)(
        ((uint16_t)cpu->registers.h << 8) | cpu->registers.l
    );
}

static void cpu_set_bc(CPU *cpu, uint16_t value)
{
    cpu->registers.b = (uint8_t)(value >> 8);
    cpu->registers.c = (uint8_t)(value & 0xFF);
}

static void cpu_set_de(CPU *cpu, uint16_t value)
{
    cpu->registers.d = (uint8_t)(value >> 8);
    cpu->registers.e = (uint8_t)(value & 0xFF);
}

/* The low nibble of F is always zero. */
static void cpu_set_af(CPU *cpu, uint16_t value)
{
    cpu->registers.a = (uint8_t)(value >> 8);
    cpu->registers.f = (uint8_t)(value & 0xF0);
}

void cpu_set_hl(CPU *cpu, uint16_t value)
{
    cpu->registers.h = (uint8_t)(value >> 8);
    cpu->registers.l = (uint8_t)(value & 0xFF);
}

uint16_t cpu_read_r16(const CPU *cpu, uint8_t index)
{
    switch (index) {
        case 0:
            return cpu_get_bc(cpu);

        case 1:
            return cpu_get_de(cpu);

        case 2:
            return cpu_get_hl(cpu);

        default:
            return cpu->registers.sp;
    }
}

void cpu_write_r16(CPU *cpu, uint8_t index, uint16_t value)
{
    switch (index) {
        case 0:
            cpu_set_bc(cpu, value);
            break;

        case 1:
            cpu_set_de(cpu, value);
            break;

        case 2:
            cpu_set_hl(cpu, value);
            break;

        default:
            cpu->registers.sp = value;
            break;
    }
}

uint16_t cpu_read_r16_stack(const CPU *cpu, uint8_t index)
{
    return index == 3 ? cpu_get_af(cpu) : cpu_read_r16(cpu, index);
}

void cpu_write_r16_stack(CPU *cpu, uint8_t index, uint16_t value)
{
    if (index == 3) {
        cpu_set_af(cpu, value);
    } else {
        cpu_write_r16(cpu, index, value);
    }
}


/*
 * Flags
 */

bool cpu_get_flag(const CPU *cpu, Flag flag)
{
    return (cpu->registers.f & flag) != 0;
}

void cpu_set_flag(CPU *cpu, Flag flag, bool value)
{
    if (value) {
        cpu->registers.f |= (uint8_t)flag;
    } else {
        cpu->registers.f &= (uint8_t)~flag;
    }
}

void cpu_set_flags(CPU *cpu, bool z, bool n, bool h, bool c)
{
    cpu->registers.f = (uint8_t)(
        (z ? FLAG_Z : 0) |
        (n ? FLAG_N : 0) |
        (h ? FLAG_H : 0) |
        (c ? FLAG_C : 0)
    );
}

/* The low nibble of F is always zero. */
static void cpu_normalize_flags(CPU *cpu)
{
    cpu->registers.f &= 0xF0;
}

bool cpu_condition(const CPU *cpu, uint8_t index)
{
    switch (index) {
        case 0:
            return !cpu_get_flag(cpu, FLAG_Z);

        case 1:
            return cpu_get_flag(cpu, FLAG_Z);

        case 2:
            return !cpu_get_flag(cpu, FLAG_C);

        default:
            return cpu_get_flag(cpu, FLAG_C);
    }
}


/*
 * Generic 8-bit register access
 */

uint8_t cpu_read_r8(CPU *cpu, uint8_t index)
{
    switch (index) {
        case 0:
            return cpu->registers.b;

        case 1:
            return cpu->registers.c;

        case 2:
            return cpu->registers.d;

        case 3:
            return cpu->registers.e;

        case 4:
            return cpu->registers.h;

        case 5:
            return cpu->registers.l;

        case 6:
            return cpu_read8(cpu, cpu_get_hl(cpu));

        default:
            return cpu->registers.a;
    }
}

void cpu_write_r8(CPU *cpu, uint8_t index, uint8_t value)
{
    switch (index) {
        case 0:
            cpu->registers.b = value;
            break;

        case 1:
            cpu->registers.c = value;
            break;

        case 2:
            cpu->registers.d = value;
            break;

        case 3:
            cpu->registers.e = value;
            break;

        case 4:
            cpu->registers.h = value;
            break;

        case 5:
            cpu->registers.l = value;
            break;

        case 6:
            cpu_write8(cpu, cpu_get_hl(cpu), value);
            break;

        default:
            cpu->registers.a = value;
            break;
    }
}

/*
 * Save states
 */

void cpu_sync_state(CPU *cpu, StateIo *io)
{
    state_u8(io, &cpu->registers.a);
    state_u8(io, &cpu->registers.f);
    state_u8(io, &cpu->registers.b);
    state_u8(io, &cpu->registers.c);
    state_u8(io, &cpu->registers.d);
    state_u8(io, &cpu->registers.e);
    state_u8(io, &cpu->registers.h);
    state_u8(io, &cpu->registers.l);
    state_u16(io, &cpu->registers.sp);
    state_u16(io, &cpu->registers.pc);

    state_bool(io, &cpu->halted);
    state_bool(io, &cpu->halt_bug);
    state_bool(io, &cpu->stopped);
    state_bool(io, &cpu->ime);
    state_u8(io, &cpu->ime_enable_delay);
    state_require(io, cpu->ime_enable_delay <= 2);

    /* With it a CPU stays locked, and the two below say by what. step_cycles is
     * not kept: every step starts it at 0. */
    uint8_t status = (uint8_t)cpu->step_status;

    state_u8(io, &status);
    state_require(io, status <= CPU_STEP_SWITCHING);
    cpu->step_status = (CpuStepStatus)status;
    state_u16(io, &cpu->fault_pc);
    state_u8(io, &cpu->fault_opcode);

    state_u16(io, &cpu->speed_switch_wait);
    state_require(io, cpu->speed_switch_wait <= CPU_SPEED_SWITCH_MCYCLES);
    state_require(io, cpu->speed_switch_wait == 0 || cpu->halted);
    state_bool(io, &cpu->opcode_fetched);
    state_u8(io, &cpu->fetched_opcode);
}
