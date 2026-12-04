#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "peak_normalizer.h"

static PeakNormalization processor;
static PeakNormalization independent;
static LoudnessPeakLookahead legacy;

static void require(int condition, const char *message) {
    if (!condition) {
        fprintf(stderr, "FAIL: %s\n", message);
        exit(1);
    }
}

static double linear(double decibels) {
    return pow(10.0, decibels / 20.0);
}

static void configure(int rate, float target, float ceiling, int boost_only, int delay_ms, int interval_ms) {
    float parameters[] = {target, ceiling, (float)boost_only, (float)delay_ms, (float)interval_ms, 24.f, 600.f, 80.f};
    peak_normalization_init(&processor, rate);
    peak_normalization_prepare(&processor, rate, 1, parameters);
}

static double render(double amplitude, double seconds) {
    int frames = (int)(seconds * processor.rate + .5);
    double peak = 0.0;
    for (int frame = 0; frame < frames; ++frame) {
        float left = (float)(amplitude * sin(2.0 * 3.141592653589793 * 997.0 * frame / processor.rate));
        float right = left * .25f;
        peak_normalization_process(&processor, &left, &right);
        require(isfinite(left) && isfinite(right), "output must stay finite");
        require(fabs(right - left * .25f) < .000002, "stereo gain must be linked");
        if (!processor.boost_only)
            require(fabs(left) <= processor.ceiling + .000002, "sample peak exceeded protection ceiling");
        if (frame >= frames - processor.rate / 2) peak = fmax(peak, fabs(left));
    }
    return peak;
}

static void steady_sines(void) {
    const int rates[] = {8000, 44100, 48000, 96000, 192000};
    const int delays[] = {5, 25, 50};
    for (size_t rate_index = 0; rate_index < sizeof(rates) / sizeof(rates[0]); ++rate_index) {
        for (size_t delay_index = 0; delay_index < sizeof(delays) / sizeof(delays[0]); ++delay_index) {
            configure(rates[rate_index], -1.5f, -1.f, 0, delays[delay_index], 1000);
            double peak = render(.1, 9.0);
            require(fabs(20.0 * log10(peak) + 1.5) < .01, "steady sine did not reach target peak");
        }
    }
    configure(48000, -12.f, -1.f, 0, 5, 100);
    require(fabs(20.0 * log10(render(.7, 5.0)) + 12.0) < .01, "attenuation did not reach target");
    configure(48000, 0.f, -3.f, 0, 5, 100);
    require(fabs(20.0 * log10(render(.1, 7.0)) + 3.0) < .01, "ceiling must override higher target");
}

static void chorus_and_transient_recovery(void) {
    configure(48000, -1.5f, -1.f, 0, 5, 1000);
    render(.1, 6.0);
    render(.8, 30.0);
    require(fabs(20.0 * log10(render(.1, 5.0)) + 1.5) < .1,
            "30 second chorus suppressed the next quiet section too long");
    float left = 3.f, right = .75f;
    peak_normalization_process(&processor, &left, &right);
    require(fabs(left) <= processor.ceiling + .000002, "impulse output was not protected");
    require(fabs(20.0 * log10(render(.1, 5.0)) + 1.5) < .1,
            "isolated impulse suppressed following audio too long");
}

static void silence_gain_cap_and_boost_only(void) {
    configure(48000, -1.5f, -1.f, 0, 5, 100);
    render(.00001, 5.0);
    require(processor.normalizer.gain == 1.0, "noise below gate increased gain");
    render(.0011, 8.0);
    require(fabs(20.0 * log10(processor.normalizer.gain) - 24.0) < .01, "24 dB gain cap not enforced");
    double before_silence = processor.normalizer.gain;
    render(0.0, 4.0);
    require(processor.normalizer.gain <= before_silence + .00001, "silence increased gain");
    configure(48000, -12.f, -1.f, 1, 5, 100);
    require(fabs(render(1.2, 5.0) - 1.2) < .0001, "boost only attenuated the original signal");
    require(processor.normalizer.gain == 1.0, "boost only chose gain below unity");
}

static void interval_updates(void) {
    PeakNormalizer normalizer;
    const int intervals[] = {100, 300, 1000, 3000};
    for (size_t interval_index = 0; interval_index < sizeof(intervals) / sizeof(intervals[0]); ++interval_index) {
        int interval = intervals[interval_index];
        peak_normalizer_init(&normalizer, 8000, 1.0);
        peak_normalizer_configure(&normalizer, -1.5f, -1.f, (float)interval, 0, 24.f, 600.f, 80.f);
        int first_update = 8000 * interval / 1000;
        for (int frame = 1; frame <= first_update; ++frame) {
            peak_normalizer_process(&normalizer, .1f, .025f);
            if (frame < first_update)
                require(normalizer.desired_gain == 1.0, "gain target changed before update interval");
        }
        require(normalizer.desired_gain > 8.0, "gain target did not update on time");
    }
}

