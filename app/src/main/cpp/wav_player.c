#define _FILE_OFFSET_BITS 64
#include "wav_player.h"

#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#ifdef _WIN32
#include <io.h>
#define seek_file _lseeki64
#else
#define seek_file lseek
#endif

static uint32_t little16(const unsigned char *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8);
}

static uint32_t little32(const unsigned char *bytes) {
    return little16(bytes) | (little16(bytes + 2) << 16);
}

static int read_at(int fd, uint64_t position, void *buffer, size_t bytes) {
    if (seek_file(fd, (int64_t)position, SEEK_SET) != (int64_t)position) return 0;
    size_t done = 0;
    while (done < bytes) {
        int count = (int)read(fd, (unsigned char *)buffer + done, bytes - done);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return 0;
        done += (size_t)count;
    }
    return 1;
}

typedef struct {
    int rate, channels, bits, format, block_align;
    uint64_t data_offset, total_frames;
} WavInfo;

static int parse_wav(int fd, WavInfo *info) {
    int64_t length = seek_file(fd, 0, SEEK_END);
    if (length < 0) return 7;
    unsigned char header[40];
    if (length < 12) return 2;
    if (!read_at(fd, 0, header, 12)) return 1;
    if (memcmp(header, "RIFF", 4) || memcmp(header + 8, "WAVE", 4)) return 2;
    uint64_t end = (uint64_t)little32(header + 4) + 8;
    if (end > (uint64_t)length) return 6;
    int have_format = 0, have_data = 0;
    uint64_t data_bytes = 0;
    memset(info, 0, sizeof(*info));
    for (uint64_t position = 12; position + 8 <= end;) {
        if (!read_at(fd, position, header, 8)) return 1;
        uint32_t size = little32(header + 4);
        uint64_t content = position + 8;
        if ((uint64_t)size > end - content) return 6;
        if (!memcmp(header, "fmt ", 4) && !have_format) {
            if (size < 16 || !read_at(fd, content, header, size < 40 ? size : 40)) return 2;
            info->format = (int)little16(header);
            info->channels = (int)little16(header + 2);
            info->rate = (int)little32(header + 4);
            info->block_align = (int)little16(header + 12);
            info->bits = (int)little16(header + 14);
            if (info->format == 0xfffe) {
                const unsigned char suffix[12] = {0, 0, 16, 0, 128, 0, 0, 170, 0, 56, 155, 113};
                if (size < 40 || little16(header + 16) < 22 ||
                        little16(header + 18) > (uint32_t)info->bits || memcmp(header + 28, suffix, 12)) return 3;
                info->format = (int)little32(header + 24);
            }
            if (info->channels < 1 || info->channels > 2 || info->rate < 8000 || info->rate > 384000 ||
                    (info->format != 1 && info->format != 3) ||
                    (info->format == 3 && info->bits != 32) ||
                    (info->bits != 8 && info->bits != 16 && info->bits != 24 && info->bits != 32) ||
                    info->block_align != info->channels * (info->bits / 8)) return 3;
            have_format = 1;
        } else if (!memcmp(header, "data", 4) && !have_data) {
            info->data_offset = content;
            data_bytes = size;
            have_data = 1;
        }
        if (have_format && have_data) break;
        position = content + size + (size & 1u);
    }
    if (!have_format || !have_data || !data_bytes || data_bytes % (uint64_t)info->block_align) return 2;
    info->total_frames = data_bytes / (uint64_t)info->block_align;
    return 0;
}

static float decode_sample(const unsigned char *bytes, int bits, int format) {
    if (format == 3) {
        uint32_t raw = little32(bytes);
        float value;
        if ((raw & 0x7f800000u) == 0x7f800000u) return 0.f;
        memcpy(&value, &raw, sizeof(value));
        return value;
    }
    if (bits == 8) return ((int)bytes[0] - 128) / 128.f;
    if (bits == 16) return (float)((int)little16(bytes) - (bytes[1] & 128 ? 65536 : 0)) / 32768.f;
    if (bits == 24) {
        int value = (int)little16(bytes) | ((int)bytes[2] << 16);
        if (value & 0x800000) value -= 0x1000000;
        return (float)value / 8388608.f;
    }
    return (float)((double)(int32_t)little32(bytes) / 2147483648.0);
}

