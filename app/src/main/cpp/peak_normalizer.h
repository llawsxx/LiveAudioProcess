#ifndef AUDIOPROCESS_PEAK_NORMALIZER_H
#define AUDIOPROCESS_PEAK_NORMALIZER_H

#include "loudness_peak.h"

#define PEAK_NORMALIZER_BLOCKS 10
#define PEAK_NORMALIZATION_PARAMETER_COUNT 8

typedef struct {
    double peaks[PEAK_NORMALIZER_BLOCKS];
    double block_peak, gain, desired_gain, target, maximum_gain;
    double attack_coefficient, release_coefficient;
    int rate, block_frames, block_count, position;
    int update_count, update_interval, boost_only;
} PeakNormalizer;

void peak_normalizer_init(PeakNormalizer *state, int rate, double initial_gain);
void peak_normalizer_configure(PeakNormalizer *state, float target_db,
                               float ceiling_db, float update_ms, int boost_only, float max_boost_db,
                               float gain_increase_ms, float gain_decrease_ms);
double peak_normalizer_process(PeakNormalizer *state, float left, float right);

typedef struct {
    PeakNormalizer normalizer;
    LoudnessPeakLookahead lookahead;
    int rate, active, boost_only;
    double ceiling;
    float output_base_gain, output_protection_gain;
} PeakNormalization;

void peak_normalization_init(PeakNormalization *state, int rate);
void peak_normalization_prepare(PeakNormalization *state, int rate, int enabled,
                                const float values[PEAK_NORMALIZATION_PARAMETER_COUNT]);
void peak_normalization_process(PeakNormalization *state, float *left, float *right);

#endif