static void bypass_reset_and_instance_isolation(void) {
    float parameters[] = {-1.5f, -1.f, 0.f, 5.f, 100.f, 24.f, 600.f, 80.f};
    configure(48000, -1.5f, -1.f, 0, 5, 100);
    render(.1, 4.0);
    peak_normalization_init(&independent, 48000);
    require(independent.normalizer.gain == 1.0 && independent.lookahead.frame_index == 0,
            "new instance inherited another processor's state");
    peak_normalization_prepare(&processor, 48000, 0, parameters);
    float left = .2f, right = -.1f;
    peak_normalization_process(&processor, &left, &right);
    require(left == .2f && right == -.1f, "bypass is not exact");
    require(processor.normalizer.gain == 1.0 && processor.lookahead.frame_index == 0,
            "bypass did not clear independent gain and lookahead");
    require(processor.output_base_gain == 1.f && processor.output_protection_gain == 1.f,
            "bypass did not reset gain monitoring");
    peak_normalization_prepare(&processor, 48000, 1, parameters);
    render(.1, 1.0);
    peak_normalization_prepare(&processor, 96000, 1, parameters);
    require(processor.rate == 96000 && processor.normalizer.gain == 1.0,
            "sample rate change did not reset history");
    require(processor.lookahead.delay_frames == 480, "sample rate change used wrong lookahead");
    parameters[3] = 50.f;
    peak_normalization_prepare(&processor, 96000, 1, parameters);
    require(processor.lookahead.delay_frames == 4800, "lookahead setting ignored");
    float malformed[] = {NAN, INFINITY, 0.f, -INFINITY, NAN, NAN, NAN, INFINITY};
    peak_normalization_prepare(&processor, 48000, 1, malformed);
    require(fabs(processor.normalizer.target - linear(-1.5)) < .000001 &&
            processor.normalizer.update_interval == 10 && processor.lookahead.delay_frames == 240,
            "non-finite settings were not normalized");
}

static void original_protection_has_independent_state(void) {
    configure(48000, -1.5f, -1.f, 0, 5, 3000);
    loudness_peak_reset(&legacy, 240);
    legacy.release_coeff = 1.0 - exp(-1.0 / (48000.0 * .100));
    for (int frame = 0; frame < 48000 / 2; ++frame) {
        float left = .2f, right = .05f;
        if (frame == 500) { left = 2.f; right = .5f; }
        float original_left = left, original_right = right, applied_gain;
        peak_normalization_process(&processor, &left, &right);
        loudness_peak_process(&legacy, &original_left, &original_right, 1.0, linear(-1.0), 0, &applied_gain);
        require(fabs(left - original_left) < .000001 && fabs(right - original_right) < .000001,
                "new module contaminated original peak protection state");
    }
}

static void reported_gains_follow_delayed_output(void) {
    float history[LOUDNESS_LOOKAHEAD_CAPACITY] = {0};
    configure(48000, -1.5f, -1.f, 0, 25, 100);
    int delay = processor.lookahead.delay_frames;
    int observed_protection = 0, observed_delayed_gain = 0;
    for (int frame = 0; frame < 48000 * 4; ++frame) {
        float input = (float)(.1 * sin(2.0 * 3.141592653589793 * 997.0 * frame / 48000));
        if (frame == 48000 * 2) input = 2.f;
        history[frame % LOUDNESS_LOOKAHEAD_CAPACITY] = input;
        float left = input, right = input * .25f;
        peak_normalization_process(&processor, &left, &right);
        double gain = (double)processor.output_base_gain * processor.output_protection_gain;
        float delayed_input = frame >= delay ? history[(frame - delay) % LOUDNESS_LOOKAHEAD_CAPACITY] : 0.f;
        require(fabs(left - delayed_input * gain) < .000002, "reported gain does not match delayed output");
        require(processor.output_protection_gain >= 0.f && processor.output_protection_gain <= 1.f,
                "reported peak protection gain out of range");
        if (processor.output_protection_gain < .99f) observed_protection = 1;
        if (fabs(processor.output_base_gain - processor.normalizer.gain) > .0001) observed_delayed_gain = 1;
    }
    require(observed_protection, "monitor did not show transient peak protection");
    require(observed_delayed_gain, "monitor incorrectly reports undelayed gain");
    float parameters[] = {-12.f, -1.f, 1.f, 5.f, 100.f, 24.f, 600.f, 80.f};
    configure(48000, -12.f, -1.f, 1, 5, 100);
    render(1.2, 3.0);
    require(fabs(processor.output_base_gain * processor.output_protection_gain - 1.f) < .000001,
            "boost only monitor reports nonexistent attenuation");
    peak_normalization_prepare(&processor, 48000, 0, parameters);
    require(processor.output_base_gain == 1.f && processor.output_protection_gain == 1.f,
            "monitor remained stale after disabling");
}