static void *wav_worker(void *argument) {
    WavPlayer *player = argument;
    unsigned char bytes[4096 * 8];
    float decoded[4096 * 2];
    pthread_mutex_lock(&player->lock);
    while (!player->stopping) {
        uint64_t consumed = (uint64_t)player->position;
        uint64_t queued = player->write_frame - consumed;
        if (player->fd < 0 || player->error || player->write_frame >= player->total_frames || queued >= WAV_PLAYER_CAPACITY) {
            pthread_cond_wait(&player->ready, &player->lock);
            continue;
        }
        uint64_t first = player->write_frame, generation = player->generation;
        uint64_t count = player->total_frames - first;
        if (count > WAV_PLAYER_CAPACITY - queued) count = WAV_PLAYER_CAPACITY - queued;
        if (count > 4096) count = 4096;
        int fd = dup(player->fd), channels = player->channels, bits = player->bits;
        int format = player->format, alignment = player->block_align;
        uint64_t offset = player->data_offset + first * (uint64_t)alignment;
        pthread_mutex_unlock(&player->lock);
        pthread_mutex_lock(&player->io_lock);
        int success = fd >= 0 && read_at(fd, offset, bytes, (size_t)count * alignment);
        pthread_mutex_unlock(&player->io_lock);
        if (fd >= 0) close(fd);
        if (success) {
            for (uint64_t frame = 0; frame < count; ++frame) {
                const unsigned char *sample = bytes + frame * (uint64_t)alignment;
                decoded[frame * 2] = decode_sample(sample, bits, format);
                decoded[frame * 2 + 1] = channels == 1 ? decoded[frame * 2] : decode_sample(sample + bits / 8, bits, format);
            }
        }
        pthread_mutex_lock(&player->lock);
        if (generation != player->generation) continue;
        if (!success) { player->error = 1; player->playing = 0; continue; }
        for (uint64_t frame = 0; frame < count; ++frame) {
            size_t slot = (size_t)((first + frame) % WAV_PLAYER_CAPACITY) * 2;
            player->ring[slot] = decoded[frame * 2];
            player->ring[slot + 1] = decoded[frame * 2 + 1];
        }
        player->write_frame += count;
    }
    pthread_mutex_unlock(&player->lock);
    return NULL;
}

int wav_player_load(WavPlayer *player, int source_fd) {
    pthread_mutex_lock(&player->control_lock);
    int fd = dup(source_fd);
    if (fd < 0) { pthread_mutex_unlock(&player->control_lock); return 1; }
    WavInfo info;
    pthread_mutex_lock(&player->io_lock);
    int error = parse_wav(fd, &info);
    pthread_mutex_unlock(&player->io_lock);
    if (error) { close(fd); pthread_mutex_unlock(&player->control_lock); return error; }
    float *ring = player->ring;
    if (!ring) ring = malloc(WAV_PLAYER_CAPACITY * 2 * sizeof(float));
    if (!ring) { close(fd); pthread_mutex_unlock(&player->control_lock); return 4; }
    pthread_mutex_lock(&player->lock);
    if (!player->worker_started) {
        if (pthread_create(&player->worker, NULL, wav_worker, player) != 0) {
            pthread_mutex_unlock(&player->lock);
            if (ring != player->ring) free(ring);
            close(fd);
            pthread_mutex_unlock(&player->control_lock);
            return 5;
        }
        player->worker_started = 1;
    }
    int previous_fd = player->fd;
    player->ring = ring;
    player->fd = fd;
    player->rate = info.rate; player->channels = info.channels; player->bits = info.bits;
    player->format = info.format; player->block_align = info.block_align;
    player->data_offset = info.data_offset; player->total_frames = info.total_frames;
    player->position = 0.0; player->write_frame = 0; player->generation++;
    player->error = 0; player->playing = 1;
    pthread_cond_signal(&player->ready);
    pthread_mutex_unlock(&player->lock);
    if (previous_fd >= 0) close(previous_fd);
    pthread_mutex_unlock(&player->control_lock);
    return 0;
}

static void seek_locked(WavPlayer *player, uint64_t frame) {
    if (frame > player->total_frames) frame = player->total_frames;
    player->position = (double)frame;
    player->write_frame = frame;
    player->generation++;
    player->error = 0;
    pthread_cond_signal(&player->ready);
}

