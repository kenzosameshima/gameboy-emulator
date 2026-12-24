#include <apu.h>

#include <string.h>

enum {
    CHANNEL_PULSE_1 = 0,
    CHANNEL_PULSE_2 = 1,
    CHANNEL_WAVE = 2,
    CHANNEL_NOISE = 3,
    CHANNEL_COUNT = 4,

    /* The frame sequencer is clocked by the falling edge of this bit of the
     * system counter: 512 Hz. */
    FRAME_SEQUENCER_BIT = 0x1000,

    /* The sequencer has 8 steps. FRAME_STEP_SKIP stands before step 0 when its
     * first tick does nothing (see power_on()). It is odd because, like the odd
     * steps, it does not clock lengths. */
    FRAME_STEPS = 8,
    FRAME_STEP_SKIP = FRAME_STEPS + 1,

    /* A register's offset from NRx0 of its channel. */
    REGISTER_SWEEP = 0,         /* NR10, and NR30's DAC enable */
    REGISTER_LENGTH = 1,
    REGISTER_ENVELOPE = 2,      /* NR32 holds the wave volume */
    REGISTER_FREQUENCY_LOW = 3,
    REGISTER_CONTROL = 4,       /* NRx4: trigger, length enable, frequency */

    NR50_INDEX = APU_NR50_ADDRESS - APU_REGISTERS_START,
    NR51_INDEX = APU_NR51_ADDRESS - APU_REGISTERS_START,

    LENGTH_ENABLE = 0x40,
    TRIGGER = 0x80,
    MAX_FREQUENCY = 2047,

    /* How many T-cycles after the trigger a pulse channel starts, and how many
     * fewer if it was playing; see start_pulse(). */
    PULSE_START_DELAY = 8,
    PULSE_RESTART_GAIN = 4,

    /* For how many T-cycles from the M-cycle of a trigger on, that one's end
     * included, a sweep step does not count; see start_sweep(). */
    SWEEP_HOLD_DMG = 4,
    SWEEP_HOLD_CGB = 8,

    /* The longest period of an envelope or a sweep, which 0 stands for, and the
     * step a trigger can add. */
    MAX_STEP_TIMER = 8 + 1,

    /* Values of envelope_timer that count no envelope clocks: the sequencer's
     * next step, whichever it is, clocks the envelope, or the one after. */
    ENVELOPE_NEXT_STEP = MAX_STEP_TIMER + 1,
    ENVELOPE_STEP_AFTER = MAX_STEP_TIMER + 2,

    /* Apu.phase when the APU is switched on. */
    PHASE_NORMAL_SPEED = 3,
    PHASE_DOUBLE_SPEED = 0,

    /* The longest channel_period(), noise with divisor 112 and shift 15, and
     * the T-cycle a speed switch can add. */
    MAX_TIMER = (112 << 15) + 1
};

/* NR10 (FF10) to NR52 (FF26): the bits that always read as 1. */
static const uint8_t read_masks[APU_REGISTERS_END - APU_REGISTERS_START + 1] = {
    0x80, 0x3F, 0x00, 0xFF, 0xBF,   /* NR10-NR14 */
    0xFF, 0x3F, 0x00, 0xFF, 0xBF,   /* unused, NR21-NR24 */
    0x7F, 0xFF, 0x9F, 0xFF, 0xBF,   /* NR30-NR34 */
    0xFF, 0xFF, 0x00, 0x00, 0xBF,   /* unused, NR41-NR44 */
    0x00, 0x00, 0x70                /* NR50-NR52 */
};

/* What the boot ROM leaves in NR10-NR51 when it hands over to the cartridge.
 * Bits that always read as 1 are set, but for channel 1's frequency. */
static const uint8_t boot_registers[] = {
    0x80, 0xBF, 0xF3, 0xC1, 0x87,
    0xFF, 0x3F, 0x00, 0xFF, 0xBF,
    0x7F, 0xFF, 0x9F, 0xFF, 0xBF,
    0xFF, 0xFF, 0x00, 0x00, 0xBF,
    0x77, 0xF3
};

/* Duty cycles 12.5%, 25%, 50% and 75%, one bit a step, step 0 first. */
static const uint8_t duty_patterns[4] = { 0x01, 0x81, 0x87, 0x7E };

static const uint8_t noise_divisors[8] = { 8, 16, 32, 48, 64, 80, 96, 112 };

/* The first address of each channel's registers. Channel 2's NRx0 is NR30. */
static const uint16_t channel_base[CHANNEL_COUNT] = {
    APU_NR10_ADDRESS, APU_NR21_ADDRESS - 1, APU_NR30_ADDRESS,
    APU_NR41_ADDRESS - 1
};

static uint8_t channel_register(
    const Apu *apu,
    unsigned channel,
    unsigned offset
)
{
    return apu->registers[channel_base[channel] + offset - APU_REGISTERS_START];
}

