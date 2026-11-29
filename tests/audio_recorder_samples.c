#include "audio_recorder.h"

#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static uint32_t read_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | (uint32_t)bytes[1] << 8 |
           (uint32_t)bytes[2] << 16 | (uint32_t)bytes[3] << 24;
}

static int64_t read_sample(FILE *file, int bits) {
    uint8_t bytes[4] = {0};
    assert(fread(bytes, 1, (size_t)bits / 8, file) == (size_t)bits / 8);
    uint32_t value = read_u32(bytes);
    if (bits < 32 && value & (1u << (bits - 1))) value |= UINT32_MAX << bits;
    return (int32_t)value;
}

static uint32_t check_header(FILE *file, int bits, int rate) {
    uint8_t header[58];
    size_t header_size = bits == 32 ? 58u : 44u;
    assert(fseek(file, 0, SEEK_SET) == 0);
    assert(fread(header, 1, header_size, file) == header_size);
    assert(memcmp(header, "RIFF", 4) == 0);
    assert(memcmp(header + 8, "WAVEfmt ", 8) == 0);
    assert(read_u32(header + 16) == (bits == 32 ? 18u : 16u));
    assert(header[20] == (bits == 32 ? 3 : 1) && header[21] == 0);
    assert(header[22] == 2 && header[23] == 0);
    assert(read_u32(header + 24) == (uint32_t)rate);
    assert(read_u32(header + 28) == (uint32_t)(rate * bits / 4));
    assert(header[32] == bits / 4 && header[33] == 0);
    assert(header[34] == bits && header[35] == 0);
    size_t data_offset = bits == 32 ? 50u : 36u;
    assert(memcmp(header + data_offset, "data", 4) == 0);
    uint32_t bytes = read_u32(header + data_offset + 4);
    if (bits == 32) {
        assert(header[36] == 0 && header[37] == 0);
        assert(memcmp(header + 38, "fact", 4) == 0);
        assert(read_u32(header + 42) == 4);
        assert(read_u32(header + 46) == bytes / 8u);
    }
    assert(read_u32(header + 4) == bytes + (uint32_t)header_size - 8u);
    assert(fseek(file, 0, SEEK_END) == 0);
    assert(ftell(file) == (long)bytes + (long)header_size);
    assert(fseek(file, (long)header_size, SEEK_SET) == 0);
    return bytes / (uint32_t)(bits / 4);
}

static int64_t expected_sample(float sample, int bits) {
    if (!isfinite(sample)) sample = 0;
    double scale = (double)(1ull << (bits - 1));
    double clipped = fmax(-1.0, fmin(1.0, sample));
    int64_t value = llround(clipped * scale);
    return value >= (int64_t)scale ? (int64_t)scale - 1 : value;
}

static void check_sample(FILE *file, float sample, int bits) {
    if (bits == 32) {
        uint8_t bytes[4];
        uint32_t expected = 0;
        if (isfinite(sample)) memcpy(&expected, &sample, sizeof(expected));
        assert(fread(bytes, 1, sizeof(bytes), file) == sizeof(bytes));
        assert(read_u32(bytes) == expected);
    } else {
        assert(read_sample(file, bits) == expected_sample(sample, bits));
    }
}

static void test_format(int dry_bits, int wet_bits) {
    FILE *dry = tmpfile(), *wet = tmpfile();
    assert(dry && wet);
    assert(audio_recorder_start(fileno(dry), fileno(wet), 48000, dry_bits, wet_bits));
    float values[] = {-1.25f, -1.f, -.5f, -1.f / 8388608.f, 0.f,
                      1.f / 8388608.f, .5f, 1.f, 1.25f, NAN, INFINITY,
                      1e-30f, -1e-30f, -0.f, 16777216.f};
    enum { frames = 660, block_frames = 60 };
    float captured[frames * 4], processed[frames * 2];
    for (int index = 0; index < frames; ++index) {
        float value = values[index % (int)(sizeof(values) / sizeof(values[0]))];
        captured[index * 4] = .875f;
        captured[index * 4 + 1] = -.875f;
        captured[index * 4 + 2] = value;
        captured[index * 4 + 3] = -value;
        processed[index * 2] = value;
        processed[index * 2 + 1] = -value;
    }
    for (int offset = 0; offset < frames; offset += block_frames) {
        audio_recorder_push_dry(captured + offset * 4, block_frames, 4, 1, 48000);
        if (offset < frames / 2)
            audio_recorder_push_wet(processed + offset * 2, block_frames, 48000);
    }
    audio_recorder_stop();
    assert(audio_recorder_error() == AUDIO_RECORD_OK);
    assert(check_header(dry, dry_bits, 48000) == frames);
    assert(check_header(wet, wet_bits, 48000) == 360);
    for (int index = 0; index < frames; ++index) {
        check_sample(dry, captured[index * 4 + 2], dry_bits);
        check_sample(dry, captured[index * 4 + 3], dry_bits);
    }
    for (int index = 0; index < 360; ++index) {
        check_sample(wet, processed[index * 2], wet_bits);
        check_sample(wet, processed[index * 2 + 1], wet_bits);
    }
    fclose(dry);
    fclose(wet);
    printf("DRY %d-bit %s / WET %d-bit %s: independent formats, headers and samples passed\n",
           dry_bits, dry_bits == 32 ? "float" : "PCM",
           wet_bits, wet_bits == 32 ? "float" : "PCM");
}

