/*
 * The audio output through the audio_output.h interface, listening to a real
 * APU: the sound of the channels (duty patterns, envelope, wave volume),
 * panning, NR50 and the DAC scale, and the resampling and the queue. Expected
 * values come from documented hardware behaviour and the sample rate.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include <apu.h>
#include <audio_output.h>
#include <timer.h>

enum {
    /* One output frame is 16 T-cycles, an exact 4 M-cycles. */
    SAMPLE_RATE = 262144,
    CYCLES_PER_SAMPLE = 16,

    /* The frame sequencer ticks every 8192 T-cycles of the system counter. */
    FRAME_TICK = 8192
};

static const HardwareMode hardware = HARDWARE_DMG;
static const SpeedSwitch speed;
static Apu apu;
static AudioOutput output;

/* The frame sequencer is clocked from the system counter. */
static Timer timer;
static InterruptRegisters timer_interrupts;

/* Each M-cycle in the Emulator's order: the output takes the mix before the
 * APU moves on. */
static void run(unsigned cycles)
{
    assert(cycles % 4 == 0);

    for (unsigned done = 0; done < cycles; done += 4) {
        timer_step(&timer, 4);
        audio_output_step(&output, 4);
        apu_step(&apu, 4, timer_take_falling_edges(&timer));
    }
}

static void write(uint16_t address, uint8_t value)
{
    apu_write(&apu, address, value, 0);
}

/* A powered-off and on APU with every register at 0 and the frame
 * sequencer at step 0, a counter that starts a tick from zero, and an output
 * with no rate. */
static void fresh(void)
{
    apu_init(&apu, &hardware, &speed);
    audio_output_init(&output, &apu);
    interrupts_init(&timer_interrupts);
    timer_init(&timer, &timer_interrupts);
    timer.divider = 0;
    write(APU_NR52_ADDRESS, 0x00);
    write(APU_NR52_ADDRESS, 0x80);
}

/* Collects `frames` stereo frames, running the APU for them. */
static void collect(int16_t *left, int16_t *right, size_t frames)
{
    run((unsigned)(frames * CYCLES_PER_SAMPLE));

    int16_t buffer[2 * 2048];

    assert(frames <= 2048);
    assert(audio_output_take(&output, buffer, frames) == frames);

    for (size_t i = 0; i < frames; i++) {
        left[i] = buffer[2 * i];
        right[i] = buffer[2 * i + 1];
    }
}

static bool near(int actual, int expected)
{
    return abs(actual - expected) <= 4;
}

static int mean(const int16_t *samples, size_t count)
{
    long total = 0;

    for (size_t i = 0; i < count; i++) {
        total += samples[i];
    }

    return (int)(total / (long)count);
}

/*
 * A channel's output is its DAC: digital 0-15 maps to -1..+1, and the mix of
 * the four channels is divided by 4 and scaled by NR50, then by 32767. So a
 * single channel at digital 15 on both sides at full volume is +8191, and at
 * digital 0 it is -8191.
 */
