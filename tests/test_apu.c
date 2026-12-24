/*
 * The APU through the apu.h interface: registers and their unused bits,
 * power, status, the frame sequencer's length counters and the channels.
 * What they sound like is in test_audio_output.c. Expected values come from
 * documented hardware behaviour: the register read masks and the frame
 * sequencer schedule (length at steps 0, 2, 4 and 6, sweep at 2 and 6).
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include <apu.h>
#include <timer.h>

enum {
    /* The frame sequencer ticks every 8192 T-cycles of the system counter. */
    FRAME_TICK = 8192
};

static Apu apu;

/* The console, a DMG but in the tests that change it. */
static HardwareMode hardware = HARDWARE_DMG;

/* At normal speed but in the tests that change it. */
static SpeedSwitch speed;

/* The frame sequencer is clocked from the system counter. As the Emulator
 * does, each M-cycle steps a real Timer and hands the APU the counter bits
 * that fell. */
static Timer timer;
static InterruptRegisters timer_interrupts;

/* Setup only: a counter at `divider` with no edges pending. */
static void counter_at(uint16_t divider)
{
    interrupts_init(&timer_interrupts);
    timer_init(&timer, &timer_interrupts);
    timer.divider = divider;
}

static void run(unsigned cycles)
{
    assert(cycles % 4 == 0);

    for (unsigned done = 0; done < cycles; done += 4) {
        timer_step(&timer, 4);
        apu_step(&apu, 4, timer_take_falling_edges(&timer));
    }
}

static uint8_t read(uint16_t address)
{
    return apu_read(&apu, address);
}

static void write(uint16_t address, uint8_t value)
{
    apu_write(&apu, address, value, timer.divider);
}

static bool channel_on(unsigned channel)
{
    return (read(APU_NR52_ADDRESS) & (1u << channel)) != 0;
}

/* A powered-off and on APU with every register at 0 and the frame
 * sequencer at step 0, and a counter that starts a tick from zero. */
static void fresh(void)
{
    apu_init(&apu, &hardware, &speed);
    counter_at(0);
    write(APU_NR52_ADDRESS, 0x00);
    write(APU_NR52_ADDRESS, 0x80);
}

static void test_registers_after_the_boot_rom(void)
{
    apu_init(&apu, &hardware, &speed);

    static const struct {
        uint16_t address;
        uint8_t value;
    } boot[] = {
        { APU_NR10_ADDRESS, 0x80 }, { APU_NR11_ADDRESS, 0xBF },
        { APU_NR12_ADDRESS, 0xF3 }, { APU_NR13_ADDRESS, 0xFF },
        { APU_NR14_ADDRESS, 0xBF }, { APU_NR21_ADDRESS, 0x3F },
        { APU_NR22_ADDRESS, 0x00 }, { APU_NR23_ADDRESS, 0xFF },
        { APU_NR24_ADDRESS, 0xBF }, { APU_NR30_ADDRESS, 0x7F },
        { APU_NR31_ADDRESS, 0xFF }, { APU_NR32_ADDRESS, 0x9F },
        { APU_NR33_ADDRESS, 0xFF }, { APU_NR34_ADDRESS, 0xBF },
        { APU_NR41_ADDRESS, 0xFF }, { APU_NR42_ADDRESS, 0x00 },
        { APU_NR43_ADDRESS, 0x00 }, { APU_NR44_ADDRESS, 0xBF },
        { APU_NR50_ADDRESS, 0x77 }, { APU_NR51_ADDRESS, 0xF3 },
        /* On, with channel 1 still playing the boot sound. */
        { APU_NR52_ADDRESS, 0xF1 },
        /* The unused addresses read as ones. */
        { 0xFF15, 0xFF }, { 0xFF1F, 0xFF }, { 0xFF27, 0xFF }, { 0xFF2F, 0xFF }
    };

    for (size_t i = 0; i < sizeof(boot) / sizeof(boot[0]); i++) {
        if (read(boot[i].address) != boot[i].value) {
            fprintf(stderr, "%04X: got %02X, want %02X\n", boot[i].address,
                    read(boot[i].address), boot[i].value);
        }

        assert(read(boot[i].address) == boot[i].value);
    }

    /* The second note, whose steps last (2048 - 7C1) * 4 = 252 cycles: where
     * in its waveform it is comes from gambatte's ch1_init_pos ROMs. */
    const ApuChannel *note = &apu.channel[0];

    assert(note->length == 64 && note->volume == 0);
    assert(note->position == 2 && note->timer == 24);
    counter_at(0);
    run(24);
    assert(note->position == 3 && note->timer == 252);
    assert(apu.frame_step == 1);
}

/* Unused bits read as 1, per register. */
static void test_read_masks(void)
{
    static const struct {
        uint16_t address;
        uint8_t mask;
    } masks[] = {
        { APU_NR10_ADDRESS, 0x80 }, { APU_NR11_ADDRESS, 0x3F },
        { APU_NR12_ADDRESS, 0x00 }, { APU_NR13_ADDRESS, 0xFF },
        { APU_NR14_ADDRESS, 0xBF }, { APU_NR21_ADDRESS, 0x3F },
        { APU_NR22_ADDRESS, 0x00 }, { APU_NR23_ADDRESS, 0xFF },
        { APU_NR24_ADDRESS, 0xBF }, { APU_NR30_ADDRESS, 0x7F },
        { APU_NR31_ADDRESS, 0xFF }, { APU_NR32_ADDRESS, 0x9F },
        { APU_NR33_ADDRESS, 0xFF }, { APU_NR34_ADDRESS, 0xBF },
        { APU_NR41_ADDRESS, 0xFF }, { APU_NR42_ADDRESS, 0x00 },
        { APU_NR43_ADDRESS, 0x00 }, { APU_NR44_ADDRESS, 0xBF },
        { APU_NR50_ADDRESS, 0x00 }, { APU_NR51_ADDRESS, 0x00 }
    };

    for (size_t i = 0; i < sizeof(masks) / sizeof(masks[0]); i++) {
        /* Zeros: only the mask shows. */
        fresh();
        write(masks[i].address, 0x00);
        assert(read(masks[i].address) == masks[i].mask);

        /* Ones: write-only bits of NRx4 and the trigger do not read back,
         * but everything else does. */
        fresh();
        write(masks[i].address, 0xFF);
        assert(read(masks[i].address) == 0xFF);
    }

    /* A value in between shows the written bits and the mask. */
    fresh();
    write(APU_NR11_ADDRESS, 0x85);
    assert(read(APU_NR11_ADDRESS) == (0x80 | 0x3F));
    write(APU_NR12_ADDRESS, 0x5A);
    assert(read(APU_NR12_ADDRESS) == 0x5A);
    write(APU_NR50_ADDRESS, 0x3C);
    assert(read(APU_NR50_ADDRESS) == 0x3C);

    /* NR52 reads bit 7 and the status bits, with bits 4-6 set. */
    fresh();
    assert(read(APU_NR52_ADDRESS) == (0x80 | 0x70));
}

static void test_power(void)
{
    fresh();
    write(APU_NR50_ADDRESS, 0x55);
    write(APU_NR51_ADDRESS, 0xAA);
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR14_ADDRESS, 0x80);
    assert(channel_on(0));

    /* Writing NR52 bit 7 clear powers it off: the registers clear, the
     * channels stop, and only bit 7 and the unused bits read. */
    write(APU_NR52_ADDRESS, 0x00);
    assert(read(APU_NR52_ADDRESS) == 0x70);
    assert(read(APU_NR50_ADDRESS) == 0x00);
    assert(read(APU_NR51_ADDRESS) == 0x00);
    assert(read(APU_NR12_ADDRESS) == 0x00);
    assert(!channel_on(0));

    /* While off, writes to the registers are ignored. */
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR14_ADDRESS, 0x80);
    assert(read(APU_NR50_ADDRESS) == 0x00);
    assert(read(APU_NR12_ADDRESS) == 0x00);
    assert(!channel_on(0));

    /* Writing the status bits of NR52 changes nothing but power. */
    write(APU_NR52_ADDRESS, 0x0F);
    assert(read(APU_NR52_ADDRESS) == 0x70);

    /* Back on, everything starts from zero. */
    write(APU_NR52_ADDRESS, 0x80);
    assert(read(APU_NR52_ADDRESS) == 0xF0);
    assert(read(APU_NR50_ADDRESS) == 0x00);
    write(APU_NR50_ADDRESS, 0x77);
    assert(read(APU_NR50_ADDRESS) == 0x77);
}

