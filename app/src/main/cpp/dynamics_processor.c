#include "dynamics_processor.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static int finite_value(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return (bits & 0x7f800000u) != 0x7f800000u;
}

DynamicsBank *dynamics_bank_create(size_t count, int enabled) {
    if (count < 2 || count > (SIZE_MAX - sizeof(DynamicsBank)) / sizeof(DynamicsPoint)) return NULL;
    DynamicsBank *bank = calloc(1, sizeof(DynamicsBank) + count * sizeof(DynamicsPoint));
    if (bank) {
        bank->count = count;
        bank->enabled = enabled;
        bank->attack_ms = 10.f;
        bank->release_ms = 120.f;
    }
    return bank;
}

int dynamics_bank_design(DynamicsBank *bank) {
    if (!bank || bank->count < 2) return 0;
    if (!finite_value(bank->attack_ms)) bank->attack_ms = 10.f;
    if (!finite_value(bank->release_ms)) bank->release_ms = 120.f;
    bank->attack_ms = fminf(200.f, fmaxf(.1f, bank->attack_ms));
    bank->release_ms = fminf(2000.f, fmaxf(5.f, bank->release_ms));
    bank->identity = 1;
    for (size_t index = 0; index < bank->count; index++) {
        DynamicsPoint *point = &bank->points[index];
        if (!finite_value(point->input) || !finite_value(point->output) ||
                point->input < -96.f || point->input > 0.f || point->output < -96.f || point->output > 0.f) return 0;
        if (index > 0 && (point->input - bank->points[index - 1].input < .099f ||
                point->output < bank->points[index - 1].output)) return 0;
        if (point->input != point->output) bank->identity = 0;
    }
    if (bank->points[0].input != -96.f || bank->points[bank->count - 1].input != 0.f) return 0;
    for (size_t index = 0; index < bank->count; index++) {
        double previous = 0.0, next = 0.0;
        if (index > 0) previous = ((double)bank->points[index].output - bank->points[index - 1].output) /
                ((double)bank->points[index].input - bank->points[index - 1].input);
        if (index + 1 < bank->count) next = ((double)bank->points[index + 1].output - bank->points[index].output) /
                ((double)bank->points[index + 1].input - bank->points[index].input);
        bank->points[index].tangent = index == 0 ? next : index + 1 == bank->count ? previous : fmin(previous, next);
    }
    for (size_t index = 0; index + 1 < bank->count; index++) {
        DynamicsPoint *point = &bank->points[index], *next = &bank->points[index + 1];
        double width = (double)next->input - point->input, height = (double)next->output - point->output;
        point->coefficients[0] = point->output;
        point->coefficients[1] = bank->smooth ? width * point->tangent : height;
        point->coefficients[2] = bank->smooth ? 3.0 * height - width * (2.0 * point->tangent + next->tangent) : 0.0;
        point->coefficients[3] = bank->smooth ? -2.0 * height + width * (point->tangent + next->tangent) : 0.0;
    }
    return 1;
}

float dynamics_bank_output_db(const DynamicsBank *bank, float input_db) {
    if (!bank || bank->identity) return input_db;
    if (input_db <= -96.f) return input_db + bank->points[0].output + 96.f;
    if (input_db >= 0.f) return input_db + bank->points[bank->count - 1].output;
    size_t lower = 0, upper = bank->count - 1;
    while (upper - lower > 1) {
        size_t middle = (lower + upper) / 2;
        if (input_db < bank->points[middle].input) upper = middle;
        else lower = middle;
    }
    double position = ((double)input_db - bank->points[lower].input) /
            ((double)bank->points[upper].input - bank->points[lower].input);
    const double *values = bank->points[lower].coefficients;
    return (float)(((values[3] * position + values[2]) * position + values[1]) * position + values[0]);
}

void dynamics_bank_inherit(DynamicsBank *bank, const DynamicsBank *previous) {
    if (!bank || !previous) return;
    bank->envelope = previous->envelope;
    bank->gain_db = previous->gain_db;
    bank->rate = previous->rate;
}

void dynamics_bank_reset(DynamicsBank *bank) {
    if (!bank) return;
    bank->envelope = bank->gain_db = 0.0;
    bank->rate = 0;
}

void dynamics_bank_prepare(DynamicsBank *bank, int rate, int enabled) {
    if (!bank) return;
    rate = rate > 0 ? rate : 48000;
    if (bank->rate != rate) {
        bank->envelope = bank->gain_db = 0.0;
        bank->rate = rate;
    }
    bank->active = enabled && bank->enabled && !bank->identity;
    bank->processing = bank->active || bank->gain_db != 0.0;
    bank->attack_coefficient = exp(-1000.0 / ((double)bank->attack_ms * rate));
    bank->release_coefficient = exp(-1000.0 / ((double)bank->release_ms * rate));
    bank->transition_coefficient = exp(-1000.0 / (5.0 * rate));
}

void dynamics_bank_process(DynamicsBank *bank, float *left, float *right) {
    if (!bank || !bank->processing) return;
    double target_gain = 0.0;
    if (bank->active) {
        double peak = fmax(fabs((double)*left), fabs((double)*right));
        double coefficient = peak > bank->envelope ? bank->attack_coefficient : bank->release_coefficient;
        bank->envelope = peak + coefficient * (bank->envelope - peak);
        float input_db = (float)(20.0 * log10(fmax(bank->envelope, 1.e-12)));
        target_gain = (double)dynamics_bank_output_db(bank, input_db) - input_db;
    }
    bank->gain_db = target_gain + bank->transition_coefficient * (bank->gain_db - target_gain);
    if (fabs(bank->gain_db - target_gain) < 1.e-5) bank->gain_db = target_gain;
    float multiplier = (float)exp(bank->gain_db * .1151292546497023);
    *left *= multiplier;
    *right *= multiplier;
}
