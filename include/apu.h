#ifndef APU_H
#define APU_H

#include <stdbool.h>
#include <stdint.h>

#include <cycles.h>
#include <hardware.h>
#include <speed.h>
#include <state_io.h>

enum {
    APU_REGISTERS_START = 0xFF10,   /* NR10 */
    APU_REGISTERS_END = 0xFF26,     /* NR52 */
    APU_WAVE_RAM_START = 0xFF30,
    APU_WAVE_RAM_END = 0xFF3F,

    APU_NR10_ADDRESS = 0xFF10,
    APU_NR11_ADDRESS = 0xFF11,
    APU_NR12_ADDRESS = 0xFF12,
    APU_NR13_ADDRESS = 0xFF13,
    APU_NR14_ADDRESS = 0xFF14,
    APU_NR21_ADDRESS = 0xFF16,
    APU_NR22_ADDRESS = 0xFF17,
    APU_NR23_ADDRESS = 0xFF18,
    APU_NR24_ADDRESS = 0xFF19,
    APU_NR30_ADDRESS = 0xFF1A,
    APU_NR31_ADDRESS = 0xFF1B,
    APU_NR32_ADDRESS = 0xFF1C,
    APU_NR33_ADDRESS = 0xFF1D,
    APU_NR34_ADDRESS = 0xFF1E,
    APU_NR41_ADDRESS = 0xFF20,
    APU_NR42_ADDRESS = 0xFF21,
    APU_NR43_ADDRESS = 0xFF22,
    APU_NR44_ADDRESS = 0xFF23,
    APU_NR50_ADDRESS = 0xFF24,
    APU_NR51_ADDRESS = 0xFF25,
    APU_NR52_ADDRESS = 0xFF26,

    /* The CGB's view of the channels' digital output. */
    APU_PCM12_ADDRESS = 0xFF76,
    APU_PCM34_ADDRESS = 0xFF77,

    APU_WAVE_RAM_SIZE = 16,

    /* The largest magnitude of either side of the mix: four channels at 15,
     * scaled by NR50's highest volume, 8. */
    APU_MIX_FULL_SCALE = 4 * 15 * 8
};

/* One of the four sound channels. Fields not used by a channel stay 0. */
typedef struct ApuChannel {
    bool enabled;               /* the status bit in NR52 */
    uint16_t length;            /* length counter, counting down */
    int32_t timer;              /* T-cycles until the frequency timer fires */
    uint8_t position;           /* duty step (pulse) or sample index (wave) */
    uint8_t volume;             /* envelope volume, 0-15 */
    uint8_t envelope_timer;     /* envelope clocks until it changes, 1-9; 0 once
                                   it stopped, 10 or 11 if the next step or the
                                   one after clocks it (see
                                   change_envelope_period()) */
    uint16_t lfsr;              /* noise generator */
    uint16_t shadow_frequency;  /* channel 1 sweep */
    uint8_t sweep_timer;        /* sweep steps until it calculates; 0 with the
                                   sweep enabled: in the next M-cycle */
    bool sweep_enabled;
    bool sweep_negated;         /* a negate calculation has been done */
    uint8_t wave_buffer;        /* sample (0-15) the wave channel last read */
    bool wave_just_read;        /* it read a sample in the last M-cycle */
    bool duty_high;             /* pulse: what the waveform was when the duty
                                   step last moved; low from off until then */
} ApuChannel;

/* The mixer's output, each side within +/-APU_MIX_FULL_SCALE. */
typedef struct ApuMix {
    int32_t left;
    int32_t right;
} ApuMix;