static void configurable_maximum_boost(void) {
    const float caps[] = {0.f, 6.f, 12.f, 24.f, 48.f, 60.f};
    for (size_t cap_index = 0; cap_index < sizeof(caps) / sizeof(caps[0]); ++cap_index) {
        float parameters[] = {-1.5f, -1.f, 0.f, 5.f, 100.f, caps[cap_index], 600.f, 80.f};
        configure(48000, -1.5f, -1.f, 0, 5, 100);
        peak_normalization_prepare(&processor, 48000, 1, parameters);
        double output_peak = render(.0011, 9.0);
        double expected_gain = fmin(linear(caps[cap_index]), linear(-1.5) / .0011);
        require(fabs(20.0 * log10(output_peak / (.0011 * expected_gain))) < .01,
                "configured maximum boost did not affect actual audio");
        require(processor.normalizer.desired_gain <= linear(caps[cap_index]) + .000001,
                "gain target exceeded configured cap");
    }
    configure(48000, -1.5f, -1.f, 0, 5, 100);
    render(.01, 8.0);
    double previous_gain = processor.normalizer.gain;
    float lower_cap[] = {-1.5f, -1.f, 0.f, 5.f, 3000.f, 6.f, 600.f, 80.f};
    peak_normalization_prepare(&processor, 48000, 1, lower_cap);
    require(processor.normalizer.gain == previous_gain, "lowering gain cap caused an abrupt gain jump");
    require(processor.normalizer.desired_gain <= processor.normalizer.maximum_gain &&
            fabs(processor.normalizer.maximum_gain - linear(6.0)) < .000000001,
            "lower gain cap waited for update interval");
    render(.01, 2.0);
    require(fabs(20.0 * log10(processor.normalizer.gain) - 6.0) < .001,
            "actual gain did not smoothly fall to new cap");
    lower_cap[5] = NAN;
    peak_normalization_prepare(&processor, 48000, 1, lower_cap);
    require(fabs(20.0 * log10(processor.normalizer.maximum_gain) - 24.0) < .00001,
            "invalid maximum boost did not use default");
    lower_cap[5] = -10.f;
    peak_normalization_prepare(&processor, 48000, 1, lower_cap);
    require(processor.normalizer.maximum_gain == 1.0, "negative maximum boost was not clamped to zero dB");
    lower_cap[5] = 100.f;
    peak_normalization_prepare(&processor, 48000, 1, lower_cap);
    require(fabs(processor.normalizer.maximum_gain - 1000.0) < .000001, "maximum boost upper bound not enforced");
}

static void configurable_gain_time_constants(void) {
    const int rates[] = {8000, 44100, 48000, 192000};
    const float times[] = {1.f, 80.f, 600.f, 10000.f, 30000.f};
    for (size_t rate_index = 0; rate_index < sizeof(rates) / sizeof(rates[0]); ++rate_index) {
        PeakNormalizer defaults;
        peak_normalizer_init(&defaults, rates[rate_index], 1.0);
        double expected_coefficient = 1.0 - exp(-1.0 / ((double)rates[rate_index] * 10.0));
        require(fabs(defaults.attack_coefficient - expected_coefficient) < 1e-12 &&
                fabs(defaults.release_coefficient - expected_coefficient) < 1e-12,
                "initial gain times did not default to ten seconds");
        for (size_t time_index = 0; time_index < sizeof(times) / sizeof(times[0]); ++time_index) {
            for (int increasing = 0; increasing <= 1; ++increasing) {
                int rate = rates[rate_index];
                float time_ms = times[time_index];
                PeakNormalizer normalizer;
                peak_normalizer_init(&normalizer, rate, increasing ? 1.0 : 5.0);
                peak_normalizer_configure(&normalizer, -1.5f, -1.f, 1000.f, 0, 24.f,
                                          increasing ? time_ms : 321.f, increasing ? 123.f : time_ms);
                int frames = (int)(rate * (double)time_ms / 1000.0 + .5);
                normalizer.block_frames = frames + 1;
                normalizer.desired_gain = increasing ? 5.0 : 1.0;
                double initial_gain = normalizer.gain;
                for (int frame = 0; frame < frames; ++frame)
                    peak_normalizer_process(&normalizer, .1f, .025f);
                double remaining = exp(-1000.0 * frames / ((double)rate * time_ms));
                double expected = normalizer.desired_gain + (initial_gain - normalizer.desired_gain) * remaining;
                require(fabs(normalizer.gain - expected) < .00000001,
                        "gain smoothing did not follow the configured directional time constant");
            }
        }
    }
}