static void test_resampling(void) {
    int source_rates[] = {44100, 48000, 96000};
    for (unsigned int test = 0; test < sizeof(source_rates) / sizeof(source_rates[0]); ++test) {
        FILE *dry = tmpfile(), *wet = tmpfile();
        assert(dry && wet);
        assert(audio_recorder_start(fileno(dry), fileno(wet), 48000, 24, 24));
        float mono[1200];
        for (int index = 0; index < 1200; ++index) mono[index] = .25f;
        int source_rate = source_rates[test];
        for (int offset = 0; offset < 1200; offset += 37) {
            int count = 1200 - offset;
            if (count > 37) count = 37;
            audio_recorder_push_dry(mono + offset, count, 1, 0, source_rate);
        }
        audio_recorder_push_wet((float[2]){.5f, -.5f}, 1, 48000);
        audio_recorder_stop();
        assert(audio_recorder_error() == AUDIO_RECORD_OK);
        int frames = (int)check_header(dry, 24, 48000);
        assert(abs(frames - (int)ceil(1200.0 * 48000.0 / source_rate)) <= 1);
        for (int index = 0; index < frames * 2; ++index) assert(read_sample(dry, 24) == 2097152);
        assert(check_header(wet, 24, 48000) == 1);
        fclose(dry);
        fclose(wet);
    }
    puts("Mono capture and chunk-independent nominal-rate resampling passed");
}

static void test_restart_and_stop(void) {
    float samples[200] = {0};
    for (int iteration = 0; iteration < 100; ++iteration) {
        FILE *dry = tmpfile(), *wet = tmpfile();
        assert(dry && wet);
        assert(audio_recorder_start(fileno(dry), fileno(wet), 48000, 32, 32));
        audio_recorder_push_dry(samples, 100, 2, 0, 48000);
        audio_recorder_push_wet(samples, 100, 48000);
        audio_recorder_stop();
        audio_recorder_push_dry(samples, 100, 2, 0, 48000);
        assert(check_header(dry, 32, 48000) == 100);
        assert(check_header(wet, 32, 48000) == 100);
        fclose(dry);
        fclose(wet);
    }
    puts("100 immediate stops/restarts drain queued audio and finalize headers");
}

static void test_overflow(void) {
    FILE *dry = tmpfile(), *wet = tmpfile();
    assert(dry && wet);
    assert(audio_recorder_start(fileno(dry), fileno(wet), 48000, 16, 16));
    float samples[200] = {0};
    audio_recorder_push_dry(samples, 100, 2, 0, 48000);
    audio_recorder_push_dry(samples, 1000000, 2, 0, 48000);
    assert(audio_recorder_error() == AUDIO_RECORD_OVERFLOW);
    audio_recorder_push_dry(samples, 100, 2, 0, 48000);
    audio_recorder_stop();
    assert(check_header(dry, 16, 48000) == 100);
    assert(check_header(wet, 16, 48000) == 0);
    fclose(dry);
    fclose(wet);
    assert(!audio_recorder_start(-1, -1, 48000, 24, 24));
    assert(!audio_recorder_start(-1, -1, 48000, 20, 24));
    assert(!audio_recorder_start(-1, -1, 48000, 24, 20));
    puts("Queue overflow stops accepting audio without clearing saved DRY; invalid starts fail");
}

int main(int argc, char **argv) {
    int formats[] = {16, 24, 32};
    for (unsigned int dry = 0; dry < sizeof(formats) / sizeof(formats[0]); ++dry)
        for (unsigned int wet = 0; wet < sizeof(formats) / sizeof(formats[0]); ++wet)
            test_format(formats[dry], formats[wet]);
    test_resampling();
    test_restart_and_stop();
    test_overflow();
    if (argc > 2) {
        FILE *dry = fopen(argv[1], "wb"), *wet = fopen(argv[2], "wb");
        assert(dry && wet);
        assert(audio_recorder_start(fileno(dry), fileno(wet), 48000, 32, 24));
        float samples[4] = {1.25f, -1.25f, 1e-30f, -1e-30f};
        audio_recorder_push_dry(samples, 2, 2, 0, 48000);
        audio_recorder_push_wet(samples, 2, 48000);
        audio_recorder_stop();
        assert(audio_recorder_error() == AUDIO_RECORD_OK);
        fclose(dry);
        fclose(wet);
    }
    return 0;
}