void wav_player_stop(WavPlayer *player) {
    pthread_mutex_lock(&player->lock);
    if (player->fd >= 0) {
        player->playing = 0;
        seek_locked(player, 0);
    }
    pthread_mutex_unlock(&player->lock);
}

void wav_player_seek(WavPlayer *player, int64_t milliseconds) {
    pthread_mutex_lock(&player->lock);
    if (player->fd >= 0) {
        uint64_t end_ms = (player->total_frames * 1000 + (uint64_t)player->rate - 1) / (uint64_t)player->rate;
        uint64_t frame = milliseconds <= 0 ? 0 :
                (uint64_t)milliseconds >= end_ms ? player->total_frames : (uint64_t)milliseconds * (uint64_t)player->rate / 1000;
        seek_locked(player, frame);
    }
    pthread_mutex_unlock(&player->lock);
}

void wav_player_play(WavPlayer *player, int playing) {
    pthread_mutex_lock(&player->lock);
    if (player->fd >= 0) {
        if (playing && player->position >= (double)player->total_frames) seek_locked(player, 0);
        player->playing = playing != 0;
    }
    pthread_mutex_unlock(&player->lock);
}

int wav_player_render(WavPlayer *player, float *stereo, int frames, int rate) {
    if (frames <= 0 || rate <= 0) return 0;
    memset(stereo, 0, (size_t)frames * 2 * sizeof(float));
    pthread_mutex_lock(&player->lock);
    int rendered = 0;
    if (player->fd >= 0 && player->playing && !player->error) {
        double step = (double)player->rate / rate;
        for (; rendered < frames && player->position < (double)player->total_frames; ++rendered) {
            uint64_t first = (uint64_t)player->position;
            uint64_t needed = first + (uint64_t)ceil(step) + 1;
            if (needed > player->total_frames) needed = player->total_frames;
            if (player->write_frame < needed) break;
            uint64_t second = first + 1 < player->total_frames ? first + 1 : first;
            double fraction = player->position - (double)first;
            for (int channel = 0; channel < 2; ++channel) {
                float before = player->ring[(first % WAV_PLAYER_CAPACITY) * 2 + channel];
                float after = player->ring[(second % WAV_PLAYER_CAPACITY) * 2 + channel];
                stereo[rendered * 2 + channel] = (float)(before + ((double)after - before) * fraction);
            }
            player->position = fmin(player->position + step, (double)player->total_frames);
        }
        if (player->position >= (double)player->total_frames) player->playing = 0;
        pthread_cond_signal(&player->ready);
    }
    pthread_mutex_unlock(&player->lock);
    return rendered;
}

void wav_player_status(WavPlayer *player, int64_t status[9]) {
    pthread_mutex_lock(&player->lock);
    status[0] = player->fd >= 0; status[1] = player->playing;
    status[2] = player->rate > 0 ? (int64_t)(player->position * 1000.0 / player->rate) : 0;
    status[3] = player->rate > 0 ? (int64_t)(player->total_frames * 1000 / (uint64_t)player->rate) : 0;
    status[4] = player->rate; status[5] = player->channels; status[6] = player->bits;
    status[7] = player->format; status[8] = player->error;
    pthread_mutex_unlock(&player->lock);
}

void wav_player_release(WavPlayer *player) {
    pthread_mutex_lock(&player->control_lock);
    pthread_mutex_lock(&player->lock);
    int fd = player->fd;
    float *ring = player->ring;
    player->stopping = 1;
    player->playing = 0;
    player->fd = -1;
    player->ring = NULL;
    player->generation++;
    player->error = 0;
    player->rate = player->channels = player->bits = player->format = player->block_align = 0;
    player->data_offset = player->total_frames = player->write_frame = 0;
    player->position = 0.0;
    pthread_cond_signal(&player->ready);
    pthread_mutex_unlock(&player->lock);
    if (player->worker_started) pthread_join(player->worker, NULL);
    if (fd >= 0) close(fd);
    free(ring);
    pthread_mutex_lock(&player->lock);
    player->worker_started = 0;
    player->stopping = 0;
    pthread_mutex_unlock(&player->lock);
    pthread_mutex_unlock(&player->control_lock);
}

void wav_player_destroy(WavPlayer *player) {
    wav_player_release(player);
    pthread_cond_destroy(&player->ready);
    pthread_mutex_destroy(&player->lock);
    pthread_mutex_destroy(&player->io_lock);
    pthread_mutex_destroy(&player->control_lock);
}