typedef struct Apu {
    uint8_t registers[APU_REGISTERS_END - APU_REGISTERS_START + 1];
    uint8_t wave_ram[APU_WAVE_RAM_SIZE];

    bool powered;
    uint8_t frame_step;        /* the step the next frame sequencer tick runs,
                                  0-7, or 9 when that tick does nothing */

    /*
     * How many T-cycles of the APU's own 4 have passed when an M-cycle of the
     * CPU begins, 0-3. A pulse channel starts on that clock, not on the CPU's.
     * It is 3 at normal speed and 0 at double speed when the APU is switched
     * on, and from there only a CGB's speed switch, which costs a T-cycle on
     * the way back, and M-cycles of 2 T-cycles move it.
     *
     * In double speed the sequencer's ticks come an M-cycle late while it is
     * odd. All that is fitted to gambatte's *_ch1_*_pos6_to_pos7_timing_* and
     * *_ch2_nr52_* ROMs in speedchange/ and sound/, checked on a CPU CGB C,
     * which all pass with it.
     */
    uint8_t phase;
    bool tick_waiting;          /* a late tick, due in the next M-cycle */

    ApuChannel channel[4];

    const HardwareMode *hardware;
    const SpeedSwitch *speed;
} Apu;

/*
 * The audio processing unit: two pulse channels (one with a frequency
 * sweep), a wave channel and a noise channel, each with its own length
 * counter, and envelopes for all but the wave channel, driven by a 512 Hz
 * frame sequencer, and the mixer with NR50 and NR51.
 *
 * Time comes from apu_step() in T-cycles. The frame sequencer is clocked by
 * the falling edge of bit 12 of the system counter (the timer's divider), so
 * apu_step() is also given the counter bits that fell during the step (see
 * timer_take_falling_edges()), as serial_step() is. In a CGB's double speed the
 * counter runs twice as fast and the APU does not: the caller then gives half
 * the cycles and every edge one bit lower (see speed.h), so that bit 13 takes
 * the place of bit 12. If that bit is set when the APU is switched on, the first
 * tick does nothing.
 *
 * Registers read with their unused bits set, as on hardware. While the APU
 * is off (NR52 bit 7 clear) the registers are cleared and writes to them are
 * ignored, except, on a DMG, the length counters, and wave RAM stays
 * accessible.
 *
 * A CGB's APU differs in that, in how the CPU gets at wave RAM while the wave
 * channel plays, in a retrigger not damaging wave RAM and in having PCM12 and
 * PCM34. That goes by the console, whatever it runs.
 *
 * Reset state is the DMG after its boot ROM: the APU on, with the registers
 * the boot ROM's start-up sound leaves behind.
 */

/* `hardware` and `speed` must outlive the APU. */
void apu_init(
    Apu *apu,
    const HardwareMode *hardware,
    const SpeedSwitch *speed
);

/*
 * NR10-NR52 (FF10-FF26), wave RAM (FF30-FF3F) and, read-only and on a CGB,
 * PCM12 and PCM34 (FF76-FF77). The unused addresses between them read 0xFF;
 * the Bus does not route them here.
 */
uint8_t apu_read(const Apu *apu, uint16_t address);

/*
 * `counter` is the system counter at the end of the write's M-cycle, moved down
 * by one bit in double speed as the edges of apu_step() are. Only switching the
 * APU on and a trigger look at it.
 */
void apu_write(Apu *apu, uint16_t address, uint8_t value, uint16_t counter);

void apu_step(Apu *apu, CpuCycles cycles, CounterEdges fell);

/*
 * The moment the speed changes; the SpeedSwitch has the new one already. `fell`
 * is what apu_step() would be given for the counter's reset, at the speed being
 * left. Its tick is never late (see Apu.phase).
 *
 * Going back to normal speed costs the APU a T-cycle, as it does the PPU.
 */
void apu_switch_speed(Apu *apu, CounterEdges fell);

/*
 * What the mixer puts out now: the four channel DACs panned by NR51 and
 * scaled by NR50. It holds until the next register write or apu_step().
 *
 * There is no filtering: real hardware also removes the DC offset with a
 * high-pass filter, which a front end can apply.
 */
ApuMix apu_mix(const Apu *apu);

void apu_sync_state(Apu *apu, StateIo *io);

#endif
