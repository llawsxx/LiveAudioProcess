#include "peak_normalizer.h"

#include <math.h>
#include <stdint.h>
#include <string.h>

static float finite_parameter(float value, float fallback, float minimum, float maximum) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    if ((bits & 0x7f800000u) == 0x7f800000u) return fallback;
    return fminf(fmaxf(value, minimum), maximum);
}

void peak_normalizer_init(PeakNormalizer *state, int rate, double initial_gain) {
    memset(state, 0, sizeof(*state));
    if (rate < 1) rate = 48000;
    state->rate = rate;
    state->block_frames = (rate + 5) / 10;
    if (state->block_frames < 1) state->block_frames = 1;
    state->gain = state->desired_gain = fmax(initial_gain, .001);
    peak_normalizer_configure(state, -1.5f, -1.f, 1000.f, 0, 24.f, 10000.f, 10000.f);
    state->gain = state->desired_gain = fmin(state->gain, state->maximum_gain);
}

void peak_normalizer_configure(PeakNormalizer *state, float target_db,
                               float ceiling_db, float update_ms, int boost_only, float max_boost_db,
                               float gain_increase_ms, float gain_decrease_ms) {
    target_db = finite_parameter(target_db, -1.5f, -30.f, 0.f);
    ceiling_db = finite_parameter(ceiling_db, -1.f, -9.f, 0.f);
    update_ms = finite_parameter(update_ms, 1000.f, 100.f, 3000.f);
    max_boost_db = finite_parameter(max_boost_db, 24.f, 0.f, 60.f);
    gain_increase_ms = finite_parameter(gain_increase_ms, 10000.f, 1.f, 30000.f);
    gain_decrease_ms = finite_parameter(gain_decrease_ms, 10000.f, 1.f, 30000.f);
    state->attack_coefficient = 1.0 - exp(-1000.0 / ((double)state->rate * gain_decrease_ms));
    state->release_coefficient = 1.0 - exp(-1000.0 / ((double)state->rate * gain_increase_ms));
    state->maximum_gain = pow(10.0, max_boost_db / 20.0);
    state->desired_gain = fmin(state->desired_gain, state->maximum_gain);
    state->target = pow(10.0, fmin(target_db, ceiling_db) / 20.0);
    state->update_interval = (int)(update_ms / 100.f + .5f);
    state->boost_only = boost_only != 0;
    if (state->boost_only) {
        state->gain = fmax(state->gain, 1.0);
        state->desired_gain = fmax(state->desired_gain, 1.0);
    }
}

double peak_normalizer_process(PeakNormalizer *state, float left, float right) {
    double peak = fmax(fabs((double)left), fabs((double)right));
    state->block_peak = fmax(state->block_peak, peak);
    if (++state->block_count >= state->block_frames) {
        double current_peak = state->block_peak;
        state->peaks[state->position] = current_peak;
        state->position = (state->position + 1) % PEAK_NORMALIZER_BLOCKS;
        state->block_count = 0;
        state->block_peak = 0.0;
        int update_due = ++state->update_count >= state->update_interval;
        if (update_due) state->update_count = 0;
        if (current_peak < .001) {
            state->desired_gain = fmin(state->desired_gain, state->gain);
        } else if (update_due) {
            double recent_peak = 0.0;
            for (int index = 0; index < PEAK_NORMALIZER_BLOCKS; ++index)
                recent_peak = fmax(recent_peak, state->peaks[index]);
            double minimum_gain = state->boost_only ? 1.0 : .001;
            state->desired_gain = fmin(fmax(state->target / recent_peak,
                                            minimum_gain), state->maximum_gain);
        }
    }
    double coefficient = state->desired_gain < state->gain
            ? state->attack_coefficient : state->release_coefficient;
    state->gain += (state->desired_gain - state->gain) * coefficient;
    return state->gain;
}

void peak_normalization_init(PeakNormalization *state, int rate) {
    if (rate < 1) rate = 48000;
    state->rate = rate;
    state->active = state->boost_only = 0;
    state->output_base_gain = state->output_protection_gain = 1.f;
    state->ceiling = pow(10.0, -1.0 / 20.0);
    peak_normalizer_init(&state->normalizer, rate, 1.0);
    loudness_peak_reset(&state->lookahead, (rate * 5 + 500) / 1000);
    state->lookahead.release_coeff = 1.0 - exp(-1.0 / ((double)rate * .100));
}

void peak_normalization_prepare(PeakNormalization *state, int rate, int enabled,
                                const float values[PEAK_NORMALIZATION_PARAMETER_COUNT]) {
    if (rate < 1) rate = 48000;
    if (state->rate != rate || (!enabled && state->active))
        peak_normalization_init(state, rate);
    state->active = enabled != 0;
    if (!state->active) return;
    float ceiling_db = finite_parameter(values[1], -1.f, -9.f, 0.f);
    float lookahead_ms = finite_parameter(values[3], 5.f, 5.f, 50.f);
    int delay = (int)(lookahead_ms * (float)rate / 1000.f + .5f);
    if (delay >= LOUDNESS_LOOKAHEAD_CAPACITY) delay = LOUDNESS_LOOKAHEAD_CAPACITY - 1;
    if (delay < 1) delay = 1;
    if (delay != state->lookahead.delay_frames) {
        loudness_peak_reset(&state->lookahead, delay);
        state->output_base_gain = state->output_protection_gain = 1.f;
    }
    state->boost_only = values[2] >= .5f;
    state->ceiling = pow(10.0, ceiling_db / 20.0);
    peak_normalizer_configure(&state->normalizer, values[0], ceiling_db,
                              values[4], state->boost_only, values[5], values[6], values[7]);
}

void peak_normalization_process(PeakNormalization *state, float *left, float *right) {
    if (!state->active) return;
    double gain = peak_normalizer_process(&state->normalizer, *left, *right);
    float applied_gain;
    loudness_peak_process(&state->lookahead, left, right, gain,
                          state->ceiling, state->boost_only, &applied_gain);
    float base_gain = state->lookahead.base_gain[state->lookahead.position];
    state->output_base_gain = base_gain;
    state->output_protection_gain = base_gain > 0.f
            ? fminf(fmaxf(applied_gain / base_gain, 0.f), 1.f) : 1.f;
}