static uint16_t channel_frequency(const Apu *apu, unsigned channel)
{
    return (uint16_t)(((channel_register(apu, channel, REGISTER_CONTROL) & 7u)
                       << 8) |
                      channel_register(apu, channel, REGISTER_FREQUENCY_LOW));
}

static bool length_enabled(const Apu *apu, unsigned channel)
{
    return (channel_register(apu, channel, REGISTER_CONTROL) & LENGTH_ENABLE)
           != 0;
}

static unsigned max_length(unsigned channel)
{
    return channel == CHANNEL_WAVE ? 256 : 64;
}

/* Whether the APU is a CGB's. All that differs is in the chip itself, so it
 * holds in compatibility mode too. */
static bool is_cgb(const Apu *apu)
{
    return hardware_is_cgb(*apu->hardware);
}

/* A channel plays only while its DAC is on: the top five bits of NRx2, or
 * NR30's bit 7 for the wave channel. */
static bool dac_enabled(const Apu *apu, unsigned channel)
{
    if (channel == CHANNEL_WAVE) {
        return (channel_register(apu, channel, REGISTER_SWEEP) & 0x80) != 0;
    }

    return (channel_register(apu, channel, REGISTER_ENVELOPE) & 0xF8) != 0;
}

/* T-cycles between steps of the channel's waveform. */
static int32_t channel_period(const Apu *apu, unsigned channel)
{
    if (channel == CHANNEL_NOISE) {
        uint8_t polynomial = channel_register(apu, channel,
                                              REGISTER_FREQUENCY_LOW);

        return (int32_t)noise_divisors[polynomial & 7u] << (polynomial >> 4);
    }

    int32_t steps = 2048 - channel_frequency(apu, channel);

    return channel == CHANNEL_WAVE ? steps * 2 : steps * 4;
}

/* ---- Triggering and the sweep ---- */

/* The next sweep frequency. Overflowing 2047 stops the channel. */
static uint16_t sweep_calculate(Apu *apu)
{
    ApuChannel *channel = &apu->channel[CHANNEL_PULSE_1];
    uint8_t sweep = channel_register(apu, CHANNEL_PULSE_1, REGISTER_SWEEP);
    uint16_t delta = (uint16_t)(channel->shadow_frequency >> (sweep & 7u));
    uint16_t next;

    if ((sweep & 0x08) != 0) {
        next = (uint16_t)(channel->shadow_frequency - delta);
        channel->sweep_negated = true;
    } else {
        next = (uint16_t)(channel->shadow_frequency + delta);
    }

    if (next > MAX_FREQUENCY) {
        channel->enabled = false;
    }

    return next;
}

static void set_frequency(Apu *apu, unsigned channel, uint16_t frequency)
{
    uint16_t base = (uint16_t)(channel_base[channel] - APU_REGISTERS_START);
    uint8_t *control = &apu->registers[base + REGISTER_CONTROL];

    apu->registers[base + REGISTER_FREQUENCY_LOW] = (uint8_t)frequency;
    *control = (uint8_t)((*control & ~7u) | (frequency >> 8));
}

/* How many T-cycles after the end of the M-cycle of a write the sequencer's
 * next tick comes, from the counter apu_write() is given: 0 if it is in that
 * M-cycle. */
static unsigned cycles_to_tick(uint16_t counter)
{
    return (0u - counter) & (2u * FRAME_SEQUENCER_BIT - 1u);
}

/*
 * A trigger holds the sweep for a while, and a step in that time does not
 * count: gambatte's sound/ch1_init_reset_sweep_counter_timing_4 has it on a DMG
 * for the step in the write's own M-cycle and _10 on a CPU CGB C for the one an
 * M-cycle later, while _1 and _7 have the step after that count. SameBoy holds
 * the sweep's calculation as long, 2 M-cycles on a CGB but the CPU CGB D.
 */
static void start_sweep(Apu *apu, uint16_t counter)
{
    ApuChannel *channel = &apu->channel[CHANNEL_PULSE_1];
    uint8_t sweep = channel_register(apu, CHANNEL_PULSE_1, REGISTER_SWEEP);
    uint8_t period = (sweep >> 4) & 7u;
    uint8_t shift = sweep & 7u;

    channel->shadow_frequency = channel_frequency(apu, CHANNEL_PULSE_1);
    channel->sweep_timer = period != 0 ? period : 8;

    if ((apu->frame_step == 2 || apu->frame_step == 6) &&
        cycles_to_tick(counter) <
            (is_cgb(apu) ? SWEEP_HOLD_CGB : SWEEP_HOLD_DMG)) {
        channel->sweep_timer++;
    }

    channel->sweep_negated = false;
    channel->sweep_enabled = period != 0 || shift != 0;

    if (shift != 0) {
        (void)sweep_calculate(apu);
    }
}

