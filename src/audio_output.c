#include <audio_output.h>

#include <string.h>

enum {
    CLOCK_HZ = 4194304,
    SAMPLE_FULL_SCALE = 32767
};

void audio_output_init(AudioOutput *output, const Apu *apu)
{
    memset(output, 0, sizeof(*output));
    output->apu = apu;
}

void audio_output_reset(AudioOutput *output)
{
    output->phase_x256 = 0;
    output->accumulated_left = 0;
    output->accumulated_right = 0;
    output->head = 0;
    output->count = 0;
}

void audio_output_set_rate(AudioOutput *output, unsigned rate)
{
    if (rate > CLOCK_HZ) {
        rate = CLOCK_HZ;
    }

    output->rate = rate;
    output->cycles_per_frame_x256 =
        rate == 0 ? 0 : (uint32_t)(((uint64_t)CLOCK_HZ * 256) / rate);
    audio_output_reset(output);
}

static int16_t scale_sample(int64_t accumulated, uint32_t cycles_x256)
{
    return (int16_t)(accumulated * SAMPLE_FULL_SCALE /
                     ((int64_t)APU_MIX_FULL_SCALE * cycles_x256));
}

static void push_frame(AudioOutput *output)
{
    size_t index;

    if (output->count < AUDIO_OUTPUT_BUFFER_FRAMES) {
        index = (output->head + output->count) % AUDIO_OUTPUT_BUFFER_FRAMES;
        output->count++;
    } else {
        /* Full: drop the oldest frame. */
        index = output->head;
        output->head = (output->head + 1) % AUDIO_OUTPUT_BUFFER_FRAMES;
    }

    output->samples[2 * index] = scale_sample(output->accumulated_left,
                                              output->cycles_per_frame_x256);
    output->samples[2 * index + 1] = scale_sample(
        output->accumulated_right, output->cycles_per_frame_x256);
    output->accumulated_left = 0;
    output->accumulated_right = 0;
    output->phase_x256 = 0;
}

void audio_output_step(AudioOutput *output, CpuCycles cycles)
{
    if (output->rate == 0) {
        return;
    }

    ApuMix mix = apu_mix(output->apu);
    uint64_t remaining = (uint64_t)cycles * 256;

    while (remaining > 0) {
        uint32_t needed = output->cycles_per_frame_x256 - output->phase_x256;
        uint32_t chunk = remaining < needed ? (uint32_t)remaining : needed;

        output->accumulated_left += (int64_t)mix.left * chunk;
        output->accumulated_right += (int64_t)mix.right * chunk;
        output->phase_x256 += chunk;
        remaining -= chunk;

        if (output->phase_x256 == output->cycles_per_frame_x256) {
            push_frame(output);
        }
    }
}

size_t audio_output_take(AudioOutput *output, int16_t *out, size_t max_frames)
{
    size_t frames = output->count < max_frames ? output->count : max_frames;

    for (size_t i = 0; i < frames; i++) {
        size_t index = (output->head + i) % AUDIO_OUTPUT_BUFFER_FRAMES;

        out[2 * i] = output->samples[2 * index];
        out[2 * i + 1] = output->samples[2 * index + 1];
    }

    output->head = (output->head + frames) % AUDIO_OUTPUT_BUFFER_FRAMES;
    output->count -= frames;

    return frames;
}
