#ifndef SPEED_H
#define SPEED_H

#include <stdbool.h>
#include <stdint.h>

#include <cycles.h>
#include <hardware.h>
#include <state_io.h>

enum {
    SPEED_KEY1_ADDRESS = 0xFF4D
};

/*
 * The CGB's speed switch and its register KEY1. Bit 0, the only bit a program
 * can write, arms the switch; the next STOP makes it (see cpu_stop()). Bit 7
 * is the speed the CPU runs at.
 *
 * In double speed the CPU, the timer with DIV, serial and the OAM DMA run
 * twice as fast. The PPU, the APU and the cartridge's clock do not, so an
 * M-cycle, which is always 4 T-cycles of the CPU's clock, is only 2 of theirs
 * (Pan Docs, "CGB Registers"). The inline functions below turn what the
 * CPU's side counts into what the other side sees.
 */
typedef struct SpeedSwitch {
    bool doubled;
    bool armed;

    const HardwareMode *hardware;
} SpeedSwitch;

/* Normal speed, nothing armed. `hardware` must outlive it. */
void speed_init(SpeedSwitch *speed, const HardwareMode *hardware);

/* KEY1. Only CGB mode has it: elsewhere it reads FF and ignores writes. */
uint8_t speed_read(const SpeedSwitch *speed);
void speed_write(SpeedSwitch *speed, uint8_t value);

/* Goes to the other speed and disarms the switch. */
void speed_toggle(SpeedSwitch *speed);

/* How long `cycles` of the CPU's clock last in T-cycles of 4194304 Hz. */
static inline CpuCycles speed_real_cycles(bool doubled, CpuCycles cycles)
{
    return doubled ? cycles / 2 : cycles;
}

/*
 * The counter's falling edges as the APU takes them. The counter runs twice as
 * fast in double speed and the APU's sequencer does not, so there it is
 * clocked by bit 13 instead of bit 12 (Pan Docs, "Audio details", which counts
 * in DIV's bits: 5 instead of 4). Moving every bit down by one says the same
 * and lets the sequencer be the same at both speeds.
 */
static inline CounterEdges speed_apu_edges(bool doubled, CounterEdges fell)
{
    return doubled ? (CounterEdges)(fell >> 1) : fell;
}

/* The counter itself, as the APU takes it, for the same reason. */
static inline uint16_t speed_apu_counter(bool doubled, uint16_t counter)
{
    return doubled ? (uint16_t)(counter >> 1) : counter;
}

void speed_sync_state(SpeedSwitch *speed, StateIo *io);

#endif