static void test_wave_ram(void)
{
    fresh();

    /* With the wave channel idle, wave RAM reads and writes like memory. */
    for (unsigned i = 0; i < APU_WAVE_RAM_SIZE; i++) {
        write((uint16_t)(APU_WAVE_RAM_START + i), (uint8_t)(0x10 * i + i));
    }

    for (unsigned i = 0; i < APU_WAVE_RAM_SIZE; i++) {
        assert(read((uint16_t)(APU_WAVE_RAM_START + i)) ==
               (uint8_t)(0x10 * i + i));
    }

    /* It survives powering off, and is writable while off. */
    write(APU_NR52_ADDRESS, 0x00);
    assert(read(APU_WAVE_RAM_START + 3) == 0x33);
    write(APU_WAVE_RAM_START + 3, 0xAB);
    assert(read(APU_WAVE_RAM_START + 3) == 0xAB);
}

/* A channel plays only with its DAC on, and triggering sets its status bit. */
static void test_status_and_dac(void)
{
    fresh();

    /* Triggering with the DAC off (NRx2 top five bits clear) does nothing. */
    write(APU_NR22_ADDRESS, 0x00);
    write(APU_NR24_ADDRESS, 0x80);
    assert(!channel_on(1));

    write(APU_NR22_ADDRESS, 0x08);   /* volume 0, increasing: DAC on */
    write(APU_NR24_ADDRESS, 0x80);
    assert(channel_on(1));

    /* Switching the DAC off stops the channel at once. */
    write(APU_NR22_ADDRESS, 0x07);
    assert(!channel_on(1));

    /* The same for each channel. */
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR14_ADDRESS, 0x80);
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR34_ADDRESS, 0x80);
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR44_ADDRESS, 0x80);
    assert(read(APU_NR52_ADDRESS) == (0x80 | 0x70 | 0x0D));

    write(APU_NR30_ADDRESS, 0x00);
    assert(!channel_on(2));
}

/*
 * Length counters tick on frame sequencer steps 0, 2, 4 and 6, and a channel
 * with length enabled stops when its counter reaches 0. The first tick comes
 * when the system counter first falls through bit 12, 8192 cycles in.
 */
static void test_length_counter(void)
{
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3E);   /* 64 - 62: two ticks */
    write(APU_NR24_ADDRESS, 0xC0);   /* trigger, length enabled */
    assert(channel_on(1));

    run(FRAME_TICK - 4);
    assert(channel_on(1));
    run(4);                          /* step 0: length 2 -> 1 */
    assert(channel_on(1));
    run(FRAME_TICK);                 /* step 1: no length tick */
    assert(channel_on(1));
    run(FRAME_TICK);                 /* step 2: length 1 -> 0, channel off */
    assert(!channel_on(1));

    /* Without length enabled it plays on. */
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
    write(APU_NR24_ADDRESS, 0x80);
    run(8 * FRAME_TICK);
    assert(channel_on(1));

    /* The wave channel counts 256, the others 64. */
    fresh();
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR31_ADDRESS, 0xFE);   /* 256 - 254 = 2 */
    write(APU_NR34_ADDRESS, 0xC0);
    run(FRAME_TICK);                 /* step 0 */
    assert(channel_on(2));
    run(2 * FRAME_TICK);             /* steps 1 and 2 */
    assert(!channel_on(2));

    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR41_ADDRESS, 0x3F);
    write(APU_NR44_ADDRESS, 0xC0);
    run(FRAME_TICK);
    assert(!channel_on(3));

    /* A counter of 0 reloads with the full length on a trigger: 64 ticks,
     * which is 64 length steps = 128 sequencer steps, so still playing
     * after 100 steps and off after 127. */
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x00);
    write(APU_NR24_ADDRESS, 0xC0);
    run(100 * FRAME_TICK);
    assert(channel_on(1));
    run(27 * FRAME_TICK);
    assert(!channel_on(1));
}

/* An initial frequency that overflows once swept stops channel 1 at once. */
static void test_sweep_overflow_on_trigger(void)
{
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x01);   /* shift 1, adding */
    write(APU_NR13_ADDRESS, 0xFF);
    write(APU_NR14_ADDRESS, 0x87);   /* frequency 0x7FF, trigger */
    assert(!channel_on(0));

    /* A lower frequency is fine: 0x3FF + 0x1FF is within 2047. */
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x01);
    write(APU_NR13_ADDRESS, 0xFF);
    write(APU_NR14_ADDRESS, 0x83);
    assert(channel_on(0));

    /* With the shift at 0 there is no calculation, so no overflow check. */
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x10);   /* period 1, shift 0 */
    write(APU_NR13_ADDRESS, 0xFF);
    write(APU_NR14_ADDRESS, 0x87);
    assert(channel_on(0));
}

/* With 15-bit width and the shortest period, the LFSR shifts every 8 cycles. */
static void test_noise_lfsr(void)
{
    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0x00);   /* divisor 8, shift 0, 15 bits */
    write(APU_NR44_ADDRESS, 0x80);
    assert(channel_on(3));

    /* A trigger fills the register with ones. Each shift moves it right
     * and feeds bit 0 XOR bit 1 into bit 14, so the ones drain out and
     * after 15 shifts it is 0x4000. */
    assert(apu.channel[3].lfsr == 0x7FFF);

    run(8 * 15);
    assert(apu.channel[3].lfsr == 0x4000);

    run(8);
    assert(apu.channel[3].lfsr == 0x2000);

    /* The 7-bit width also copies the new bit into bit 6. */
    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0x08);
    write(APU_NR44_ADDRESS, 0x80);
    run(8 * 7);
    assert((apu.channel[3].lfsr & 0x7F) == 0x40);
}

/*
 * The sweep runs on steps 2 and 6: it calculates the next frequency, applies
 * it, and calculates once more to check that one for overflow.
 */
static void test_sweep_runs_on_steps_2_and_6(void)
{
    /* 0x500 -> 0x780 at step 2, and 0x780 + 0x3C0 overflows right then. */
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x11);   /* period 1, adding, shift 1 */
    write(APU_NR13_ADDRESS, 0x00);
    write(APU_NR14_ADDRESS, 0x85);
    assert(channel_on(0));           /* 0x500 + 0x280 = 0x780 fits */
    run(2 * FRAME_TICK);             /* steps 0 and 1 */
    assert(channel_on(0));
    run(FRAME_TICK);                 /* step 2 */
    run(4);
    assert(!channel_on(0));

    /* 0x300 -> 0x480 at step 2 -> 0x6C0 at step 6, and 0x6C0 + 0x360
     * overflows then. */
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x11);
    write(APU_NR13_ADDRESS, 0x00);
    write(APU_NR14_ADDRESS, 0x83);
    run(3 * FRAME_TICK);             /* steps 0, 1 and 2 */
    assert(channel_on(0));
    run(3 * FRAME_TICK);             /* steps 3, 4 and 5 */
    assert(channel_on(0));
    run(FRAME_TICK);                 /* step 6 */
    run(4);
    assert(!channel_on(0));
}

/* Channel 1 at frequency 0x700, which overflows when the sweep adds it to
 * itself, on the second sweep step after the trigger. */
static void start_sweep_that_overflows(void)
{
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x20);   /* period 2, adding, shift 0 */
    write(APU_NR13_ADDRESS, 0x00);
    write(APU_NR14_ADDRESS, 0x87);
}

/*
 * The sweep takes an M-cycle to calculate: NR52 still shows the channel right
 * after the tick (gambatte's ch1_init_reset_sweep_counter_timing_nr52_1 to 4),
 * and NR10 at 0 by then stops the calculation (_timing_1 to 12, which leave out
 * that very M-cycle, where a console gives another pitch).
 */
