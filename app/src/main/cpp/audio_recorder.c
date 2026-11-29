#include "audio_recorder.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define RECORD_WRITE_BYTES 16384
#define RECORD_BATCH_FRAMES 2048

typedef struct {
    float left, right;
    int rate;
} RecordFrame;

typedef struct {
    RecordFrame *frames;
    uint32_t capacity;
    atomic_uint read, write, producers;
    FILE *file;
    uint32_t bytes;
    int bits;
    int source_rate, has_previous;
    float previous[2];
    double position;
    uint8_t encoded[RECORD_WRITE_BYTES];
    size_t encoded_bytes;
} RecordQueue;

static struct {
    RecordQueue dry, wet;
    atomic_int accepting, running, error;
    pthread_t thread;
    int started, rate;
} recorder;

static void record_fail(int error) {
    int expected = AUDIO_RECORD_OK;
    atomic_compare_exchange_strong(&recorder.error, &expected, error);
    atomic_store(&recorder.accepting, 0);
}

static void write_u16(FILE *file, uint16_t value) {
    uint8_t bytes[2] = {(uint8_t)value, (uint8_t)(value >> 8)};
    fwrite(bytes, 1, sizeof(bytes), file);
}

static void write_u32(FILE *file, uint32_t value) {
    uint8_t bytes[4] = {(uint8_t)value, (uint8_t)(value >> 8),
                        (uint8_t)(value >> 16), (uint8_t)(value >> 24)};
    fwrite(bytes, 1, sizeof(bytes), file);
}

static uint32_t record_header_size(const RecordQueue *queue) {
    return queue->bits == 32 ? 58u : 44u;
}

static int write_header(RecordQueue *queue) {
    FILE *file = queue->file;
    if (fseek(file, 0, SEEK_SET) != 0) return 0;
    fwrite("RIFF", 1, 4, file);
    write_u32(file, record_header_size(queue) - 8u + queue->bytes);
    fwrite("WAVEfmt ", 1, 8, file);
    write_u32(file, queue->bits == 32 ? 18 : 16);
    write_u16(file, queue->bits == 32 ? 3 : 1);
    write_u16(file, 2);
    write_u32(file, (uint32_t)recorder.rate);
    write_u32(file, (uint32_t)(recorder.rate * queue->bits / 4));
    write_u16(file, (uint16_t)(queue->bits / 4));
    write_u16(file, (uint16_t)queue->bits);
    if (queue->bits == 32) {
        write_u16(file, 0);
        fwrite("fact", 1, 4, file);
        write_u32(file, 4);
        write_u32(file, queue->bytes / 8u);
    }
    fwrite("data", 1, 4, file);
    write_u32(file, queue->bytes);
    return !ferror(file);
}

static int flush_encoded(RecordQueue *queue) {
    if (!queue->encoded_bytes) return 1;
    if (queue->encoded_bytes > UINT32_MAX - (record_header_size(queue) - 8u) - queue->bytes) {
        record_fail(AUDIO_RECORD_SIZE_LIMIT);
        return 0;
    }
    size_t written = fwrite(queue->encoded, 1, queue->encoded_bytes, queue->file);
    queue->bytes += (uint32_t)(written - written % (size_t)(queue->bits / 4));
    if (written != queue->encoded_bytes) {
        record_fail(AUDIO_RECORD_IO_ERROR);
        return 0;
    }
    queue->encoded_bytes = 0;
    return 1;
}

static int encode_frame(RecordQueue *queue, float left, float right) {
    int sample_bytes = queue->bits / 8;
    if (queue->encoded_bytes + (size_t)sample_bytes * 2 > sizeof(queue->encoded) &&
        !flush_encoded(queue)) return 0;
    float samples[2] = {left, right};
    double scale = (double)(1ull << (queue->bits - 1));
    for (int channel = 0; channel < 2; ++channel) {
        uint32_t representation;
        memcpy(&representation, &samples[channel], sizeof(representation));
        int finite = (representation & 0x7f800000u) != 0x7f800000u;
        uint32_t packed;
        if (queue->bits == 32) {
            packed = finite ? representation : 0u;
        } else {
            double sample = finite ? samples[channel] : 0.0;
            if (sample < -1.0) sample = -1.0;
            if (sample > 1.0) sample = 1.0;
            int64_t value = llround(sample * scale);
            if (value >= (int64_t)scale) value = (int64_t)scale - 1;
            packed = (uint32_t)value;
        }
        for (int byte = 0; byte < sample_bytes; ++byte)
            queue->encoded[queue->encoded_bytes++] = (uint8_t)(packed >> (byte * 8));
    }
    return 1;
}

