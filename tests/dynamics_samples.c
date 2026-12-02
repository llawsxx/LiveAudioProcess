#include "dynamics_processor.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static void near_value(double actual, double expected, double tolerance) {
    if (!isfinite(actual) || fabs(actual - expected) > tolerance) {
        fprintf(stderr, "Expected %.9f, got %.9f (tolerance %.9f)\n", expected, actual, tolerance);
        abort();
    }
}

static DynamicsBank *make_curve(int smooth, int rate) {
    DynamicsBank *bank = dynamics_bank_create(3, 1);
    assert(bank);
    bank->smooth = smooth;
    bank->attack_ms = 1.f;
    bank->release_ms = 20.f;
    bank->points[0].input = bank->points[0].output = -96.f;
    bank->points[1].input = -20.f;
    bank->points[1].output = -10.f;
    bank->points[2].input = bank->points[2].output = 0.f;
    assert(dynamics_bank_design(bank));
    dynamics_bank_prepare(bank, rate, 1);
    return bank;
}

static float run_signal(DynamicsBank *bank, float input, int frames) {
    float left = input, right = input * .25f;
    for (int frame = 0; frame < frames; frame++) {
        left = input;
        right = input * .25f;
        dynamics_bank_process(bank, &left, &right);
        near_value(right, left * .25f, 1.e-6);
    }
    return left;
}

static void test_nodes_and_real_gain(void) {
    const float inputs[] = {-96, -77, -58, -39, -20, -10, 0, 6, 12, 24};
    const float linear[] = {-96, -74.5f, -53, -31.5f, -10, -5, 0, 6, 12, 24};
    const float smooth[] = {-96, -72.25f, -47, -24.75f, -10, -5, 0, 6, 12, 24};
    const int rates[] = {8000, 44100, 48000, 96000, 192000};
    for (size_t rate_index = 0; rate_index < sizeof(rates) / sizeof(rates[0]); rate_index++) {
        int rate = rates[rate_index];
        for (int mode = 0; mode <= 1; mode++) {
            for (size_t index = 0; index < sizeof(inputs) / sizeof(inputs[0]); index++) {
                DynamicsBank *bank = make_curve(mode, rate);
                double expected = mode ? smooth[index] : linear[index];
                near_value(dynamics_bank_output_db(bank, inputs[index]), expected, .0001);
                float output = run_signal(bank, powf(10.f, inputs[index] / 20.f), rate / 2);
                near_value(20.f * log10f(output), expected, .005);
                if (expected > 0.0) assert(output > 1.f);
                free(bank);
            }
        }
    }
}

static void test_interpolation_bounds_and_continuity(void) {
    DynamicsBank *bank = make_curve(1, 48000);
    double previous = -96.0;
    for (int sample = 0; sample <= 9600; sample++) {
        float input = -96.f + (float)sample / 100.f;
        double output = dynamics_bank_output_db(bank, input);
        assert(output >= previous - .0001 && output >= -96.0 && output <= .0001);
        previous = output;
    }
    double left_slope = (dynamics_bank_output_db(bank, -20.f) - dynamics_bank_output_db(bank, -20.01f)) / .01;
    double right_slope = (dynamics_bank_output_db(bank, -19.99f) - dynamics_bank_output_db(bank, -20.f)) / .01;
    near_value(left_slope, right_slope, .002);
    near_value(dynamics_bank_output_db(bank, -120.f), -120.0, 0.0);
    free(bank);
}

static void test_time_constants_stereo_link_and_silence(void) {
    DynamicsBank *bank = make_curve(0, 48000);
    bank->attack_ms = 10;
    bank->release_ms = 100;
    dynamics_bank_prepare(bank, 48000, 1);
    run_signal(bank, .1f, 480);
    near_value(bank->envelope, .1 * (1.0 - exp(-1.0)), .000001);
    run_signal(bank, .1f, 48000);
    run_signal(bank, 0.f, 4800);
    near_value(bank->envelope, .1 * exp(-1.0), .000001);
    run_signal(bank, 0.f, 480000);
    near_value(run_signal(bank, 0.f, 48000), 0.0, 0.0);
    run_signal(bank, .1f, 48000);
    float left = .025f, right = .1f;
    dynamics_bank_process(bank, &left, &right);
    near_value(left / right, .25, .000001);
    near_value(20.f * log10f(right), -10.0, .005);
    free(bank);
}