/* The envelope timer counts 8 when the period is 0, but changes nothing. */
static uint8_t envelope_period(uint8_t envelope)
{
    return (envelope & 7u) != 0 ? envelope & 7u : 8;
}

/* Whether the sequencer's next step after a write is the one that clocks
 * envelopes. Step 6 is over for a trigger in the same M-cycle, on both consoles:
 * gambatte's sound/ch2_init_reset_env_counter_timing_11 and _13 to _15. */
static bool before_envelope_step(const Apu *apu, uint16_t counter)
{
    return apu->frame_step == 7 ||
           (apu->frame_step == 6 && cycles_to_tick(counter) == 0);
}

/* The first period is one longer if the sequencer's next step is the one that
 * clocks envelopes (Pan Docs, "Audio details"). */
static void start_envelope(Apu *apu, unsigned channel, uint16_t counter)
{
    uint8_t envelope = channel_register(apu, channel, REGISTER_ENVELOPE);

    apu->channel[channel].volume = envelope >> 4;
    apu->channel[channel].envelope_timer = envelope_period(envelope);

    if (before_envelope_step(apu, counter)) {
        apu->channel[channel].envelope_timer++;
    }
}

/*
 * Retriggering the wave channel just as it fetches a sample damages wave RAM
 * on the DMG: the byte it was about to read, if that is one of the first
 * four, replaces byte 0, and otherwise the aligned group of four bytes it is
 * in replaces the first four. A CGB does not do this (Pan Docs, "Audio
 * registers"; Blargg's cgb_sound 10).
 */
static void corrupt_wave_ram(Apu *apu)
{
    unsigned next = ((apu->channel[CHANNEL_WAVE].position + 1u) >> 1) & 0xFu;

    if (next < 4) {
        apu->wave_ram[0] = apu->wave_ram[next];
    } else {
        memcpy(apu->wave_ram, apu->wave_ram + (next & ~3u), 4);
    }
}

/*
 * A pulse channel starts on the APU's clock, a little after the trigger, and
 * one that was off puts out 0 until its first step is over. The duty step does
 * not move, so it is step 0 only after the APU was switched on. gambatte's
 * sound/ch1_duty*_pos* and ch2_init_pos_* ROMs show both, on a DMG and on a CPU
 * CGB C. That a channel which was playing starts 4 T-cycles sooner is
 * SameBoy's; SameSuite's restart ROMs, for a later CGB, allow 4 or 2.
 */
static void start_pulse(Apu *apu, unsigned channel, bool was_playing)
{
    ApuChannel *state = &apu->channel[channel];

    state->timer += PULSE_START_DELAY - apu->phase;

    if (was_playing) {
        state->timer -= PULSE_RESTART_GAIN;
    } else {
        state->duty_high = false;
    }
}

static void trigger(Apu *apu, unsigned channel, uint16_t counter)
{
    ApuChannel *state = &apu->channel[channel];

    bool was_playing = state->enabled;

    /* The channel is about to fetch its next sample. */
    bool about_to_read = was_playing && state->timer <= 2;

    state->enabled = dac_enabled(apu, channel);

    if (state->length == 0) {
        state->length = (uint16_t)max_length(channel);

        /* Reloading a counter that is enabled when the next sequencer step
         * does not clock lengths leaves it one short. */
        if (length_enabled(apu, channel) && (apu->frame_step & 1u) != 0) {
            state->length--;
        }
    }

    state->timer = channel_period(apu, channel);

    switch (channel) {
    case CHANNEL_PULSE_1:
        start_pulse(apu, channel, was_playing);
        start_sweep(apu, counter);
        start_envelope(apu, channel, counter);
        break;
    case CHANNEL_PULSE_2:
        start_pulse(apu, channel, was_playing);
        start_envelope(apu, channel, counter);
        break;
    case CHANNEL_WAVE:
        if (about_to_read && !is_cgb(apu)) {
            corrupt_wave_ram(apu);
        }

        /* The first sample is read a little after the channel starts. */
        state->timer += 6;
        state->position = 0;
        break;
    default:
        start_envelope(apu, channel, counter);
        state->lfsr = 0x7FFF;
        break;
    }
}

/* ---- Frame sequencer ---- */

static void clock_lengths(Apu *apu)
{
    for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
        ApuChannel *state = &apu->channel[channel];

        if (length_enabled(apu, channel) && state->length != 0) {
            state->length--;

            if (state->length == 0) {
                state->enabled = false;
            }
        }
    }
}

/* A timer that gets to 0 leaves the rest to finish_sweep(). */
static void clock_sweep(Apu *apu)
{
    ApuChannel *channel = &apu->channel[CHANNEL_PULSE_1];

    if (channel->sweep_enabled && channel->sweep_timer != 0) {
        channel->sweep_timer--;
    }
}