static void test_sweep_overflow_is_late(void)
{
    static const HardwareMode consoles[] = { HARDWARE_DMG, HARDWARE_CGB };

    for (size_t console = 0; console < 2; console++) {
        hardware = consoles[console];

        fresh();
        start_sweep_that_overflows();
        run(7 * FRAME_TICK);         /* steps 0 to 6, the last just now */
        assert(channel_on(0));
        run(4);
        assert(!channel_on(0));

        fresh();
        start_sweep_that_overflows();
        run(7 * FRAME_TICK - 4);
        write(APU_NR10_ADDRESS, 0x00);
        run(16 * FRAME_TICK);
        assert(channel_on(0));

        fresh();
        start_sweep_that_overflows();
        run(7 * FRAME_TICK + 4);
        write(APU_NR10_ADDRESS, 0x00);
        assert(!channel_on(0));

        /* A trigger in between starts over. */
        fresh();
        start_sweep_that_overflows();
        run(7 * FRAME_TICK);
        start_sweep_that_overflows();
        run(7 * FRAME_TICK);         /* steps 7 to 5: one sweep step */
        assert(channel_on(0));
        run(FRAME_TICK + 4);         /* step 6 */
        assert(!channel_on(0));
    }

    hardware = HARDWARE_DMG;
}

/*
 * Runs up to `m_cycles` M-cycles before the sequencer's tick number `tick`,
 * counted from fresh(), and triggers there as the CPU does: the write's own
 * M-cycle is the first of them, and passes with the next run().
 */
static void trigger_before_tick(uint16_t address, unsigned tick,
                                unsigned m_cycles)
{
    assert(timer.divider == 0);
    run(tick * FRAME_TICK - 4 * m_cycles);
    apu_write(&apu, address, 0x87, (uint16_t)(timer.divider + 4));
}

/*
 * A trigger holds the sweep for a while, and a sweep step in that time does not
 * count: the one in the write's own M-cycle, and on a CGB the one in the next
 * M-cycle too (gambatte's ch1_init_reset_sweep_counter_timing_4 and _10, and _1
 * and _7 for the step an M-cycle later).
 */
static void test_trigger_holds_the_sweep(void)
{
    /* The third tick is step 2, and the seventh step 6. */
    static const struct {
        HardwareMode console;
        unsigned tick;
        unsigned m_cycles;
        bool held;
    } triggers[] = {
        { HARDWARE_DMG, 3, 1, true }, { HARDWARE_DMG, 3, 2, false },
        { HARDWARE_DMG, 7, 1, true }, { HARDWARE_DMG, 7, 2, false },
        { HARDWARE_CGB, 3, 1, true }, { HARDWARE_CGB, 3, 2, true },
        { HARDWARE_CGB, 3, 3, false }, { HARDWARE_CGB, 7, 2, true },
        { HARDWARE_CGB, 7, 3, false }
    };

    for (size_t i = 0; i < sizeof(triggers) / sizeof(triggers[0]); i++) {
        unsigned second_step = triggers[i].tick + 4;

        if (triggers[i].held) {
            second_step += 4;
        }

        hardware = triggers[i].console;
        fresh();
        write(APU_NR12_ADDRESS, 0xF0);
        write(APU_NR10_ADDRESS, 0x20);      /* period 2, as above */
        trigger_before_tick(APU_NR14_ADDRESS, triggers[i].tick,
                            triggers[i].m_cycles);
        run(4 * triggers[i].m_cycles);
        run((second_step - triggers[i].tick) * FRAME_TICK);
        assert(channel_on(0));
        run(4);
        assert(!channel_on(0));
    }

    /* Steps that do not clock the sweep have nothing to hold: from step 1 on
     * there are steps 2 and 6. */
    hardware = HARDWARE_CGB;
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x20);
    trigger_before_tick(APU_NR14_ADDRESS, 2, 1);
    run(4 + 5 * FRAME_TICK);
    assert(channel_on(0));
    run(4);
    assert(!channel_on(0));

    hardware = HARDWARE_DMG;
}

/*
 * A trigger makes the envelope's first period one longer if the sequencer's next
 * step is the one that clocks it, 7 (Pan Docs, "Audio details"). Step 6 is over
 * for a trigger in its own M-cycle (gambatte's ch2_init_reset_env_counter_
 * timing_9 to 16, on both consoles).
 */
static void test_trigger_before_an_envelope_step(void)
{
    static const HardwareMode consoles[] = { HARDWARE_DMG, HARDWARE_CGB };
    static const uint16_t envelopes[] = {
        APU_NR12_ADDRESS, APU_NR22_ADDRESS, APU_NR42_ADDRESS
    };
    static const uint16_t controls[] = {
        APU_NR14_ADDRESS, APU_NR24_ADDRESS, APU_NR44_ADDRESS
    };
    static const uint8_t channels[] = { 0, 1, 3 };

    /* The 7th tick is step 6, the 8th and the 16th step 7. */
    static const struct {
        unsigned tick;
        unsigned m_cycles;
        unsigned period;
        unsigned clocked_at;
    } triggers[] = {
        { 6, 1, 1, 8 }, { 7, 2, 1, 8 }, { 7, 1, 1, 16 }, { 8, 2048, 1, 16 },
        { 8, 2, 1, 16 }, { 8, 1, 1, 16 }, { 9, 2048, 1, 16 }, { 9, 1, 1, 16 },
        { 7, 2, 2, 16 }, { 7, 1, 2, 24 }
    };

    for (size_t console = 0; console < 2; console++) {
        hardware = consoles[console];

        for (size_t i = 0; i < 3; i++) {
            const ApuChannel *channel = &apu.channel[channels[i]];

            for (size_t t = 0; t < sizeof(triggers) / sizeof(triggers[0]);
                 t++) {
                unsigned tick = triggers[t].tick;

                fresh();
                write(envelopes[i], (uint8_t)(0x08 | triggers[t].period));
                trigger_before_tick(controls[i], tick, triggers[t].m_cycles);
                run(4 * triggers[t].m_cycles);
                run((triggers[t].clocked_at - tick) * FRAME_TICK - 4);
                assert(channel->volume == 0);
                run(4);
                assert(channel->volume == 1);
            }
        }
    }

    hardware = HARDWARE_DMG;
}

/* The registers of the channels with an envelope. */
typedef struct EnvelopeChannel {
    unsigned channel;
    uint16_t envelope;
    uint16_t trigger;
} EnvelopeChannel;

static const EnvelopeChannel envelope_channels[3] = {
    { 0, APU_NR12_ADDRESS, APU_NR14_ADDRESS },
    { 1, APU_NR22_ADDRESS, APU_NR24_ADDRESS },
    { 3, APU_NR42_ADDRESS, APU_NR44_ADDRESS }
};

/*
 * Writing NRx2 while the channel plays changes its volume (Pan Docs, "Audio
 * details", zombie mode; SameBoy, Core/apu.c, up to the CPU CGB C). The values
 * are worked out by hand from Pan Docs' rule: 1 more if the old period was 0,
 * else 2 more if it counted down, then 16 less that if the direction changes.
 * On a DMG a value that ends in 0 has no fixed result, and changes nothing here.
 */
