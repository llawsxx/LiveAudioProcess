#define _POSIX_C_SOURCE 200809L
#include "wav_player.h"
#include <assert.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#define O_BINARY 0
#endif

static WavPlayer player = WAV_PLAYER_INITIALIZER;
static WavPlayer independent = WAV_PLAYER_INITIALIZER;
static const char *fixtures;

static void wait_worker(void) {
#ifdef _WIN32
    Sleep(1);
#else
    struct timespec delay = {0, 1000000};
    nanosleep(&delay, NULL);
#endif
}

static int load_file(WavPlayer *target, const char *name) {
    char path[2048];
    snprintf(path, sizeof(path), "%s/%s", fixtures, name);
    int fd = open(path, O_RDONLY | O_BINARY);
    assert(fd >= 0);
    int result = wav_player_load(target, fd);
    close(fd);
    return result;
}

static void render_exact(WavPlayer *target, float *stereo, int frames, int rate) {
    int completed = 0, retries = 0;
    while (completed < frames) {
        int rendered = wav_player_render(target, stereo + completed * 2, frames - completed, rate);
        completed += rendered;
        if (!rendered) {
            assert(++retries < 5000);
            wait_worker();
        }
    }
}

static float pattern(int frame) {
    return ((frame % 128) - 64) / 128.f;
}

static void check_samples(const char *name, int channels, int bits, int format) {
    assert(load_file(&player, name) == 0);
    int64_t status[9];
    wav_player_status(&player, status);
    assert(status[0] == 1 && status[1] == 1 && status[2] == 0 && status[3] == 1000);
    assert(status[4] == 8000 && status[5] == channels && status[6] == bits && status[7] == format && status[8] == 0);
    float stereo[128 * 2];
    render_exact(&player, stereo, 128, 8000);
    for (int frame = 0; frame < 128; ++frame) {
        float expected = pattern(frame);
        if (format == 3 && frame >= 100 && frame <= 103) {
            expected = frame == 100 ? 1.5f : frame == 101 ? -2.f : 0.f;
        }
        assert(isfinite(stereo[frame * 2]));
        assert(fabsf(stereo[frame * 2] - expected) < 1e-6f);
        assert(fabsf(stereo[frame * 2 + 1] - (channels == 1 ? expected : -expected)) < 1e-6f);
    }
}

static void check_transport(void) {
    assert(load_file(&player, "long.wav") == 0);
    float stereo[1024 * 2];
    wav_player_play(&player, 0);
    wav_player_seek(&player, 15000);
    memset(stereo, 1, sizeof(stereo));
    assert(wav_player_render(&player, stereo, 1024, 8000) == 0);
    for (int sample = 0; sample < 2048; ++sample) assert(stereo[sample] == 0.f);
    int64_t status[9];
    wav_player_status(&player, status);
    assert(status[1] == 0 && status[2] == 15000 && status[3] == 20000);
    wav_player_play(&player, 1);
    render_exact(&player, stereo, 32, 8000);
    for (int frame = 0; frame < 32; ++frame) assert(stereo[frame * 2] == pattern(120000 + frame));
    for (int iteration = 0; iteration < 100; ++iteration) {
        int milliseconds = (iteration * 977) % 19900;
        wav_player_seek(&player, milliseconds);
        render_exact(&player, stereo, 32, 8000);
        for (int frame = 0; frame < 32; ++frame) assert(stereo[frame * 2] == pattern(milliseconds * 8 + frame));
    }
    const char *invalid[] = {"unsupported.wav", "truncated.wav", "invalid.wav", "bad-guid.wav"};
    wav_player_seek(&player, 100);
    for (unsigned int index = 0; index < sizeof(invalid) / sizeof(invalid[0]); ++index) {
        assert(load_file(&player, invalid[index]) != 0);
    }
    wav_player_status(&player, status);
    assert(status[2] == 100 && status[3] == 20000 && status[8] == 0);
    render_exact(&player, stereo, 32, 8000);
    assert(stereo[0] == pattern(800));
    wav_player_seek(&player, 999999);
    assert(wav_player_render(&player, stereo, 32, 8000) == 0);
    wav_player_status(&player, status);
    assert(status[1] == 0 && status[2] == status[3]);
    wav_player_play(&player, 1);
    render_exact(&player, stereo, 32, 8000);
    assert(stereo[0] == pattern(0));
    wav_player_seek(&player, -100);
    wav_player_status(&player, status);
    assert(status[2] == 0);
    assert(load_file(&independent, "pcm8-1.wav") == 0);
    render_exact(&independent, stereo, 16, 8000);
    wav_player_seek(&player, 500);
    wav_player_status(&independent, status);
    assert(status[2] == 2 && status[3] == 1000);
}

static void check_conversion(const char *name, int source_rate) {
    assert(load_file(&player, name) == 0);
    float stereo[256 * 2];
    int completed = 0, retries = 0;
    int64_t status[9];
    while (1) {
        int rendered = wav_player_render(&player, stereo, 256, 48000);
        for (int frame = 0; frame < rendered; ++frame) {
            double position = (double)(completed + frame) * source_rate / 48000.0;
            int first = (int)position;
            if (first >= source_rate) { first = source_rate - 1; position = first; }
            int second = first + 1 < source_rate ? first + 1 : first;
            float expected = (float)(pattern(first) + (pattern(second) - pattern(first)) * (position - first));
            assert(fabsf(stereo[frame * 2] - expected) < 2e-5f);
            assert(fabsf(stereo[frame * 2 + 1] + expected) < 2e-5f);
        }
        completed += rendered;
        wav_player_status(&player, status);
        if (!status[1]) break;
        if (!rendered) { assert(++retries < 5000); wait_worker(); }
    }
    assert(abs(completed - 48000) <= 1);
    assert(status[2] == status[3] && status[3] == 1000);
}

