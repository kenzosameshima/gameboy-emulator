#ifndef SERIAL_H
#define SERIAL_H

#include <stdbool.h>
#include <stdint.h>

#include <cycles.h>
#include <hardware.h>
#include <interrupts.h>
#include <state_io.h>

enum {
    SERIAL_SB_ADDRESS = 0xFF01,
    SERIAL_SC_ADDRESS = 0xFF02,
    SERIAL_SC_START = 0x80,
    SERIAL_SC_INTERNAL_CLOCK = 0x01,
    /* The CGB's fast clock, in CGB mode only. */
    SERIAL_SC_FAST_CLOCK = 0x02,
    /* 8 bits at the usual internal clock, 8192 Hz at normal speed. */
    SERIAL_TRANSFER_CYCLES = 4096,
    /* The clock goes there and back for each of the 8 bits. */
    SERIAL_CLOCK_EDGES = 16
};

/* Called with the byte shifted out when a transfer starts. */
typedef void (*SerialOutputFn)(void *context, uint8_t byte);

typedef struct Serial {
    uint8_t sb;
    uint8_t sc;

    bool transferring;
    uint8_t edges_remaining;    /* of the clock */

    InterruptRegisters *interrupts;
    const HardwareMode *hardware;

    SerialOutputFn output;
    void *output_context;
} Serial;

/*
 * There is no link partner: a transfer started with the internal clock
 * (SC = 0x81) reports its byte to the output callback, then completes
 * with SB = 0xFF, SC bit 7 cleared and a serial interrupt request. SB takes in
 * a 1 with each bit it gives away, which can be read meanwhile. Writing
 * SC = 0x81 again restarts the transfer. With the external clock (SC = 0x80)
 * the transfer never completes.
 *
 * The serial clock turns over on each falling edge of bit 7 of the system
 * counter (the timer divider), every 256 T-cycles, and the SC write that starts
 * a transfer puts it back to its beginning. Every second edge from there shifts
 * a bit, and the sixteenth completes the transfer, which so takes more than
 * 15 * 256 and up to 16 * 256 cycles from the write, depending on where the
 * counter is. serial_step() is given the counter bits that fell during the
 * M-cycle (see timer_take_falling_edges()), so a DIV write that drops bit 7
 * turns the clock over too. gambatte's ROMs in serial show all of it, on a DMG
 * and on a CPU CGB C (nopx2_start_*, start_late_div_write_* and
 * start_wait_read_sb_*).
 *
 * In CGB mode SC bit 1 picks a clock 32 times as fast, 262144 Hz (Pan Docs,
 * "Serial Data Transfer"): a bit every 16 T-cycles, by the falling edges of
 * counter bit 2 (start83_*). The T-cycles are of the CPU's clock, which the counter
 * follows, so in double speed both clocks are twice as fast without anything
 * to do here.
 */

/* Clears state and the output callback. `hardware` must outlive it. */
void serial_init(
    Serial *serial,
    InterruptRegisters *interrupts,
    const HardwareMode *hardware
);

/* Clears state and keeps the output callback. */
void serial_reset(Serial *serial);

void serial_set_output(Serial *serial, SerialOutputFn output, void *context);

uint8_t serial_read(const Serial *serial, uint16_t address);
void serial_write(Serial *serial, uint16_t address, uint8_t value);

void serial_step(Serial *serial, CounterEdges fell);

/* The registers and the transfer in progress, not the output callback. */
void serial_sync_state(Serial *serial, StateIo *io);

#endif