static void test_pulse_output(void)
{
    static int16_t left[2048];
    static int16_t right[2048];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR51_ADDRESS, 0x22);   /* channel 2, both sides */
    write(APU_NR21_ADDRESS, 0x80);   /* duty 2: 10000111, 50% */
    write(APU_NR22_ADDRESS, 0xF0);   /* volume 15, no envelope */
    write(APU_NR23_ADDRESS, 0xC0);
    /* The first step ends 264 cycles after the trigger, the first M-cycle in
     * which its 261 have passed. That is halfway into a frame of 16 cycles, so
     * go on by half a frame to have the edges fall between two. */
    run(8);
    write(APU_NR24_ADDRESS, 0x87);   /* frequency 0x7C0: 256 cycles a step */

    /* Skip the first cycle, then look at the runs: one duty cycle is 2048
     * cycles = 128 frames, high for 64 (3 steps + 1 step wrapping round)
     * and low for 64. */
    collect(left, right, 256);
    collect(left, right, 512);

    unsigned run_length = 0;
    int level = 0;
    unsigned high_runs = 0;
    unsigned low_runs = 0;

    for (size_t i = 0; i < 512; i++) {
        int now = left[i] > 0 ? 1 : -1;

        if (now == level) {
            run_length++;
            continue;
        }

        /* A complete run between two transitions. */
        if (level != 0 && i > 128) {
            assert(run_length == 64);

            if (level > 0) {
                high_runs++;
            } else {
                low_runs++;
            }
        }

        level = now;
        run_length = 1;
    }

    assert(high_runs >= 2 && low_runs >= 2);

    /* The two levels, and the same on the right. */
    int high = 0;
    int low = 0;

    for (size_t i = 0; i < 512; i++) {
        assert(left[i] == right[i]);

        if (left[i] > 0) {
            high = left[i];
        } else {
            low = left[i];
        }
    }

    assert(near(high, 8191));
    assert(near(low, -8191));

    /* Back to where a frame begins, so that the writes below are not in one. */
    run(8);
    assert(audio_output_take(&output, left, 1) == 1);

    /* Panning: channel 2 on the left only. */
    write(APU_NR51_ADDRESS, 0x20);
    collect(left, right, 256);
    for (size_t i = 0; i < 256; i++) {
        assert(right[i] == 0);
        assert(near(abs(left[i]), 8191));
    }

    /* NR50: left volume 3 is 4/8, right volume 1 is 2/8. */
    write(APU_NR51_ADDRESS, 0x22);
    write(APU_NR50_ADDRESS, 0x31);
    collect(left, right, 256);
    for (size_t i = 0; i < 256; i++) {
        assert(near(abs(left[i]), 8191 / 2));
        assert(near(abs(right[i]), 8191 / 4));
    }

    /* Volume 8: digital 8 is (8 / 7.5 - 1) = +0.0667 of 8191, so 546. */
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR22_ADDRESS, 0x80);
    write(APU_NR24_ADDRESS, 0x87);
    collect(left, right, 512);
    int volume_8 = 0;

    for (size_t i = 0; i < 512; i++) {
        if (left[i] > volume_8) {
            volume_8 = left[i];
        }
    }

    assert(near(volume_8, 546));
}

/* The envelope changes the volume once every `period` 64 Hz steps. */
static void test_envelope(void)
{
    static int16_t left[2048];
    static int16_t right[2048];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR51_ADDRESS, 0x22);
    write(APU_NR21_ADDRESS, 0x80);
    write(APU_NR22_ADDRESS, 0xF1);   /* volume 15, decreasing, period 1 */
    write(APU_NR23_ADDRESS, 0xC0);
    write(APU_NR24_ADDRESS, 0x87);

    /* The envelope is clocked on step 7, the 8th tick of the sequencer, at
     * 8 * 8192 cycles. Look at the 4096 cycles before it and after it. */
    run(7 * FRAME_TICK + FRAME_TICK / 2);
    audio_output_set_rate(&output, SAMPLE_RATE);   /* drop what has queued */
    collect(left, right, 256);

    int before = 0;

    for (size_t i = 0; i < 256; i++) {
        if (left[i] > before) {
            before = left[i];
        }
    }

    assert(near(before, 8191));

    run(4096);
    collect(left, right, 256);

    int after = 0;

    for (size_t i = 0; i < 256; i++) {
        if (left[i] > after) {
            after = left[i];
        }
    }

    /* Digital 14: (14 / 7.5 - 1) / 4 * 32767 = 7099. */
    assert(near(after, 7099));
}

static void test_wave_output(void)
{
    static int16_t left[2048];
    static int16_t right[2048];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);

    /* Sample 0 is 15 and the other 31 are 0. */
    write(APU_WAVE_RAM_START, 0xF0);
    for (unsigned i = 1; i < APU_WAVE_RAM_SIZE; i++) {
        write((uint16_t)(APU_WAVE_RAM_START + i), 0x00);
    }

    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR51_ADDRESS, 0x44);   /* channel 3, both sides */
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR32_ADDRESS, 0x20);   /* 100% */
    write(APU_NR33_ADDRESS, 0x80);
    write(APU_NR34_ADDRESS, 0x87);   /* frequency 0x780: 256 cycles a sample */

    /*
     * Over two whole periods (1024 frames) the mean does not depend on
     * where the window starts. One step in 32 at the sample's level and 31
     * at digital 0 (-8191.75): 100% is (8191.75 - 31 * 8191.75) / 32.
     */
    collect(left, right, 1024);
    collect(left, right, 1024);
    assert(near(mean(left, 1024), -7680));

    /* 50%: digital 7 is -1/15 of full scale, -546. 25%: digital 3 is -9/15,
     * -4915. */
    write(APU_NR32_ADDRESS, 0x40);
    write(APU_NR34_ADDRESS, 0x87);
    collect(left, right, 1024);
    collect(left, right, 1024);
    assert(near(mean(left, 1024), -7953));

    write(APU_NR32_ADDRESS, 0x60);
    write(APU_NR34_ADDRESS, 0x87);
    collect(left, right, 1024);
    collect(left, right, 1024);
    assert(near(mean(left, 1024), -8089));

    /* Volume code 0 mutes it: digital 0 throughout. */
    write(APU_NR32_ADDRESS, 0x00);
    write(APU_NR34_ADDRESS, 0x87);
    collect(left, right, 1024);
    collect(left, right, 1024);

    for (size_t i = 0; i < 1024; i++) {
        assert(near(left[i], -8191));
    }
}