/*
 * The sweep calculates an M-cycle after the tick, so NR52 shows the channel on
 * right after the tick that ends it, and NR10 can still stop the calculation:
 * gambatte's sound/ch1_init_reset_sweep_counter_timing_* ROMs, on a DMG and on
 * a CPU CGB C. They all have a shift of 0. SameBoy waits an M-cycle more for
 * each shift, which is not modelled.
 */
static void finish_sweep(Apu *apu)
{
    ApuChannel *channel = &apu->channel[CHANNEL_PULSE_1];

    if (!channel->sweep_enabled || channel->sweep_timer != 0) {
        return;
    }

    uint8_t sweep = channel_register(apu, CHANNEL_PULSE_1, REGISTER_SWEEP);
    uint8_t period = (sweep >> 4) & 7u;

    channel->sweep_timer = period != 0 ? period : 8;

    if (period == 0) {
        return;
    }

    uint16_t next = sweep_calculate(apu);

    if (next <= MAX_FREQUENCY && (sweep & 7u) != 0) {
        channel->shadow_frequency = next;
        set_frequency(apu, CHANNEL_PULSE_1, next);

        /* The sweep checks the following step for overflow at once. */
        (void)sweep_calculate(apu);
    }
}

/* An envelope that would go past 15 or below 0 stops until the next trigger. */
static void clock_envelopes(Apu *apu, uint8_t step)
{
    static const uint8_t envelope_channels[] = {
        CHANNEL_PULSE_1, CHANNEL_PULSE_2, CHANNEL_NOISE
    };

    for (size_t i = 0; i < sizeof(envelope_channels); i++) {
        unsigned channel = envelope_channels[i];
        ApuChannel *state = &apu->channel[channel];
        uint8_t envelope = channel_register(apu, channel, REGISTER_ENVELOPE);
        bool up = (envelope & 0x08) != 0;

        if (state->envelope_timer == ENVELOPE_STEP_AFTER) {
            state->envelope_timer = ENVELOPE_NEXT_STEP;
            continue;
        }

        if (state->envelope_timer != ENVELOPE_NEXT_STEP &&
            (step != 7 || state->envelope_timer == 0 ||
             --state->envelope_timer != 0)) {
            continue;
        }

        /* As after a trigger, step 7 does not count right after step 6. */
        state->envelope_timer =
            (uint8_t)(envelope_period(envelope) + (step == 6 ? 1u : 0u));

        if ((envelope & 7u) == 0) {
            continue;
        }

        if (state->volume == (up ? 15 : 0)) {
            state->envelope_timer = 0;
        } else if (up) {
            state->volume++;
        } else {
            state->volume--;
        }
    }
}

static void clock_frame_sequencer(Apu *apu)
{
    uint8_t step = apu->frame_step;

    if (step == FRAME_STEP_SKIP) {
        apu->frame_step = 0;
        return;
    }

    if ((step & 1u) == 0) {
        clock_lengths(apu);
    }

    if (step == 2 || step == 6) {
        clock_sweep(apu);
    }

    clock_envelopes(apu, step);

    apu->frame_step = (step + 1u) % FRAME_STEPS;
}

/* ---- Channel waveforms ---- */

/* Runs the channel's frequency timer for `cycles` and returns how many times
 * it expired. */
static unsigned run_timer(ApuChannel *channel, uint32_t cycles, int32_t period)
{
    unsigned expirations = 0;

    channel->timer -= (int32_t)cycles;

    while (channel->timer <= 0) {
        channel->timer += period;
        expirations++;
    }

    return expirations;
}

static void clock_noise(Apu *apu, unsigned times)
{
    ApuChannel *channel = &apu->channel[CHANNEL_NOISE];
    uint8_t polynomial = channel_register(apu, CHANNEL_NOISE,
                                          REGISTER_FREQUENCY_LOW);

    for (unsigned i = 0; i < times; i++) {
        unsigned feedback = (channel->lfsr ^ (channel->lfsr >> 1)) & 1u;

        channel->lfsr = (uint16_t)((channel->lfsr >> 1) | (feedback << 14));

        if ((polynomial & 0x08) != 0) {
            channel->lfsr = (uint16_t)((channel->lfsr & ~0x40u) |
                                       (feedback << 6));
        }
    }
}

/*
 * The waveform is read only as the duty step moves. A duty written meanwhile
 * waits for the next step, even through a write to the envelope and a trigger:
 * gambatte's sound/ch1_duty0_to_duty3_pos3 ROMs, on a DMG and on a CPU CGB C
 * (SameBoy has it so on a DMG only).
 */