static int finish_resampling(RecordQueue *queue) {
    if (queue->has_previous) {
        double step = (double)queue->source_rate / recorder.rate;
        while (queue->position < 1.0) {
            if (!encode_frame(queue, queue->previous[0], queue->previous[1])) return 0;
            queue->position += step;
        }
        queue->has_previous = 0;
    }
    return 1;
}

static int write_frame(RecordQueue *queue, const RecordFrame *frame) {
    if (queue->source_rate != frame->rate) {
        if (!finish_resampling(queue)) return 0;
        queue->source_rate = frame->rate;
        queue->position = 0.0;
    }
    if (frame->rate == recorder.rate) return encode_frame(queue, frame->left, frame->right);
    if (queue->has_previous) {
        double step = (double)frame->rate / recorder.rate;
        while (queue->position < 1.0) {
            float fraction = (float)queue->position;
            float left = queue->previous[0] + (frame->left - queue->previous[0]) * fraction;
            float right = queue->previous[1] + (frame->right - queue->previous[1]) * fraction;
            if (!encode_frame(queue, left, right)) return 0;
            queue->position += step;
        }
        queue->position -= 1.0;
    }
    queue->previous[0] = frame->left;
    queue->previous[1] = frame->right;
    queue->has_previous = 1;
    return 1;
}

static int drain_queue(RecordQueue *queue) {
    uint32_t read = atomic_load_explicit(&queue->read, memory_order_relaxed);
    uint32_t write = atomic_load_explicit(&queue->write, memory_order_acquire);
    uint32_t count = write - read;
    if (count > RECORD_BATCH_FRAMES) count = RECORD_BATCH_FRAMES;
    for (uint32_t index = 0; index < count; ++index) {
        if (!write_frame(queue, &queue->frames[(read + index) & (queue->capacity - 1u)])) return -1;
    }
    atomic_store_explicit(&queue->read, read + count, memory_order_release);
    if (!flush_encoded(queue)) return -1;
    return (int)count;
}

static void *record_worker(void *unused) {
    (void)unused;
    for (;;) {
        int dry = drain_queue(&recorder.dry);
        int wet = drain_queue(&recorder.wet);
        if (dry < 0 || wet < 0) return NULL;
        if (!dry && !wet) {
            if (!atomic_load_explicit(&recorder.running, memory_order_acquire)) {
                if (atomic_load_explicit(&recorder.dry.read, memory_order_relaxed) !=
                    atomic_load_explicit(&recorder.dry.write, memory_order_acquire) ||
                    atomic_load_explicit(&recorder.wet.read, memory_order_relaxed) !=
                    atomic_load_explicit(&recorder.wet.write, memory_order_acquire)) continue;
                break;
            }
            struct timespec wait = {0, 2000000};
            nanosleep(&wait, NULL);
        }
    }
    if (finish_resampling(&recorder.dry)) flush_encoded(&recorder.dry);
    if (finish_resampling(&recorder.wet)) flush_encoded(&recorder.wet);
    return NULL;
}