static void test_sample_buffer(void)
{
    /* No rate, no samples. */
    fresh();
    write(APU_NR12_ADDRESS, 0xF0);
    write(APU_NR14_ADDRESS, 0x80);
    run(10000);

    int16_t out[16];

    assert(audio_output_take(&output, out, 8) == 0);

    /* With a rate, a frame every 16 cycles. */
    audio_output_set_rate(&output, SAMPLE_RATE);
    run(16 * 10);
    assert(audio_output_take(&output, out, 4) == 4);
    assert(audio_output_take(&output, out, 8) == 6);
    assert(audio_output_take(&output, out, 8) == 0);

    /* Turning it off clears what is queued. */
    run(16 * 5);
    audio_output_set_rate(&output, 0);
    assert(audio_output_take(&output, out, 8) == 0);

    /* A full buffer drops the oldest frames. */
    audio_output_set_rate(&output, SAMPLE_RATE);
    run(16 * (AUDIO_OUTPUT_BUFFER_FRAMES + 100));
    assert(output.count == AUDIO_OUTPUT_BUFFER_FRAMES);

    /* A rate that is not a divisor of the clock still averages evenly:
     * 48000 Hz is 87.38 cycles a frame, so 1 second gives 48000 frames
     * give or take one. */
    audio_output_set_rate(&output, 48000);
    size_t produced = 0;

    for (unsigned i = 0; i < 4194304 / 4096; i++) {
        run(4096);
        int16_t scratch[128];
        produced += audio_output_take(&output, scratch, 128);
    }

    assert(produced >= 48000 - 2 && produced <= 48000 + 2);
}

/* A full buffer drops the oldest frames and keeps the order of the rest. */
static void test_full_buffer_keeps_the_newest(void)
{
    static int16_t out[2 * 4096];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);
    write(APU_NR22_ADDRESS, 0x08);   /* DAC on, nothing playing: digital 0 */
    write(APU_NR51_ADDRESS, 0x22);

    /* Quiet at 1/8 volume, then at full volume. 10000 frames in all, so
     * 1808 are lost and 3192 quiet ones remain. */
    write(APU_NR50_ADDRESS, 0x00);
    run(5000 * CYCLES_PER_SAMPLE);
    write(APU_NR50_ADDRESS, 0x77);
    run(5000 * CYCLES_PER_SAMPLE);
    assert(output.count == AUDIO_OUTPUT_BUFFER_FRAMES);

    assert(audio_output_take(&output, out, 4096) == 4096);
    assert(near(out[0], -1023));
    assert(near(out[2 * 3191], -1023));
    assert(near(out[2 * 3192], -8191));

    assert(audio_output_take(&output, out, 4096) == 4096);
    assert(near(out[2 * 4095], -8191));
    assert(audio_output_take(&output, out, 4096) == 0);
}

/* An envelope period of 0 holds the volume. */
static void test_envelope_period_0_holds(void)
{
    static int16_t left[2048];
    static int16_t right[2048];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR51_ADDRESS, 0x22);
    write(APU_NR21_ADDRESS, 0x80);
    write(APU_NR22_ADDRESS, 0xF0);   /* volume 15, period 0 */
    write(APU_NR23_ADDRESS, 0xC0);
    write(APU_NR24_ADDRESS, 0x87);
    run(70 * FRAME_TICK);            /* past eight envelope clocks */
    audio_output_set_rate(&output, SAMPLE_RATE);
    collect(left, right, 256);

    int peak = 0;

    for (size_t i = 0; i < 256; i++) {
        if (left[i] > peak) {
            peak = left[i];
        }
    }

    assert(near(peak, 8191));
}