static void assert_released(WavPlayer *target) {
    int64_t status[9];
    wav_player_status(target, status);
    for (int field = 0; field < 9; ++field) assert(status[field] == 0);
    pthread_mutex_lock(&target->lock);
    assert(target->fd == -1 && target->ring == NULL && target->worker_started == 0 && target->stopping == 0);
    pthread_mutex_unlock(&target->lock);
    float stereo[64];
    memset(stereo, 1, sizeof(stereo));
    assert(wav_player_render(target, stereo, 32, 8000) == 0);
    for (int sample = 0; sample < 64; ++sample) assert(stereo[sample] == 0.f);
}

static void check_unseekable_source(void) {
    int64_t before[9], after[9];
    wav_player_status(&player, before);
    int descriptors[2];
#ifdef _WIN32
    assert(_pipe(descriptors, 4096, O_BINARY) == 0);
#else
    assert(pipe(descriptors) == 0);
#endif
    unsigned char marker = 0x5a, received = 0;
    assert(write(descriptors[1], &marker, 1) == 1);
    int result = wav_player_load(&player, descriptors[0]);
    assert(result != 0);
#ifndef _WIN32
    assert(result == 7);
#endif
    close(descriptors[1]);
    assert(read(descriptors[0], &received, 1) == 1 && received == marker);
    assert(read(descriptors[0], &received, 1) == 0);
    close(descriptors[0]);
    wav_player_status(&player, after);
    for (int field = 0; field < 9; ++field) assert(before[field] == after[field]);
    if (!before[0]) assert_released(&player);
}

static void check_stop(void) {
    assert(load_file(&player, "long.wav") == 0);
    wav_player_seek(&player, 15000);
    float stereo[64];
    render_exact(&player, stereo, 32, 8000);
    wav_player_stop(&player);
    int64_t status[9];
    wav_player_status(&player, status);
    assert(status[0] == 1 && status[1] == 0 && status[2] == 0 && status[3] == 20000);
    assert(player.ring != NULL && player.worker_started == 1);
    assert(wav_player_render(&player, stereo, 32, 8000) == 0);
    for (int sample = 0; sample < 64; ++sample) assert(stereo[sample] == 0.f);
    wav_player_stop(&player);
    wav_player_play(&player, 1);
    render_exact(&player, stereo, 32, 8000);
    for (int frame = 0; frame < 32; ++frame) assert(stereo[frame * 2] == pattern(frame));
}

typedef struct {
    WavPlayer *player;
    atomic_int done;
} RenderCheck;

static void *render_background(void *argument) {
    RenderCheck *check = argument;
    float stereo[128];
    while (!atomic_load(&check->done)) {
        wav_player_render(check->player, stereo, 64, 8000);
        for (int sample = 0; sample < 128; ++sample) {
            assert(isfinite(stereo[sample]) && fabsf(stereo[sample]) <= .5f);
        }
        wait_worker();
    }
    return NULL;
}

static void check_release(void) {
    wav_player_release(&player);
    assert_released(&player);
    wav_player_release(&player);
    wav_player_stop(&player);
    wav_player_play(&player, 1);
    wav_player_seek(&player, 100);
    assert_released(&player);
    RenderCheck check = {&player, ATOMIC_VAR_INIT(0)};
    pthread_t renderer;
    assert(pthread_create(&renderer, NULL, render_background, &check) == 0);
    for (int iteration = 0; iteration < 40; ++iteration) {
        assert(load_file(&player, "long.wav") == 0);
        wav_player_seek(&player, iteration * 373);
        if (iteration % 2) wav_player_play(&player, 0);
        if (iteration % 3) wait_worker();
        wav_player_release(&player);
        assert_released(&player);
        assert(load_file(&player, "invalid.wav") != 0);
        assert_released(&player);
    }
    atomic_store(&check.done, 1);
    assert(pthread_join(renderer, NULL) == 0);
    int64_t status[9];
    wav_player_status(&independent, status);
    assert(status[0] == 1 && status[2] == 2);
    assert(load_file(&player, "pcm16-1.wav") == 0);
    float stereo[64];
    render_exact(&player, stereo, 32, 8000);
    for (int frame = 0; frame < 32; ++frame) assert(stereo[frame * 2] == pattern(frame));
    wav_player_release(&player);
    assert_released(&player);
}

int main(int argc, char **argv) {
    assert(argc == 2);
    fixtures = argv[1];
    assert_released(&player);
    wav_player_release(&player);
    assert_released(&player);
    check_unseekable_source();
    char name[64];
    for (int bits = 8; bits <= 32; bits += 8) {
        for (int channels = 1; channels <= 2; ++channels) {
            snprintf(name, sizeof(name), "pcm%d-%d.wav", bits, channels);
            check_samples(name, channels, bits, 1);
        }
    }
    check_samples("float.wav", 2, 32, 3);
    check_samples("extensible.wav", 2, 24, 1);
    check_samples("extensible-float.wav", 1, 32, 3);
    check_samples("data-first.wav", 1, 16, 1);
    check_transport();
    check_unseekable_source();
    check_conversion("44100.wav", 44100);
    check_conversion("96000.wav", 96000);
    assert(load_file(&player, "single.wav") == 0);
    float stereo[2];
    render_exact(&player, stereo, 1, 8000);
    assert(stereo[0] == -.5f && stereo[1] == -.5f);
    int64_t status[9];
    wav_player_status(&player, status);
    assert(status[1] == 0);
    check_stop();
    check_release();
    wav_player_destroy(&independent);
    wav_player_destroy(&player);
    puts("WAV decoding, streaming, seek, unseekable-source rejection, transport, resource release and sample-rate conversion passed");
    return 0;
}