static void configurable_gain_speeds_affect_audio(void) {
    float parameters[] = {-1.5f, -1.f, 0.f, 5.f, 100.f, 24.f, 20.f, 40.f};
    configure(48000, -1.5f, -1.f, 0, 5, 100);
    peak_normalization_prepare(&processor, 48000, 1, parameters);
    require(fabs(20.0 * log10(render(.1, .7)) + 1.5) < .01,
            "fast gain increase did not reach target on actual audio");
    double fast_increase_gain = processor.normalizer.gain;
    parameters[6] = 6000.f;
    configure(48000, -1.5f, -1.f, 0, 5, 100);
    peak_normalization_prepare(&processor, 48000, 1, parameters);
    render(.1, .7);
    require(processor.normalizer.gain < 2.0 && fast_increase_gain > 8.0,
            "slow gain increase had no effect on actual audio");
    for (int slow = 0; slow <= 1; ++slow) {
        parameters[7] = slow ? 6000.f : 10.f;
        configure(48000, -1.5f, -1.f, 0, 5, 100);
        peak_normalization_prepare(&processor, 48000, 1, parameters);
        processor.normalizer.gain = processor.normalizer.desired_gain = 8.0;
        render(.8, .7);
        if (slow) {
            require(processor.normalizer.gain > 7.0,
                    "slow gain decrease did not keep the base gain moving slowly");
            require(processor.output_protection_gain < .2f,
                    "slow gain decrease disabled independent peak protection");
        } else {
            require(processor.normalizer.gain < 1.1, "fast gain decrease had no effect");
        }
    }
}

static void gain_speed_changes_preserve_state_and_normalize(void) {
    float parameters[] = {-1.5f, -1.f, 0.f, 5.f, 100.f, 24.f, 20.f, 2000.f};
    configure(48000, -1.5f, -1.f, 0, 5, 100);
    render(.1, .35);
    double gain = processor.normalizer.gain;
    double desired = processor.normalizer.desired_gain;
    double protection_release = processor.lookahead.release_coeff;
    int block_count = processor.normalizer.block_count;
    int position = processor.normalizer.position;
    uint64_t frame_index = processor.lookahead.frame_index;
    peak_normalization_prepare(&processor, 48000, 1, parameters);
    require(processor.normalizer.gain == gain && processor.normalizer.desired_gain == desired,
            "changing gain speed caused an abrupt gain jump");
    require(processor.normalizer.block_count == block_count && processor.normalizer.position == position &&
            processor.lookahead.frame_index == frame_index, "changing gain speed cleared audio or measurement history");
    require(processor.lookahead.release_coeff == protection_release,
            "gain speed changed independent peak protection release");
    require(fabs(processor.normalizer.release_coefficient - (1.0 - exp(-1000.0 / (48000.0 * 20.0)))) < 1e-12 &&
            fabs(processor.normalizer.attack_coefficient - (1.0 - exp(-1000.0 / (48000.0 * 2000.0)))) < 1e-12,
            "directional parameters did not reach their native coefficients");
    peak_normalization_prepare(&processor, 96000, 1, parameters);
    require(fabs(processor.normalizer.release_coefficient - (1.0 - exp(-1000.0 / (96000.0 * 20.0)))) < 1e-12,
            "sample rate change did not preserve the configured gain speed");
    parameters[6] = NAN;
    parameters[7] = INFINITY;
    peak_normalization_prepare(&processor, 48000, 1, parameters);
    require(fabs(processor.normalizer.release_coefficient - (1.0 - exp(-1000.0 / (48000.0 * 10000.0)))) < 1e-12 &&
            fabs(processor.normalizer.attack_coefficient - (1.0 - exp(-1000.0 / (48000.0 * 10000.0)))) < 1e-12,
            "nonfinite gain speeds did not restore ten-second defaults");
    parameters[6] = -10.f;
    parameters[7] = 60000.f;
    peak_normalization_prepare(&processor, 48000, 1, parameters);
    require(fabs(processor.normalizer.release_coefficient - (1.0 - exp(-1000.0 / 48000.0))) < 1e-12 &&
            fabs(processor.normalizer.attack_coefficient - (1.0 - exp(-1000.0 / (48000.0 * 30000.0)))) < 1e-12,
            "gain speed bounds were not enforced");
}

int main(void) {
    steady_sines();
    chorus_and_transient_recovery();
    silence_gain_cap_and_boost_only();
    interval_updates();
    bypass_reset_and_instance_isolation();
    original_protection_has_independent_state();
    reported_gains_follow_delayed_output();
    configurable_maximum_boost();
    configurable_gain_time_constants();
    configurable_gain_speeds_affect_audio();
    gain_speed_changes_preserve_state_and_normalize();
    puts("Peak normalization: steady target, configurable gain speeds, protection, gate, gain cap, live changes, bypass and gain monitoring passed");
    return 0;
}