static void test_envelope_write_changes_the_volume(void)
{
    static const HardwareMode consoles[] = { HARDWARE_DMG, HARDWARE_CGB };
    static const struct {
        uint8_t old;            /* the high nibble is the volume */
        uint8_t value;
        uint8_t volume[2];      /* on a DMG and on a CGB */
    } writes[] = {
        /* Up, period 0. */
        { 0x58, 0x08, { 6, 6 } }, { 0x08, 0x08, { 1, 1 } },
        { 0xF8, 0x08, { 0, 0 } }, { 0x58, 0xF9, { 6, 6 } },
        { 0x58, 0x13, { 10, 10 } }, { 0xF8, 0x13, { 0, 0 } },
        { 0x58, 0x10, { 5, 10 } },
        /* Down, period 0. */
        { 0x50, 0x13, { 6, 6 } }, { 0xF0, 0x13, { 0, 0 } },
        { 0x50, 0x08, { 10, 10 } }, { 0x10, 0x08, { 14, 14 } },
        { 0xF0, 0x0B, { 0, 0 } }, { 0x50, 0x50, { 5, 6 } },
        /* Up, running. */
        { 0x5A, 0x08, { 5, 5 } }, { 0x5A, 0xF9, { 5, 5 } },
        { 0x5A, 0x11, { 11, 11 } }, { 0x0A, 0x11, { 0, 0 } },
        { 0xFA, 0x11, { 1, 1 } }, { 0x5A, 0x10, { 5, 11 } },
        /* Down, running. */
        { 0x53, 0x12, { 7, 7 } }, { 0xF3, 0x13, { 1, 1 } },
        { 0xE3, 0x13, { 0, 0 } }, { 0x53, 0x08, { 9, 9 } },
        { 0xF3, 0x0A, { 15, 15 } }, { 0xE3, 0x08, { 0, 0 } },
        { 0x53, 0x10, { 5, 7 } }
    };

    for (size_t console = 0; console < 2; console++) {
        hardware = consoles[console];

        for (size_t c = 0; c < 3; c++) {
            const EnvelopeChannel *regs = &envelope_channels[c];
            const ApuChannel *channel = &apu.channel[regs->channel];

            for (size_t i = 0; i < sizeof(writes) / sizeof(writes[0]); i++) {
                fresh();
                write(regs->envelope, writes[i].old);
                write(regs->trigger, 0x80);
                write(regs->envelope, writes[i].value);

                if (channel->volume != writes[i].volume[console]) {
                    fprintf(stderr, "%02X to %02X: got %u, want %u\n",
                            writes[i].old, writes[i].value, channel->volume,
                            writes[i].volume[console]);
                }

                assert(channel->volume == writes[i].volume[console]);
                assert(channel_on(regs->channel));
                assert(read(regs->envelope) == writes[i].value);
            }

            /* The way games use it: 08 moves the volume up by 1, round past
             * 15, so 15 of them move it down by 1. */
            fresh();
            write(regs->envelope, 0x98);
            write(regs->trigger, 0x80);

            for (unsigned i = 1; i <= 40; i++) {
                write(regs->envelope, 0x08);
                assert(channel->volume == (9 + i) % 16);
            }

            /* A trigger takes the volume from the register. */
            write(regs->envelope, 0x48);
            write(regs->trigger, 0x80);
            assert(channel->volume == 4);

            /* A channel that is off keeps its volume, and 00 to 07 switch it
             * off as ever. */
            write(regs->envelope, 0x07);
            assert(!channel_on(regs->channel) && channel->volume == 4);
            write(regs->envelope, 0x08);
            write(regs->envelope, 0x08);
            assert(!channel_on(regs->channel) && channel->volume == 4);
        }
    }

    hardware = HARDWARE_DMG;
}

/*
 * An envelope that has to go past 15 or below 0 stops until the next trigger,
 * and then a period of 0 adds nothing. One that has just got there has not
 * stopped yet.
 */
static void test_envelope_write_after_it_stopped(void)
{
    static const struct {
        uint8_t old;
        unsigned clocks;            /* of the envelope, before the writes */
        uint8_t writes[3];
        uint8_t volumes[3];
    } runs[] = {
        { 0xF9, 1, { 0x08, 0x08, 0x08 }, { 15, 15, 15 } },
        { 0xE9, 2, { 0x08, 0x08, 0x13 }, { 15, 15, 1 } },
        { 0xE9, 1, { 0x08, 0x08, 0x08 }, { 15, 0, 1 } },
        { 0x11, 2, { 0x08, 0x08, 0x08 }, { 14, 14, 14 } },
        { 0x11, 1, { 0x08, 0x08, 0x08 }, { 14, 15, 0 } },
        /* A period of 0 never clocks it, so it does not stop. */
        { 0xF8, 9, { 0x08, 0x08, 0x08 }, { 0, 1, 2 } }
    };

    for (size_t c = 0; c < 3; c++) {
        const EnvelopeChannel *regs = &envelope_channels[c];
        const ApuChannel *channel = &apu.channel[regs->channel];

        for (size_t i = 0; i < sizeof(runs) / sizeof(runs[0]); i++) {
            fresh();
            write(regs->envelope, runs[i].old);
            write(regs->trigger, 0x80);
            run(runs[i].clocks * 8 * FRAME_TICK);

            for (size_t w = 0; w < 3; w++) {
                write(regs->envelope, runs[i].writes[w]);
                assert(channel->volume == runs[i].volumes[w]);
            }
        }

        /* A new direction does not start it again, and a trigger does. */
        fresh();
        write(regs->envelope, 0xF9);
        write(regs->trigger, 0x80);
        run(8 * FRAME_TICK);
        write(regs->envelope, 0x91);
        assert(channel->volume == 1);
        run(32 * FRAME_TICK);
        assert(channel->volume == 1);
        write(regs->trigger, 0x80);
        assert(channel->volume == 9);
        run(8 * FRAME_TICK);
        assert(channel->volume == 8);
    }
}

/*
 * With a period of 0 the envelope counts 8, and in the first of them a period
 * written clocks it at the next step of the sequencer, of any kind, that has
 * the rise of the counter's bit before it. The first six rows are SameSuite's
 * channel_*_nrx2_speed_change, the rest is SameBoy's.
 */
static void test_envelope_period_written_over_0(void)
{
    enum { QUARTER = FRAME_TICK / 4 };

    static const HardwareMode consoles[] = { HARDWARE_DMG, HARDWARE_CGB };
    static const struct {
        uint8_t value;
        unsigned quarter;       /* of a tick, when it is written, */
        unsigned early;         /* less so many T-cycles */
        unsigned clocks[3];     /* the ticks that change the volume */
    } periods[] = {
        { 0x09, 3, 0, { 2, 8, 16 } }, { 0x0A, 3, 0, { 2, 16, 32 } },
        { 0x09, 5, 0, { 2, 8, 16 } }, { 0x0A, 5, 0, { 2, 16, 32 } },
        { 0x09, 1, 0, { 1, 8, 16 } }, { 0x0A, 1, 0, { 1, 16, 32 } },
        /* In the M-cycle of a tick, that tick is over. */
        { 0x09, 4, 4, { 2, 8, 16 } },
        /* The tick before step 7 closes it. */
        { 0x09, 23, 0, { 7, 16, 24 } }, { 0x09, 25, 0, { 7, 16, 24 } },
        { 0x09, 27, 0, { 64, 72, 80 } }, { 0x09, 28, 4, { 64, 72, 80 } },
        { 0x09, 29, 0, { 64, 72, 80 } }, { 0x0F, 41, 0, { 64, 120, 176 } },
        /* The next time round it is open from there to the next one. */
        { 0x09, 251, 0, { 64, 72, 80 } }, { 0x09, 253, 0, { 64, 72, 80 } },
        { 0x09, 255, 0, { 65, 72, 80 } }, { 0x09, 257, 0, { 65, 72, 80 } }
    };

    for (size_t console = 0; console < 2; console++) {
        hardware = consoles[console];

        for (size_t c = 0; c < 3; c++) {
            const EnvelopeChannel *regs = &envelope_channels[c];
            const ApuChannel *channel = &apu.channel[regs->channel];

            for (size_t i = 0; i < sizeof(periods) / sizeof(periods[0]); i++) {
                unsigned at = periods[i].quarter * QUARTER - periods[i].early;

                fresh();
                write(regs->envelope, 0x08);
                write(regs->trigger, 0x80);
                run(at);
                assert(channel->volume == 0);
                apu_write(&apu, regs->envelope, periods[i].value,
                          (uint16_t)(timer.divider + periods[i].early));
                assert(channel->volume == 1);

                for (unsigned n = 0; n < 3; n++) {
                    unsigned clock = periods[i].clocks[n] * FRAME_TICK;

                    run(clock - 4 - at);
                    assert(channel->volume == 1 + n);
                    run(4);
                    assert(channel->volume == 2 + n);
                    at = clock;
                }
            }

            /* A period of 0 again before that step takes it back. The bit has
             * risen since, so the next period waits for the step after. */
            fresh();
            write(regs->envelope, 0x08);
            write(regs->trigger, 0x80);
            run(QUARTER);
            write(regs->envelope, 0x09);
            run(2 * QUARTER);
            write(regs->envelope, 0x08);
            write(regs->envelope, 0x09);
            assert(channel->volume == 2);
            run(2 * FRAME_TICK - 3 * QUARTER - 4);
            assert(channel->volume == 2);
            run(4);
            assert(channel->volume == 3);

            /* After a trigger just before step 7 the count is one longer, and
             * the way is open until the step 6 after that. */
            fresh();
            write(regs->envelope, 0x08);
            run(29 * QUARTER);
            write(regs->trigger, 0x80);
            write(regs->envelope, 0x09);
            write(regs->envelope, 0x08);
            assert(channel->volume == 1);
            run(4 * QUARTER);
            assert(channel->volume == 1);
            write(regs->envelope, 0x09);
            assert(channel->volume == 2);
            run(2 * QUARTER);
            assert(channel->volume == 2);
            run(QUARTER);
            assert(channel->volume == 3);

            fresh();
            write(regs->envelope, 0x08);
            run(29 * QUARTER);
            write(regs->trigger, 0x80);
            write(regs->envelope, 0x09);
            run(3 * QUARTER);
            assert(channel->volume == 2);

            /* An envelope that is due keeps its step. */
            fresh();
            write(regs->envelope, 0x09);
            write(regs->trigger, 0x80);
            run(31 * QUARTER);
            write(regs->envelope, 0x0A);
            assert(channel->volume == 0);
            run(QUARTER);
            assert(channel->volume == 1);
            run(16 * FRAME_TICK - 4);
            assert(channel->volume == 1);
            run(4);
            assert(channel->volume == 2);

            /* The tick that does nothing after switching the APU on with the
             * bit set does not clock it either. */
            apu_init(&apu, &hardware, &speed);
            counter_at(FRAME_TICK / 2);
            write(APU_NR52_ADDRESS, 0x00);
            write(APU_NR52_ADDRESS, 0x80);
            write(regs->envelope, 0x08);
            write(regs->trigger, 0x80);
            run(QUARTER);
            write(regs->envelope, 0x09);
            run(QUARTER + FRAME_TICK - 4);
            assert(channel->volume == 1);
            run(4);
            assert(channel->volume == 2);
        }
    }

    hardware = HARDWARE_DMG;
}