static void step_duty(Apu *apu, unsigned channel, unsigned times)
{
    ApuChannel *state = &apu->channel[channel];
    uint8_t duty = channel_register(apu, channel, REGISTER_LENGTH) >> 6;

    state->position = (uint8_t)((state->position + times) & 7u);
    state->duty_high = ((duty_patterns[duty] << state->position) & 0x80) != 0;
}

static void advance_channels(Apu *apu, uint32_t cycles)
{
    ApuChannel *wave = &apu->channel[CHANNEL_WAVE];

    wave->wave_just_read = false;

    for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
        ApuChannel *state = &apu->channel[channel];

        if (!state->enabled) {
            continue;
        }

        int32_t period = channel_period(apu, channel);
        unsigned expirations = run_timer(state, cycles,
                                         period);

        switch (channel) {
        case CHANNEL_WAVE:
            if (expirations != 0) {
                state->position = (uint8_t)((state->position + expirations) &
                                            31u);

                uint8_t byte = apu->wave_ram[state->position >> 1];

                state->wave_buffer = (state->position & 1u) == 0
                                         ? (uint8_t)(byte >> 4)
                                         : (uint8_t)(byte & 0x0F);

                /* The CPU only gets at wave RAM if the fetch landed on the
                 * very end of the step. */
                state->wave_just_read = state->timer == period;
            }
            break;
        case CHANNEL_NOISE:
            /* Shifts of 14 and 15 stop the generator. */
            if (channel_register(apu, channel, REGISTER_FREQUENCY_LOW) <
                0xE0) {
                clock_noise(apu, expirations);
            }
            break;
        default:
            if (expirations != 0) {
                step_duty(apu, channel, expirations);
            }
            break;
        }
    }
}

/* The channel's digital output, 0-15. */
static unsigned digital_output(const Apu *apu, unsigned channel)
{
    const ApuChannel *state = &apu->channel[channel];

    if (!state->enabled) {
        return 0;
    }

    switch (channel) {
    case CHANNEL_WAVE: {
        static const uint8_t volume_shifts[4] = { 4, 0, 1, 2 };
        uint8_t code = (channel_register(apu, channel, REGISTER_ENVELOPE) >> 5)
                       & 3u;

        return (unsigned)state->wave_buffer >> volume_shifts[code];
    }
    case CHANNEL_NOISE:
        return (state->lfsr & 1u) == 0 ? state->volume : 0u;
    default:
        return state->duty_high ? state->volume : 0u;
    }
}

/* ---- Mixer ---- */

/* Each DAC maps 0-15 to -1..+1, so in fifteenths a channel is -15..15, and
 * one with its DAC off adds nothing. The sides are scaled by NR50's volume. */
ApuMix apu_mix(const Apu *apu)
{
    uint8_t panning = apu->registers[NR51_INDEX];
    uint8_t volume = apu->registers[NR50_INDEX];
    int32_t sum_left = 0;
    int32_t sum_right = 0;

    for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
        if (!dac_enabled(apu, channel)) {
            continue;
        }

        int32_t level = 2 * (int32_t)digital_output(apu, channel) - 15;

        if ((panning & (0x10u << channel)) != 0) {
            sum_left += level;
        }

        if ((panning & (1u << channel)) != 0) {
            sum_right += level;
        }
    }

    return (ApuMix){
        .left = sum_left * (int32_t)(((volume >> 4) & 7u) + 1u),
        .right = sum_right * (int32_t)((volume & 7u) + 1u)
    };
}

/* ---- Power ---- */

/* Powering off clears the registers and stops the channels. The length
 * counters are the one thing that survives, and only on the DMG (Pan Docs,
 * "Audio registers"; Blargg's cgb_sound 08 and 11). */
static void power_off(Apu *apu)
{
    for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
        uint16_t length = is_cgb(apu) ? 0 : apu->channel[channel].length;

        apu->channel[channel] = (ApuChannel){ .length = length };
    }

    memset(apu->registers, 0, sizeof(apu->registers));
    apu->powered = false;
    apu->tick_waiting = false;
}

/*
 * If the bit that clocks the sequencer is set when the APU is switched on, the
 * tick when it falls does nothing, and step 0 waits for the next one (SameBoy,
 * Core/apu.c; gambatte's sound/ch*_nr52 ROMs; SameSuite's div_*_10 ROMs).
 */
static void power_on(Apu *apu, uint16_t counter)
{
    apu->powered = true;
    apu->phase = apu->speed->doubled ? PHASE_DOUBLE_SPEED : PHASE_NORMAL_SPEED;
    apu->frame_step =
        (counter & FRAME_SEQUENCER_BIT) != 0 ? FRAME_STEP_SKIP : 0;
}