/* Over whole duty cycles the mean is the fraction high: with levels of
 * +/-8191, 1/8 high is (1 - 7) / 8 of that, and so on. A 128-frame window is
 * exactly one cycle wherever it starts. */
static void test_duty_cycles(void)
{
    static const struct {
        uint8_t nr21;
        int mean;
    } cases[] = {
        { 0x00, -6144 },    /* 12.5% */
        { 0x40, -4096 },    /* 25% */
        { 0x80, 0 },        /* 50% */
        { 0xC0, 4096 }      /* 75% */
    };
    static int16_t left[2048];
    static int16_t right[2048];

    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        fresh();
        audio_output_set_rate(&output, SAMPLE_RATE);
        write(APU_NR50_ADDRESS, 0x77);
        write(APU_NR51_ADDRESS, 0x22);
        write(APU_NR21_ADDRESS, cases[i].nr21);
        write(APU_NR22_ADDRESS, 0xF0);
        write(APU_NR23_ADDRESS, 0xC0);
        write(APU_NR24_ADDRESS, 0x87);
        collect(left, right, 256);
        collect(left, right, 512);
        assert(near(mean(left, 512), cases[i].mean));
    }
}

/* A channel whose DAC is off adds nothing to the mix, not even its idle
 * level. */
static void test_dac_off_is_silent(void)
{
    static int16_t left[2048];
    static int16_t right[2048];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR51_ADDRESS, 0xFF);
    write(APU_NR12_ADDRESS, 0x00);
    write(APU_NR22_ADDRESS, 0x00);
    write(APU_NR30_ADDRESS, 0x00);
    write(APU_NR42_ADDRESS, 0x00);
    collect(left, right, 64);

    for (size_t i = 0; i < 64; i++) {
        assert(left[i] == 0);
        assert(right[i] == 0);
    }
}

/* The mix as the APU gives it, before any resampling: a channel at digital 0
 * is -15, times NR50's 1-8. It is what a register write leaves, at once. */
static void test_mix_follows_the_registers(void)
{
    fresh();
    write(APU_NR22_ADDRESS, 0x08);   /* DAC on, nothing playing: digital 0 */
    write(APU_NR50_ADDRESS, 0x70);   /* left volume 8, right volume 1 */
    write(APU_NR51_ADDRESS, 0x22);

    ApuMix mix = apu_mix(&apu);

    assert(mix.left == -15 * 8);
    assert(mix.right == -15);

    write(APU_NR51_ADDRESS, 0x02);   /* right only */
    mix = apu_mix(&apu);
    assert(mix.left == 0);
    assert(mix.right == -15);

    /* All four DACs at the lowest level are the full scale. */
    write(APU_NR12_ADDRESS, 0x08);
    write(APU_NR30_ADDRESS, 0x80);
    write(APU_NR42_ADDRESS, 0x08);
    write(APU_NR50_ADDRESS, 0x77);
    write(APU_NR51_ADDRESS, 0xFF);
    mix = apu_mix(&apu);
    assert(mix.left == -APU_MIX_FULL_SCALE);
    assert(mix.right == -APU_MIX_FULL_SCALE);
}

/* A reset drops the queue and the frame in progress and keeps the rate. */
static void test_reset_keeps_the_rate(void)
{
    int16_t out[16];

    fresh();
    audio_output_set_rate(&output, SAMPLE_RATE);
    run(3 * CYCLES_PER_SAMPLE + 12);   /* 4 cycles short of a frame */
    audio_output_reset(&output);
    assert(audio_output_take(&output, out, 8) == 0);

    run(CYCLES_PER_SAMPLE - 4);
    assert(audio_output_take(&output, out, 8) == 0);
    run(4);
    assert(audio_output_take(&output, out, 8) == 1);
}

int main(void)
{
    test_pulse_output();
    test_envelope();
    test_wave_output();
    test_sample_buffer();
    test_full_buffer_keeps_the_newest();
    test_envelope_period_0_holds();
    test_duty_cycles();
    test_dac_off_is_silent();
    test_mix_follows_the_registers();
    test_reset_keeps_the_rate();

    printf("Audio output tests passed!\n");

    return 0;
}