/*
 * A counter that ran out reloads on a trigger: 256 for the wave channel. The
 * next step (1) does not clock lengths, so it comes up one short.
 */
static void test_length_reload_on_trigger(void)
{
    fresh();
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR31_ADDRESS, 0xFF);   /* length 1 */
    write(APU_NR34_ADDRESS, 0xC0);
    run(FRAME_TICK);                 /* step 0 clocks it to 0 */
    assert(!channel_on(2));

    write(APU_NR34_ADDRESS, 0xC0);   /* length 255; ticks at steps 2, 4... */
    run(509 * FRAME_TICK);           /* steps 1 to 509: 254 length ticks */
    assert(channel_on(2));
    run(FRAME_TICK);                 /* step 510 is the 255th */
    assert(!channel_on(2));
}

static void test_length_counters_survive_power_off(void)
{
    /* Set before powering off. */
    fresh();
    write(APU_NR21_ADDRESS, 0x3E);   /* length 2 */
    write(APU_NR52_ADDRESS, 0x00);
    write(APU_NR52_ADDRESS, 0x80);
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR24_ADDRESS, 0xC0);
    run(FRAME_TICK);                 /* step 0 */
    assert(channel_on(1));
    run(2 * FRAME_TICK);             /* steps 1 and 2 */
    assert(!channel_on(1));

    /* Loaded while off. */
    fresh();
    write(APU_NR52_ADDRESS, 0x00);
    write(APU_NR31_ADDRESS, 0xFE);   /* length 2 */
    write(APU_NR52_ADDRESS, 0x80);
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR34_ADDRESS, 0xC0);
    run(FRAME_TICK);
    assert(channel_on(2));
    run(2 * FRAME_TICK);
    assert(!channel_on(2));
}

/* The frame sequencer follows the system counter, so writing DIV (which sets
 * it to 0) clocks it if bit 12 was set. */
static void test_divider_reset_clocks_the_sequencer(void)
{
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
    write(APU_NR24_ADDRESS, 0xC0);
    run(0x1000);                     /* bit 12 now set, no edge yet */
    assert(channel_on(1));

    /* DIV is written: the counter drops to 0 and bit 12 falls, which the
     * next M-cycle delivers. */
    timer_write(&timer, TIMER_DIV_ADDRESS, 0);
    run(4);
    assert(!channel_on(1));
}

/* Only a fall of counter bit 12 clocks the frame sequencer. */
static void test_only_counter_bit_12_clocks_the_sequencer(void)
{
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
    write(APU_NR24_ADDRESS, 0xC0);

    for (unsigned i = 0; i < 16; i++) {
        apu_step(&apu, 4, (CounterEdges)~0x1000);
    }
    assert(channel_on(1));

    apu_step(&apu, 4, 0x1000);
    assert(!channel_on(1));
}

static void test_noise_period(void)
{
    /* Divisor code 1 is 16, shifted left by 1: 32 cycles. */
    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0x11);
    write(APU_NR44_ADDRESS, 0x80);
    run(28);
    assert(apu.channel[3].lfsr == 0x7FFF);
    run(4);
    assert(apu.channel[3].lfsr == 0x3FFF);

    /* Divisor code 7 is 112. */
    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0x07);
    write(APU_NR44_ADDRESS, 0x80);
    run(108);
    assert(apu.channel[3].lfsr == 0x7FFF);
    run(4);
    assert(apu.channel[3].lfsr == 0x3FFF);

    /* Shifts of 14 and 15 stop the generator. */
    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0xE0);   /* 8 << 14 = 131072 cycles */
    write(APU_NR44_ADDRESS, 0x80);
    run(140000);
    assert(apu.channel[3].lfsr == 0x7FFF);

    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0xF0);
    write(APU_NR44_ADDRESS, 0x80);
    run(270000);
    assert(apu.channel[3].lfsr == 0x7FFF);

    /* Shift 13 still runs: 8 << 13 = 65536 cycles. */
    fresh();
    write(APU_NR42_ADDRESS, 0xF0);
    write(APU_NR43_ADDRESS, 0xD0);
    write(APU_NR44_ADDRESS, 0x80);
    run(70000);
    assert(apu.channel[3].lfsr == 0x3FFF);
}

/* While the wave channel plays, the CPU can only get at wave RAM in the
 * cycle the channel fetches a sample. */
static void test_wave_ram_while_playing(void)
{
    fresh();
    write(APU_WAVE_RAM_START, 0x12);
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR33_ADDRESS, 0x00);
    write(APU_NR34_ADDRESS, 0x80);   /* 4096 cycles a sample: no fetch yet */
    assert(channel_on(2));

    assert(read(APU_WAVE_RAM_START) == 0xFF);
    write(APU_WAVE_RAM_START, 0x55);

    write(APU_NR30_ADDRESS, 0x00);   /* DAC off stops it */
    assert(read(APU_WAVE_RAM_START) == 0x12);
}

/* Enabling a length counter when the next step does not clock lengths clocks
 * it once at once. */
static void test_length_enable_extra_clock(void)
{
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
    write(APU_NR24_ADDRESS, 0x80);   /* trigger, length not enabled */
    run(FRAME_TICK);                 /* step 0; the next, 1, does not clock */
    assert(channel_on(1));

    write(APU_NR24_ADDRESS, 0x40);
    assert(!channel_on(1));

    /* Before a step that does clock lengths there is no extra clock. */
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);
    write(APU_NR24_ADDRESS, 0x80);
    write(APU_NR24_ADDRESS, 0x40);
    assert(channel_on(1));
}

/* Negate mode subtracts, so 0x7FF does not overflow, and clearing the bit
 * afterwards stops the channel. */
static void test_sweep_negate(void)
{
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x19);   /* period 1, subtracting, shift 1 */
    write(APU_NR13_ADDRESS, 0xFF);
    write(APU_NR14_ADDRESS, 0x87);   /* 0x7FF - 0x3FF */
    assert(channel_on(0));

    write(APU_NR10_ADDRESS, 0x11);   /* back to adding after a negate */
    assert(!channel_on(0));

    /* Without a negated calculation there is nothing to stop. */
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR10_ADDRESS, 0x08);   /* shift 0: no calculation */
    write(APU_NR14_ADDRESS, 0x80);
    write(APU_NR10_ADDRESS, 0x00);
    assert(channel_on(0));
}

/*
 * On the DMG, triggering the wave channel as it is about to fetch a sample
 * damages wave RAM: if the byte it was about to read is one of the first
 * four it replaces byte 0, and otherwise its group of four replaces the
 * first four.
 */
static void test_retrigger_corrupts_wave_ram(void)
{
    static const struct {
        uint8_t position;
        int32_t timer;
        bool corrupted;
        uint8_t expected[4];
    } cases[] = {
        /* The byte after sample 5 is byte 3. */
        { 5, 2, true, { 0x33, 0x11, 0x22, 0x33 } },
        /* Sample 17 is followed by byte 9, in the group of bytes 8-11. */
        { 17, 2, true, { 0x88, 0x99, 0xAA, 0xBB } },
        /* Not about to fetch. */
        { 5, 3, false, { 0x00, 0x11, 0x22, 0x33 } }
    };

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        fresh();

        for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
            write((uint16_t)(APU_WAVE_RAM_START + byte), (uint8_t)(0x11 * byte));
        }

        write(APU_NR30_ADDRESS, 0x80);
        write(APU_NR34_ADDRESS, 0x80);
        apu.channel[2].position = cases[i].position;
        apu.channel[2].timer = cases[i].timer;
        write(APU_NR34_ADDRESS, 0x80);

        for (unsigned byte = 0; byte < 4; byte++) {
            assert(apu.wave_ram[byte] == cases[i].expected[byte]);
        }

        for (unsigned byte = 4; byte < APU_WAVE_RAM_SIZE; byte++) {
            assert(apu.wave_ram[byte] == (uint8_t)(0x11 * byte));
        }
    }
}

