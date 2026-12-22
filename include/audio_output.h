#ifndef AUDIO_OUTPUT_H
#define AUDIO_OUTPUT_H

#include <stddef.h>
#include <stdint.h>

#include <apu.h>
#include <cycles.h>

enum {
    /* Room for about 0.17 s of audio at 48 kHz before the oldest is lost. */
    AUDIO_OUTPUT_BUFFER_FRAMES = 8192
};

typedef struct AudioOutput {
    const Apu *apu;

    unsigned rate;              /* frames per second; 0 means no output */
    uint32_t cycles_per_frame_x256;

    /* The frame being averaged. */
    uint32_t phase_x256;
    int64_t accumulated_left;   /* mixer output times x256 cycles so far */
    int64_t accumulated_right;

    /* Finished frames, interleaved left, right. */
    int16_t samples[AUDIO_OUTPUT_BUFFER_FRAMES * 2];
    size_t head;                /* next frame to read */
    size_t count;               /* frames waiting */
} AudioOutput;

/*
 * The host's side of the sound: resamples the APU's mix to the rate a front
 * end asks for and queues the frames until it takes them. None of this is in
 * the Game Boy, so the APU does not know about it.
 *
 * All it uses of the APU is apu_mix(), and it calls that itself rather than
 * being handed the mix, so that with a rate of 0 nothing is mixed and the
 * caller has no rate to check.
 */

/* Rate 0 and an empty queue, listening to `apu`. */
void audio_output_init(AudioOutput *output, const Apu *apu);

/* Drops the queued frames and the one in progress, and keeps the rate. */
void audio_output_reset(AudioOutput *output);

/*
 * Produces `rate` stereo frames a second, at most one a T-cycle. A rate of 0,
 * the default, produces nothing. Setting the rate, even to the same value,
 * also resets the output.
 */
void audio_output_set_rate(AudioOutput *output, unsigned rate);

/*
 * Adds `cycles` T-cycles of the APU's mix as it is now, so this comes before
 * the apu_step() for the same cycles. Each frame is the average of the mix
 * over 4194304 / rate T-cycles. If the queue is full the oldest frame is
 * dropped.
 */
void audio_output_step(AudioOutput *output, CpuCycles cycles);

/*
 * Moves up to `max_frames` interleaved left, right frames into `out` and
 * returns how many it moved.
 */
size_t audio_output_take(AudioOutput *output, int16_t *out, size_t max_frames);

#endif