void apu_init(
    Apu *apu,
    const HardwareMode *hardware,
    const SpeedSwitch *speed
)
{
    memset(apu, 0, sizeof(*apu));
    apu->hardware = hardware;
    apu->speed = speed;
    memcpy(apu->registers, boot_registers, sizeof(boot_registers));
    apu->powered = true;
    apu->phase = PHASE_NORMAL_SPEED;

    /*
     * The boot ROM's start-up sound is still playing on channel 1, though its
     * envelope has run down. Its second note has frequency 7C1 and, from 80 in
     * NR11, length 64. A trigger does not move the duty step, so a program can
     * hear where in its waveform the note was: of the places an M-cycle apart,
     * this is the only one that gives what gambatte's eight ch1_init_pos ROMs
     * expect of a DMG. Step 1 of the sequencer is the only one that suits its
     * ch2_init_env_counter_timing_* ROMs.
     */
    apu->frame_step = 1;
    apu->channel[CHANNEL_PULSE_1].enabled = true;
    apu->channel[CHANNEL_PULSE_1].length = 64;
    apu->channel[CHANNEL_PULSE_1].position = 2;
    apu->channel[CHANNEL_PULSE_1].timer = 24;
}

/* ---- Registers ---- */

/*
 * Finds the byte of wave RAM the CPU gets at, or returns false if it gets at
 * none. While the channel plays, that is the byte being played, whatever the
 * address: on a CGB at any time, and on the DMG only in the cycle the channel
 * reads it (Pan Docs, "Audio registers"; Blargg's cgb_sound 09).
 */
static bool find_wave_byte(const Apu *apu, uint16_t address, unsigned *index)
{
    const ApuChannel *wave = &apu->channel[CHANNEL_WAVE];

    if (!wave->enabled) {
        *index = address - APU_WAVE_RAM_START;
        return true;
    }

    *index = wave->position >> 1;

    return wave->wave_just_read || is_cgb(apu);
}

/*
 * PCM12 and PCM34: the digital output of `channel` in the low nibble and of
 * the one after it in the high one, 0 for a channel that is off (Pan Docs,
 * "Audio details"). They are there in compatibility mode too (Mooneye's
 * boot_hwio-C and unused_hwio-C). A DMG has neither.
 *
 * Up to the CPU CGB C, SameBoy has a read in the very cycle a channel's output
 * changes give a wrong value, which is not modelled.
 */
static uint8_t read_pcm(const Apu *apu, unsigned channel)
{
    if (!is_cgb(apu)) {
        return 0xFF;
    }

    return (uint8_t)(digital_output(apu, channel) |
                     (digital_output(apu, channel + 1) << 4));
}

uint8_t apu_read(const Apu *apu, uint16_t address)
{
    if (address >= APU_WAVE_RAM_START && address <= APU_WAVE_RAM_END) {
        unsigned index;

        return find_wave_byte(apu, address, &index) ? apu->wave_ram[index]
                                                    : 0xFF;
    }

    if (address == APU_PCM12_ADDRESS) {
        return read_pcm(apu, CHANNEL_PULSE_1);
    }

    if (address == APU_PCM34_ADDRESS) {
        return read_pcm(apu, CHANNEL_WAVE);
    }

    if (address < APU_REGISTERS_START || address > APU_REGISTERS_END) {
        return 0xFF;
    }

    if (address == APU_NR52_ADDRESS) {
        uint8_t status = apu->powered ? 0x80 : 0x00;

        for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
            if (apu->channel[channel].enabled) {
                status |= (uint8_t)(1u << channel);
            }
        }

        return status | read_masks[address - APU_REGISTERS_START];
    }

    return apu->registers[address - APU_REGISTERS_START] |
           read_masks[address - APU_REGISTERS_START];
}

/* NRx1 (NR31 for the wave channel) loads a length counter. These are the
 * only registers that take writes while the APU is off, and only on the
 * DMG. */
static void load_length(Apu *apu, uint16_t address, uint8_t value)
{
    switch (address) {
    case APU_NR11_ADDRESS:
        apu->channel[CHANNEL_PULSE_1].length = 64u - (value & 0x3Fu);
        break;
    case APU_NR21_ADDRESS:
        apu->channel[CHANNEL_PULSE_2].length = 64u - (value & 0x3Fu);
        break;
    case APU_NR31_ADDRESS:
        apu->channel[CHANNEL_WAVE].length = 256u - value;
        break;
    case APU_NR41_ADDRESS:
        apu->channel[CHANNEL_NOISE].length = 64u - (value & 0x3Fu);
        break;
    default:
        break;
    }
}

/* Writing NRx4 can enable the length counter and trigger the channel. */
static void write_control(
    Apu *apu,
    unsigned channel,
    uint8_t value,
    uint16_t counter
)
{
    ApuChannel *state = &apu->channel[channel];
    bool was_enabled = length_enabled(apu, channel);

    apu->registers[channel_base[channel] + REGISTER_CONTROL -
                   APU_REGISTERS_START] = value;

    /* Enabling the length counter when the next sequencer step does not
     * clock lengths clocks it once now. */
    if (!was_enabled && (value & LENGTH_ENABLE) != 0 && state->length != 0 &&
        (apu->frame_step & 1u) != 0) {
        state->length--;

        if (state->length == 0 && (value & TRIGGER) == 0) {
            state->enabled = false;
        }
    }

    if ((value & TRIGGER) != 0) {
        trigger(apu, channel, counter);
    }
}