/* A pulse counter that ran out reloads with 64 on a trigger, one short as
 * in the wave channel's case. */
static void test_pulse_length_reload_on_trigger(void)
{
    fresh();
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
    write(APU_NR24_ADDRESS, 0xC0);
    run(FRAME_TICK);
    assert(!channel_on(1));

    write(APU_NR24_ADDRESS, 0xC0);   /* length 63 */
    run(125 * FRAME_TICK);           /* 62 length ticks */
    assert(channel_on(1));
    run(FRAME_TICK);
    assert(!channel_on(1));
}

/* A power cycle restarts the sequencer at step 0, wherever it had got to. */
static void test_power_on_restarts_the_sequencer(void)
{
    fresh();
    run(3 * FRAME_TICK);             /* the next step is now 3 */
    write(APU_NR52_ADDRESS, 0x00);
    write(APU_NR52_ADDRESS, 0x80);
    write(APU_NR22_ADDRESS, 0xF0);
    write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
    write(APU_NR24_ADDRESS, 0xC0);
    run(FRAME_TICK);                 /* step 0 clocks the length */
    assert(!channel_on(1));
}

/*
 * Switched on while the counter bit it watches is set, the sequencer lets the
 * first tick pass and runs step 0 at the second (SameBoy, Core/apu.c; gambatte
 * sound/ch*_nr52_*, on a DMG and on a CPU CGB C). With a length of 1, step 0
 * is what stops the channel.
 */
static void test_first_tick_is_skipped(void)
{
    static const struct {
        uint16_t counter;
        unsigned ticks;         /* to the end of a length of 1 */
    } cases[] = {
        { 0x0000, 1 }, { 0x0FFC, 1 }, { 0x1000, 2 }, { 0x1FFC, 2 },
        { 0x2000, 1 }, { 0xF000, 2 }
    };
    static const HardwareMode modes[] = {
        HARDWARE_DMG, HARDWARE_CGB_COMPATIBILITY, HARDWARE_CGB
    };

    for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++) {
        hardware = modes[m];

        for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
            fresh();
            write(APU_NR52_ADDRESS, 0x00);
            counter_at(cases[i].counter);
            write(APU_NR52_ADDRESS, 0x80);
            write(APU_NR22_ADDRESS, 0xF0);
            write(APU_NR24_ADDRESS, 0x40);   /* so that no quirk clocks it */
            write(APU_NR21_ADDRESS, 0x3F);   /* length 1 */
            write(APU_NR24_ADDRESS, 0xC0);

            for (unsigned tick = 1; tick <= cases[i].ticks; tick++) {
                assert(channel_on(1));
                apu_step(&apu, 4, 0x1000);
            }

            assert(!channel_on(1));
        }
    }

    hardware = HARDWARE_DMG;
}

/* Until that tick the next one does not clock lengths, so enabling a length
 * counter clocks it at once, as after any odd step. */
static void test_length_quirk_before_the_skipped_tick(void)
{
    for (unsigned bit_high = 0; bit_high <= 1; bit_high++) {
        fresh();
        write(APU_NR52_ADDRESS, 0x00);
        counter_at(bit_high ? 0x1000 : 0x0000);
        write(APU_NR52_ADDRESS, 0x80);
        write(APU_NR22_ADDRESS, 0xF0);
        write(APU_NR21_ADDRESS, 0x3F);       /* length 1 */
        write(APU_NR24_ADDRESS, 0x80);
        assert(channel_on(1));
        write(APU_NR24_ADDRESS, 0x40);
        assert(channel_on(1) == !bit_high);
    }
}

/* Starts the wave channel at a 6-cycle sample period (frequency 0x7FD), so
 * with the 6-cycle start-up delay its fetches fall at cycles 12, 18, 24...
 * and those at 12, 24, 36... land on the end of a 4-cycle step. */
static void start_wave_with_period_6(void)
{
    fresh();

    for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
        write((uint16_t)(APU_WAVE_RAM_START + byte),
              (uint8_t)(0x11 * byte + 1));
    }

    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR33_ADDRESS, 0xFD);
    write(APU_NR34_ADDRESS, 0x87);
}

static void test_wave_fetch_timing(void)
{
    /* Before the first fetch. */
    start_wave_with_period_6();
    run(8);
    assert(read(APU_WAVE_RAM_START) == 0xFF);

    /* The first fetch at cycle 12 reads sample 1, in byte 0. */
    start_wave_with_period_6();
    run(12);
    assert(read(APU_WAVE_RAM_START) == 0x01);

    /* One at 18 is not at the end of a step. */
    start_wave_with_period_6();
    run(20);
    assert(read(APU_WAVE_RAM_START) == 0xFF);

    /* The one at 24 reads sample 3, in byte 1, and a write then lands there
     * whatever the address. */
    start_wave_with_period_6();
    run(24);
    assert(read(APU_WAVE_RAM_START + 9) == 0x12);
    write(APU_WAVE_RAM_START + 7, 0xAB);
    write(APU_NR30_ADDRESS, 0x00);

    for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
        assert(apu.wave_ram[byte] == (byte == 1 ? 0xAB
                                                : (uint8_t)(0x11 * byte + 1)));
    }

    /* Off the fetch, a write is lost. */
    start_wave_with_period_6();
    run(20);
    write(APU_WAVE_RAM_START + 7, 0xAB);
    write(APU_NR30_ADDRESS, 0x00);

    for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
        assert(apu.wave_ram[byte] == (uint8_t)(0x11 * byte + 1));
    }
}

/*
 * What a CGB does otherwise, whatever it runs. Expected values come from Pan
 * Docs ("Audio registers", "Audio details") and from Blargg's cgb_sound ROMs,
 * named with each test.
 */
static const HardwareMode cgb_modes[] = {
    HARDWARE_CGB, HARDWARE_CGB_COMPATIBILITY
};

enum { CGB_MODES = sizeof(cgb_modes) / sizeof(cgb_modes[0]) };

/* 09-wave read while on: the CPU gets the byte being played, at any time and
 * whatever the address. */
static void test_cgb_wave_ram_while_playing(void)
{
    /* Bytes 0, 0 and 1 are played at these times; see
     * start_wave_with_period_6(). A DMG gives FF at the first and the last. */
    static const struct {
        unsigned cycles;
        unsigned byte;
    } reads[] = { { 8, 0 }, { 12, 0 }, { 20, 1 } };

    for (size_t mode = 0; mode < CGB_MODES; mode++) {
        hardware = cgb_modes[mode];

        for (size_t i = 0; i < sizeof(reads) / sizeof(reads[0]); i++) {
            unsigned playing = reads[i].byte;

            start_wave_with_period_6();
            run(reads[i].cycles);
            assert(read(APU_WAVE_RAM_START) == (uint8_t)(0x11 * playing + 1));
            assert(read(APU_WAVE_RAM_START + 9) ==
                   (uint8_t)(0x11 * playing + 1));

            /* A write lands there too. */
            write(APU_WAVE_RAM_START + 7, 0xAB);
            write(APU_NR30_ADDRESS, 0x00);

            for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
                assert(read((uint16_t)(APU_WAVE_RAM_START + byte)) ==
                       (byte == playing ? 0xAB : (uint8_t)(0x11 * byte + 1)));
            }
        }
    }

    hardware = HARDWARE_DMG;
}

/* 10-wave trigger while on: no retrigger damages wave RAM. The two positions
 * are those that do so on a DMG; see test_retrigger_corrupts_wave_ram(). */
