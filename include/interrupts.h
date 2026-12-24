#ifndef INTERRUPTS_H
#define INTERRUPTS_H

#include <stdbool.h>
#include <stdint.h>

#include <state_io.h>

enum {
    INTERRUPT_VBLANK = 0x01,
    INTERRUPT_LCD_STAT = 0x02,
    INTERRUPT_TIMER = 0x04,
    INTERRUPT_SERIAL = 0x08,
    INTERRUPT_JOYPAD = 0x10
};

enum {
    INTERRUPT_VALID_MASK = 0x1F,
    INTERRUPT_FLAG_ADDRESS = 0xFF0F,
    INTERRUPT_ENABLE_ADDRESS = 0xFFFF
};

typedef struct InterruptRegisters {
    uint8_t interrupt_flag;
    uint8_t interrupt_enable;

    /*
     * Sources requested in the second half of the M-cycle that just ended.
     * A running CPU sees them at once, but one waiting in HALT samples
     * earlier in the cycle and notices them a cycle later. The CPU clears
     * the set as each M-cycle begins.
     */
    uint8_t late;

    /*
     * Of the M-cycle that just ended: sources requested in its second half on
     * either console. The last M-cycle of a dispatch takes back a request of the
     * same source made in its first half.
     */
    uint8_t second_half;

    /*
     * Of the M-cycle that just ended: sources the PPU requested in its first dot.
     * A write to IF in that M-cycle still decides about them (gambatte's
     * m2int_m0irq/m2int_m0irq_scx3_ifw_*, on both consoles and at both speeds;
     * the scx4 ones show that a dot later is too late). They show it for HBlank,
     * and the PPU's other requests are taken to be the same.
     */
    uint8_t first_dot;

    /*
     * Whether every request counts as late, as on a CGB. There a CPU in HALT
     * samples before its M-cycle begins, and a DMG's in the middle of it
     * (SameBoy, Core/sm83_cpu.c). That is what gambatte's halt/ ROMs show, and
     * Mooneye's vblank_stat_intr-C. Part of the console, not of its state.
     */
    bool all_late;
} InterruptRegisters;

/* Initial state: IF = 0, IE = 0, on a DMG. IME lives in the CPU. */
void interrupts_init(InterruptRegisters *interrupts);

/* Hardware components raise interrupts through this call. */
void interrupts_request(InterruptRegisters *interrupts, uint8_t mask);

/* Like interrupts_request() for a source whose edge falls late in the cycle. */
void interrupts_request_late(InterruptRegisters *interrupts, uint8_t mask);

/*
 * Raises an interrupt whose edge is one of the system counter's: the timer's and
 * the serial port's. It falls in the second half of the M-cycle on a DMG and in
 * the first on a CGB (gambatte's tc00_irq_late_retrigger_2 in tima and
 * start_wait_trigger_int8_read_if_2 in serial).
 */
void interrupts_request_from_counter(
    InterruptRegisters *interrupts,
    uint8_t mask
);

/* Forgets which requests were late, as an M-cycle begins. */
static inline void interrupts_begin_cycle(InterruptRegisters *interrupts)
{
    interrupts->late = 0;
    interrupts->second_half = 0;
    interrupts->first_dot = 0;
}

/* Clears the request bits in `mask`, as servicing an interrupt does. */
void interrupts_acknowledge(InterruptRegisters *interrupts, uint8_t mask);

/* Requested and enabled interrupts: IF & IE & INTERRUPT_VALID_MASK. */
uint8_t interrupts_pending(const InterruptRegisters *interrupts);

/*
 * The highest-priority source in `pending` (VBlank first, Joypad last), as a
 * single-bit mask, or 0 if none of the five sources is set.
 */
uint8_t interrupts_highest_priority(uint8_t pending);

/* Jump vector of a single-bit source mask: 0x40 + 8 * bit number. */
uint16_t interrupts_vector(uint8_t source);

void interrupts_sync_state(InterruptRegisters *interrupts, StateIo *io);

#endif