/*
 * What a write to NRx2 does to the timer of an envelope that has not stopped.
 * With a period of 0 it runs on, and until the first step 6 after it starts to
 * count 8 a new period clocks the envelope at the sequencer's next step, if the
 * counter's bit rises before it, or else at the one after. SameSuite's
 * channel_1_nrx2_speed_change and SameBoy have it so.
 */
static void change_envelope_period(
    Apu *apu,
    unsigned channel,
    uint8_t previous,
    uint16_t counter
)
{
    uint8_t *timer = &apu->channel[channel].envelope_timer;
    uint8_t envelope = channel_register(apu, channel, REGISTER_ENVELOPE);
    bool before_step_7 = before_envelope_step(apu, counter);

    if ((envelope & 7u) == 0) {
        if (*timer >= ENVELOPE_NEXT_STEP) {
            *timer = before_step_7 ? 9 : 8;
        }

        return;
    }

    if ((previous & 7u) != 0 ||
        (*timer != 9 && *timer != (before_step_7 ? 1 : 8))) {
        return;
    }

    /* The bit is still set when the first tick after a power on is skipped, and
     * rises again before the step. */
    if (cycles_to_tick(counter) > FRAME_SEQUENCER_BIT ||
        apu->frame_step == FRAME_STEP_SKIP) {
        *timer = ENVELOPE_NEXT_STEP;
    } else if (apu->frame_step != 6 || before_step_7) {
        *timer = ENVELOPE_STEP_AFTER;
    }
}

/*
 * "Zombie mode": writing NRx2 while the channel plays changes its volume. The
 * rule is the one Pan Docs ("Audio details") gives for its CGB-02 and CGB-04 and
 * SameBoy has up to the CPU CGB C. SameBoy has it on a DMG too, but says that
 * the result of writing a value that ends in 0 varies there, so here that
 * changes nothing. SameSuite's channel_*_nrx2_glitch and channel_*_volume ROMs
 * are for the CPU CGB E, whose rule is another.
 */
static void write_envelope(
    Apu *apu,
    unsigned channel,
    uint8_t previous,
    uint16_t counter
)
{
    ApuChannel *state = &apu->channel[channel];
    uint8_t envelope = channel_register(apu, channel, REGISTER_ENVELOPE);
    bool stopped = state->envelope_timer == 0;

    if (is_cgb(apu) || (envelope & 0x0F) != 0) {
        unsigned volume = state->volume;

        if ((previous & 7u) == 0 && !stopped) {
            volume++;
        } else if ((previous & 0x08) == 0) {
            volume += 2;
        }

        if (((previous ^ envelope) & 0x08) != 0) {
            volume = 16u - volume;
        }

        state->volume = volume & 0x0F;
    }

    if (!stopped) {
        change_envelope_period(apu, channel, previous, counter);
    }
}

static void write_wave_ram(Apu *apu, uint16_t address, uint8_t value)
{
    unsigned index;

    if (find_wave_byte(apu, address, &index)) {
        apu->wave_ram[index] = value;
    }
}

void apu_write(Apu *apu, uint16_t address, uint8_t value, uint16_t counter)
{
    if (address >= APU_WAVE_RAM_START && address <= APU_WAVE_RAM_END) {
        write_wave_ram(apu, address, value);
        return;
    }

    if (address < APU_REGISTERS_START || address > APU_REGISTERS_END) {
        return;
    }

    if (address == APU_NR52_ADDRESS) {
        if ((value & 0x80) == 0) {
            power_off(apu);
        } else if (!apu->powered) {
            power_on(apu, counter);
        }

        return;
    }

    if (!apu->powered) {
        if (!is_cgb(apu)) {
            load_length(apu, address, value);
        }

        return;
    }

    uint16_t index = address - APU_REGISTERS_START;
    unsigned channel = 0;

    while (channel + 1 < CHANNEL_COUNT && address >= channel_base[channel + 1]) {
        channel++;
    }

    unsigned offset = address - channel_base[channel];

    if (address >= APU_NR50_ADDRESS) {
        apu->registers[index] = value;
        return;
    }

    if (offset == REGISTER_CONTROL) {
        write_control(apu, channel, value, counter);
        return;
    }

    uint8_t previous = apu->registers[index];

    apu->registers[index] = value;

    switch (offset) {
    case REGISTER_SWEEP:
        if (channel == CHANNEL_PULSE_1) {
            /* Leaving negate mode after a negated calculation stops it. */
            if ((value & 0x08) == 0 && (previous & 0x08) != 0 &&
                apu->channel[channel].sweep_negated) {
                apu->channel[channel].enabled = false;
            }
        } else if (channel == CHANNEL_WAVE && !dac_enabled(apu, channel)) {
            apu->channel[channel].enabled = false;
        }
        break;
    case REGISTER_LENGTH:
        load_length(apu, address, value);
        break;
    case REGISTER_ENVELOPE:
        if (channel == CHANNEL_WAVE) {
            break;
        }

        if (!dac_enabled(apu, channel)) {
            apu->channel[channel].enabled = false;
        } else if (apu->channel[channel].enabled) {
            write_envelope(apu, channel, previous, counter);
        }
        break;
    default:
        break;
    }
}