static void test_cgb_retrigger_keeps_wave_ram(void)
{
    static const uint8_t positions[] = { 5, 17 };

    for (size_t mode = 0; mode < CGB_MODES; mode++) {
        hardware = cgb_modes[mode];

        for (size_t i = 0; i < sizeof(positions); i++) {
            start_wave_with_period_6();
            apu.channel[2].position = positions[i];
            apu.channel[2].timer = 2;
            write(APU_NR34_ADDRESS, 0x87);

            for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
                assert(apu.wave_ram[byte] == (uint8_t)(0x11 * byte + 1));
            }
        }
    }

    hardware = HARDWARE_DMG;
}

/* 08-len ctr during power and 11-regs after power: powering off clears the
 * length counters, and writes to them are ignored until it is on again. */
static void test_cgb_power_off_clears_the_lengths(void)
{
    static const struct {
        uint16_t length;
        uint16_t dac;
        uint8_t dac_on;
        uint16_t control;
    } channels[] = {
        { APU_NR11_ADDRESS, APU_NR12_ADDRESS, 0xF0, APU_NR14_ADDRESS },
        { APU_NR21_ADDRESS, APU_NR22_ADDRESS, 0xF0, APU_NR24_ADDRESS },
        { APU_NR31_ADDRESS, APU_NR30_ADDRESS, 0x80, APU_NR34_ADDRESS },
        { APU_NR41_ADDRESS, APU_NR42_ADDRESS, 0xF0, APU_NR44_ADDRESS }
    };

    for (size_t mode = 0; mode < CGB_MODES; mode++) {
        hardware = cgb_modes[mode];

        for (unsigned channel = 0; channel < 4; channel++) {
            /* Length 1, once before powering off and once while off. */
            fresh();
            write(channels[channel].length, 0xFF);
            write(APU_NR52_ADDRESS, 0x00);
            write(channels[channel].length, 0xFF);
            assert(apu.channel[channel].length == 0);
            write(APU_NR52_ADDRESS, 0x80);

            /* The trigger finds 0 and so loads the longest. */
            write(channels[channel].dac, channels[channel].dac_on);
            write(channels[channel].control, 0xC0);
            run((channel == 2 ? 2 * 255 : 2 * 63) * FRAME_TICK);
            assert(channel_on(channel));
            run(FRAME_TICK);
            assert(!channel_on(channel));
        }
    }

    hardware = HARDWARE_DMG;
}

/* Wave RAM takes writes while the APU is off, on a CGB too (Pan Docs). */
static void test_cgb_wave_ram_while_off(void)
{
    hardware = HARDWARE_CGB;
    fresh();
    write(APU_NR52_ADDRESS, 0x00);
    write(APU_WAVE_RAM_START + 3, 0xAB);
    assert(read(APU_WAVE_RAM_START + 3) == 0xAB);
    write(APU_NR52_ADDRESS, 0x80);
    assert(read(APU_WAVE_RAM_START + 3) == 0xAB);
    hardware = HARDWARE_DMG;
}

/*
 * PCM12 and PCM34 hold what each channel puts out now, 0 to 15: channels 1 and
 * 3 in the low nibble, 2 and 4 in the high one (Pan Docs, "Audio details").
 */
static void test_pcm_registers(void)
{
    for (size_t mode = 0; mode < CGB_MODES; mode++) {
        hardware = cgb_modes[mode];
        fresh();
        assert(read(APU_PCM12_ADDRESS) == 0x00);
        assert(read(APU_PCM34_ADDRESS) == 0x00);

        /* Duty 3 is 01111110: low in step 0 and high in steps 1 to 6. A step
         * is 4 cycles long at frequency 7FF. */
        write(APU_NR11_ADDRESS, 0xC0);
        write(APU_NR12_ADDRESS, 0xA0);
        write(APU_NR13_ADDRESS, 0xFF);
        write(APU_NR14_ADDRESS, 0x87);
        assert(read(APU_PCM12_ADDRESS) == 0x00);
        run(12);
        assert(read(APU_PCM12_ADDRESS) == 0x0A);
        run(24);                     /* step 7 */
        assert(read(APU_PCM12_ADDRESS) == 0x00);
        run(8);                      /* step 1 again */
        assert(read(APU_PCM12_ADDRESS) == 0x0A);

        /* Channel 2, at the slowest frequency, so that channel 1 can come
         * round to the same step while it stays in step 1. */
        write(APU_NR21_ADDRESS, 0xC0);
        write(APU_NR22_ADDRESS, 0x50);
        write(APU_NR24_ADDRESS, 0x80);
        run(8192 + 8);
        assert(read(APU_PCM12_ADDRESS) == 0x5A);

        /* NR50 and NR51 come after it, and a write does nothing. */
        write(APU_NR50_ADDRESS, 0x00);
        write(APU_NR51_ADDRESS, 0x00);
        write(APU_PCM12_ADDRESS, 0xFF);
        assert(read(APU_PCM12_ADDRESS) == 0x5A);

        /* A channel that is off gives 0. */
        write(APU_NR12_ADDRESS, 0x00);
        assert(read(APU_PCM12_ADDRESS) == 0x50);

        /* The wave channel's samples are C and 3 in turn. The first one it
         * reads is sample 1; at half volume it gives 1. */
        for (unsigned byte = 0; byte < APU_WAVE_RAM_SIZE; byte++) {
            write((uint16_t)(APU_WAVE_RAM_START + byte), 0xC3);
        }

        write(APU_NR30_ADDRESS, 0x80);
        write(APU_NR32_ADDRESS, 0x20);
        write(APU_NR33_ADDRESS, 0xFE);
        write(APU_NR34_ADDRESS, 0x87);      /* 4 cycles a sample */
        run(12);
        assert(read(APU_PCM34_ADDRESS) == 0x03);
        run(4);
        assert(read(APU_PCM34_ADDRESS) == 0x0C);
        write(APU_NR32_ADDRESS, 0x40);
        assert(read(APU_PCM34_ADDRESS) == 0x06);

        /* The noise starts with all ones, which is low, and is high once a 0
         * has come down to bit 0, after 15 shifts of 8 cycles. */
        write(APU_NR42_ADDRESS, 0x70);
        write(APU_NR44_ADDRESS, 0x80);
        assert((read(APU_PCM34_ADDRESS) & 0xF0) == 0x00);
        run(8 * 14);
        assert((read(APU_PCM34_ADDRESS) & 0xF0) == 0x00);
        run(8);
        assert((read(APU_PCM34_ADDRESS) & 0xF0) == 0x70);

        write(APU_NR52_ADDRESS, 0x00);
        assert(read(APU_PCM12_ADDRESS) == 0x00);
        assert(read(APU_PCM34_ADDRESS) == 0x00);
    }

    /* A DMG has neither. */
    hardware = HARDWARE_DMG;
    fresh();
    assert(read(APU_PCM12_ADDRESS) == 0xFF);
    assert(read(APU_PCM34_ADDRESS) == 0xFF);
}

/* The registers of a pulse channel's duty, envelope and trigger. */
typedef struct PulseRegisters {
    uint16_t duty;
    uint16_t envelope;
    uint16_t low;
    uint16_t trigger;
} PulseRegisters;

static const PulseRegisters pulses[2] = {
    { APU_NR11_ADDRESS, APU_NR12_ADDRESS, APU_NR13_ADDRESS, APU_NR14_ADDRESS },
    { APU_NR21_ADDRESS, APU_NR22_ADDRESS, APU_NR23_ADDRESS, APU_NR24_ADDRESS }
};

/* How many M-cycles of `cycles` each pass until the duty step moves. */
static unsigned steps_until_it_moves(unsigned channel, CpuCycles cycles)
{
    uint8_t from = apu.channel[channel].position;
    unsigned steps = 0;

    while (apu.channel[channel].position == from) {
        apu_step(&apu, cycles, 0);
        steps++;
        assert(steps < 10000);
    }

    return steps;
}

/*
 * The first step of a pulse channel is longer than its period, here 64 cycles:
 * by 8 T-cycles if it was off and by 4 if it was playing, less the APU's phase,
 * which is 3 at normal speed. An M-cycle sees it once it has passed.
 */
static void test_pulse_start_is_late(void)
{
    for (unsigned channel = 0; channel < 2; channel++) {
        const PulseRegisters *pulse = &pulses[channel];

        fresh();
        write(pulse->envelope, 0xF0);
        write(pulse->low, 0xF0);
        write(pulse->trigger, 0x87);
        assert(steps_until_it_moves(channel, 4) == 18);     /* 69 cycles */

        /* A trigger does not move the duty step. */
        run(20);
        write(pulse->trigger, 0x87);
        assert(apu.channel[channel].position == 1);
        assert(steps_until_it_moves(channel, 4) == 17);     /* 65 cycles */

        /* One that was stopped starts as late as the first time. */
        write(pulse->envelope, 0x00);
        write(pulse->envelope, 0xF0);
        write(pulse->trigger, 0x87);
        assert(apu.channel[channel].position == 2);
        assert(steps_until_it_moves(channel, 4) == 18);
    }
}

