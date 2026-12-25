#ifndef CPU_H
#define CPU_H

#include <stdint.h>
#include <stdbool.h>

#include <cycles.h>
#include <interrupts.h>
#include <state_io.h>

typedef struct Bus Bus;

typedef enum {
    FLAG_Z = 0x80,
    FLAG_N = 0x40,
    FLAG_H = 0x20,
    FLAG_C = 0x10
} Flag;

typedef enum {
    CPU_STEP_EXECUTED,
    CPU_STEP_HALTED,
    CPU_STEP_INTERRUPT_SERVICED,
    /* STOP is active and no joypad interrupt has been requested. */
    CPU_STEP_STOPPED,
    /*
     * The CPU has met one of the 11 undefined opcodes and does nothing any
     * more, whatever is requested: every step is an M-cycle that only passes,
     * and only cpu_init() ends it. PC stays at the opcode; see fault_pc and
     * fault_opcode.
     */
    CPU_STEP_LOCKED,
    /* A STOP has met an interrupt: the speed changes in the first M-cycle of
     * the dispatch, which is next. See cpu_stop(). */
    CPU_STEP_SWITCHING
} CpuStepStatus;

enum {
    /*
     * How long the CPU waits after a speed switch, in M-cycles of the new
     * speed, once both bytes of the STOP are read. No source says it like
     * this. It is the one number that gives what the AGE test ROMs read from
     * DIV and TIMA on real consoles (spsw-div, spsw-tima), in both directions,
     * and with the two bytes it comes to SameBoy's 20008 (hex) T-cycles on the
     * way to double speed. Pan Docs' flowchart of STOP says "about 20000". Its
     * text on KEY1 says 2050 M-cycles and that DIV stands still, marked as to
     * be verified, which the AGE ROMs contradict.
     */
    CPU_SPEED_SWITCH_MCYCLES = 32769
};

typedef struct {
    uint8_t a;
    uint8_t f;

    uint8_t b;
    uint8_t c;

    uint8_t d;
    uint8_t e;

    uint8_t h;
    uint8_t l;

    uint16_t sp;
    uint16_t pc;
} Registers;

/*
 * Called after every M-cycle (4 T-cycles) the CPU consumes, right after
 * the bus access of that cycle, so the machine components advance in
 * lockstep with the instruction. These are cycles of the CPU's own clock,
 * which is twice as fast in a CGB's double speed.
 */
typedef void (*CpuTickFn)(void *context, CpuCycles cycles);

typedef struct {
    Registers registers;

    Bus *bus;
    InterruptRegisters *interrupts;

    bool halted;
    /* The HALT bug: the next opcode fetch does not increment PC. */
    bool halt_bug;
    bool stopped;
    bool ime; /* Interrupt Master Enable. */
    uint8_t ime_enable_delay;
    CpuStepStatus step_status;

    /*
     * M-cycles left of the pause a speed switch makes, 0 for none. `halted`
     * is set all through it: the CPU waits as in HALT, but the wait also ends
     * by itself.
     */
    uint16_t speed_switch_wait;

    /* The opcode at PC was read before that pause or before a HALT: the next
     * instruction is this one, whatever memory holds by then, and it runs before
     * any interrupt. See cpu_stop() and cpu_halt(). */
    bool opcode_fetched;
    uint8_t fetched_opcode;

    /* T-cycles consumed by the current cpu_step(). */
    CpuCycles step_cycles;

    CpuTickFn tick;
    void *tick_context;

    uint16_t fault_pc;
    uint8_t fault_opcode;
} CPU;

/*
 * Resets the CPU to the post-boot state. Clears the tick handler.
 *
 * `interrupts` must be the same registers the Bus maps at FF0F and FFFF.
 */
void cpu_init(CPU *cpu, Bus *bus, InterruptRegisters *interrupts);

void cpu_set_tick_handler(CPU *cpu, CpuTickFn tick, void *context);

/*
 * Executes one instruction, one interrupt dispatch, or one halted cycle
 * and returns the T-cycles it took. Timing is modelled per M-cycle: each
 * bus access is followed by a 4 T-cycle tick, and internal delays are
 * explicit idle ticks, so a bus access observes the machine as it is
 * after all the earlier M-cycles of the same instruction. The tick handler
 * may let more time pass than it is told of, for a CGB's VRAM DMA; that is
 * not counted here.
 */
CpuCycles cpu_step(CPU *cpu);

/* The CPU does nothing until something wakes it: HALT, STOP or the pause of a
 * speed switch. */
static inline bool cpu_is_waiting(const CPU *cpu)
{
    return cpu->halted || cpu->stopped;
}

/*
 * For a tick handler: whether the M-cycle is one of a HALT, but not its first.
 * Until that one is over, step_status is still that of the HALT instruction.
 */
static inline bool cpu_is_deep_in_halt(const CPU *cpu)
{
    return cpu->halted && cpu->step_status == CPU_STEP_HALTED;
}

/*
 * For a tick handler: whether the M-cycle is the first of an instruction, in
 * which its opcode was fetched, or of an interrupt dispatch, in which the CPU
 * drops the one it fetched. Nothing else of either is done yet.
 */
static inline bool cpu_is_fetching_opcode(const CPU *cpu)
{
    return cpu->step_cycles == CYCLES_PER_MCYCLE && !cpu_is_waiting(cpu) &&
           (cpu->step_status == CPU_STEP_EXECUTED ||
            cpu->step_status == CPU_STEP_INTERRUPT_SERVICED);
}

/*
 * True while the CPU is locked, or waiting in HALT or STOP, and nothing in this
 * machine can end that, so running further would spin forever.
 *
 * HALT ends when an enabled interrupt is requested, so it is stalled only
 * with every source masked in IE, and not while a speed switch is what it
 * waits for. STOP ends on a joypad request, and the
 * front end can press a button at any time, so STOP is never stalled. This
 * mirrors the wake rules in cpu_step().
 */
bool cpu_is_stalled(const CPU *cpu);

/*
 * The CPU between two cpu_step() calls; not during one, when a tick handler
 * or a bus access runs.
 */
void cpu_sync_state(CPU *cpu, StateIo *io);

#endif