/* ---- Time ---- */

void apu_step(Apu *apu, CpuCycles cycles, CounterEdges fell)
{
    bool tick = (fell & FRAME_SEQUENCER_BIT) != 0;

    if (apu->powered) {
        advance_channels(apu, cycles);
        finish_sweep(apu);

        apu->phase = (uint8_t)((apu->phase + cycles) & 3u);

        /* A late tick waits for the next M-cycle; see Apu.phase. */
        if (apu->speed->doubled && (apu->phase & 1u) != 0) {
            bool due = apu->tick_waiting;

            apu->tick_waiting = tick;
            tick = due;
        }

        if (tick) {
            clock_frame_sequencer(apu);
        }
    }
}

void apu_switch_speed(Apu *apu, CounterEdges fell)
{
    if (!apu->powered) {
        return;
    }

    if (apu->tick_waiting || (fell & FRAME_SEQUENCER_BIT) != 0) {
        clock_frame_sequencer(apu);
    }

    apu->tick_waiting = false;

    if (!apu->speed->doubled) {
        apu->phase = (apu->phase + 3u) & 3u;

        for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
            if (apu->channel[channel].enabled) {
                apu->channel[channel].timer++;
            }
        }
    }
}

/* ---- Save states ---- */

static void sync_channel(Apu *apu, unsigned channel, StateIo *io)
{
    ApuChannel *state = &apu->channel[channel];
    bool wave = channel == CHANNEL_WAVE;

    state_bool(io, &state->enabled);
    state_u16(io, &state->length);
    state_require(io, state->length <= max_length(channel));

    /* run_timer() loops until the timer is above 0, so its range matters. */
    uint32_t timer = (uint32_t)state->timer;

    state_u32(io, &timer);
    state_require(io, timer <= MAX_TIMER);
    state->timer = (int32_t)timer;

    state_u8(io, &state->position);
    state_require(io, state->position < (wave ? 2 * APU_WAVE_RAM_SIZE : 8));
    state_u8(io, &state->volume);
    state_require(io, state->volume <= 15);
    state_u8(io, &state->envelope_timer);
    state_require(io, state->envelope_timer <= ENVELOPE_STEP_AFTER);
    state_u16(io, &state->lfsr);
    state_require(io, state->lfsr <= 0x7FFF);
    state_u16(io, &state->shadow_frequency);
    state_require(io, state->shadow_frequency <= MAX_FREQUENCY);
    state_u8(io, &state->sweep_timer);
    state_require(io, state->sweep_timer <= MAX_STEP_TIMER);
    state_bool(io, &state->sweep_enabled);
    state_bool(io, &state->sweep_negated);
    state_u8(io, &state->wave_buffer);
    state_require(io, state->wave_buffer <= 15);
    state_bool(io, &state->wave_just_read);
    state_bool(io, &state->duty_high);
    state_require(io, !state->duty_high || channel <= CHANNEL_PULSE_2);
}

void apu_sync_state(Apu *apu, StateIo *io)
{
    state_bytes(io, apu->registers, sizeof(apu->registers));
    state_bytes(io, apu->wave_ram, sizeof(apu->wave_ram));
    state_bool(io, &apu->powered);
    state_u8(io, &apu->frame_step);
    state_require(io, apu->frame_step < FRAME_STEPS ||
                      apu->frame_step == FRAME_STEP_SKIP);

    /* Only CGB mode has double speed, which alone moves the phase or lets a
     * tick wait. */
    bool cgb_mode = hardware_in_cgb_mode(*apu->hardware);

    state_u8(io, &apu->phase);
    state_require(io, cgb_mode ? apu->phase <= 3
                               : apu->phase == PHASE_NORMAL_SPEED);
    state_bool(io, &apu->tick_waiting);
    state_require(io, !apu->tick_waiting ||
                      (cgb_mode && apu->powered && (apu->phase & 1u) != 0));

    for (unsigned channel = 0; channel < CHANNEL_COUNT; channel++) {
        sync_channel(apu, channel, io);
    }
}
