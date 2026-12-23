#ifndef TIMER_H
#define TIMER_H

#include <stdbool.h>
#include <stdint.h>

#include <cycles.h>
#include <interrupts.h>
#include <state_io.h>

enum {
    TIMER_DIV_ADDRESS = 0xFF04,
    TIMER_TIMA_ADDRESS = 0xFF05,
    TIMER_TMA_ADDRESS = 0xFF06,
    TIMER_TAC_ADDRESS = 0xFF07,
    TIMER_TAC_ENABLE = 0x04,
    TIMER_TAC_FREQUENCY_MASK = 0x03,
    TIMER_TAC_VALID_MASK = 0x07
};

typedef struct Timer {
    uint16_t divider;
    uint8_t tima;
    uint8_t tma;
    uint8_t tac;

    bool reload_pending;
    uint8_t reload_delay;
    /* M-cycle after the reload, when writes behave differently. */
    uint8_t reload_hold;

    /* Counter bits that fell and have not been taken yet. */
    CounterEdges falling_edges;

    InterruptRegisters *interrupts;
} Timer;

/*
 * TIMA is clocked on falling edges of the selected divider bit.
 * Overflow exposes TIMA as 00 for one M-cycle (a write to TIMA then cancels
 * the reload), then reloads TMA and requests the timer interrupt. During the
 * M-cycle after the reload, writes to TIMA are ignored and a write to TMA is
 * also loaded into TIMA.
 */

void timer_init(Timer *timer, InterruptRegisters *interrupts);

/*
 * Puts the timer in the state the DMG boot ROM leaves it: the divider at
 * 0xABCC, so DIV reads 0xAB at the entry point. timer_init() starts it at 0.
 * Both are resets: no falling edges are pending afterwards.
 */
void timer_power_on(Timer *timer);

uint8_t timer_read(const Timer *timer, uint16_t address);
void timer_write(Timer *timer, uint16_t address, uint8_t value);

/*
 * The reset of the divider that a CGB's speed switch makes. It is a DIV write,
 * but for the bits DIV shows, the upper 8: those count as set only if they were
 * an M-cycle earlier too. So one that has just risen gives no falling edge, to
 * TIMA at its slowest rate or to the APU. Of gambatte's speedchange/ ROMs,
 * *_tima0* show it for TIMA, where the lower bits do count at once, and
 * *_ch2_nr52_* for the APU, as AGE's spsw-ch2-lc-delay does.
 */
void timer_switch_speed(Timer *timer);

void timer_step(Timer *timer, CpuCycles cycles);

/*
 * Returns the counter bits that fell, from counting or a DIV write, and
 * clears them. Records whether each counter bit fell since the last take or
 * reset; repeated falls are coalesced. Taking once per M-cycle, with at most
 * one DIV write before that cycle's four increments, preserves every fall
 * for bits 2 and above.
 */
CounterEdges timer_take_falling_edges(Timer *timer);

void timer_sync_state(Timer *timer, StateIo *io);

#endif