static void test_bypass_and_inherited_state(void) {
    DynamicsBank *old = make_curve(0, 48000);
    run_signal(old, .1f, 48000);
    DynamicsBank *incoming = make_curve(1, 48000);
    dynamics_bank_inherit(incoming, old);
    dynamics_bank_prepare(incoming, 48000, 1);
    near_value(incoming->envelope, old->envelope, 0.0);
    near_value(incoming->gain_db, old->gain_db, 0.0);
    incoming->enabled = 0;
    dynamics_bank_prepare(incoming, 48000, 1);
    near_value(run_signal(incoming, .1f, 48000), .1, .000001);
    incoming->enabled = 1;
    dynamics_bank_prepare(incoming, 48000, 1);
    near_value(20.f * log10f(run_signal(incoming, .1f, 48000)), -10.0, .005);
    dynamics_bank_prepare(incoming, 48000, 0);
    near_value(run_signal(incoming, .1f, 48000), .1, .000001);
    dynamics_bank_reset(incoming);
    near_value(incoming->gain_db, 0.0, 0.0);
    near_value(incoming->envelope, 0.0, 0.0);
    near_value(run_signal(NULL, .25f, 10), .25, 0.0);
    free(incoming);
    free(old);
}

static void test_validation_and_many_nodes(void) {
    assert(dynamics_bank_create(0, 1) == NULL);
    assert(dynamics_bank_create((size_t)-1, 1) == NULL);
    DynamicsBank *bank = make_curve(0, 48000);
    bank->points[1].input = NAN;
    assert(!dynamics_bank_design(bank));
    bank->points[1].input = 6.f;
    assert(!dynamics_bank_design(bank));
    bank->points[1].input = -20.f;
    bank->points[1].output = 6.f;
    assert(!dynamics_bank_design(bank));
    bank->points[1].output = -10.f;
    bank->attack_ms = NAN;
    bank->release_ms = INFINITY;
    assert(dynamics_bank_design(bank));
    near_value(bank->attack_ms, 10.0, 0.0);
    near_value(bank->release_ms, 120.0, 0.0);
    free(bank);
    bank = dynamics_bank_create(259, 1);
    assert(bank);
    bank->smooth = 1;
    for (size_t index = 0; index < bank->count; index++) {
        bank->points[index].input = -96.f + (float)index / (float)(bank->count - 1) * 96.f;
        bank->points[index].output = bank->points[index].input;
    }
    assert(dynamics_bank_design(bank));
    assert(bank->identity);
    dynamics_bank_prepare(bank, 48000, 1);
    assert(!bank->processing);
    near_value(run_signal(bank, .25f, 4800), .25, 0.0);
    for (size_t index = 0; index < bank->count; index++) {
        float position = (float)index / (float)(bank->count - 1);
        bank->points[index].output = -96.f + position * position * 96.f;
    }
    assert(dynamics_bank_design(bank));
    assert(!bank->identity);
    dynamics_bank_prepare(bank, 48000, 1);
    for (size_t index = 0; index < bank->count; index++) {
        near_value(dynamics_bank_output_db(bank, bank->points[index].input), bank->points[index].output, .0001);
        if (index + 1 < bank->count) {
            float input = (bank->points[index].input + bank->points[index + 1].input) * .5f;
            float output = dynamics_bank_output_db(bank, input);
            assert(output >= bank->points[index].output && output <= bank->points[index + 1].output);
        }
    }
    near_value(20.f * log10f(run_signal(bank, .25f, 48000)), dynamics_bank_output_db(bank, 20.f * log10f(.25f)), .005);
    free(bank);
}

static void test_adjustable_endpoint_outputs(void) {
    DynamicsBank *bank = make_curve(0, 48000);
    bank->points[1].output = -20.f;
    bank->points[2].output = -10.f;
    assert(dynamics_bank_design(bank));
    dynamics_bank_prepare(bank, 48000, 1);
    near_value(dynamics_bank_output_db(bank, -10.f), -15.0, .0001);
    near_value(dynamics_bank_output_db(bank, 0.f), -10.0, .0001);
    near_value(dynamics_bank_output_db(bank, 6.f), -4.0, .0001);
    near_value(20.f * log10f(run_signal(bank, 1.f, 48000)), -10.0, .005);
    bank->points[0].output = -90.f;
    assert(dynamics_bank_design(bank));
    near_value(dynamics_bank_output_db(bank, -120.f), -114.0, .0001);
    free(bank);
}

int main(void) {
    test_nodes_and_real_gain();
    test_interpolation_bounds_and_continuity();
    test_time_constants_stereo_link_and_silence();
    test_bypass_and_inherited_state();
    test_validation_and_many_nodes();
    test_adjustable_endpoint_outputs();
    puts("Dynamics curve: -20 -> -10, 2:1 compression, real gain, smooth interpolation, stereo link, timing and 257 nodes passed");
    return 0;
}