static void push_samples(RecordQueue *queue, const float *samples, int frames,
                         int channels, int pair, int rate) {
    atomic_fetch_add(&queue->producers, 1);
    if (!atomic_load(&recorder.accepting) ||
        !samples || frames <= 0 || channels <= 0 || rate <= 0) goto done;
    uint32_t write = atomic_load_explicit(&queue->write, memory_order_relaxed);
    uint32_t read = atomic_load_explicit(&queue->read, memory_order_acquire);
    if ((uint32_t)frames > queue->capacity - (write - read)) {
        record_fail(AUDIO_RECORD_OVERFLOW);
        goto done;
    }
    int first = pair >= 0 && pair <= (channels - 1) / 2 ? pair * 2 : 0;
    int second = first + 1 < channels ? first + 1 : first;
    for (int index = 0; index < frames; ++index) {
        RecordFrame *frame = &queue->frames[(write + (uint32_t)index) & (queue->capacity - 1u)];
        frame->left = samples[(size_t)index * channels + first];
        frame->right = samples[(size_t)index * channels + second];
        frame->rate = rate;
    }
    atomic_store_explicit(&queue->write, write + (uint32_t)frames, memory_order_release);
done:
    atomic_fetch_sub(&queue->producers, 1);
}

void audio_recorder_push_dry(const float *samples, int frames, int channels, int pair, int rate) {
    push_samples(&recorder.dry, samples, frames, channels, pair, rate);
}

void audio_recorder_push_wet(const float *samples, int frames, int rate) {
    push_samples(&recorder.wet, samples, frames, 2, 0, rate);
}

int audio_recorder_error(void) {
    return atomic_load_explicit(&recorder.error, memory_order_acquire);
}

static void close_queue(RecordQueue *queue) {
    if (queue->file) {
        if (!write_header(queue)) record_fail(AUDIO_RECORD_IO_ERROR);
        if (fclose(queue->file) != 0) record_fail(AUDIO_RECORD_IO_ERROR);
        queue->file = NULL;
    }
    free(queue->frames);
    queue->frames = NULL;
}

void audio_recorder_stop(void) {
    atomic_store(&recorder.accepting, 0);
    while (atomic_load(&recorder.dry.producers) || atomic_load(&recorder.wet.producers)) {
        struct timespec wait = {0, 100000};
        nanosleep(&wait, NULL);
    }
    atomic_store_explicit(&recorder.running, 0, memory_order_release);
    if (recorder.started) pthread_join(recorder.thread, NULL);
    recorder.started = 0;
    close_queue(&recorder.dry);
    close_queue(&recorder.wet);
}

static int open_queue(RecordQueue *queue, int fd, uint32_t capacity, int bits) {
    queue->capacity = capacity;
    queue->bits = bits;
    queue->bytes = 0;
    queue->source_rate = queue->has_previous = 0;
    queue->position = 0.0;
    queue->encoded_bytes = 0;
    atomic_store(&queue->read, 0);
    atomic_store(&queue->write, 0);
    queue->frames = calloc(capacity, sizeof(*queue->frames));
    if (!queue->frames) return 0;
    int owned_fd = dup(fd);
    if (owned_fd < 0) return 0;
    queue->file = fdopen(owned_fd, "wb");
    if (!queue->file) { close(owned_fd); return 0; }
    return write_header(queue);
}

int audio_recorder_start(int dry_fd, int wet_fd, int rate, int dry_bits, int wet_bits) {
    audio_recorder_stop();
    atomic_store(&recorder.error, AUDIO_RECORD_OK);
    if (rate < 8000 || rate > 192000 ||
        (dry_bits != 16 && dry_bits != 24 && dry_bits != 32) ||
        (wet_bits != 16 && wet_bits != 24 && wet_bits != 32)) return 0;
    recorder.rate = rate;
    uint32_t capacity = 1;
    while (capacity < (uint32_t)rate * 2u) capacity <<= 1;
    if (!open_queue(&recorder.dry, dry_fd, capacity, dry_bits) ||
        !open_queue(&recorder.wet, wet_fd, capacity, wet_bits)) {
        audio_recorder_stop();
        return 0;
    }
    atomic_store_explicit(&recorder.running, 1, memory_order_release);
    if (pthread_create(&recorder.thread, NULL, record_worker, NULL) != 0) {
        audio_recorder_stop();
        return 0;
    }
    recorder.started = 1;
    atomic_store(&recorder.accepting, 1);
    return 1;
}