/* In double speed the phase is 0 when the APU is switched on, and every other
 * M-cycle is 2 T-cycles into the APU's 4. */
static void test_pulse_start_in_double_speed(void)
{
    hardware = HARDWARE_CGB;
    speed.doubled = true;

    for (unsigned odd = 0; odd < 2; odd++) {
        fresh();
        assert(apu.phase == 0);
        write(APU_NR12_ADDRESS, 0xF0);
        write(APU_NR13_ADDRESS, 0xF0);

        for (unsigned i = 0; i < 4 + odd; i++) {
            apu_step(&apu, 2, 0);
        }

        write(APU_NR14_ADDRESS, 0x87);
        assert(steps_until_it_moves(0, 2) == (odd ? 35 : 36));
    }

    speed.doubled = false;
    hardware = HARDWARE_DMG;
}

/* The step a channel starts in from off puts out 0, whatever the waveform has
 * there; a trigger while it plays silences nothing. */
static void test_first_pulse_step_is_silent(void)
{
    hardware = HARDWARE_CGB;

    for (unsigned channel = 0; channel < 2; channel++) {
        const PulseRegisters *pulse = &pulses[channel];
        uint8_t high = channel == 0 ? 0x0F : 0xF0;

        fresh();
        write(pulse->duty, 0x80);       /* 10000111 from step 0 on */
        write(pulse->envelope, 0xF0);
        write(pulse->low, 0xF0);
        write(pulse->trigger, 0x87);
        assert(read(APU_PCM12_ADDRESS) == 0x00);

        /* Still in that step, and still silent, after another trigger. */
        run(32);
        write(pulse->trigger, 0x87);
        assert(read(APU_PCM12_ADDRESS) == 0x00);

        /* Its next high step. */
        while (read(APU_PCM12_ADDRESS) == 0x00) {
            run(4);
        }

        assert(read(APU_PCM12_ADDRESS) == high);
        write(pulse->trigger, 0x87);
        assert(read(APU_PCM12_ADDRESS) == high);

        /* In the same high step, but from off. */
        write(pulse->envelope, 0x00);
        write(pulse->envelope, 0xF0);
        write(pulse->trigger, 0x87);
        assert(read(APU_PCM12_ADDRESS) == 0x00);
        (void)steps_until_it_moves(channel, 4);
        assert(read(APU_PCM12_ADDRESS) == high);
    }

    hardware = HARDWARE_DMG;
}

/* What the mixer puts out for a pulse channel, alone and at full volume, while
 * its waveform is high. */
enum { PULSE_HIGH = 15 * 8 };

/*
 * The waveform is read as the duty step moves, so a new duty waits for the next
 * step, even if the envelope is written and the channel triggered meanwhile
 * (gambatte's ch1_duty0_to_duty3_pos3 ROMs, for both consoles).
 */
static void test_duty_waits_for_the_next_step(void)
{
    static const HardwareMode consoles[] = { HARDWARE_DMG, HARDWARE_CGB };

    for (size_t console = 0; console < 2; console++) {
        hardware = consoles[console];

        for (unsigned channel = 0; channel < 2; channel++) {
            const PulseRegisters *pulse = &pulses[channel];

            fresh();
            write(APU_NR50_ADDRESS, 0x77);
            write(APU_NR51_ADDRESS, (uint8_t)(0x11 << channel));
            write(pulse->duty, 0x00);       /* 00000001 from step 0 on */
            write(pulse->envelope, 0xF0);
            write(pulse->low, 0xF0);
            write(pulse->trigger, 0x87);

            for (unsigned step = 0; step < 3; step++) {
                (void)steps_until_it_moves(channel, 4);
            }

            /* Step 3 is low, and high in the new waveform. */
            write(pulse->duty, 0xC0);       /* 01111110 */
            assert(apu_mix(&apu).left == -PULSE_HIGH);
            write(pulse->envelope, 0xF8);
            assert(apu_mix(&apu).left == -PULSE_HIGH);
            write(pulse->trigger, 0x87);
            assert(apu_mix(&apu).left == -PULSE_HIGH);
            (void)steps_until_it_moves(channel, 4);
            assert(apu_mix(&apu).left == PULSE_HIGH);

            /* And the other way round. */
            write(pulse->duty, 0x00);
            write(pulse->trigger, 0x87);
            assert(apu_mix(&apu).left == PULSE_HIGH);
            (void)steps_until_it_moves(channel, 4);
            assert(apu_mix(&apu).left == -PULSE_HIGH);
        }
    }

    hardware = HARDWARE_DMG;
}

/* The way back to normal speed costs the APU a T-cycle: the phase falls by one
 * and what a channel that plays waits for comes one later. The way to double
 * speed moves neither. */
static void test_speed_switch_moves_the_phase(void)
{
    hardware = HARDWARE_CGB;
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR14_ADDRESS, 0x80);

    int32_t left = apu.channel[0].timer;

    assert(apu.phase == 3);

    for (unsigned back = 1; back <= 4; back++) {
        uint8_t before = apu.phase;

        speed.doubled = true;
        apu_switch_speed(&apu, 0);
        assert(apu.phase == before);
        assert(apu.channel[0].timer == left + (int32_t)back - 1);

        speed.doubled = false;
        apu_switch_speed(&apu, 0);
        assert(apu.phase == (7 - back) % 4);
        assert(apu.channel[0].timer == left + (int32_t)back);
        assert(apu.channel[1].timer == 0);      /* it is off */
    }

    hardware = HARDWARE_DMG;
}

/* The channels take any step: 2 T-cycles is an M-cycle of a CGB in double
 * speed. The first fetch, at cycle 12, is met at the end of the 6th step. */
static void test_steps_of_2(void)
{
    start_wave_with_period_6();

    for (unsigned i = 0; i < 5; i++) {
        apu_step(&apu, 2, 0);
    }

    assert(read(APU_WAVE_RAM_START) == 0xFF);
    apu_step(&apu, 2, 0);
    assert(read(APU_WAVE_RAM_START) == 0x01);
    apu_step(&apu, 2, 0);
    assert(read(APU_WAVE_RAM_START) == 0xFF);

    /* The one at 18, which steps of 4 pass by, reads sample 2. */
    apu_step(&apu, 2, 0);
    apu_step(&apu, 2, 0);
    assert(read(APU_WAVE_RAM_START) == 0x12);
}

int main(void)
{
    test_registers_after_the_boot_rom();
    test_read_masks();
    test_power();
    test_wave_ram();
    test_status_and_dac();
    test_length_counter();
    test_sweep_overflow_on_trigger();
    test_noise_lfsr();
    test_sweep_runs_on_steps_2_and_6();
    test_sweep_overflow_is_late();
    test_trigger_holds_the_sweep();
    test_trigger_before_an_envelope_step();
    test_envelope_write_changes_the_volume();
    test_envelope_write_after_it_stopped();
    test_envelope_period_written_over_0();
    test_length_reload_on_trigger();
    test_length_counters_survive_power_off();
    test_divider_reset_clocks_the_sequencer();
    test_only_counter_bit_12_clocks_the_sequencer();
    test_noise_period();
    test_wave_ram_while_playing();
    test_length_enable_extra_clock();
    test_sweep_negate();
    test_retrigger_corrupts_wave_ram();
    test_pulse_length_reload_on_trigger();
    test_power_on_restarts_the_sequencer();
    test_first_tick_is_skipped();
    test_length_quirk_before_the_skipped_tick();
    test_wave_fetch_timing();
    test_steps_of_2();
    test_cgb_wave_ram_while_playing();
    test_cgb_retrigger_keeps_wave_ram();
    test_cgb_power_off_clears_the_lengths();
    test_cgb_wave_ram_while_off();
    test_pcm_registers();
    test_pulse_start_is_late();
    test_pulse_start_in_double_speed();
    test_first_pulse_step_is_silent();
    test_duty_waits_for_the_next_step();
    test_speed_switch_moves_the_phase();

    printf("APU tests passed!\n");

    return 0;
}
