#ifndef AUDIOPROCESS_WAV_PLAYER_H
#define AUDIOPROCESS_WAV_PLAYER_H

#include <pthread.h>
#include <stdint.h>

#define WAV_PLAYER_CAPACITY 65536
#define WAV_PLAYER_INITIALIZER {.lock = PTHREAD_MUTEX_INITIALIZER, .io_lock = PTHREAD_MUTEX_INITIALIZER, .control_lock = PTHREAD_MUTEX_INITIALIZER, .ready = PTHREAD_COND_INITIALIZER, .fd = -1}

typedef struct {
    pthread_mutex_t lock, io_lock, control_lock;
    pthread_cond_t ready;
    pthread_t worker;
    int fd, worker_started, stopping, playing, error;
    int rate, channels, bits, format, block_align;
    uint64_t data_offset, total_frames, write_frame, generation;
    double position;
    float *ring;
} WavPlayer;

int wav_player_load(WavPlayer *player, int fd);
void wav_player_play(WavPlayer *player, int playing);
void wav_player_stop(WavPlayer *player);
void wav_player_release(WavPlayer *player);
void wav_player_seek(WavPlayer *player, int64_t milliseconds);
int wav_player_render(WavPlayer *player, float *stereo, int frames, int rate);
void wav_player_status(WavPlayer *player, int64_t status[9]);
void wav_player_destroy(WavPlayer *player);

#endif
