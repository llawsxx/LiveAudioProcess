#pragma once

#include <stddef.h>

#define DYNAMICS_PARAMETER_VALUES 3
#define DYNAMICS_POINT_VALUES 2

typedef struct {
    float input, output;
    double tangent, coefficients[4];
} DynamicsPoint;

typedef struct {
    size_t count;
    int enabled, smooth, identity, active, processing, rate;
    float attack_ms, release_ms;
    double envelope, gain_db, attack_coefficient, release_coefficient, transition_coefficient;
    DynamicsPoint points[];
} DynamicsBank;

DynamicsBank *dynamics_bank_create(size_t count, int enabled);
int dynamics_bank_design(DynamicsBank *bank);
float dynamics_bank_output_db(const DynamicsBank *bank, float input_db);
void dynamics_bank_inherit(DynamicsBank *bank, const DynamicsBank *previous);
void dynamics_bank_reset(DynamicsBank *bank);
void dynamics_bank_prepare(DynamicsBank *bank, int rate, int enabled);
void dynamics_bank_process(DynamicsBank *bank, float *left, float *right);
