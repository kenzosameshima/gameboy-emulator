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

/* The other end of the link cable: called with each bit the internal clock
 * shifts out, it returns the bit that comes in. */
typedef bool (*SerialLinkFn)(void *context, bool bit);

typedef struct Serial {
    uint8_t sb;
    uint8_t sc;

    bool transferring;
    uint8_t edges_remaining;    /* of the clock, whichever it is */

    InterruptRegisters *interrupts;
    const HardwareMode *hardware;

    SerialOutputFn output;
    void *output_context;

    SerialLinkFn link;          /* NULL with no cable in the port */
    void *link_context;
} Serial;

/*
 * A transfer started with the internal clock (SC = 0x81) reports its byte to
 * the output callback, then shifts SB bit by bit, highest first, and completes
 * with SC bit 7 cleared and a serial interrupt request. Each bit it gives away
 * goes to the link callback, whose answer SB takes in. With no cable that is a
 * 1, so SB ends as 0xFF. Writing SC = 0x81 again restarts the transfer.
 *
 * With the external clock (SC = 0x80) the port waits for serial_clock(), which
 * the other console's clock calls, and completes on the 8th bit since SC was
 * written. With no cable that never comes.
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

/* Clears state and both callbacks. `hardware` must outlive it. */
void serial_init(
    Serial *serial,
    InterruptRegisters *interrupts,
    const HardwareMode *hardware
);

/* Clears state and keeps the callbacks. */
void serial_reset(Serial *serial);

void serial_set_output(Serial *serial, SerialOutputFn output, void *context);

/* Puts a cable in the port, or takes it out if `link` is NULL. */
void serial_set_link(Serial *serial, SerialLinkFn link, void *context);

/*
 * One bit by the clock of the console at the other end: takes `bit` in and
 * returns the one that goes out.
 *
 * Only a port that waits for it (SC = 0x80) shifts. One with SC bit 7 clear
 * keeps SB and gives 0, and one on its own clock keeps SB and gives 1 (SameBoy,
 * GB_serial_get_data_bit() and GB_serial_set_data_bit(); Pan Docs says only
 * that bit 7 has to be set).
 *
 * The other clock has no fixed place in this console's M-cycle. The interrupt is
 * requested as if between two of them, which is assumed.
 */
bool serial_clock(Serial *serial, bool bit);

/* CPU T-cycles until the transfer on the internal clock completes, if nothing
 * is written to SC or DIV; 0 with none. `counter` is the system counter. */
CpuCycles serial_cycles_left(const Serial *serial, uint16_t counter);

uint8_t serial_read(const Serial *serial, uint16_t address);
void serial_write(Serial *serial, uint16_t address, uint8_t value);

void serial_step(Serial *serial, CounterEdges fell);

/* The registers and the transfer in progress, not the callbacks. */
void serial_sync_state(Serial *serial, StateIo *io);

#endif
