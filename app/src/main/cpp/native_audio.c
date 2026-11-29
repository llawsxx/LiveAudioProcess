#include <aaudio/AAudio.h>
#include <jni.h>
#include <android/log.h>
#include <errno.h>
#include <limits.h>
#include <linux/futex.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/ip.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#include "convolution_reverb.h"
#include "input_clock_correction.h"
#include "parametric_eq.h"
#include "harmonic_exciter.h"
#include "loudness_peak.h"
#include "test_music.h"
#include "usb_host_bridge.h"
#include "wifi_aac_bridge.h"
#include "wifi_opus_bridge.h"

#define TAG "AudioProcessNative"
#define NET_LOG_LINES 1000
#define NET_LOG_LINE_BYTES 256
static uint64_t now_ns(void);
static pthread_mutex_t g_log_lock = PTHREAD_MUTEX_INITIALIZER;
static char g_log_lines[NET_LOG_LINES][NET_LOG_LINE_BYTES];
static int g_log_write, g_log_count;
static void app_log_print(android_LogPriority priority, const char *fmt, ...) {
    va_list args, copy;
    va_start(args, fmt);
    va_copy(copy, args);
    __android_log_vprint(priority, TAG, fmt, args);
    pthread_mutex_lock(&g_log_lock);
    struct timespec wall_time;
    struct tm local_time;
    clock_gettime(CLOCK_REALTIME,&wall_time);
    localtime_r(&wall_time.tv_sec,&local_time);
    int prefix=snprintf(g_log_lines[g_log_write],NET_LOG_LINE_BYTES,
                        "%04d-%02d-%02d %02d:%02d:%02d.%03ld %c | ",
                        local_time.tm_year+1900,local_time.tm_mon+1,local_time.tm_mday,
                        local_time.tm_hour,local_time.tm_min,local_time.tm_sec,
                        wall_time.tv_nsec/1000000L,
                        priority==ANDROID_LOG_ERROR?'E':'I');
    if(prefix<0)prefix=0;
    if(prefix>=NET_LOG_LINE_BYTES)prefix=NET_LOG_LINE_BYTES-1;
    vsnprintf(g_log_lines[g_log_write]+prefix,NET_LOG_LINE_BYTES-(size_t)prefix,fmt,copy);
    g_log_write=(g_log_write+1)%NET_LOG_LINES;
    if(g_log_count<NET_LOG_LINES)g_log_count++;
    pthread_mutex_unlock(&g_log_lock);
    va_end(copy);
    va_end(args);
}
#define LOGE(...) app_log_print(ANDROID_LOG_ERROR, __VA_ARGS__)
#define LOGI(...) app_log_print(ANDROID_LOG_INFO, __VA_ARGS__)
#define MAX_FRAMES 2048
#define NET_PCM_MAX_PACKET_FRAMES 9600
#define NET_UDP_MAX_PAYLOAD_BYTES 65507
#define NET_AAC_FRAMES 1024
#define NET_AAC_MAX_PACKET_BYTES 8192
#define NET_AAC_MAX_FRAMES_PER_PACKET 10
#define NET_COMPRESSED_STORED_PACKET_BYTES 16384
#define NET_AAC_STORED_PACKET_BYTES NET_COMPRESSED_STORED_PACKET_BYTES
#define NET_OPUS_STORED_PACKET_BYTES NET_COMPRESSED_STORED_PACKET_BYTES
#define NET_OPUS_MAX_FRAME_SAMPLES 2880
#define NET_AAC_JITTER_SLOTS 128
#define NET_JITTER_SLOTS 1024
#define NET_OPUS_JITTER_SLOTS 128
#define NET_REORDER_BACKTRACK_PACKETS 8
#define NET_PROTOCOL_VERSION 3
#define NET_TRANSPORT_UDP 0
#define NET_TRANSPORT_TCP 1
#define NET_TCP_BUFFER_BYTES 262144
#define NET_TCP_RECEIVE_BUFFER_BYTES (1024 * 1024)
#define NET_TCP_SEND_BUFFER_BYTES (512 * 1024)
#define NET_UDP_RECEIVE_BUFFER_BYTES (1024 * 1024)
#define NET_UDP_SEND_BUFFER_BYTES (512 * 1024)
#define NET_CONTROL_MAGIC 0x50464354u
#define NET_CONTROL_RETRANSMIT 1u
#define NET_RETRANSMIT_CACHE_SLOTS 32
#define NET_RETRANSMIT_MAX_REQUESTS 3
#define NET_RETRANSMIT_WAIT_NS 30000000ull
#define DSP_VALUE_COUNT (16 + EXCITER_PARAMETER_COUNT)
#define MAX_INPUT_CHANNELS 8

typedef struct __attribute__((packed)) { uint32_t magic; uint16_t version; uint8_t codec; uint8_t channels; uint32_t rate; uint32_t frames; uint64_t timestamp_ns; uint32_t sequence; } NetHeader;
typedef struct __attribute__((packed)) { uint32_t magic; uint16_t version; uint8_t type; uint8_t reserved; uint32_t sequence; } NetControl;
typedef struct {
    uint32_t sequence;
    uint32_t size;
    int valid;
    uint8_t data[NET_UDP_MAX_PAYLOAD_BYTES];
} NetRetransmitSlot;
enum {
    NET_ERROR_NONE = 0,
    NET_ERROR_INVALID_ROLE = 1,
    NET_ERROR_INVALID_TRANSPORT = 2,
    NET_ERROR_INVALID_CODEC = 3,
    NET_ERROR_INVALID_SAMPLE_RATE = 4,
    NET_ERROR_INVALID_HOST = 5,
    NET_ERROR_INVALID_PORT = 6,
    NET_ERROR_AAC_INIT = 7,
    NET_ERROR_SOCKET = 8,
    NET_ERROR_ADDRESS_IN_USE = 9,
    NET_ERROR_BIND = 10,
    NET_ERROR_LISTEN = 11,
    NET_ERROR_CONNECT = 12,
    NET_ERROR_TCP_WAITING_DATA = 13,
    NET_ERROR_PACKET_TOO_SHORT = 20,
    NET_ERROR_MAGIC_MISMATCH = 21,
    NET_ERROR_VERSION_MISMATCH = 22,
    NET_ERROR_CODEC_MISMATCH = 23,
    NET_ERROR_CHANNEL_MISMATCH = 24,
    NET_ERROR_RATE_MISMATCH = 25,
    NET_ERROR_FRAMES_MISMATCH = 26,
    NET_ERROR_PCM_FORMAT_MISMATCH = 27,
    NET_ERROR_AAC_PACKET_SIZE = 28,
    NET_ERROR_AAC_DECODE = 29,
    NET_ERROR_TCP_FRAMING = 30,
    NET_ERROR_TCP_RECEIVE = 31,
    NET_ERROR_PEER_DISCONNECTED = 32,
    NET_ERROR_OPUS_INIT = 33,
    NET_ERROR_OPUS_PACKET_SIZE = 34,
    NET_ERROR_OPUS_DECODE = 35
};
typedef struct {
    uint32_t sequence;
    uint32_t frames;
    uint32_t offset;
    int valid;
    float *samples;
} NetJitterSlot;
typedef struct {
    uint32_t sequence;
    uint32_t size;
    uint32_t frames;
    int valid;
    uint8_t data[NET_COMPRESSED_STORED_PACKET_BYTES];
} NetCompressedJitterSlot;
#define RECORD_QUEUE_BLOCKS 32
#define LOUDNESS_SUBBLOCKS 30
#define LOUDNESS_GATE_BLOCKS 300
#define LOUDNESS_LRA_BLOCKS 30
typedef struct {
    int frames;
    int16_t dry[MAX_FRAMES * 2];
    int16_t wet[MAX_FRAMES * 2];
} RecordBlock;
typedef struct {
    atomic_uint sequence;
    atomic_ullong frames, time_ns;
} CallbackClock;

typedef struct {
    AAudioStream *input, *output;
    pthread_t thread;
    pthread_t net_rx_thread;
    atomic_int running, recording, flags;
    atomic_int net_rx_worker_running, net_rx_worker_started;
    _Atomic(float) levels[6];
    _Atomic(float) loudness_applied_gain;
    _Atomic(float) loudness_base_gain;
    _Atomic(float) loudness_peak_gain;
    _Atomic(float) peak_levels[4];
    uint64_t peak_hold_until_ns[4];
    float waveform_dry[512], waveform_wet[512];
    float waveform_difference[512], waveform_wet_difference[512];
    int waveform_count, waveform_pos;
    pthread_mutex_t waveform_lock;
    int rate, output_rate, frames, in_channels, pair;
    double output_resample_phase, input_resample_phase;
    int input_rate;
    CallbackClock input_callback_clock, output_callback_clock;
    InputClockCorrection input_clock;
    double input_clock_ratio;
    uint64_t input_clock_next_poll_ns, input_clock_last_valid_ns;
    int input_clock_input_source, input_clock_output_source;
    atomic_int input_clock_enabled;
    atomic_llong input_clock_stats[9];
    float values[DSP_VALUE_COUNT];
    pthread_mutex_t param_lock, file_lock, stream_lock;
    ParametricEqBank *eq, *eq_pending, *eq_retired;
    HarmonicExciter exciter;
    ConvolutionReverb *reverb;
    pthread_mutex_t reverb_lock;
    pthread_t reverb_thread;
    atomic_int reverb_worker_running, reverb_worker_started;
    atomic_uint reverb_generation;
    float *lookahead;
    int look_size, look_pos;
    int *limiter_next_pos;
    double *limiter_next_delta;
    int limiter_delay_frames, limiter_next_iter, limiter_next_len;
    double limiter_gain, limiter_delta, limiter_peak_activity;
    /* BS.1770 measurement runs on a side-chain and never buffers output. */
    double loudness_b[5], loudness_a[5], loudness_v[2][5];
    double loudness_subblocks[LOUDNESS_SUBBLOCKS];
    double loudness_gate_blocks[LOUDNESS_GATE_BLOCKS];
    double loudness_lra_blocks[LOUDNESS_LRA_BLOCKS];
    double loudness_subblock_sum;
    int loudness_subblock_frames, loudness_subblock_count;
    int loudness_update_subblocks;
    int loudness_subblock_pos, loudness_subblock_valid;
    int loudness_gate_pos, loudness_gate_valid;
    int loudness_lra_pos, loudness_lra_valid, loudness_lra_hop;
    double loudness_measured_lra;
    double loudness_gain, loudness_desired_gain, loudness_gain_coeff;
    double loudness_tp_limit;
    double loudness_tp_db;
    LoudnessPeakLookahead loudness_peak;
    int loudness_was_active;
    FILE *dry_file, *wet_file;
    uint32_t dry_bytes, wet_bytes;
    pthread_t record_thread;
    atomic_int record_worker_running, record_worker_started;
    pthread_mutex_t record_cv_mutex;
    pthread_cond_t record_cv;
    RecordBlock *record_blocks;
    atomic_uint record_write_block, record_read_block, record_drops, record_producers;
    atomic_ullong record_written_frames;
    /* A recording is one timeline. Route restarts may change g.rate, so keep
       the format/timebase captured when the files were opened. */
    int record_rate;
    atomic_ullong dsp_last_us, dsp_max_us;
    int net_sock, net_listen_sock, net_transport, net_codec, net_bitrate, net_port, net_packet_ms, net_pcm_packet_frames, net_aac_frames_per_packet, net_min_ms, net_max_ms;
    int net_opus_frame_size, net_opus_application, net_opus_frame_ms;
    int net_max_hold_ms;
    uint64_t net_max_since_ns;
    uint64_t net_arrival_prev_ns;
    uint32_t net_arrival_prev_sequence, net_arrival_prev_frames;
    int net_arrival_initialized;
    unsigned int net_jitter_samples;
    double net_jitter_ewma_ms;
    uint32_t net_observed_packet_frames;
    atomic_int net_clock_correction_enabled;
    atomic_int net_clock_correction_limit_ppm;
    atomic_int net_target_dynamic_enabled;
    atomic_int net_target_bias_permille;
    atomic_int net_qos_enabled;
    atomic_int net_retransmit_enabled;
    double net_play_phase;
    double net_playback_ratio;
    int net_tcp_connecting;
    wifi_aac_t net_aac;
    wifi_opus_t net_opus;
    pthread_mutex_t net_codec_lock;
    pthread_mutex_t net_rx_lock;
    pthread_mutex_t net_retransmit_lock;
    atomic_int net_role, use_network_input, net_packet_seen;
    atomic_int net_error, net_error_detail0, net_error_detail1;
    atomic_int net_rx_disconnect_requested, net_rx_timeout_reported, net_tx_disconnect_requested;
    atomic_uint net_tcp_connect_attempts;
    atomic_ullong net_last_packet_ns;
    atomic_int net_buffer_ms;
    atomic_ullong net_min_buffer_events, net_max_buffer_events;
    uint64_t net_tx_stats_start_ns;
    uint64_t net_tx_prev_ns;
    uint32_t net_tx_prev_frames;
    uint64_t net_tx_packet_count, net_tx_byte_count;
    double net_tx_jitter_ewma_ms;
    double net_jitter_max_ms;
    atomic_ullong net_retransmit_requests, net_retransmitted_packets;
    NetRetransmitSlot net_retransmit_cache[NET_RETRANSMIT_CACHE_SLOTS];
    struct sockaddr_in net_udp_peer;
    int net_udp_peer_valid, net_retransmit_pending;
    uint32_t net_retransmit_sequence;
    uint64_t net_retransmit_first_ns, net_retransmit_last_ns, net_retransmit_delay_ns;
    int net_retransmit_attempts;
    int net_wire_sequence_initialized;
    uint32_t net_wire_high_sequence;
    uint64_t net_wire_high_arrival_ns;
    NetJitterSlot *net_jitter;
    NetCompressedJitterSlot *net_aac_jitter;
    NetCompressedJitterSlot *net_opus_jitter;
    int net_opus_packet_count, net_opus_started, net_opus_seq_initialized;
    uint32_t net_opus_play_seq, net_opus_high_seq;
    usb_host_audio_t usb_audio;
    int usb_input_host, usb_output_host;
    int usb_buffer_max_ms;
    atomic_int usb_input_buffer_max_ms;
    atomic_int usb_output_dither_enabled;
    atomic_int output_buffer_max_ms;
    float *input_ring;
    uint32_t input_ring_capacity;
    atomic_uint input_ring_wakeup;
    atomic_uint input_write_frame, input_read_frame;
    atomic_uint input_callback_overruns, input_buffer_clears;
    atomic_int input_buffer_max_ms;
    atomic_int input_error;
    float *output_ring;
    uint32_t output_ring_capacity;
    atomic_uint output_ring_wakeup;
    atomic_uint output_prefill_frames, output_queue_limit;
    atomic_uint output_write_frame, output_read_frame;
    atomic_uint output_callback_underflows, output_buffer_clears;
    atomic_int output_callback_started, output_error;
    int net_packet_count, net_started, net_play_offset, net_seq_initialized;
    int net_buffer_monitor_started, net_min_boundary_latched, net_max_boundary_latched;
    int net_aac_packet_count, net_aac_started, net_aac_seq_initialized;
    int net_send_count;
    struct sockaddr_in net_addr;
    uint32_t net_seq, net_play_seq, net_high_seq;
    uint32_t net_aac_play_seq, net_aac_high_seq;
    uint64_t net_missing_packets, net_late_packets, net_duplicate_packets;
    uint8_t net_rx_buffer[NET_TCP_BUFFER_BYTES];
    size_t net_rx_used, net_tx_used, net_tx_offset;
    uint8_t net_tx_buffer[NET_TCP_BUFFER_BYTES];
    uint64_t net_tx_blocked_since_ns;
    uint64_t net_tcp_next_connect_ns;
    atomic_int tone_enabled;
    int tone_waveform;
    int tone_music;
    int tone_channels;
    float tone_frequency, tone_frequency2, tone_duration_seconds, tone_click_interval_ms, tone_level;
    double tone_phase, tone_phase2;
    uint64_t tone_frame_counter;
    uint32_t tone_noise_state;
    TestMusicState tone_music_state;
    float net_send_buffer[NET_PCM_MAX_PACKET_FRAMES * 2];
    uint8_t net_aac_send_buffer[NET_AAC_STORED_PACKET_BYTES];
    size_t net_aac_send_used;
    int net_aac_send_frames;
} Engine;

static Engine g = {
    .net_sock = -1,
    .net_listen_sock = -1,
    .usb_buffer_max_ms = 50,
    .output_buffer_max_ms = ATOMIC_VAR_INIT(40),
    .usb_input_buffer_max_ms = ATOMIC_VAR_INIT(20),
    .usb_output_dither_enabled = ATOMIC_VAR_INIT(1),
    .input_buffer_max_ms = ATOMIC_VAR_INIT(20),
    .input_clock_enabled = ATOMIC_VAR_INIT(1),
    .net_opus_frame_ms = 20,
    .net_opus_application = WIFI_OPUS_APPLICATION_AUDIO,
    .net_target_dynamic_enabled = ATOMIC_VAR_INIT(1),
    .net_target_bias_permille = ATOMIC_VAR_INIT(500),
    .net_qos_enabled = ATOMIC_VAR_INIT(0),
    .net_retransmit_enabled = ATOMIC_VAR_INIT(1),
    .net_clock_correction_limit_ppm = ATOMIC_VAR_INIT(100),
    .net_max_hold_ms = 1000,
    .param_lock = PTHREAD_MUTEX_INITIALIZER,
    .file_lock = PTHREAD_MUTEX_INITIALIZER,
    .stream_lock = PTHREAD_MUTEX_INITIALIZER,
    .record_cv_mutex = PTHREAD_MUTEX_INITIALIZER,
    .record_cv = PTHREAD_COND_INITIALIZER,
    .net_codec_lock = PTHREAD_MUTEX_INITIALIZER,
    .net_rx_lock = PTHREAD_MUTEX_INITIALIZER,
    .net_retransmit_lock = PTHREAD_MUTEX_INITIALIZER,
    .reverb_lock = PTHREAD_MUTEX_INITIALIZER,
    .waveform_lock = PTHREAD_MUTEX_INITIALIZER,
    .tone_noise_state = 0x13579BDFu
};

/* shutdown() makes a TCP peer and any in-flight operation observe a
 * transport switch immediately; close() then releases the descriptor/port. */
static void network_close_socket(int *fd) {
    if (!fd || *fd < 0) return;
    shutdown(*fd, SHUT_RDWR);
    close(*fd);
    *fd = -1;
}

/* Lock-free binary futex event for the SPSC audio rings.  Waiters clear the
 * state and recheck the ring before sleeping; producers set it and wake.  The
 * recheck closes the clear-to-wait race, while the binary state avoids ABA from
 * a wrapping event counter. */
static void ring_notify(atomic_uint *state) {
    atomic_store_explicit(state, 1u, memory_order_release);
    syscall(SYS_futex, (int *)state, FUTEX_WAKE_PRIVATE, INT_MAX, NULL, NULL, 0);
}

static void ring_prepare_wait(atomic_uint *state) {
    atomic_store_explicit(state, 0u, memory_order_release);
}

static void ring_wait(atomic_uint *state) {
    while (atomic_load_explicit(state, memory_order_acquire) == 0u) {
        int rc = (int)syscall(SYS_futex, (int *)state, FUTEX_WAIT_PRIVATE,
                              0, NULL, NULL, 0);
        if (rc < 0 && errno != EINTR && errno != EAGAIN) break;
    }
}

static void ring_wake_all(void) {
    ring_notify(&g.input_ring_wakeup);
    ring_notify(&g.output_ring_wakeup);
}

#define NET_MAGIC 0x50464C58u

enum { DSP_ON=1, EQ_ON=2, REVERB_ON=4, LIMITER_ON=8, LOUDNESS_ON=16, EXCITER_ON=32 };
enum {
    P_ROOM,P_DECAY,P_DAMP,P_MIX,P_LIM_IN,P_LIMIT,P_RELEASE,P_CEILING,P_LOOKAHEAD,P_ADAPTIVE_RELEASE,
    P_LOUDNESS_TARGET,P_LOUDNESS_LRA,P_LOUDNESS_TP,P_LOUDNESS_BOOST_ONLY,
    P_LOUDNESS_LOOKAHEAD,P_LOUDNESS_UPDATE_MS,
    P_EXCITER_FREQUENCY,P_EXCITER_DRIVE,P_EXCITER_AMOUNT,P_EXCITER_TONE,P_EXCITER_EVEN,P_EXCITER_OUTPUT,
    P_VALUE_COUNT
};

_Static_assert(P_VALUE_COUNT == DSP_VALUE_COUNT, "DSP parameter count mismatch");

static float db_to_linear(float db) { return powf(10.f, db / 20.f); }
static float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }

static uint32_t next_power_of_two(uint32_t value) {
    uint32_t result = 1;
    while (result < value && result < (1u << 30)) result <<= 1;
    return result;
}

static void callback_clock_add(CallbackClock *clock, uint32_t frames) {
    atomic_fetch_add_explicit(&clock->sequence, 1, memory_order_acq_rel);
    atomic_fetch_add_explicit(&clock->frames, frames, memory_order_relaxed);
    atomic_store_explicit(&clock->time_ns, now_ns(), memory_order_relaxed);
    atomic_fetch_add_explicit(&clock->sequence, 1, memory_order_release);
}

static int callback_clock_read(CallbackClock *clock, uint64_t *frames, uint64_t *time_ns) {
    for (int attempt = 0; attempt < 4; attempt++) {
        unsigned int sequence = atomic_load_explicit(&clock->sequence, memory_order_acquire);
        if (sequence & 1u) continue;
        uint64_t sampled_frames = atomic_load_explicit(&clock->frames, memory_order_relaxed);
        uint64_t sampled_time = atomic_load_explicit(&clock->time_ns, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        if (sequence == atomic_load_explicit(&clock->sequence, memory_order_acquire)) {
            *frames = sampled_frames;
            *time_ns = sampled_time;
            return sampled_time != 0;
        }
    }
    return 0;
}

static void callback_clock_reset(CallbackClock *clock) {
    atomic_store(&clock->sequence, 0);
    atomic_store(&clock->frames, 0);
    atomic_store(&clock->time_ns, 0);
}

static uint32_t input_ring_queued_frames(void) {
    /* Monotonic uint32 cursors intentionally wrap; unsigned subtraction keeps
       the SPSC distance valid because the queue can never span 2^32 frames. */
    uint32_t write = atomic_load_explicit(&g.input_write_frame, memory_order_acquire);
    uint32_t read = atomic_load_explicit(&g.input_read_frame, memory_order_acquire);
    uint32_t queued = write - read;
    return queued <= g.input_ring_capacity ? queued : 0;
}

static int input_ring_create(int frames_per_burst, int processing_frames) {
    uint32_t burst = frames_per_burst > 0 ? (uint32_t)frames_per_burst : 192u;
    uint32_t block = processing_frames > 0 ? (uint32_t)processing_frames : burst;
    uint32_t channels = g.in_channels > 0 && g.in_channels <= MAX_INPUT_CHANNELS
            ? (uint32_t)g.in_channels : 1u;
    uint32_t configured_frames = (uint32_t)(((uint64_t)g.input_rate * 200u) / 1000u);
    uint32_t required = configured_frames + burst * 2u + block;
    if (required < 4096u) required = 4096u;
    g.input_ring_capacity = next_power_of_two(required);
    g.input_ring = calloc((size_t)g.input_ring_capacity * channels, sizeof(float));
    atomic_store(&g.input_ring_wakeup, 0u);
    atomic_store(&g.input_write_frame, 0);
    atomic_store(&g.input_read_frame, 0);
    atomic_store(&g.input_callback_overruns, 0);
    atomic_store(&g.input_buffer_clears, 0);
    g.input_resample_phase = 0.0;
    return g.input_ring != NULL;
}

static void input_ring_destroy(void) {
    ring_notify(&g.input_ring_wakeup);
    free(g.input_ring);
    g.input_ring = NULL;
    g.input_ring_capacity = 0;
}

static int input_ring_read(float *data, uint32_t frames) {
    if (!g.input_ring || !data || frames == 0 || frames > g.input_ring_capacity) return 0;
    double step = (double)g.input_rate / (double)g.rate * g.input_clock_ratio;
    double end_position = 0.0;
    uint32_t read, consumed = 0;
    int interpolate = 0;
    while (atomic_load(&g.running) && atomic_load(&g.input_error) == AAUDIO_OK) {
        interpolate = step != 1.0 || g.input_resample_phase != 0.0;
        end_position = g.input_resample_phase + (double)frames * step;
        consumed = (uint32_t)end_position;
        uint32_t required = interpolate
                ? (uint32_t)(g.input_resample_phase + (double)(frames - 1u) * step) + 2u : frames;
        if (required < consumed) required = consumed;
        if (required > g.input_ring_capacity) return 0;
        uint32_t write = atomic_load_explicit(&g.input_write_frame, memory_order_acquire);
        read = atomic_load_explicit(&g.input_read_frame, memory_order_relaxed);
        uint32_t available = write - read;
        int max_ms = atomic_load_explicit(&g.input_buffer_max_ms, memory_order_relaxed);
        uint32_t max_frames = (uint32_t)(((uint64_t)g.input_rate * (uint32_t)max_ms) / 1000u);
        if (max_frames < required) max_frames = required;
        if (available > max_frames) {
            atomic_store_explicit(&g.input_read_frame, write, memory_order_release);
            g.input_resample_phase = 0.0;
            unsigned int count = atomic_fetch_add(&g.input_buffer_clears, 1) + 1;
            if (count == 1 || count % 100 == 0)
                LOGI("AAudio input buffer cleared: queued=%u limit=%u count=%u",
                     available, max_frames, count);
            continue;
        }
        if (available <= g.input_ring_capacity && available >= required) break;
        ring_prepare_wait(&g.input_ring_wakeup);
        write = atomic_load_explicit(&g.input_write_frame, memory_order_acquire);
        read = atomic_load_explicit(&g.input_read_frame, memory_order_relaxed);
        available = write - read;
        if (available <= g.input_ring_capacity && available >= required) continue;
        ring_wait(&g.input_ring_wakeup);
    }
    if (!atomic_load(&g.running) || atomic_load(&g.input_error) != AAUDIO_OK) return 0;
    uint32_t channels = (uint32_t)g.in_channels;
    uint32_t offset = read & (g.input_ring_capacity - 1u);
    if (interpolate) {
        for (uint32_t frame = 0; frame < frames; frame++) {
            double position = g.input_resample_phase + (double)frame * step;
            uint32_t source = (uint32_t)position;
            float fraction = (float)(position - source);
            uint32_t first = (offset + source) & (g.input_ring_capacity - 1u);
            uint32_t second = (first + 1u) & (g.input_ring_capacity - 1u);
            for (uint32_t channel = 0; channel < channels; channel++) {
                float before = g.input_ring[(size_t)first * channels + channel];
                float after = g.input_ring[(size_t)second * channels + channel];
                data[(size_t)frame * channels + channel] = before + (after - before) * fraction;
            }
        }
    } else {
        uint32_t first = frames < g.input_ring_capacity - offset ? frames : g.input_ring_capacity - offset;
        memcpy(data, g.input_ring + (size_t)offset * channels, (size_t)first * channels * sizeof(float));
        if (first < frames)
            memcpy(data + (size_t)first * channels, g.input_ring, (size_t)(frames - first) * channels * sizeof(float));
    }
    g.input_resample_phase = end_position - consumed;
    atomic_store_explicit(&g.input_read_frame, read + consumed, memory_order_release);
    return (int)frames;
}

static aaudio_data_callback_result_t input_data_callback(
        AAudioStream *stream, void *user_data, void *audio_data, int32_t num_frames) {
    (void)stream;
    (void)user_data;
    const float *source = audio_data;
    if (!source || num_frames <= 0 || !atomic_load(&g.running) || !g.input_ring)
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    uint32_t frames = (uint32_t)num_frames;
    callback_clock_add(&g.input_callback_clock, frames);
    uint32_t channels = (uint32_t)g.in_channels;
    uint32_t write = atomic_load_explicit(&g.input_write_frame, memory_order_relaxed);
    uint32_t read = atomic_load_explicit(&g.input_read_frame, memory_order_acquire);
    uint32_t queued = write - read;
    if (queued > g.input_ring_capacity || frames > g.input_ring_capacity - queued) {
        unsigned int count = atomic_fetch_add(&g.input_callback_overruns, 1) + 1;
        if (count == 1 || count % 100 == 0)
            LOGI("AAudio input callback overrun count=%u", count);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    uint32_t offset = write & (g.input_ring_capacity - 1u);
    uint32_t first = frames < g.input_ring_capacity - offset ? frames : g.input_ring_capacity - offset;
    memcpy(g.input_ring + (size_t)offset * channels, source,
           (size_t)first * channels * sizeof(float));
    if (first < frames)
        memcpy(g.input_ring, source + (size_t)first * channels,
               (size_t)(frames - first) * channels * sizeof(float));
    atomic_store_explicit(&g.input_write_frame, write + frames, memory_order_release);
    ring_notify(&g.input_ring_wakeup);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void input_error_callback(AAudioStream *stream, void *user_data, aaudio_result_t error) {
    (void)stream;
    (void)user_data;
    atomic_store(&g.input_error, error);
    ring_notify(&g.input_ring_wakeup);
    LOGE("AAudio input stream error: %d", error);
}

static uint32_t output_ring_queued_frames(void) {
    uint32_t write = atomic_load_explicit(&g.output_write_frame, memory_order_acquire);
    uint32_t read = atomic_load_explicit(&g.output_read_frame, memory_order_acquire);
    uint32_t queued = write - read;
    return queued <= g.output_ring_capacity ? queued : 0;
}

static void output_ring_update_limits(int sample_rate, int processing_frames) {
    if (!g.output_ring || g.output_ring_capacity == 0) return;
    uint32_t block = processing_frames > 0 ? (uint32_t)processing_frames : 1u;
    int max_ms = atomic_load_explicit(&g.output_buffer_max_ms, memory_order_relaxed);
    uint32_t limit = sample_rate > 0
            ? (uint32_t)(((uint64_t)(uint32_t)sample_rate * (uint32_t)max_ms) / 1000u)
            : block;
    if (limit < block) limit = block;
    if (limit > g.output_ring_capacity) limit = g.output_ring_capacity;
    uint32_t prefill = limit / 2u;
    if (prefill < block) prefill = block;
    if (prefill > limit) prefill = limit;
    atomic_store_explicit(&g.output_prefill_frames, prefill, memory_order_release);
    atomic_store_explicit(&g.output_queue_limit, limit, memory_order_release);
    ring_notify(&g.output_ring_wakeup);
}

static int output_ring_create(int frames_per_burst, int processing_frames, int sample_rate) {
    uint32_t burst = frames_per_burst > 0 ? (uint32_t)frames_per_burst : 192u;
    uint32_t block = processing_frames > 0 ? (uint32_t)processing_frames : burst;
    uint32_t configured_frames = sample_rate > 0
            ? (uint32_t)(((uint64_t)(uint32_t)sample_rate * 200u) / 1000u)
            : 9600u;
    uint32_t required = configured_frames > block * 2u ? configured_frames : block * 2u;
    g.output_ring_capacity = next_power_of_two(required);
    g.output_ring = calloc((size_t)g.output_ring_capacity * 2u, sizeof(float));
    if (!g.output_ring) return 0;
    atomic_store(&g.output_ring_wakeup, 0u);
    output_ring_update_limits(sample_rate, processing_frames);
    atomic_store(&g.output_write_frame, 0);
    atomic_store(&g.output_read_frame, 0);
    atomic_store(&g.output_callback_underflows, 0);
    atomic_store(&g.output_buffer_clears, 0);
    atomic_store(&g.output_callback_started, 0);
    return 1;
}

static void output_ring_destroy(void) {
    ring_notify(&g.output_ring_wakeup);
    free(g.output_ring);
    g.output_ring = NULL;
    g.output_ring_capacity = 0;
    atomic_store(&g.output_prefill_frames, 0);
    atomic_store(&g.output_queue_limit, 0);
}

static int output_ring_write(const float *data, uint32_t frames) {
    if (!g.output_ring || frames == 0 || frames > g.output_ring_capacity) return 0;
    uint32_t write;
    while (atomic_load(&g.running)) {
        write = atomic_load_explicit(&g.output_write_frame, memory_order_relaxed);
        uint32_t read = atomic_load_explicit(&g.output_read_frame, memory_order_acquire);
        uint32_t queued = write - read;
        /* Network input is packet-buffered and can be consumed faster than
         * wall clock. Apply backpressure at the same logical limit used by
         * output_data_callback; allowing the physical ring capacity here
         * creates a fill-to-16384/clear-to-zero loop. */
        uint32_t limit = atomic_load_explicit(&g.output_queue_limit,
                                              memory_order_acquire);
        if (limit == 0 || limit > g.output_ring_capacity)
            limit = g.output_ring_capacity;
        if (queued <= limit && frames <= limit - queued) break;
        ring_prepare_wait(&g.output_ring_wakeup);
        write = atomic_load_explicit(&g.output_write_frame, memory_order_relaxed);
        read = atomic_load_explicit(&g.output_read_frame, memory_order_acquire);
        queued = write - read;
        if (queued <= limit && frames <= limit - queued) continue;
        ring_wait(&g.output_ring_wakeup);
    }
    if (!atomic_load(&g.running)) return 0;
    uint32_t offset = write & (g.output_ring_capacity - 1u);
    uint32_t first = frames < g.output_ring_capacity - offset ? frames : g.output_ring_capacity - offset;
    memcpy(g.output_ring + (size_t)offset * 2u, data, (size_t)first * 2u * sizeof(float));
    if (first < frames)
        memcpy(g.output_ring, data + (size_t)first * 2u, (size_t)(frames - first) * 2u * sizeof(float));
    atomic_store_explicit(&g.output_write_frame, write + frames, memory_order_release);
    return 1;
}

static aaudio_data_callback_result_t output_data_callback(
        AAudioStream *stream, void *user_data, void *audio_data, int32_t num_frames) {
    (void)stream;
    (void)user_data;
    float *target = audio_data;
    if (!target || num_frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    if (!atomic_load(&g.running) || !g.output_ring) {
        memset(target, 0, (size_t)num_frames * 2u * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    callback_clock_add(&g.output_callback_clock, (uint32_t)num_frames);
    uint32_t write = atomic_load_explicit(&g.output_write_frame, memory_order_acquire);
    uint32_t read = atomic_load_explicit(&g.output_read_frame, memory_order_relaxed);
    uint32_t available = write - read;
    /* The writer applies the logical queue limit as backpressure. A live
     * limit reduction can leave a valid queue temporarily above that limit;
     * drain it instead of clearing audio. Only a physical ring overrun is
     * unrecoverable and warrants a reset. */
    if (available > g.output_ring_capacity) {
        uint32_t limit = atomic_load_explicit(&g.output_queue_limit,
                                              memory_order_acquire);
        atomic_store_explicit(&g.output_read_frame, write, memory_order_release);
        atomic_store_explicit(&g.output_callback_started, 0, memory_order_relaxed);
        ring_notify(&g.output_ring_wakeup);
        unsigned int count = atomic_fetch_add(&g.output_buffer_clears, 1) + 1;
        if (count == 1 || count % 100 == 0)
            LOGI("AAudio output buffer cleared: queued=%u limit=%u count=%u",
                 available, limit, count);
        memset(target, 0, (size_t)num_frames * 2u * sizeof(float));
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    if (!atomic_load_explicit(&g.output_callback_started, memory_order_relaxed)) {
        uint32_t prefill = atomic_load_explicit(&g.output_prefill_frames, memory_order_acquire);
        if (available < prefill) {
            memset(target, 0, (size_t)num_frames * 2u * sizeof(float));
            return AAUDIO_CALLBACK_RESULT_CONTINUE;
        }
        atomic_store_explicit(&g.output_callback_started, 1, memory_order_relaxed);
    }
    uint32_t requested = (uint32_t)num_frames;
    double step = (double)(g.rate > 0 ? g.rate : 48000) /
                  (double)(g.output_rate > 0 ? g.output_rate : (g.rate > 0 ? g.rate : 48000));
    double end_position = g.output_resample_phase + (double)requested * step;
    uint32_t source_needed = (uint32_t)end_position;
    uint32_t last_index = requested > 0
            ? (uint32_t)(g.output_resample_phase + (double)(requested - 1u) * step) : 0u;
    if (available < source_needed || available <= last_index + 1u) {
        memset(target, 0, (size_t)requested * 2u * sizeof(float));
        unsigned int count = atomic_fetch_add(&g.output_callback_underflows, 1) + 1;
        atomic_store_explicit(&g.output_callback_started, 0, memory_order_relaxed);
        if (count == 1 || count % 100 == 0) LOGI("AAudio output callback underflow count=%u", count);
        return AAUDIO_CALLBACK_RESULT_CONTINUE;
    }
    uint32_t offset = read & (g.output_ring_capacity - 1u);
    for (uint32_t i = 0; i < requested; ++i) {
        double position = g.output_resample_phase + (double)i * step;
        uint32_t source_offset = (uint32_t)position;
        float frac = (float)(position - (double)source_offset);
        uint32_t p0 = (offset + source_offset) & (g.output_ring_capacity - 1u);
        uint32_t p1 = (offset + source_offset + 1u) & (g.output_ring_capacity - 1u);
        target[i * 2] = g.output_ring[p0 * 2] + (g.output_ring[p1 * 2] - g.output_ring[p0 * 2]) * frac;
        target[i * 2 + 1] = g.output_ring[p0 * 2 + 1] + (g.output_ring[p1 * 2 + 1] - g.output_ring[p0 * 2 + 1]) * frac;
    }
    g.output_resample_phase = end_position - (double)source_needed;
    atomic_store_explicit(&g.output_read_frame, read + source_needed, memory_order_release);
    ring_notify(&g.output_ring_wakeup);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

static void output_error_callback(AAudioStream *stream, void *user_data, aaudio_result_t error) {
    (void)stream;
    (void)user_data;
    atomic_store(&g.output_error, error);
    ring_notify(&g.output_ring_wakeup);
    LOGE("AAudio output stream error: %d", error);
}

/* IR preparation is deliberately kept off the real-time AAudio processing thread. */
static void *reverb_worker(void *unused) {
    (void)unused;
    unsigned int built_generation = atomic_load(&g.reverb_generation);
    while (atomic_load(&g.reverb_worker_running)) {
        unsigned int requested_generation = atomic_load(&g.reverb_generation);
        if (requested_generation == built_generation) {
            usleep(10000);
            continue;
        }
        float room, decay, damping;
        pthread_mutex_lock(&g.param_lock);
        room = g.values[P_ROOM];
        decay = g.values[P_DECAY];
        damping = g.values[P_DAMP];
        pthread_mutex_unlock(&g.param_lock);
        ConvolutionReverb *replacement = convolution_reverb_create(
                g.rate, room, decay, damping);
        if (!atomic_load(&g.reverb_worker_running)) {
            convolution_reverb_destroy(replacement);
            break;
        }
        if (replacement) {
            pthread_mutex_lock(&g.reverb_lock);
            ConvolutionReverb *previous = g.reverb;
            g.reverb = replacement;
            pthread_mutex_unlock(&g.reverb_lock);
            convolution_reverb_destroy(previous);
        }
        built_generation = requested_generation;
    }
    return NULL;
}

static void limiter_reset(int delay_frames) {
    memset(g.lookahead, 0, (size_t)g.look_size * sizeof(*g.lookahead));
    memset(g.limiter_next_delta, 0, (size_t)g.look_size * sizeof(*g.limiter_next_delta));
    for (int i = 0; i < g.look_size; i++) g.limiter_next_pos[i] = -1;
    g.look_pos = 0;
    g.limiter_delay_frames = delay_frames;
    g.limiter_next_iter = 0;
    g.limiter_next_len = 0;
    g.limiter_gain = 1.0;
    g.limiter_delta = 0.0;
    g.limiter_peak_activity = 0.0;
}

static double loudness_to_energy(double loudness) {
    return pow(10.0, (loudness + 0.691) / 10.0);
}

static double loudness_from_energy(double energy) {
    return 10.0 * log10(fmax(energy, 1.0e-12)) - 0.691;
}

static double loudness_recent_average(const double *values, int size,
                                      int next_pos, int count) {
    double sum = 0.0;
    if (count > size) count = size;
    for (int i = 1; i <= count; ++i) {
        int index = next_pos - i;
        if (index < 0) index += size;
        sum += values[index];
    }
    return count > 0 ? sum / (double)count : 0.0;
}

/* Coefficients match FFmpeg's ebur128 K-weighting filter. The filtered signal
 * is used only for measurement, so its phase response adds no output delay. */
static void loudness_init_filter(int rate) {
    double f0 = 1681.974450955533;
    double gain = 3.999843853973347;
    double q = 0.7071752369554196;
    double k = tan(M_PI * f0 / (double)rate);
    double vh = pow(10.0, gain / 20.0);
    double vb = pow(vh, 0.4996667741545416);
    double pb[3], pa[3] = {1.0, 0.0, 0.0};
    double rb[3] = {1.0, -2.0, 1.0}, ra[3] = {1.0, 0.0, 0.0};
    double a0 = 1.0 + k / q + k * k;
    pb[0] = (vh + vb * k / q + k * k) / a0;
    pb[1] = 2.0 * (k * k - vh) / a0;
    pb[2] = (vh - vb * k / q + k * k) / a0;
    pa[1] = 2.0 * (k * k - 1.0) / a0;
    pa[2] = (1.0 - k / q + k * k) / a0;

    f0 = 38.13547087602444;
    q = 0.5003270373238773;
    k = tan(M_PI * f0 / (double)rate);
    a0 = 1.0 + k / q + k * k;
    ra[1] = 2.0 * (k * k - 1.0) / a0;
    ra[2] = (1.0 - k / q + k * k) / a0;

    g.loudness_b[0] = pb[0] * rb[0];
    g.loudness_b[1] = pb[0] * rb[1] + pb[1] * rb[0];
    g.loudness_b[2] = pb[0] * rb[2] + pb[1] * rb[1] + pb[2] * rb[0];
    g.loudness_b[3] = pb[1] * rb[2] + pb[2] * rb[1];
    g.loudness_b[4] = pb[2] * rb[2];
    g.loudness_a[0] = 1.0;
    g.loudness_a[1] = ra[1] + pa[1];
    g.loudness_a[2] = ra[2] + pa[1] * ra[1] + pa[2];
    g.loudness_a[3] = pa[1] * ra[2] + pa[2] * ra[1];
    g.loudness_a[4] = pa[2] * ra[2];
}

static void loudness_reset_lookahead(int delay_frames) {
    loudness_peak_reset(&g.loudness_peak, delay_frames);
    atomic_store(&g.loudness_applied_gain, 1.f);
    atomic_store(&g.loudness_base_gain, 1.f);
    atomic_store(&g.loudness_peak_gain, 1.f);
}

static void loudness_reset(void) {
    memset(g.loudness_v, 0, sizeof(g.loudness_v));
    memset(g.loudness_subblocks, 0, sizeof(g.loudness_subblocks));
    memset(g.loudness_gate_blocks, 0, sizeof(g.loudness_gate_blocks));
    memset(g.loudness_lra_blocks, 0, sizeof(g.loudness_lra_blocks));
    g.loudness_subblock_sum = 0.0;
    g.loudness_subblock_count = 0;
    g.loudness_update_subblocks = 0;
    g.loudness_subblock_pos = g.loudness_subblock_valid = 0;
    g.loudness_gate_pos = g.loudness_gate_valid = 0;
    g.loudness_lra_pos = g.loudness_lra_valid = g.loudness_lra_hop = 0;
    g.loudness_measured_lra = 0.0;
    g.loudness_gain = g.loudness_desired_gain = 1.0;
    g.loudness_gain_coeff = 0.0;
    loudness_reset_lookahead(g.loudness_peak.delay_frames);
    g.loudness_tp_limit = 1.0;
    g.loudness_tp_db = 1000.0;
}

static void loudness_init(int rate) {
    int safe_rate = rate > 0 ? rate : 48000;
    g.loudness_was_active = 0;
    int delay_frames = (safe_rate * 5 + 999) / 1000;
    loudness_peak_reset(&g.loudness_peak, delay_frames);
    loudness_init_filter(safe_rate);
    g.loudness_subblock_frames = (safe_rate + 5) / 10;
    if (g.loudness_subblock_frames < 1) g.loudness_subblock_frames = 1;
    g.loudness_peak.release_coeff = 1.0 -
            exp(-1.0 / ((double)safe_rate * 0.100));
    loudness_reset();
}

static double loudness_filter_sample(int channel, double sample) {
    double *v = g.loudness_v[channel];
    v[0] = sample - g.loudness_a[1] * v[1] - g.loudness_a[2] * v[2]
                  - g.loudness_a[3] * v[3] - g.loudness_a[4] * v[4];
    double output = g.loudness_b[0] * v[0] + g.loudness_b[1] * v[1]
                  + g.loudness_b[2] * v[2] + g.loudness_b[3] * v[3]
                  + g.loudness_b[4] * v[4];
    v[4] = v[3]; v[3] = v[2]; v[2] = v[1]; v[1] = v[0];
    return output;
}

static void loudness_update_lra(double short_term_energy) {
    if (++g.loudness_lra_hop < 10) return;
    g.loudness_lra_hop = 0;
    g.loudness_lra_blocks[g.loudness_lra_pos] = short_term_energy;
    g.loudness_lra_pos = (g.loudness_lra_pos + 1) % LOUDNESS_LRA_BLOCKS;
    if (g.loudness_lra_valid < LOUDNESS_LRA_BLOCKS) g.loudness_lra_valid++;

    const double absolute_gate = loudness_to_energy(-70.0);
    double sum = 0.0;
    int count = 0;
    for (int i = 0; i < g.loudness_lra_valid; ++i) {
        if (g.loudness_lra_blocks[i] >= absolute_gate) {
            sum += g.loudness_lra_blocks[i];
            count++;
        }
    }
    if (count < 4) return;
    double gate = fmax(absolute_gate, (sum / (double)count) * 0.01);
    double sorted[LOUDNESS_LRA_BLOCKS];
    int sorted_count = 0;
    for (int i = 0; i < g.loudness_lra_valid; ++i) {
        double energy = g.loudness_lra_blocks[i];
        if (energy < gate) continue;
        double loudness = loudness_from_energy(energy);
        int insert = sorted_count;
        while (insert > 0 && sorted[insert - 1] > loudness) {
            sorted[insert] = sorted[insert - 1];
            insert--;
        }
        sorted[insert] = loudness;
        sorted_count++;
    }
    if (sorted_count < 4) return;
    int low = (int)floor(0.10 * (double)(sorted_count - 1));
    int high = (int)ceil(0.95 * (double)(sorted_count - 1));
    g.loudness_measured_lra = sorted[high] - sorted[low];
}

static void loudness_update_target(const float *p) {
    /* The gate and LRA still receive every 100 ms measurement block. */
    int interval_subblocks = (int)(clampf(p[P_LOUDNESS_UPDATE_MS], 100.f, 3000.f) /
                                   100.f + 0.5f);
    g.loudness_update_subblocks++;
    int update_due = g.loudness_update_subblocks >= interval_subblocks;
    if (update_due) g.loudness_update_subblocks %= interval_subblocks;
    if (g.loudness_subblock_valid < 4) return;

    double momentary_energy = loudness_recent_average(
            g.loudness_subblocks, LOUDNESS_SUBBLOCKS,
            g.loudness_subblock_pos, 4);
    g.loudness_gate_blocks[g.loudness_gate_pos] = momentary_energy;
    g.loudness_gate_pos = (g.loudness_gate_pos + 1) % LOUDNESS_GATE_BLOCKS;
    if (g.loudness_gate_valid < LOUDNESS_GATE_BLOCKS) g.loudness_gate_valid++;

    int short_count = g.loudness_subblock_valid < LOUDNESS_SUBBLOCKS ?
                      g.loudness_subblock_valid : LOUDNESS_SUBBLOCKS;
    double short_term_energy = loudness_recent_average(
            g.loudness_subblocks, LOUDNESS_SUBBLOCKS,
            g.loudness_subblock_pos, short_count);
    double short_term = loudness_from_energy(short_term_energy);
    if (short_term >= -60.0 && short_count == LOUDNESS_SUBBLOCKS)
        loudness_update_lra(short_term_energy);
    if (!update_due || short_term < -60.0) return;

    /* BS.1770 integrated gate: first reject blocks below -70 LUFS, then reject
     * blocks more than 10 LU below the absolute-gated mean. */
    const double absolute_gate = loudness_to_energy(-70.0);
    double absolute_sum = 0.0;
    int absolute_count = 0;
    for (int i = 0; i < g.loudness_gate_valid; ++i) {
        double energy = g.loudness_gate_blocks[i];
        if (energy >= absolute_gate) { absolute_sum += energy; absolute_count++; }
    }
    if (absolute_count == 0) return;
    double relative_gate = (absolute_sum / (double)absolute_count) * 0.1;
    double gate = fmax(absolute_gate, relative_gate);
    double gated_sum = 0.0;
    int gated_count = 0;
    for (int i = 0; i < g.loudness_gate_valid; ++i) {
        double energy = g.loudness_gate_blocks[i];
        if (energy >= gate) { gated_sum += energy; gated_count++; }
    }
    if (gated_count == 0) return;

    double integrated = loudness_from_energy(gated_sum / (double)gated_count);
    double target = clampf(p[P_LOUDNESS_TARGET], -70.f, -5.f);
    double target_lra = clampf(p[P_LOUDNESS_LRA], 1.f, 50.f);
    double deviation = short_term - integrated;
    double dynamic_correction = 0.0;
    if (g.loudness_measured_lra > target_lra) {
        double range_ratio = target_lra / g.loudness_measured_lra;
        dynamic_correction = deviation * (range_ratio - 1.0);
    }
    dynamic_correction = fmin(fmax(dynamic_correction, -6.0), 6.0);
    double gain_db = fmin(fmax(target - integrated + dynamic_correction,
                              -12.0), 18.0);
    if (p[P_LOUDNESS_BOOST_ONLY] >= 0.5f)
        gain_db = fmax(gain_db, 0.0);
    g.loudness_desired_gain = pow(10.0, gain_db / 20.0);
    double gain_tau = g.loudness_desired_gain < g.loudness_gain ? 0.080 :
                      fmin(1.500, 0.250 + 0.035 * target_lra);
    g.loudness_gain_coeff = 1.0 - exp(-1.0 / ((double)g.rate * gain_tau));
}

/* K-weighted, gated loudness measurement and linked-stereo gain control.
 * The configured 5-50 ms delay ramps peak attenuation before a transient. */
static void loudness_process(float *l, float *r, const float *p) {
    double target_tp = clampf(p[P_LOUDNESS_TP], -9.f, 0.f);
    if (target_tp != g.loudness_tp_db) {
        g.loudness_tp_db = target_tp;
        g.loudness_tp_limit = pow(10.0, target_tp / 20.0);
    }
    double weighted_l = loudness_filter_sample(0, *l);
    double weighted_r = loudness_filter_sample(1, *r);
    g.loudness_subblock_sum += weighted_l * weighted_l + weighted_r * weighted_r;
    if (++g.loudness_subblock_count >= g.loudness_subblock_frames) {
        double energy = g.loudness_subblock_sum /
                        (double)g.loudness_subblock_count;
        g.loudness_subblocks[g.loudness_subblock_pos] = energy;
        g.loudness_subblock_pos = (g.loudness_subblock_pos + 1) % LOUDNESS_SUBBLOCKS;
        if (g.loudness_subblock_valid < LOUDNESS_SUBBLOCKS)
            g.loudness_subblock_valid++;
        g.loudness_subblock_sum = 0.0;
        g.loudness_subblock_count = 0;
        loudness_update_target(p);
    }

    g.loudness_gain += (g.loudness_desired_gain - g.loudness_gain) *
                       g.loudness_gain_coeff;
    g.loudness_gain = fmin(fmax(g.loudness_gain, 0.0630957), 7.94328);

    float applied_gain;
    loudness_peak_process(&g.loudness_peak, l, r, g.loudness_gain,
                          g.loudness_tp_limit,
                          p[P_LOUDNESS_BOOST_ONLY] >= 0.5f, &applied_gain);
    /* The ring delays the measured gain with its audio. Report that same gain
     * and the peak protection's effective multiplier for the current output. */
    float base_gain = g.loudness_peak.base_gain[g.loudness_peak.position];
    float peak_gain = base_gain > 0.f ? fminf(fmaxf(applied_gain / base_gain, 0.f), 1.f) : 1.f;
    atomic_store(&g.loudness_base_gain, base_gain);
    atomic_store(&g.loudness_peak_gain, peak_gain);
    atomic_store(&g.loudness_applied_gain, (float)applied_gain);
}

/*
 * Linked-stereo lookahead limiter adapted from FFmpeg af_alimiter's
 * scheduled-peak attenuation algorithm. Each detected peak installs an
 * attack ramp that reaches the required gain when that peak leaves the ring.
 */
static void limiter_process(float *l, float *r, const float *p) {
    const int channels = 2;
    float input_gain = db_to_linear(p[P_LIM_IN]);
    double threshold = fmin(fmax(pow(10.0, (double)p[P_LIMIT] / 20.0), 0.000001), 1.0);
    double ceiling = fmin(fmax(pow(10.0, (double)p[P_CEILING] / 20.0), 0.000001), 1.0);
    double limit = fmin(threshold, ceiling);
    double base_release = fmax((double)p[P_RELEASE], 10.0) / 1000.0;
    int adaptive_release = p[P_ADAPTIVE_RELEASE] >= 0.5f;
    int delay_frames = (int)(clampf(p[P_LOOKAHEAD], 0.f, 50.f) * g.rate / 1000.f);
    int max_delay_frames = g.look_size / channels;
    if (delay_frames < 1) delay_frames = 1;
    if (delay_frames > max_delay_frames) delay_frames = max_delay_frames;
    int buffer_size = delay_frames * channels;

    if (delay_frames != g.limiter_delay_frames) limiter_reset(delay_frames);

    float x0 = *l * input_gain;
    float x1 = *r * input_gain;
    float peak = fmaxf(fabsf(x0), fabsf(x1));
    g.lookahead[g.look_pos] = x0;
    g.lookahead[g.look_pos + 1] = x1;

    /* A smoothed overload activity tracks peak duration without resetting at
       waveform zero crossings. Transients use 0.5x release; sustained peaks
       approach 2x release. The final time remains inside the UI's range. */
    if (adaptive_release) {
        if ((double)peak > limit)
            g.limiter_peak_activity += (1.0 - g.limiter_peak_activity) /
                                       ((double)g.rate * 0.150);
        else
            g.limiter_peak_activity -= g.limiter_peak_activity /
                                       ((double)g.rate * 0.400);
        g.limiter_peak_activity = fmin(fmax(g.limiter_peak_activity, 0.0), 1.0);
    } else {
        g.limiter_peak_activity = 0.0;
    }
    double release_scale = adaptive_release ?
            0.5 + 1.5 * g.limiter_peak_activity : 1.0;
    double release = fmin(fmax(base_release * release_scale, 0.010), 10.0);

    if (peak > limit) {
        double target_gain = limit / (double)peak;
        double release_delta = (1.0 - target_gain) / ((double)g.rate * release);
        double attack_delta = (target_gain - g.limiter_gain) / (double)delay_frames;

        if (attack_delta < g.limiter_delta) {
            g.limiter_delta = attack_delta;
            g.limiter_next_pos[0] = g.look_pos;
            if (buffer_size > 1) g.limiter_next_pos[1] = -1;
            g.limiter_next_delta[0] = release_delta;
            g.limiter_next_len = 1;
            g.limiter_next_iter = 0;
        } else {
            int found = 0;
            int i;
            for (i = g.limiter_next_iter;
                 i < g.limiter_next_iter + g.limiter_next_len; i++) {
                int j = i % buffer_size;
                int scheduled_pos = g.limiter_next_pos[j];
                if (scheduled_pos < 0) continue;
                float scheduled_peak = fmaxf(fabsf(g.lookahead[scheduled_pos]),
                                              fabsf(g.lookahead[scheduled_pos + 1]));
                int distance_frames = ((buffer_size - scheduled_pos + g.look_pos) %
                                       buffer_size) / channels;
                if (scheduled_peak <= 0.f || distance_frames <= 0) continue;
                double scheduled_delta = (target_gain - limit / (double)scheduled_peak) /
                                         (double)distance_frames;
                if (scheduled_delta < g.limiter_next_delta[j]) {
                    g.limiter_next_delta[j] = scheduled_delta;
                    found = 1;
                    break;
                }
            }
            if (found) {
                g.limiter_next_len = i - g.limiter_next_iter + 1;
                int insert = (g.limiter_next_iter + g.limiter_next_len) % buffer_size;
                int sentinel = (insert + 1) % buffer_size;
                g.limiter_next_pos[insert] = g.look_pos;
                g.limiter_next_delta[insert] = release_delta;
                g.limiter_next_pos[sentinel] = -1;
                g.limiter_next_len++;
            }
        }
    }

    int output_pos = (g.look_pos + channels) % buffer_size;
    float out0 = g.lookahead[output_pos];
    float out1 = g.lookahead[output_pos + 1];
    float output_peak = fmaxf(fabsf(out0), fabsf(out1));

    g.limiter_gain += g.limiter_delta;
    *l = (float)((double)out0 * g.limiter_gain);
    *r = (float)((double)out1 * g.limiter_gain);

    if (g.limiter_next_len > 0 &&
        output_pos == g.limiter_next_pos[g.limiter_next_iter]) {
        g.limiter_delta = g.limiter_next_delta[g.limiter_next_iter];
        g.limiter_gain = output_peak > 0.f ? fmin(limit / (double)output_peak, 1.0) : 1.0;
        g.limiter_next_len--;
        g.limiter_next_pos[g.limiter_next_iter] = -1;
        g.limiter_next_iter = (g.limiter_next_iter + 1) % buffer_size;
    }

    /* Numerical guard rails copied from af_alimiter: keep the envelope
       finite and avoid spending time accumulating sub-ULP deltas. */
    if (g.limiter_gain > 1.0) {
        g.limiter_gain = 1.0;
        g.limiter_delta = 0.0;
        g.limiter_next_iter = 0;
        g.limiter_next_len = 0;
        g.limiter_next_pos[0] = -1;
    }
    if (g.limiter_gain <= 0.0) {
        g.limiter_gain = 0.0000000000001;
        g.limiter_delta = (1.0 - g.limiter_gain) / ((double)g.rate * release);
    }
    if (g.limiter_gain != 1.0 && (1.0 - g.limiter_gain) < 0.0000000000001)
        g.limiter_gain = 1.0;
    if (g.limiter_delta != 0.0 && fabs(g.limiter_delta) < 0.00000000000001)
        g.limiter_delta = 0.0;

    *l = clampf(*l, -ceiling, ceiling);
    *r = clampf(*r, -ceiling, ceiling);
    atomic_store(&g.levels[4], (float)g.limiter_gain);
    atomic_store(&g.levels[5], (float)(release * 1000.0));
    g.look_pos = output_pos;
}

static void wav_header(FILE *f, uint32_t bytes, int rate) {
    uint16_t one=1, channels=2, bits=16, align=4; uint32_t riff=36+bytes, byte_rate=rate*4, fmt=16;
    fseek(f,0,SEEK_SET); fwrite("RIFF",1,4,f); fwrite(&riff,4,1,f); fwrite("WAVEfmt ",1,8,f); fwrite(&fmt,4,1,f);
    fwrite(&one,2,1,f); fwrite(&channels,2,1,f); fwrite(&rate,4,1,f); fwrite(&byte_rate,4,1,f); fwrite(&align,2,1,f); fwrite(&bits,2,1,f); fwrite("data",1,4,f); fwrite(&bytes,4,1,f);
}
static void record_samples(const float *dry, const float *wet, int frames) {
    if (!atomic_load_explicit(&g.recording, memory_order_relaxed) || !g.record_blocks || frames <= 0) return;
    atomic_fetch_add_explicit(&g.record_producers, 1, memory_order_acquire);
    if (!atomic_load_explicit(&g.recording, memory_order_relaxed) || !g.record_blocks) {
        atomic_fetch_sub_explicit(&g.record_producers, 1, memory_order_release);
        return;
    }
    if (frames > MAX_FRAMES) frames = MAX_FRAMES;
    uint32_t write = atomic_load_explicit(&g.record_write_block, memory_order_relaxed);
    uint32_t read = atomic_load_explicit(&g.record_read_block, memory_order_acquire);
    if (write - read >= RECORD_QUEUE_BLOCKS) {
        atomic_fetch_add_explicit(&g.record_drops, 1, memory_order_relaxed);
        atomic_fetch_sub_explicit(&g.record_producers, 1, memory_order_release);
        return;
    }
    RecordBlock *block = &g.record_blocks[write % RECORD_QUEUE_BLOCKS];
    block->frames = frames;
    for (int i = 0; i < frames * 2; ++i) {
        block->dry[i] = (int16_t)(clampf(dry[i], -1.f, 1.f) * 32767.f);
        block->wet[i] = (int16_t)(clampf(wet[i], -1.f, 1.f) * 32767.f);
    }
    atomic_store_explicit(&g.record_write_block, write + 1, memory_order_release);
    pthread_cond_signal(&g.record_cv);
    atomic_fetch_sub_explicit(&g.record_producers, 1, memory_order_release);
}

static uint64_t now_ns(void);

static void write_record_block(const RecordBlock *block) {
    if (!block) return;
    if (g.dry_file) { fwrite(block->dry, sizeof(int16_t), (size_t)block->frames * 2u, g.dry_file); g.dry_bytes += (uint32_t)block->frames * 4u; }
    if (g.wet_file) { fwrite(block->wet, sizeof(int16_t), (size_t)block->frames * 2u, g.wet_file); g.wet_bytes += (uint32_t)block->frames * 4u; }
    atomic_fetch_add_explicit(&g.record_written_frames, (unsigned int)block->frames, memory_order_relaxed);
}

static void *record_worker(void *unused) {
    (void)unused;
    for (;;) {
        uint32_t read = atomic_load_explicit(&g.record_read_block, memory_order_relaxed);
        uint32_t write = atomic_load_explicit(&g.record_write_block, memory_order_acquire);
        if (read == write) {
            if (!atomic_load_explicit(&g.record_worker_running, memory_order_acquire)) break;
            pthread_mutex_lock(&g.record_cv_mutex);
            if (atomic_load_explicit(&g.record_worker_running, memory_order_acquire) &&
                atomic_load_explicit(&g.record_read_block, memory_order_relaxed) ==
                atomic_load_explicit(&g.record_write_block, memory_order_acquire)) {
                struct timespec deadline;
                clock_gettime(CLOCK_REALTIME, &deadline);
                deadline.tv_nsec += 2000000L;
                if (deadline.tv_nsec >= 1000000000L) { deadline.tv_nsec -= 1000000000L; deadline.tv_sec++; }
                pthread_cond_timedwait(&g.record_cv, &g.record_cv_mutex, &deadline);
            }
            pthread_mutex_unlock(&g.record_cv_mutex);
            continue;
        }
        RecordBlock *block = &g.record_blocks[read % RECORD_QUEUE_BLOCKS];
        write_record_block(block);
        atomic_store_explicit(&g.record_read_block, read + 1, memory_order_release);
    }
    return NULL;
}

static void stop_recording_internal(void) {
    atomic_store_explicit(&g.recording, 0, memory_order_release);
    while (atomic_load_explicit(&g.record_producers, memory_order_acquire) != 0) usleep(100);
    atomic_store_explicit(&g.record_worker_running, 0, memory_order_release);
    pthread_cond_broadcast(&g.record_cv);
    if (atomic_exchange(&g.record_worker_started, 0)) pthread_join(g.record_thread, NULL);
    pthread_mutex_lock(&g.file_lock);
    int rate = g.record_rate > 0 ? g.record_rate : (g.rate > 0 ? g.rate : 48000);
    if (g.dry_file) { wav_header(g.dry_file, g.dry_bytes, rate); fclose(g.dry_file); g.dry_file = NULL; }
    if (g.wet_file) { wav_header(g.wet_file, g.wet_bytes, rate); fclose(g.wet_file); g.wet_file = NULL; }
    pthread_mutex_unlock(&g.file_lock);
    free(g.record_blocks); g.record_blocks = NULL;
    atomic_store(&g.record_written_frames, 0);
}
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec*1000000000ull + (uint64_t)t.tv_nsec; }
static void network_set_error(int code, int detail0, int detail1) {
    atomic_store(&g.net_error_detail0, detail0);
    atomic_store(&g.net_error_detail1, detail1);
    atomic_store(&g.net_error, code);
}

static void network_configure_udp_buffer(int fd, int role) {
    if(fd<0)return;
    int option=role==2?SO_RCVBUF:SO_SNDBUF;
    int requested=role==2?NET_UDP_RECEIVE_BUFFER_BYTES:NET_UDP_SEND_BUFFER_BYTES;
    if(setsockopt(fd,SOL_SOCKET,option,&requested,sizeof(requested))<0) {
        LOGI("Wi-Fi UDP %s buffer request failed: bytes=%d errno=%d",
             role==2?"receive":"send",requested,errno);
    }
    int actual=0;
    socklen_t actual_size=sizeof(actual);
    if(getsockopt(fd,SOL_SOCKET,option,&actual,&actual_size)==0) {
        LOGI("Wi-Fi UDP %s buffer: requested=%d actual=%d",
             role==2?"receive":"send",requested,actual);
    }
}

static void network_configure_tcp_buffer(int fd, int role) {
    if(fd<0)return;
    int option=role==2?SO_RCVBUF:SO_SNDBUF;
    int requested=role==2?NET_TCP_RECEIVE_BUFFER_BYTES:NET_TCP_SEND_BUFFER_BYTES;
    if(setsockopt(fd,SOL_SOCKET,option,&requested,sizeof(requested))<0) {
        LOGI("Wi-Fi TCP %s buffer request failed: bytes=%d errno=%d",
             role==2?"receive":"send",requested,errno);
    }
    int actual=0;
    socklen_t actual_size=sizeof(actual);
    if(getsockopt(fd,SOL_SOCKET,option,&actual,&actual_size)==0) {
        LOGI("Wi-Fi TCP %s buffer: requested=%d actual=%d",
             role==2?"receive":"send",requested,actual);
    }
}

/* Optional Wi-Fi QoS marking. The kernel maps DSCP EF (0xB8) to the 802.11e
 * voice access category via the RFC8325 default mapping in
 * cfg80211_classify8021d(), which shortens the contention/backoff window and
 * reduces jitter. Applied best-effort: some kernels/drivers ignore IP_TOS. */
#define NET_QOS_DSCP_EF 0xB8
static void network_apply_qos(int fd) {
    if(fd<0)return;
    int tos=atomic_load(&g.net_qos_enabled)?NET_QOS_DSCP_EF:0;
    setsockopt(fd,IPPROTO_IP,IP_TOS,&tos,sizeof(tos));
}

static void network_tcp_open_sender(void) {
    if(g.net_transport!=NET_TRANSPORT_TCP||atomic_load(&g.net_role)!=1||g.net_sock>=0)return;
    uint64_t now=now_ns();
    if(now<g.net_tcp_next_connect_ns)return;
    atomic_fetch_add(&g.net_tcp_connect_attempts,1);
    g.net_sock=socket(AF_INET,SOCK_STREAM,0);
    if(g.net_sock<0){int error=errno;network_set_error(NET_ERROR_SOCKET,error,0);LOGI("Wi-Fi TCP sender socket failed errno=%d",error);g.net_tcp_next_connect_ns=now+1000000000ull;return;}
    network_configure_tcp_buffer(g.net_sock,1);
    network_apply_qos(g.net_sock);
    fcntl(g.net_sock,F_SETFL,O_NONBLOCK);
    int rc=connect(g.net_sock,(struct sockaddr*)&g.net_addr,sizeof(g.net_addr));
    if(rc==0) {
        g.net_tcp_connecting=0;
        g.net_tcp_next_connect_ns=0;
        network_set_error(NET_ERROR_NONE,0,0);
        LOGI("Wi-Fi TCP sender connected");
    } else if(errno==EINPROGRESS) {
        g.net_tcp_connecting=1;
    } else {
        int error=errno;
        network_set_error(NET_ERROR_CONNECT,error,g.net_port);
        LOGI("Wi-Fi TCP sender connect failed errno=%d",error);
        close(g.net_sock);g.net_sock=-1;g.net_tcp_connecting=0;
        g.net_tcp_next_connect_ns=now+1000000000ull;
    }
}
static void network_tcp_flush(void) {
    if (g.net_transport != NET_TRANSPORT_TCP || g.net_sock < 0) return;
    if (atomic_exchange(&g.net_tx_disconnect_requested,0)) {
        shutdown(g.net_sock,SHUT_RDWR); close(g.net_sock); g.net_sock=-1;
        g.net_tcp_connecting=0; g.net_tx_used=g.net_tx_offset=0;
        g.net_tx_blocked_since_ns=0;
        return;
    }
    if (g.net_tcp_connecting) {
        struct pollfd pfd={g.net_sock,POLLOUT|POLLERR|POLLHUP,0};
        int ready=poll(&pfd,1,0);
        if(ready<=0)return;
        g.net_tcp_connecting=0;
    }
    int error=0; socklen_t error_len=sizeof(error);
    if (getsockopt(g.net_sock,SOL_SOCKET,SO_ERROR,&error,&error_len)==0 && error!=0) {
        network_set_error(NET_ERROR_CONNECT,error,g.net_port);
        LOGI("Wi-Fi TCP sender connection error errno=%d",error);
        close(g.net_sock);g.net_sock=-1;g.net_tcp_connecting=0;
        g.net_tcp_next_connect_ns=now_ns()+1000000000ull;
        g.net_tx_offset=g.net_tx_used=0;
        g.net_tx_blocked_since_ns=0;
        return;
    }
    network_set_error(NET_ERROR_NONE,0,0);
    while (g.net_tx_offset < g.net_tx_used) {
        ssize_t n=send(g.net_sock,g.net_tx_buffer+g.net_tx_offset,
                       g.net_tx_used-g.net_tx_offset,MSG_DONTWAIT);
        if(n>0) { g.net_tx_offset+=(size_t)n; g.net_tx_blocked_since_ns=0; continue; }
        if(n<0&&(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)) break;
        int error=errno;
        network_set_error(NET_ERROR_CONNECT,error,g.net_port);
        LOGI("Wi-Fi TCP sender send failed errno=%d",error);
        close(g.net_sock); g.net_sock=-1; g.net_tcp_connecting=0;
        g.net_tcp_next_connect_ns=now_ns()+1000000000ull;
        g.net_tx_offset=g.net_tx_used;
        g.net_tx_blocked_since_ns=0;
        break;
    }
    if(g.net_tx_offset==g.net_tx_used) {
        g.net_tx_used=g.net_tx_offset=0;
        g.net_tx_blocked_since_ns=0;
    } else if(g.net_tx_blocked_since_ns==0) {
        g.net_tx_blocked_since_ns=now_ns();
    }
}
static void network_record_tx_packet(const uint8_t *packet, size_t size) {
    if (!packet || size < sizeof(NetHeader)) return;
    NetHeader header;
    memcpy(&header, packet, sizeof(header));
    uint64_t now = now_ns();
    if (g.net_tx_stats_start_ns == 0) g.net_tx_stats_start_ns = now;
    g.net_tx_packet_count++;
    g.net_tx_byte_count += size;
    if (g.net_tx_prev_ns != 0 && g.rate > 0) {
        uint64_t actual_ns = now >= g.net_tx_prev_ns ? now - g.net_tx_prev_ns : 0;
        uint64_t expected_ns = (uint64_t)(g.net_tx_prev_frames ? g.net_tx_prev_frames : header.frames) * 1000000000ull / (uint32_t)g.rate;
        uint64_t deviation_ns = actual_ns >= expected_ns ? actual_ns - expected_ns : expected_ns - actual_ns;
        if (deviation_ns > 1000000000ull) deviation_ns = 1000000000ull;
        double sample_ms = (double)deviation_ns / 1000000.0;
        if (g.net_tx_packet_count == 1) g.net_tx_jitter_ewma_ms = sample_ms;
        else g.net_tx_jitter_ewma_ms += (sample_ms - g.net_tx_jitter_ewma_ms) / 16.0;
    }
    g.net_tx_prev_ns = now;
    g.net_tx_prev_frames = header.frames;
}

static void network_cache_udp_packet(const uint8_t *packet, size_t size) {
    if (!atomic_load(&g.net_retransmit_enabled) || !packet ||
        size < sizeof(NetHeader) || size > NET_UDP_MAX_PAYLOAD_BYTES) return;
    NetHeader header;
    memcpy(&header, packet, sizeof(header));
    NetRetransmitSlot *slot=&g.net_retransmit_cache[header.sequence%NET_RETRANSMIT_CACHE_SLOTS];
    pthread_mutex_lock(&g.net_retransmit_lock);
    slot->valid=0;
    memcpy(slot->data,packet,size);
    slot->sequence=header.sequence;
    slot->size=(uint32_t)size;
    slot->valid=1;
    pthread_mutex_unlock(&g.net_retransmit_lock);
}

static void network_handle_retransmit_request(const NetControl *control,
                                              const struct sockaddr_in *source) {
    if (!atomic_load(&g.net_retransmit_enabled) || !control || !source ||
        control->magic!=NET_CONTROL_MAGIC ||
        control->version!=NET_PROTOCOL_VERSION || control->type!=NET_CONTROL_RETRANSMIT ||
        source->sin_addr.s_addr!=g.net_addr.sin_addr.s_addr ||
        source->sin_port!=g.net_addr.sin_port || g.net_sock<0) return;
    NetRetransmitSlot *slot=&g.net_retransmit_cache[control->sequence%NET_RETRANSMIT_CACHE_SLOTS];
    pthread_mutex_lock(&g.net_retransmit_lock);
    if(slot->valid && slot->sequence==control->sequence && slot->size>0) {
        ssize_t sent=sendto(g.net_sock,slot->data,slot->size,0,
                            (const struct sockaddr*)source,sizeof(*source));
        if(sent==(ssize_t)slot->size)atomic_fetch_add(&g.net_retransmitted_packets,1);
    }
    pthread_mutex_unlock(&g.net_retransmit_lock);
}

static void network_write_packet(const uint8_t *packet, size_t size) {
    if(!packet||size==0)return;
    if(g.net_transport==NET_TRANSPORT_TCP) {
        network_tcp_open_sender();
        if(g.net_sock<0)return;
        uint32_t wire_len=htonl((uint32_t)size);
        size_t total=size+sizeof(wire_len);
        network_tcp_flush();
        if(total>sizeof(g.net_tx_buffer)-g.net_tx_used)return;
        memcpy(g.net_tx_buffer+g.net_tx_used,&wire_len,sizeof(wire_len));
        memcpy(g.net_tx_buffer+g.net_tx_used+sizeof(wire_len),packet,size);
        g.net_tx_used+=total;
        network_record_tx_packet(packet, size);
        if(g.net_tx_blocked_since_ns==0)g.net_tx_blocked_since_ns=now_ns();
        network_tcp_flush();
    } else {
        if(g.net_sock<0)return;
        ssize_t sent=sendto(g.net_sock,packet,size,0,(struct sockaddr*)&g.net_addr,sizeof(g.net_addr));
        if(sent<0)network_set_error(NET_ERROR_CONNECT,errno,g.net_port);
        else if ((size_t)sent == size) {
            network_set_error(NET_ERROR_NONE,0,0);
            network_cache_udp_packet(packet,size);
            network_record_tx_packet(packet,size);
        }
    }
}
static void network_send_pcm_packet(const float *data, int frames) {
    NetHeader h={NET_MAGIC,NET_PROTOCOL_VERSION,0,2,(uint32_t)g.rate,
                 (uint32_t)frames,now_ns(),g.net_seq};
    g.net_seq++;
    uint8_t packet[sizeof(NetHeader)+NET_PCM_MAX_PACKET_FRAMES*2*sizeof(float)];
    size_t packet_size=sizeof(NetHeader)+(size_t)frames*2*sizeof(float);
    memcpy(packet,&h,sizeof(h));
    memcpy(packet+sizeof(h),data,(size_t)frames*2*sizeof(float));
    network_write_packet(packet,packet_size);
    if(h.sequence==0)
        LOGI("Wi-Fi protocol v%d PCM packet: frames=%d bytes=%zu",NET_PROTOCOL_VERSION,
             frames,packet_size);
}

static void network_flush_aac_packet(void) {
    if(g.net_aac_send_frames<=0||g.net_aac_send_used==0)return;
    uint8_t packet[sizeof(NetHeader)+NET_AAC_STORED_PACKET_BYTES];
    int frames=g.net_aac_send_frames*NET_AAC_FRAMES;
    NetHeader h={NET_MAGIC,NET_PROTOCOL_VERSION,1,2,(uint32_t)g.rate,
                 (uint32_t)frames,now_ns(),g.net_seq};
    g.net_seq++;
    memcpy(packet,&h,sizeof(h));
    memcpy(packet+sizeof(h),g.net_aac_send_buffer,g.net_aac_send_used);
    size_t packet_size=sizeof(h)+g.net_aac_send_used;
    network_write_packet(packet,packet_size);
    if(h.sequence==0)
        LOGI("Wi-Fi AAC protocol v%d: frames=%d bitrate=%d bytes=%zu",NET_PROTOCOL_VERSION,
             frames,g.net_bitrate,packet_size);
    g.net_aac_send_used=0;
    g.net_aac_send_frames=0;
}

static void network_send_opus_packet(const float *data) {
    if (!g.net_opus || !data) return;
    uint8_t encoded[NET_OPUS_STORED_PACKET_BYTES];
    pthread_mutex_lock(&g.net_codec_lock);
    int encoded_size = wifi_opus_encode(g.net_opus, data, g.net_opus_frame_size,
                                        encoded, (int)sizeof(encoded));
    pthread_mutex_unlock(&g.net_codec_lock);
    if (encoded_size <= 0) return;
    uint8_t packet[sizeof(NetHeader) + NET_OPUS_STORED_PACKET_BYTES];
    NetHeader h={NET_MAGIC,NET_PROTOCOL_VERSION,2,2,(uint32_t)g.rate,
                 (uint32_t)g.net_opus_frame_size,now_ns(),g.net_seq};
    g.net_seq++;
    memcpy(packet,&h,sizeof(h));
    memcpy(packet+sizeof(h),encoded,(size_t)encoded_size);
    network_write_packet(packet,sizeof(h)+(size_t)encoded_size);
}

static void network_append_aac_frame(const float *data) {
    uint8_t encoded_data[NET_AAC_MAX_PACKET_BYTES];
    pthread_mutex_lock(&g.net_codec_lock);
    int encoded=wifi_aac_encode(g.net_aac,data,NET_AAC_FRAMES,
                                encoded_data,NET_AAC_MAX_PACKET_BYTES);
    pthread_mutex_unlock(&g.net_codec_lock);
    if(encoded<=0)return;
    size_t framed_size=sizeof(uint32_t)+(size_t)encoded;
    size_t transport_limit=g.net_transport==NET_TRANSPORT_UDP
            ? NET_UDP_MAX_PAYLOAD_BYTES-sizeof(NetHeader)
            : NET_AAC_STORED_PACKET_BYTES;
    if(g.net_aac_send_frames>0&&g.net_aac_send_used+framed_size>transport_limit) {
        network_flush_aac_packet();
    }
    if(framed_size>sizeof(g.net_aac_send_buffer))return;
    uint32_t wire_size=htonl((uint32_t)encoded);
    memcpy(g.net_aac_send_buffer+g.net_aac_send_used,&wire_size,sizeof(wire_size));
    memcpy(g.net_aac_send_buffer+g.net_aac_send_used+sizeof(wire_size),encoded_data,(size_t)encoded);
    g.net_aac_send_used+=framed_size;
    g.net_aac_send_frames++;
    if(g.net_aac_send_frames>=g.net_aac_frames_per_packet)network_flush_aac_packet();
}

static void network_send(const float *data, int frames) {
    if (atomic_load(&g.net_role) != 1 || !data || frames<=0) return;
    if (atomic_exchange(&g.net_tx_disconnect_requested,0)) {
        if(g.net_sock>=0){shutdown(g.net_sock,SHUT_RDWR);close(g.net_sock);}
        g.net_sock=-1; g.net_tcp_connecting=0;
        g.net_tx_used=g.net_tx_offset=0; g.net_tx_blocked_since_ns=0;
    }
    if (g.net_transport != NET_TRANSPORT_TCP && g.net_sock < 0) return;
    int offset=0;
    if (g.net_codec == 2) {
        while (offset < frames) {
            int room = g.net_opus_frame_size - g.net_send_count;
            int take = frames - offset < room ? frames - offset : room;
            memcpy(g.net_send_buffer + g.net_send_count * 2, data + offset * 2,
                   (size_t)take * 2 * sizeof(float));
            g.net_send_count += take;
            offset += take;
            if (g.net_send_count == g.net_opus_frame_size) {
                network_send_opus_packet(g.net_send_buffer);
                g.net_send_count = 0;
            }
        }
        return;
    }
    while(offset<frames) {
        int packet_frames=g.net_codec==1?NET_AAC_FRAMES:g.net_pcm_packet_frames;
        int room=packet_frames-g.net_send_count;
        int take=frames-offset<room?frames-offset:room;
        memcpy(g.net_send_buffer+g.net_send_count*2,data+offset*2,(size_t)take*2*sizeof(float));
        g.net_send_count+=take;
        offset+=take;
        if(g.net_send_count==packet_frames) {
            if(g.net_codec==1)network_append_aac_frame(g.net_send_buffer);
            else network_send_pcm_packet(g.net_send_buffer,packet_frames);
            g.net_send_count=0;
        }
    }
}

/* Jitter state is produced by the Wi-Fi receive worker and consumed by the
 * audio/DSP thread. Call the _unlocked variant only while net_rx_lock is held. */
static void network_clear_jitter_state_unlocked(void) {
    if(g.net_jitter) {
        for(int i=0;i<NET_JITTER_SLOTS;i++) {
            free(g.net_jitter[i].samples);
            g.net_jitter[i].samples=NULL;
        }
        memset(g.net_jitter,0,NET_JITTER_SLOTS*sizeof(*g.net_jitter));
    }
    if(g.net_aac_jitter) memset(g.net_aac_jitter,0,NET_AAC_JITTER_SLOTS*sizeof(*g.net_aac_jitter));
    if(g.net_opus_jitter) memset(g.net_opus_jitter,0,NET_OPUS_JITTER_SLOTS*sizeof(*g.net_opus_jitter));
    g.net_packet_count=0;
    g.net_started=0;
    g.net_play_offset=0;
    g.net_seq_initialized=0;
    g.net_play_seq=0;
    g.net_high_seq=0;
    g.net_aac_packet_count=0;
    g.net_aac_started=0;
    g.net_aac_seq_initialized=0;
    g.net_aac_play_seq=0;
    g.net_aac_high_seq=0;
    g.net_opus_packet_count=0;
    g.net_opus_started=0;
    g.net_opus_seq_initialized=0;
    g.net_opus_play_seq=0;
    g.net_opus_high_seq=0;
    g.net_buffer_monitor_started=0;
    g.net_min_boundary_latched=0;
    g.net_max_boundary_latched=0;
    g.net_max_since_ns=0;
    g.net_arrival_prev_ns=0;
    g.net_arrival_prev_sequence=0;
    g.net_arrival_prev_frames=0;
    g.net_arrival_initialized=0;
    g.net_jitter_samples=0;
    g.net_jitter_ewma_ms=0.0;
    g.net_jitter_max_ms=0.0;
    g.net_tx_stats_start_ns=0;
    g.net_tx_prev_ns=0;
    g.net_tx_prev_frames=0;
    g.net_tx_packet_count=0;
    g.net_tx_byte_count=0;
    g.net_tx_jitter_ewma_ms=0.0;
    g.net_observed_packet_frames=0;
    g.net_play_phase=0.0;
    g.net_playback_ratio=1.0;
    atomic_store(&g.net_buffer_ms,0);
}

static void network_reset_retransmit_receiver(void) {
    g.net_udp_peer_valid=0;
    g.net_retransmit_pending=0;
    g.net_retransmit_attempts=0;
    g.net_wire_sequence_initialized=0;
    g.net_wire_high_sequence=0;
    g.net_wire_high_arrival_ns=0;
}

static void network_clear_retransmit_cache(void) {
    pthread_mutex_lock(&g.net_retransmit_lock);
    for(int i=0;i<NET_RETRANSMIT_CACHE_SLOTS;i++)g.net_retransmit_cache[i].valid=0;
    pthread_mutex_unlock(&g.net_retransmit_lock);
}

static void network_clear_jitter_state(void) {
    pthread_mutex_lock(&g.net_rx_lock);
    network_clear_jitter_state_unlocked();
    pthread_mutex_unlock(&g.net_rx_lock);
}

static void network_restart_jitter(uint32_t sequence) {
    network_clear_jitter_state_unlocked();
    g.net_seq_initialized=1;
    g.net_play_seq=sequence;
    g.net_high_seq=sequence;
}

static int network_valid_frames(void) {
    if(!g.net_jitter || !g.net_seq_initialized) return 0;
    int64_t frames=0;
    for(int i=0;i<NET_JITTER_SLOTS;i++) {
        NetJitterSlot *slot=&g.net_jitter[i];
        if(slot->valid && slot->sequence>=g.net_play_seq) {
            frames += slot->frames > slot->offset ? slot->frames-slot->offset : 0;
        }
    }
    return frames>INT32_MAX?INT32_MAX:(frames>0?(int)frames:0);
}

static int network_span_frames(void) {
    if(!g.net_seq_initialized) return 0;
    int32_t packets=(int32_t)(g.net_high_seq-g.net_play_seq)+1;
    if(packets<=0) return 0;
    if(packets>NET_JITTER_SLOTS) packets=NET_JITTER_SLOTS;
    int hint=(int)g.net_observed_packet_frames;
    if(hint<=0) hint=g.net_pcm_packet_frames>0?g.net_pcm_packet_frames:1;
    int64_t frames=-(int64_t)g.net_play_offset;
    for(int32_t i=0;i<packets;i++) {
        uint32_t sequence=g.net_play_seq+(uint32_t)i;
        NetJitterSlot *slot=&g.net_jitter[sequence%NET_JITTER_SLOTS];
        frames += slot->valid && slot->sequence==sequence ? (int64_t)slot->frames : hint;
    }
    return frames>INT32_MAX?INT32_MAX:(frames>0?(int)frames:0);
}

/* Estimate arrival jitter without relying on synchronized sender clocks. */
static void network_update_jitter_estimate(const NetHeader *h, uint64_t arrival_ns) {
    if (!h || g.rate <= 0 || arrival_ns == 0) return;
    uint32_t packet_frames = h->frames ? h->frames : 1;
    if (!g.net_arrival_initialized) {
        g.net_arrival_initialized = 1;
        g.net_arrival_prev_ns = arrival_ns;
        g.net_arrival_prev_sequence = h->sequence;
        g.net_arrival_prev_frames = packet_frames;
        return;
    }
    int32_t sequence_delta = (int32_t)(h->sequence - g.net_arrival_prev_sequence);
    if (sequence_delta <= 0 || sequence_delta > NET_JITTER_SLOTS) return;
    uint64_t expected_ns = (uint64_t)g.net_arrival_prev_frames * (uint32_t)sequence_delta * 1000000000ull /
                           (uint32_t)g.rate;
    uint64_t actual_ns = arrival_ns >= g.net_arrival_prev_ns
            ? arrival_ns - g.net_arrival_prev_ns : 0;
    uint64_t deviation_ns = actual_ns >= expected_ns
            ? actual_ns - expected_ns : expected_ns - actual_ns;
    /* Do not let a suspend/resume or scheduling pause permanently inflate the
     * target buffer. */
    if (deviation_ns > 1000000000ull) deviation_ns = 1000000000ull;
    double sample_ms = (double)deviation_ns / 1000000.0;
    if (g.net_jitter_samples == 0) g.net_jitter_ewma_ms = sample_ms;
    else g.net_jitter_ewma_ms += (sample_ms - g.net_jitter_ewma_ms) / 16.0;
    if (sample_ms > g.net_jitter_max_ms) g.net_jitter_max_ms = sample_ms;
    if (g.net_jitter_samples < 1000000u) g.net_jitter_samples++;

    g.net_arrival_prev_ns = arrival_ns;
    g.net_arrival_prev_sequence = h->sequence;
    g.net_arrival_prev_frames = packet_frames;
}

static int network_target_buffer_ms(void) {
    int min_ms = g.net_min_ms < 0 ? 0 : g.net_min_ms;
    int max_ms = g.net_max_ms > 0 ? g.net_max_ms : min_ms;
    int packet_ms = g.net_packet_ms > 0 ? g.net_packet_ms : 1;
    if (g.net_observed_packet_frames > 0 && g.rate > 0) {
        packet_ms = (int)(((uint64_t)g.net_observed_packet_frames * 1000ull +
                           (uint32_t)g.rate - 1u) / (uint32_t)g.rate);
    } else if (g.net_codec == 1 && g.net_aac_frames_per_packet > 0 && g.rate > 0) {
        packet_ms = (int)(((int64_t)g.net_aac_frames_per_packet * NET_AAC_FRAMES * 1000ll +
                           g.rate - 1) / g.rate);
    } else if (g.net_codec == 0 && g.net_pcm_packet_frames > 0 && g.rate > 0) {
        packet_ms = (int)(((int64_t)g.net_pcm_packet_frames * 1000ll + g.rate - 1) / g.rate);
    } else if (g.net_codec == 2 && g.net_opus_frame_size > 0 && g.rate > 0) {
        packet_ms = (int)(((int64_t)g.net_opus_frame_size * 1000ll + g.rate - 1) / g.rate);
    }
    if (!atomic_load(&g.net_target_dynamic_enabled)) {
        int bias = atomic_load(&g.net_target_bias_permille);
        if (bias < 0) bias = 0;
        if (bias > 1000) bias = 1000;
        return min_ms + (int)(((int64_t)(max_ms - min_ms) * bias + 500) / 1000);
    }
    int target_ms;
    if (g.net_jitter_samples < 8u) {
        target_ms = min_ms + packet_ms * 2;
    } else {
        int jitter_guard_ms = (int)ceil(g.net_jitter_ewma_ms * 4.0);
        target_ms = min_ms + packet_ms + jitter_guard_ms;
    }
    if (target_ms < min_ms) target_ms = min_ms;
    if (target_ms > max_ms) target_ms = max_ms;
    return target_ms;
}

static int network_violation_sustained(uint64_t *since_ns, int hold_ms, int violated, uint64_t now) {
    if (!violated) {
        *since_ns = 0;
        return 0;
    }
    if (*since_ns == 0) *since_ns = now;
    if (hold_ms <= 0) return 1;
    return now >= *since_ns && now - *since_ns >= (uint64_t)hold_ms * 1000000ull;
}

static void network_update_buffer_monitor(int allow_events) {
    int valid_frames=network_valid_frames();
    int span_frames=network_span_frames();
    int rate=g.rate>0?g.rate:48000;
    int buffer_ms=(int)(((int64_t)valid_frames*1000ll)/rate);
    atomic_store(&g.net_buffer_ms,buffer_ms);
    if(!allow_events||!g.net_buffer_monitor_started)return;
    int min_frames=(rate*g.net_min_ms)/1000;
    int max_frames=(rate*g.net_max_ms)/1000;
    uint64_t now=now_ns();
    int at_max=network_violation_sustained(&g.net_max_since_ns,g.net_max_hold_ms,max_frames>0&&span_frames>=max_frames,now);
    int at_min=valid_frames<=min_frames;
    if(at_min&&!g.net_min_boundary_latched)atomic_fetch_add(&g.net_min_buffer_events,1);
    if(at_max&&!g.net_max_boundary_latched)atomic_fetch_add(&g.net_max_buffer_events,1);
    g.net_min_boundary_latched=at_min;
    g.net_max_boundary_latched=at_max;
}

static void network_drop_until(uint32_t sequence) {
    int32_t packets=(int32_t)(sequence-g.net_play_seq);
    if(packets<=0) return;
    if(packets>NET_JITTER_SLOTS) packets=NET_JITTER_SLOTS;
    while(packets-->0) {
        NetJitterSlot *slot=&g.net_jitter[g.net_play_seq%NET_JITTER_SLOTS];
        if(slot->valid && slot->sequence==g.net_play_seq) {
            free(slot->samples); slot->samples=NULL;
            slot->valid=0;
            g.net_packet_count--;
        }
        g.net_play_seq++;
    }
    g.net_play_offset=0;
}

/* Return one source frame relative to the current play cursor.
 *  1 = packet data, 0 = known loss, -1 = not arrived yet. */
static int network_peek_frame(int relative, float *stereo) {
    if (!stereo || relative < 0) return -1;
    uint32_t sequence = g.net_play_seq;
    int offset=g.net_play_offset;
    int remaining=relative;
    for(int i=0;i<=NET_JITTER_SLOTS;i++) {
        NetJitterSlot *slot=&g.net_jitter[sequence%NET_JITTER_SLOTS];
        if(slot->valid && slot->sequence==sequence) {
            int available=(int)slot->frames-offset;
            if(available>remaining) {
                int at=offset+remaining;
                stereo[0]=slot->samples[at*2]; stereo[1]=slot->samples[at*2+1]; return 1;
            }
            remaining-=available;
        } else {
            if((int32_t)(sequence-g.net_high_seq)>0) return -1;
            int hint=g.net_observed_packet_frames>0?(int)g.net_observed_packet_frames:
                     (g.net_pcm_packet_frames>0?g.net_pcm_packet_frames:1);
            if(remaining<hint) return 0;
            remaining-=hint;
        }
        sequence++; offset=0;
        if(remaining<0) remaining=0;
    }
    return -1;
}

static void network_advance_source_frames(int frames) {
    while (frames-- > 0) {
        NetJitterSlot *slot=&g.net_jitter[g.net_play_seq%NET_JITTER_SLOTS];
        int packet_frames=(slot->valid && slot->sequence==g.net_play_seq) ? (int)slot->frames :
                          (g.net_observed_packet_frames>0 ? (int)g.net_observed_packet_frames :
                           (g.net_pcm_packet_frames>0 ? g.net_pcm_packet_frames : 1));
        g.net_play_offset++;
        if (g.net_play_offset < packet_frames) continue;
        if (slot->valid && slot->sequence==g.net_play_seq) {
            free(slot->samples); slot->samples=NULL; slot->valid=0;
            if (g.net_packet_count>0) g.net_packet_count--;
        } else if ((int32_t)(g.net_high_seq-g.net_play_seq)>=0) {
            g.net_missing_packets++;
            if (g.net_missing_packets==1 || g.net_missing_packets%100==0)
                LOGI("Wi-Fi missing packet count=%llu sequence=%u",
                     (unsigned long long)g.net_missing_packets,g.net_play_seq);
        }
        g.net_play_seq++;
        g.net_play_offset=0;
    }
}

static double network_playback_step(int target_frames) {
    if (!atomic_load(&g.net_clock_correction_enabled)) {
        g.net_playback_ratio=1.0;
        return 1.0;
    }
    int valid_frames=network_valid_frames();
    int control_window=target_frames;
    int rate=g.rate>0?g.rate:48000;
    int minimum_window=rate/100; /* 10 ms prevents an excessive gain near zero. */
    if (control_window<minimum_window) control_window=minimum_window;
    if (control_window<1) control_window=1;
    double error=(double)(valid_frames-target_frames)/(double)control_window;
    /* Positive error means the receiver is ahead, so consume source slightly
     * faster; negative error slows consumption and lets the buffer recover. */
    int limit_ppm = atomic_load(&g.net_clock_correction_limit_ppm);
    if (limit_ppm < 1) limit_ppm = 1;
    if (limit_ppm > 200) limit_ppm = 200;
    double limit = (double)limit_ppm / 1000000.0;
    double correction=clampf((float)(error*0.02), (float)-limit, (float)limit);
    double desired=1.0+correction;
    g.net_playback_ratio += (desired-g.net_playback_ratio)*0.05;
    if (g.net_playback_ratio<1.0-limit) g.net_playback_ratio=1.0-limit;
    if (g.net_playback_ratio>1.0+limit) g.net_playback_ratio=1.0+limit;
    return g.net_playback_ratio;
}

static int network_wire_packet_present(uint32_t sequence) {
    if(g.net_codec==1&&g.net_aac_jitter) {
        NetCompressedJitterSlot *slot=&g.net_aac_jitter[sequence%NET_AAC_JITTER_SLOTS];
        return slot->valid&&slot->sequence==sequence;
    }
    if(g.net_codec==2&&g.net_opus_jitter) {
        NetCompressedJitterSlot *slot=&g.net_opus_jitter[sequence%NET_OPUS_JITTER_SLOTS];
        return slot->valid&&slot->sequence==sequence;
    }
    if(g.net_codec==0&&g.net_jitter) {
        NetJitterSlot *slot=&g.net_jitter[sequence%NET_JITTER_SLOTS];
        return slot->valid&&slot->sequence==sequence;
    }
    return 0;
}

static uint64_t network_wire_packet_duration_ns(void) {
    return g.rate>0&&g.net_observed_packet_frames>0
           ?(uint64_t)g.net_observed_packet_frames*1000000000ull/(uint32_t)g.rate
           :10000000ull;
}

static void network_arm_expected_packet(uint32_t after_sequence, uint64_t now) {
    uint64_t packet_ns=network_wire_packet_duration_ns();
    uint32_t candidate=after_sequence+1u;
    while((int32_t)(g.net_wire_high_sequence-candidate)>=0&&network_wire_packet_present(candidate))
        candidate++;
    uint64_t delay=packet_ns/2;
    if(delay<3000000ull)delay=3000000ull;
    if(delay>15000000ull)delay=15000000ull;
    g.net_retransmit_pending=1;
    g.net_retransmit_sequence=candidate;
    g.net_retransmit_delay_ns=delay;
    if((int32_t)(g.net_wire_high_sequence-candidate)>=0) {
        uint32_t packets_behind=g.net_wire_high_sequence-candidate;
        uint64_t offset=(uint64_t)packets_behind*packet_ns;
        g.net_retransmit_first_ns=g.net_wire_high_arrival_ns>offset
                ?g.net_wire_high_arrival_ns-offset:now;
    } else {
        g.net_retransmit_first_ns=g.net_wire_high_arrival_ns+packet_ns;
    }
    g.net_retransmit_last_ns=0;
    g.net_retransmit_attempts=0;
}

static void network_track_expected_packet(const NetHeader *header, uint64_t arrival) {
    if(!atomic_load(&g.net_retransmit_enabled)||!header)return;
    if(g.net_wire_sequence_initialized &&
       ((int32_t)(header->sequence-g.net_wire_high_sequence)<-NET_JITTER_SLOTS ||
        (arrival>g.net_wire_high_arrival_ns&&arrival-g.net_wire_high_arrival_ns>500000000ull)))
        g.net_wire_sequence_initialized=0;
    if(!g.net_wire_sequence_initialized) {
        g.net_wire_sequence_initialized=1;
        g.net_wire_high_sequence=header->sequence;
        g.net_wire_high_arrival_ns=arrival;
        network_arm_expected_packet(header->sequence,arrival);
        return;
    }
    if((int32_t)(header->sequence-g.net_wire_high_sequence)>0) {
        g.net_wire_high_sequence=header->sequence;
        g.net_wire_high_arrival_ns=arrival;
    }
    if(g.net_retransmit_pending&&header->sequence==g.net_retransmit_sequence)
        network_arm_expected_packet(header->sequence,arrival);
}

static void network_abandon_expected_packet(uint32_t sequence) {
    if(g.net_retransmit_pending&&g.net_retransmit_sequence==sequence)
        network_arm_expected_packet(sequence,now_ns());
}

static void network_request_missing_packet(uint64_t now) {
    if(!atomic_load(&g.net_retransmit_enabled)||g.net_transport!=NET_TRANSPORT_UDP||
       !g.net_udp_peer_valid||g.net_sock<0||
       !g.net_retransmit_pending)return;
    uint64_t due=g.net_retransmit_attempts==0
            ?g.net_retransmit_first_ns+g.net_retransmit_delay_ns
            :g.net_retransmit_last_ns+g.net_retransmit_delay_ns;
    if(now<due||g.net_retransmit_attempts>=NET_RETRANSMIT_MAX_REQUESTS)return;
    NetControl control={NET_CONTROL_MAGIC,NET_PROTOCOL_VERSION,NET_CONTROL_RETRANSMIT,0,
                        g.net_retransmit_sequence};
    ssize_t sent=sendto(g.net_sock,&control,sizeof(control),0,
                        (struct sockaddr*)&g.net_udp_peer,sizeof(g.net_udp_peer));
    if(sent==(ssize_t)sizeof(control)) {
        g.net_retransmit_last_ns=now;
        g.net_retransmit_attempts++;
        atomic_fetch_add(&g.net_retransmit_requests,1);
    }
}

static int network_waiting_for_retransmit(uint32_t sequence) {
    if(!atomic_load(&g.net_retransmit_enabled)||!g.net_retransmit_pending||
       g.net_retransmit_sequence!=sequence)return 0;
    uint64_t now=now_ns();
    return now>=g.net_retransmit_first_ns&&
           now-g.net_retransmit_first_ns<NET_RETRANSMIT_WAIT_NS;
}

static void network_store_packet(const NetHeader *h, const float *samples, uint64_t arrival_ns) {
    uint64_t previous_arrival=atomic_load(&g.net_last_packet_ns);
    if(!g.net_seq_initialized) {
        network_restart_jitter(h->sequence);
    } else {
        int32_t delta=(int32_t)(h->sequence-g.net_play_seq);
        if(delta<0 && !g.net_started && g.net_play_offset==0 &&
           delta>=-NET_REORDER_BACKTRACK_PACKETS) {
            g.net_play_seq=h->sequence;
            delta=0;
        } else if(delta<0 && previous_arrival>0 && arrival_ns-previous_arrival>500000000ull) {
            network_restart_jitter(h->sequence);
            delta=0;
        } else if(delta<0) {
            g.net_late_packets++;
            if(g.net_late_packets==1 || g.net_late_packets%100==0)
                LOGI("Wi-Fi late packet count=%llu sequence=%u expected=%u",
                     (unsigned long long)g.net_late_packets,h->sequence,g.net_play_seq);
            return;
        }
        if(delta>=NET_JITTER_SLOTS) {
            LOGI("Wi-Fi sequence jump: sequence=%u expected=%u",h->sequence,g.net_play_seq);
            network_restart_jitter(h->sequence);
        }
    }

    if(h->frames==0 || h->frames>NET_PCM_MAX_PACKET_FRAMES || !samples) return;
    NetJitterSlot *slot=&g.net_jitter[h->sequence%NET_JITTER_SLOTS];
    if(slot->valid && slot->sequence==h->sequence) {
        g.net_duplicate_packets++;
        if(g.net_duplicate_packets==1 || g.net_duplicate_packets%100==0)
            LOGI("Wi-Fi duplicate packet count=%llu sequence=%u",
                 (unsigned long long)g.net_duplicate_packets,h->sequence);
        return;
    }
    if(slot->valid) {
        free(slot->samples); slot->samples=NULL;
        slot->valid=0;
        g.net_packet_count--;
    }
    slot->sequence=h->sequence;
    slot->frames=h->frames;
    slot->offset=0;
    slot->samples=(float*)malloc((size_t)h->frames*2*sizeof(float));
    if(!slot->samples) return;
    memcpy(slot->samples,samples,(size_t)h->frames*2*sizeof(float));
    slot->valid=1;
    g.net_packet_count++;
    if((int32_t)(h->sequence-g.net_high_seq)>0) g.net_high_seq=h->sequence;
}

static void network_store_aac_packet(const NetHeader *h, const uint8_t *data, uint32_t size) {
    if(!g.net_aac_jitter||!data||size==0||size>NET_AAC_STORED_PACKET_BYTES)return;
    uint32_t end_sequence=h->sequence;
    if(!g.net_aac_seq_initialized) {
        g.net_aac_seq_initialized=1;
        g.net_aac_play_seq=h->sequence;
        g.net_aac_high_seq=end_sequence;
    } else {
        int32_t delta=(int32_t)(h->sequence-g.net_aac_play_seq);
        if(delta<0&&!g.net_aac_started&&delta>=-NET_AAC_MAX_FRAMES_PER_PACKET) {
            g.net_aac_play_seq=h->sequence;
            delta=0;
        } else if(delta < -NET_AAC_JITTER_SLOTS) {
            /* A sender may restart its sequence at zero while changing
             * bitrate. Treat a large backwards jump as a new stream rather
             * than dropping every packet as late. */
            LOGI("Wi-Fi AAC sequence restart: sequence=%u expected=%u",
                 h->sequence, g.net_aac_play_seq);
            network_clear_jitter_state_unlocked();
            g.net_aac_seq_initialized=1;
            g.net_aac_play_seq=h->sequence;
            g.net_aac_high_seq=end_sequence;
            delta=0;
        } else if(delta<0) {
            g.net_late_packets++;
            return;
        }
        if(delta>=NET_AAC_JITTER_SLOTS) {
            memset(g.net_aac_jitter,0,NET_AAC_JITTER_SLOTS*sizeof(*g.net_aac_jitter));
            g.net_aac_packet_count=0;g.net_aac_started=0;g.net_aac_play_seq=h->sequence;g.net_aac_high_seq=end_sequence;
        }
    }
    uint32_t packet_index=h->sequence;
    NetCompressedJitterSlot *slot=&g.net_aac_jitter[packet_index%NET_AAC_JITTER_SLOTS];
    if(slot->valid&&slot->sequence==h->sequence){g.net_duplicate_packets++;return;}
    if(slot->valid)g.net_aac_packet_count--;
    slot->sequence=h->sequence;slot->size=size;slot->frames=h->frames;memcpy(slot->data,data,size);slot->valid=1;
    g.net_aac_packet_count++;
    if((int32_t)(end_sequence-g.net_aac_high_seq)>0)g.net_aac_high_seq=end_sequence;
}

static void network_decode_aac_packets(void) {
    if(!g.net_aac_seq_initialized||!g.net_aac_jitter)return;
    int target_frames=(g.rate*network_target_buffer_ms())/1000;
    int packet_frames_hint = g.net_observed_packet_frames > 0 ? (int)g.net_observed_packet_frames :
                              g.net_aac_frames_per_packet * NET_AAC_FRAMES;
    if(packet_frames_hint<1) packet_frames_hint=NET_AAC_FRAMES;
    int target_packets=(target_frames+packet_frames_hint-1)/packet_frames_hint;
    if(target_packets<1)target_packets=1;
    int span=(int32_t)(g.net_aac_high_seq-g.net_aac_play_seq)+1;
    if(!g.net_aac_started){if(span<target_packets)return;g.net_aac_started=1;}
    float decoded_packet[NET_AAC_MAX_FRAMES_PER_PACKET*NET_AAC_FRAMES*2];
    while(g.net_aac_packet_count>0) {
        uint32_t packet_index=g.net_aac_play_seq;
        NetCompressedJitterSlot *slot=&g.net_aac_jitter[packet_index%NET_AAC_JITTER_SLOTS];
        if(!slot->valid||slot->sequence!=g.net_aac_play_seq) {
            if((int32_t)(g.net_aac_high_seq-g.net_aac_play_seq)>0) {
                if(network_waiting_for_retransmit(g.net_aac_play_seq))break;
                network_abandon_expected_packet(g.net_aac_play_seq);
                g.net_aac_play_seq++;
                continue;
            }
            break;
        }
        uint32_t sequence=slot->sequence;
        uint32_t packet_frames=slot->frames;
        memset(decoded_packet,0,sizeof(decoded_packet));
        size_t payload_offset=0;
        int access_units=(int)(packet_frames/NET_AAC_FRAMES);
        slot->valid=0;g.net_aac_packet_count--;
        g.net_aac_play_seq++;
        if(!g.net_seq_initialized) {
            g.net_seq_initialized=1;
            g.net_play_seq=sequence;
            g.net_high_seq=sequence;
        }
        for(int unit=0;unit<access_units;unit++) {
            if(slot->size-payload_offset<sizeof(uint32_t)) {
                network_set_error(NET_ERROR_AAC_PACKET_SIZE,(int)slot->size,access_units);
                break;
            }
            uint32_t wire_size;
            memcpy(&wire_size,slot->data+payload_offset,sizeof(wire_size));
            uint32_t encoded_size=ntohl(wire_size);
            payload_offset+=sizeof(wire_size);
            if(encoded_size==0||encoded_size>slot->size-payload_offset) {
                network_set_error(NET_ERROR_AAC_PACKET_SIZE,(int)encoded_size,(int)(slot->size-payload_offset));
                break;
            }
            pthread_mutex_lock(&g.net_codec_lock);
            int decoded_frames=wifi_aac_decode(g.net_aac,slot->data+payload_offset,(int)encoded_size,
                                               decoded_packet + unit*NET_AAC_FRAMES*2,NET_AAC_FRAMES);
            pthread_mutex_unlock(&g.net_codec_lock);
            payload_offset+=encoded_size;
            if(decoded_frames!=NET_AAC_FRAMES){
                network_set_error(NET_ERROR_AAC_DECODE,decoded_frames,NET_AAC_FRAMES);
                continue;
            }
        }
        NetHeader decoded_header={NET_MAGIC,NET_PROTOCOL_VERSION,1,2,(uint32_t)g.rate,
                                  packet_frames,0,sequence};
        network_store_packet(&decoded_header,decoded_packet,now_ns());
    }
}

static int network_store_opus_packet(const NetHeader *h, const uint8_t *data, uint32_t size) {
    if (!g.net_opus_jitter || !data || size == 0 || size > NET_OPUS_STORED_PACKET_BYTES) return 0;
    uint32_t end_sequence = h->sequence;
    if (!g.net_opus_seq_initialized) {
        g.net_opus_seq_initialized = 1;
        g.net_opus_play_seq = h->sequence;
        g.net_opus_high_seq = end_sequence;
    } else {
        int32_t delta = (int32_t)(h->sequence - g.net_opus_play_seq);
        if (delta < 0 && !g.net_opus_started && delta >= -NET_OPUS_JITTER_SLOTS) {
            g.net_opus_play_seq = h->sequence;
        } else if (delta < 0) {
            if (delta < -NET_OPUS_JITTER_SLOTS) {
                /* Match AAC behavior: a large backwards jump means the
                 * sender restarted its sequence. Rebuild immediately so the
                 * receiver can prebuffer and resume without waiting seconds. */
                LOGI("Wi-Fi Opus sequence restart: sequence=%u expected=%u",
                     h->sequence, g.net_opus_play_seq);
                network_clear_jitter_state_unlocked();
                g.net_opus_seq_initialized = 1;
                g.net_opus_play_seq = h->sequence;
                g.net_opus_high_seq = end_sequence;
                delta = 0;
            } else {
                g.net_late_packets++;
                return 0;
            }
        } else if (delta >= NET_OPUS_JITTER_SLOTS) {
            memset(g.net_opus_jitter, 0, NET_OPUS_JITTER_SLOTS * sizeof(*g.net_opus_jitter));
            g.net_opus_packet_count = 0;
            g.net_opus_started = 0;
            g.net_opus_play_seq = h->sequence;
            g.net_opus_high_seq = end_sequence;
        }
    }
    NetCompressedJitterSlot *slot = &g.net_opus_jitter[h->sequence % NET_OPUS_JITTER_SLOTS];
    if (slot->valid && slot->sequence == h->sequence) { g.net_duplicate_packets++; return 0; }
    if (slot->valid) g.net_opus_packet_count--;
    slot->sequence = h->sequence;
    slot->size = size;
    slot->frames = h->frames;
    memcpy(slot->data, data, size);
    slot->valid = 1;
    g.net_opus_packet_count++;
    if ((int32_t)(end_sequence - g.net_opus_high_seq) > 0) g.net_opus_high_seq = end_sequence;
    return 1;
}

static void network_decode_opus_packets(void) {
    if (!g.net_opus_seq_initialized || !g.net_opus_jitter || !g.net_opus) return;
    int target_frames = (g.rate * network_target_buffer_ms()) / 1000;
    int packet_frames_hint = g.net_observed_packet_frames > 0 ? (int)g.net_observed_packet_frames : g.net_opus_frame_size;
    int target_packets = (target_frames + packet_frames_hint - 1) / packet_frames_hint;
    if (target_packets < 1) target_packets = 1;
    int span = (int32_t)(g.net_opus_high_seq - g.net_opus_play_seq) + 1;
    if (!g.net_opus_started) { if (span < target_packets) return; g.net_opus_started = 1; }
    float decoded[NET_OPUS_MAX_FRAME_SAMPLES * 2];
    while (g.net_opus_packet_count > 0) {
        NetCompressedJitterSlot *slot = &g.net_opus_jitter[g.net_opus_play_seq % NET_OPUS_JITTER_SLOTS];
        if (!slot->valid || slot->sequence != g.net_opus_play_seq) {
            if ((int32_t)(g.net_opus_high_seq - g.net_opus_play_seq) > 0) {
                if(network_waiting_for_retransmit(g.net_opus_play_seq))break;
                network_abandon_expected_packet(g.net_opus_play_seq);
                g.net_opus_play_seq++;
                continue;
            }
            break;
        }
        uint32_t sequence = slot->sequence;
        int packet_frames = (int)slot->frames;
        pthread_mutex_lock(&g.net_codec_lock);
        int decoded_frames = wifi_opus_decode(g.net_opus, slot->data, (int)slot->size,
                                              decoded, NET_OPUS_MAX_FRAME_SAMPLES);
        pthread_mutex_unlock(&g.net_codec_lock);
        slot->valid = 0;
        /* AAC/Opus packet storage is copied into the PCM jitter queue below;
         * release the compressed slot immediately after decoding. */
        g.net_opus_packet_count--;
        g.net_opus_play_seq++;
        if (decoded_frames <= 0) {
            network_set_error(NET_ERROR_OPUS_DECODE, decoded_frames, packet_frames);
            continue;
        }
        if (!g.net_seq_initialized) {
            g.net_seq_initialized = 1;
            g.net_play_seq = sequence;
            g.net_high_seq = sequence;
        }
        NetHeader slice_header={NET_MAGIC,NET_PROTOCOL_VERSION,2,2,(uint32_t)g.rate,
                                (uint32_t)decoded_frames,0,sequence};
        network_store_packet(&slice_header, decoded, now_ns());
    }
}

static void network_process_packet(const uint8_t *packet, size_t n) {
    if(!packet||n<sizeof(NetHeader)){
        network_set_error(NET_ERROR_PACKET_TOO_SHORT,(int)n,(int)sizeof(NetHeader));
        return;
    }
    NetHeader h; memcpy(&h,packet,sizeof(h));
    if(h.magic!=NET_MAGIC){network_set_error(NET_ERROR_MAGIC_MISMATCH,(int)h.magic,(int)NET_MAGIC);return;}
    if(h.version!=NET_PROTOCOL_VERSION){network_set_error(NET_ERROR_VERSION_MISMATCH,h.version,NET_PROTOCOL_VERSION);return;}
    if(h.codec!=(uint8_t)g.net_codec){network_set_error(NET_ERROR_CODEC_MISMATCH,h.codec,g.net_codec);return;}
    if(h.channels!=2){network_set_error(NET_ERROR_CHANNEL_MISMATCH,h.channels,2);return;}
    if(h.rate!=(uint32_t)g.rate){network_set_error(NET_ERROR_RATE_MISMATCH,(int)h.rate,g.rate);return;}
    uint64_t arrival=now_ns();
    if(h.codec==0) {
        if(h.frames<1||h.frames>NET_PCM_MAX_PACKET_FRAMES){network_set_error(NET_ERROR_FRAMES_MISMATCH,(int)h.frames,1);return;}
        size_t expected=sizeof(NetHeader)+(size_t)h.frames*2*sizeof(float);
        if(n!=expected){
            size_t payload=n-sizeof(NetHeader);
            size_t samples=(size_t)h.frames*h.channels;
            int bytes_per_sample=samples>0&&payload%samples==0?(int)(payload/samples):0;
            network_set_error(NET_ERROR_PCM_FORMAT_MISMATCH,bytes_per_sample,(int)sizeof(float));
            return;
        }
        network_store_packet(&h,(const float *)(packet+sizeof(h)),arrival);
    } else if(h.codec==1) {
        if(h.frames<NET_AAC_FRAMES||h.frames>NET_AAC_MAX_FRAMES_PER_PACKET*NET_AAC_FRAMES||h.frames%NET_AAC_FRAMES!=0){network_set_error(NET_ERROR_FRAMES_MISMATCH,(int)h.frames,NET_AAC_FRAMES);return;}
        if(n<=sizeof(NetHeader)||n-sizeof(NetHeader)>NET_AAC_STORED_PACKET_BYTES){
            network_set_error(NET_ERROR_AAC_PACKET_SIZE,(int)(n-sizeof(NetHeader)),NET_AAC_STORED_PACKET_BYTES);
            return;
        }
        network_store_aac_packet(&h,packet+sizeof(NetHeader),
                                 (uint32_t)(n-sizeof(NetHeader)));
    } else if(h.codec==2) {
        if(h.frames < 1 || h.frames > NET_OPUS_MAX_FRAME_SAMPLES ||
           (g.net_opus_frame_size > 0 && h.frames != (uint32_t)g.net_opus_frame_size)) {
            network_set_error(NET_ERROR_FRAMES_MISMATCH,(int)h.frames,
                              g.net_opus_frame_size > 0 ? g.net_opus_frame_size : NET_OPUS_MAX_FRAME_SAMPLES);
            return;
        }
        if(n <= sizeof(NetHeader) || n-sizeof(NetHeader) > NET_OPUS_STORED_PACKET_BYTES) {
            network_set_error(NET_ERROR_OPUS_PACKET_SIZE,(int)(n-sizeof(NetHeader)),NET_OPUS_STORED_PACKET_BYTES); return;
        }
        int accepted = network_store_opus_packet(&h, packet + sizeof(NetHeader), (uint32_t)(n-sizeof(NetHeader)));
        if (!accepted) {
            atomic_store(&g.net_last_packet_ns, arrival);
            atomic_store(&g.net_rx_timeout_reported, 0);
            return;
        }
    } else return;
    /* Target buffering must follow the packet actually received from the
     * sender. The UI packet-duration field is only a sender hint and may be
     * stale or different on the two devices. */
    g.net_observed_packet_frames=h.frames;
    network_track_expected_packet(&h,arrival);
    network_update_jitter_estimate(&h,arrival);
    atomic_store(&g.net_last_packet_ns,arrival);
    if(!atomic_exchange(&g.net_packet_seen,1))
        LOGI("first valid Wi-Fi packet: protocol=%u codec=%u rate=%u frames=%u bytes=%zu",
             h.version,h.codec,h.rate,h.frames,n);
    atomic_store(&g.net_rx_timeout_reported,0);
    network_set_error(NET_ERROR_NONE,0,0);
}

static void network_fill(void) {
    pthread_mutex_lock(&g.net_rx_lock);
    int role=atomic_load(&g.net_role);
    if(role==1 && g.net_transport==NET_TRANSPORT_UDP && g.net_sock>=0) {
        uint8_t control_buffer[sizeof(NetControl)];
        for(;;) {
            struct sockaddr_in source={0};
            socklen_t source_size=sizeof(source);
            ssize_t n=recvfrom(g.net_sock,control_buffer,sizeof(control_buffer),MSG_DONTWAIT,
                               (struct sockaddr*)&source,&source_size);
            if(n<0){
                if(errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)
                    network_set_error(NET_ERROR_TCP_RECEIVE,errno,0);
                break;
            }
            if(n==(ssize_t)sizeof(NetControl)) {
                NetControl control;
                memcpy(&control,control_buffer,sizeof(control));
                network_handle_retransmit_request(&control,&source);
            }
        }
        pthread_mutex_unlock(&g.net_rx_lock);
        return;
    }
    if (role != 2 || !g.net_jitter) {
        pthread_mutex_unlock(&g.net_rx_lock);
        return;
    }
    if (atomic_exchange(&g.net_rx_disconnect_requested,0)) {
        if(g.net_sock>=0){shutdown(g.net_sock,SHUT_RDWR);close(g.net_sock);}
        g.net_sock=-1; g.net_rx_used=0;
    }
    if(g.net_transport==NET_TRANSPORT_TCP) {
        if(g.net_sock<0 && g.net_listen_sock>=0) {
            int accepted=accept(g.net_listen_sock,NULL,NULL);
            if(accepted>=0) { network_configure_tcp_buffer(accepted,2); network_apply_qos(accepted); fcntl(accepted,F_SETFL,O_NONBLOCK); g.net_sock=accepted; g.net_rx_used=0; network_set_error(NET_ERROR_TCP_WAITING_DATA,0,0); LOGI("Wi-Fi TCP client connected"); }
        }
        if(g.net_sock>=0) {
            for(;;) {
                if(g.net_rx_used==sizeof(g.net_rx_buffer))break;
                ssize_t n=recv(g.net_sock,g.net_rx_buffer+g.net_rx_used,
                               sizeof(g.net_rx_buffer)-g.net_rx_used,MSG_DONTWAIT);
                if(n>0){g.net_rx_used+=(size_t)n;continue;}
                if(n==0){network_set_error(NET_ERROR_PEER_DISCONNECTED,0,0);close(g.net_sock);g.net_sock=-1;g.net_rx_used=0;break;}
                if(errno==EAGAIN||errno==EWOULDBLOCK||errno==EINTR)break;
                network_set_error(NET_ERROR_TCP_RECEIVE,errno,0);
                close(g.net_sock);g.net_sock=-1;g.net_rx_used=0;break;
            }
            size_t consumed=0;
            while(g.net_rx_used-consumed>=sizeof(uint32_t)) {
                uint32_t wire_len; memcpy(&wire_len,g.net_rx_buffer+consumed,sizeof(wire_len));
                size_t packet_len=ntohl(wire_len);
                if(packet_len<sizeof(NetHeader)||packet_len>sizeof(g.net_rx_buffer)-sizeof(uint32_t)) { network_set_error(NET_ERROR_TCP_FRAMING,(int)packet_len,(int)(sizeof(g.net_rx_buffer)-sizeof(uint32_t))); consumed=g.net_rx_used; break; }
                if(g.net_rx_used-consumed<sizeof(uint32_t)+packet_len)break;
                network_process_packet(g.net_rx_buffer+consumed+sizeof(uint32_t),packet_len);
                consumed+=sizeof(uint32_t)+packet_len;
            }
            if(consumed){memmove(g.net_rx_buffer,g.net_rx_buffer+consumed,g.net_rx_used-consumed);g.net_rx_used-=consumed;}
        }
        if(g.net_codec==1)network_decode_aac_packets();
        else if(g.net_codec==2)network_decode_opus_packets();
        pthread_mutex_unlock(&g.net_rx_lock);
        return;
    }
    if (g.net_sock < 0) { pthread_mutex_unlock(&g.net_rx_lock); return; }
    uint8_t packet[sizeof(NetHeader)+NET_PCM_MAX_PACKET_FRAMES*2*sizeof(float)];
    for (;;) {
        struct sockaddr_in source={0};
        socklen_t source_size=sizeof(source);
        ssize_t n=recvfrom(g.net_sock,packet,sizeof(packet),MSG_DONTWAIT,
                           (struct sockaddr*)&source,&source_size);
        if(n<0){if(errno!=EAGAIN&&errno!=EWOULDBLOCK&&errno!=EINTR)network_set_error(NET_ERROR_TCP_RECEIVE,errno,0);break;}
        if(n<(ssize_t)sizeof(NetHeader)){network_set_error(NET_ERROR_PACKET_TOO_SHORT,(int)n,(int)sizeof(NetHeader));break;}
        g.net_udp_peer=source;
        g.net_udp_peer_valid=1;
        network_process_packet(packet,(size_t)n);
    }
    network_request_missing_packet(now_ns());
    if(g.net_codec==1)network_decode_aac_packets();
    else if(g.net_codec==2)network_decode_opus_packets();
    pthread_mutex_unlock(&g.net_rx_lock);
}

/* Wait in the kernel until the receiver socket is readable.  The socket
 * itself remains non-blocking so network_fill() can drain all packets without
 * holding net_rx_lock while waiting for a future packet. */
static void network_wait_for_receive(void) {
    struct pollfd pfd;
    int fd = -1;
    int timeout_ms=100;
    memset(&pfd, 0, sizeof(pfd));
    pthread_mutex_lock(&g.net_rx_lock);
    int role=atomic_load(&g.net_role);
    if (role == 2) {
        if (g.net_transport == NET_TRANSPORT_TCP)
            fd = g.net_sock >= 0 ? g.net_sock : g.net_listen_sock;
        else
            fd = g.net_sock;
    } else if(role==1 && g.net_transport==NET_TRANSPORT_UDP) {
        fd=g.net_sock;
    }
    if(role==2&&g.net_transport==NET_TRANSPORT_UDP&&g.net_retransmit_pending&&
       g.net_retransmit_attempts<NET_RETRANSMIT_MAX_REQUESTS) {
        uint64_t due=g.net_retransmit_attempts==0
                ?g.net_retransmit_first_ns+g.net_retransmit_delay_ns
                :g.net_retransmit_last_ns+g.net_retransmit_delay_ns;
        uint64_t now=now_ns();
        timeout_ms=due<=now?0:(int)((due-now+999999ull)/1000000ull);
        if(timeout_ms>100)timeout_ms=100;
    }
    pthread_mutex_unlock(&g.net_rx_lock);
    if (fd < 0) {
        /* No client/socket yet (for example TCP server waiting for a client).
         * A short poll timeout avoids busy looping and also observes stop or
         * reconfiguration promptly. */
        poll(NULL, 0, 20);
        return;
    }
    pfd.fd = fd;
    pfd.events = POLLIN | POLLERR | POLLHUP;
    poll(&pfd,1,timeout_ms);
}

static void *network_receive_thread(void *unused) {
    (void)unused;
    while (atomic_load(&g.net_rx_worker_running)) {
        if (!atomic_load(&g.running)) break;
        network_wait_for_receive();
        if (atomic_load(&g.running)) network_fill();
    }
    return NULL;
}

static int network_receive(float *data, int frames) {
    pthread_mutex_lock(&g.net_rx_lock);
    if ((g.net_sock < 0 && !(g.net_transport==NET_TRANSPORT_TCP && g.net_listen_sock>=0)) ||
        atomic_load(&g.net_role) != 2 || !g.net_jitter) {
        atomic_store(&g.net_buffer_ms,0);
        pthread_mutex_unlock(&g.net_rx_lock);
        return 0;
    }
    int min_frames=(g.rate*g.net_min_ms)/1000;
    int max_frames=(g.rate*g.net_max_ms)/1000;
    int target_frames=(g.rate*network_target_buffer_ms())/1000;
    if(target_frames<1) target_frames=1;
    if(max_frames<target_frames) max_frames=target_frames;
    if(!g.net_started) {
        if(network_valid_frames()>=target_frames) {
            g.net_started=1;
            g.net_buffer_monitor_started=1;
        } else {
            network_update_buffer_monitor(0);
            memset(data,0,(size_t)frames*2*sizeof(float));
            pthread_mutex_unlock(&g.net_rx_lock);
            return frames;
        }
    }
    network_update_buffer_monitor(1);
    uint64_t violation_now=now_ns();
    int max_sustained=network_violation_sustained(&g.net_max_since_ns,g.net_max_hold_ms,
                                                  network_span_frames()>=max_frames,violation_now);
    if(max_sustained) {
        int packet_hint=g.net_observed_packet_frames>0?(int)g.net_observed_packet_frames:
                        (g.net_pcm_packet_frames>0?g.net_pcm_packet_frames:1);
        int keep_packets=(target_frames+packet_hint-1)/packet_hint;
        uint32_t new_play_seq=g.net_high_seq-(uint32_t)(keep_packets-1);
        network_drop_until(new_play_seq);
        network_update_buffer_monitor(1);
    }
    int valid_frames=network_valid_frames();
    if(valid_frames==0||valid_frames<min_frames) {
        g.net_started=0;
        network_update_buffer_monitor(1);
        memset(data,0,(size_t)frames*2*sizeof(float));
        pthread_mutex_unlock(&g.net_rx_lock);
        return frames;
    }

    if (atomic_load(&g.net_clock_correction_enabled)) {
        double step=network_playback_step(target_frames);
        int produced=0;
        while (produced<frames) {
            float first[2], second[2];
            int first_status=network_peek_frame(0,first);
            if (first_status<0) {
                memset(data+produced*2,0,(size_t)(frames-produced)*2*sizeof(float));
                g.net_started=0;
                break;
            }
            int second_status=network_peek_frame(1,second);
            if (second_status<0) { second[0]=first[0]; second[1]=first[1]; }
            float fraction=(float)g.net_play_phase;
            data[produced*2]=first[0]+(second[0]-first[0])*fraction;
            data[produced*2+1]=first[1]+(second[1]-first[1])*fraction;
            produced++;
            g.net_play_phase+=step;
            int consume=(int)g.net_play_phase;
            g.net_play_phase-=(double)consume;
            network_advance_source_frames(consume);
        }
        if(network_valid_frames()==0)g.net_started=0;
        network_update_buffer_monitor(1);
        pthread_mutex_unlock(&g.net_rx_lock);
        return frames;
    }

    int produced=0;
    while(produced<frames) {
        NetJitterSlot *slot=&g.net_jitter[g.net_play_seq%NET_JITTER_SLOTS];
        if(slot->valid && slot->sequence==g.net_play_seq) {
            int available=(int)slot->frames-g.net_play_offset;
            int take=frames-produced<available?frames-produced:available;
            memcpy(data+produced*2,slot->samples+g.net_play_offset*2,(size_t)take*2*sizeof(float));
            produced+=take;
            g.net_play_offset+=take;
            if(g.net_play_offset>=(int)slot->frames) {
                free(slot->samples); slot->samples=NULL;
                slot->valid=0;
                if(g.net_packet_count>0) g.net_packet_count--;
                g.net_play_seq++;
                g.net_play_offset=0;
            }
            continue;
        }
        if((int32_t)(g.net_high_seq-g.net_play_seq)>0) {
            int packet_frames=g.net_observed_packet_frames>0?(int)g.net_observed_packet_frames:
                              (g.net_pcm_packet_frames>0?g.net_pcm_packet_frames:1);
            int missing=packet_frames-g.net_play_offset;
            int take=frames-produced<missing?frames-produced:missing;
            memset(data+produced*2,0,(size_t)take*2*sizeof(float));
            produced+=take;
            g.net_play_offset+=take;
            if(g.net_play_offset>=packet_frames) {
                g.net_missing_packets++;
                if(g.net_missing_packets==1 || g.net_missing_packets%100==0)
                    LOGI("Wi-Fi missing packet count=%llu sequence=%u",
                         (unsigned long long)g.net_missing_packets,g.net_play_seq);
                g.net_play_seq++;
                g.net_play_offset=0;
            }
            continue;
        }
        memset(data+produced*2,0,(size_t)(frames-produced)*2*sizeof(float));
        break;
    }
    if(network_valid_frames()==0)g.net_started=0;
    network_update_buffer_monitor(1);
    pthread_mutex_unlock(&g.net_rx_lock);
    return frames;
}

static void input_clock_publish(int status, int input_rate, int output_rate, int input_source, int output_source) {
    int measured = g.input_clock.ready && status != INPUT_CLOCK_WAITING;
    atomic_store(&g.input_clock_stats[1], input_rate);
    atomic_store(&g.input_clock_stats[2], measured ? llround(g.input_clock.estimated_input_rate * 1000.0) : 0);
    atomic_store(&g.input_clock_stats[3], output_rate);
    atomic_store(&g.input_clock_stats[4], measured ? llround(g.input_clock.drift_ppm * 1000.0) : 0);
    atomic_store(&g.input_clock_stats[5], llround((g.input_clock_ratio - 1.0) * 1e9));
    atomic_store(&g.input_clock_stats[6], llround(g.input_clock.span_seconds * 1000.0));
    atomic_store(&g.input_clock_stats[7], input_source);
    atomic_store(&g.input_clock_stats[8], output_source);
    atomic_store(&g.input_clock_stats[0], status);
}

static void input_clock_reset(void) {
    input_clock_correction_reset(&g.input_clock);
    g.input_rate = 0;
    g.input_clock_ratio = 1.0;
    g.input_clock_next_poll_ns = g.input_clock_last_valid_ns = 0;
    g.input_clock_input_source = g.input_clock_output_source = 0;
    callback_clock_reset(&g.input_callback_clock);
    callback_clock_reset(&g.output_callback_clock);
    input_clock_publish(INPUT_CLOCK_MEASURING, 0, 0, 0, 0);
}

static int aaudio_clock_read(AAudioStream *stream, CallbackClock *callback,
        int previous_source, uint64_t *frames, uint64_t *time_ns) {
    int64_t position = 0, timestamp = 0;
    aaudio_result_t result = AAudioStream_getTimestamp(stream, CLOCK_MONOTONIC, &position, &timestamp);
    uint64_t now = now_ns();
    if (result == AAUDIO_OK && position >= 0 && timestamp > 0 &&
            now >= (uint64_t)timestamp && now - (uint64_t)timestamp <= 2000000000ull) {
        *frames = (uint64_t)position;
        *time_ns = (uint64_t)timestamp;
        return 1;
    }
    return previous_source != 1 && callback_clock_read(callback, frames, time_ns) ? 2 : 0;
}

static void input_clock_update(void) {
    uint64_t now = now_ns();
    if (now < g.input_clock_next_poll_ns) return;
    g.input_clock_next_poll_ns = now + 250000000ull;
    int enabled = atomic_load(&g.input_clock_enabled);
    usb_host_audio_clock_t usb_clock = {0};
    if (g.usb_audio) usb_host_audio_get_clock(g.usb_audio, &usb_clock);
    int input_rate = g.usb_input_host ? (int)usb_clock.input_rate : g.input_rate;
    int output_rate = g.usb_output_host ? (int)usb_clock.output_rate : g.output_rate;
    int usb_failed = g.usb_audio && usb_host_audio_has_failed(g.usb_audio);
    int has_input = g.usb_input_host ? !usb_failed : g.input && atomic_load(&g.input_error) == AAUDIO_OK;
    int has_output = g.usb_output_host ? !usb_failed : g.output && atomic_load(&g.output_error) == AAUDIO_OK;
    if (!has_input || !has_output) {
        input_clock_correction_reset(&g.input_clock);
        g.input_clock_ratio = 1.0;
        usb_host_audio_set_input_clock_ratio(g.usb_audio, 1.0);
        input_clock_publish(!has_input ? INPUT_CLOCK_NO_INPUT : INPUT_CLOCK_NO_OUTPUT,
                has_input ? input_rate : 0, has_output ? output_rate : 0, 0, 0);
        return;
    }
    uint64_t input_frames = usb_clock.input_frames, input_time = usb_clock.input_time_ns;
    uint64_t output_frames = usb_clock.output_frames, output_time = usb_clock.output_time_ns;
    int input_source = g.usb_input_host ? (input_time ? 3 : 0)
            : aaudio_clock_read(g.input, &g.input_callback_clock, g.input_clock_input_source, &input_frames, &input_time);
    int output_source = g.usb_output_host ? (output_time ? 3 : 0)
            : aaudio_clock_read(g.output, &g.output_callback_clock, g.input_clock_output_source, &output_frames, &output_time);
    now = now_ns();
    int fresh = input_source && output_source && now >= input_time && now >= output_time &&
            now - input_time <= 2000000000ull && now - output_time <= 2000000000ull;
    if (!fresh) {
        g.input_clock_ratio = g.input_clock.ratio = 1.0;
        if (!g.input_clock_last_valid_ns || now - g.input_clock_last_valid_ns > 2000000000ull) {
            input_clock_correction_reset(&g.input_clock);
            g.input_clock_ratio = 1.0;
            g.input_clock_input_source = g.input_clock_output_source = 0;
        }
        input_clock_publish(INPUT_CLOCK_WAITING, input_rate, output_rate, input_source, output_source);
        usb_host_audio_set_input_clock_ratio(g.usb_audio, g.input_clock_ratio);
        return;
    }
    g.input_clock_last_valid_ns = now;
    if (input_source != g.input_clock_input_source || output_source != g.input_clock_output_source) {
        input_clock_correction_reset(&g.input_clock);
        g.input_clock_ratio = 1.0;
        g.input_clock_input_source = input_source;
        g.input_clock_output_source = output_source;
    }
    double queued = g.usb_input_host ? usb_clock.input_queued_frames : input_ring_queued_frames();
    int max_ms = atomic_load(g.usb_input_host ? &g.usb_input_buffer_max_ms : &g.input_buffer_max_ms);
    double target = fmax((double)g.frames * input_rate / g.rate + 2.0,
            input_rate * fmin(max_ms * 0.5, 10.0) / 1000.0);
    int ready = input_clock_correction_update(&g.input_clock,
            input_frames, input_time, output_frames, output_time,
            input_rate, output_rate, queued, target, now, enabled);
    g.input_clock_ratio = g.input_clock.ratio;
    usb_host_audio_set_input_clock_ratio(g.usb_audio, g.input_clock_ratio);
    input_clock_publish(!enabled ? INPUT_CLOCK_DISABLED : (ready ? INPUT_CLOCK_ACTIVE : INPUT_CLOCK_MEASURING),
            input_rate, output_rate, input_source, output_source);
}

static void *audio_thread(void *unused) {
    (void)unused;
    if (setpriority(PRIO_PROCESS, 0, -16) != 0)
        LOGI("Audio DSP thread priority request failed: errno=%d", errno);
    float input[MAX_FRAMES*MAX_INPUT_CHANNELS], dry[MAX_FRAMES*2], output[MAX_FRAMES*2], p[DSP_VALUE_COUNT];
    while(atomic_load(&g.running)) {
        input_clock_update();
        uint64_t block_begin_us = now_ns() / 1000ull;
        int want=g.frames<MAX_FRAMES?g.frames:MAX_FRAMES;
        aaudio_result_t got;
        int using_network=atomic_load(&g.use_network_input)&&atomic_load(&g.net_role)==2;
        int using_tone=atomic_load(&g.tone_enabled);
        if(using_network){ got=network_receive(output,want); if(got<=0){ memset(output,0,(size_t)want*2*sizeof(float)); got=want; } memcpy(dry,output,(size_t)got*2*sizeof(float)); }
        else if(g.usb_input_host && g.usb_audio){got=usb_host_audio_read(g.usb_audio,input,want);}
        else if(g.input){got=input_ring_read(input,(uint32_t)want);}
        else if(using_tone){ got=want; }
        else { memset(input,0,(size_t)want*MAX_INPUT_CHANNELS*sizeof(float)); got=want; }
        if(got<=0){usleep(1000);continue;}
        int tone_waveform, tone_music, tone_channels;
        float tone_frequency, tone_frequency2, tone_duration_seconds, tone_click_interval_ms, tone_level;
        pthread_mutex_lock(&g.param_lock);
        memcpy(p,g.values,sizeof(p));
        if (g.eq_pending) {
            parametric_eq_bank_inherit(g.eq_pending, g.eq);
            g.eq_retired = g.eq;
            g.eq = g.eq_pending;
            g.eq_pending = NULL;
        }
        ParametricEqBank *eq = g.eq;
        int flags = atomic_load(&g.flags);
        tone_waveform=g.tone_waveform;
        tone_music=g.tone_music;
        tone_channels=g.tone_channels;
        tone_frequency=g.tone_frequency;
        tone_frequency2=g.tone_frequency2;
        tone_duration_seconds=g.tone_duration_seconds;
        tone_click_interval_ms=g.tone_click_interval_ms;
        tone_level=g.tone_level;
        pthread_mutex_unlock(&g.param_lock);
        float peaks[4]={0.f,0.f,0.f,0.f};
        parametric_eq_bank_prepare(eq, g.rate, (flags & DSP_ON) && (flags & EQ_ON));
        harmonic_exciter_prepare(&g.exciter, g.rate, (flags & DSP_ON) && (flags & EXCITER_ON),
                &p[P_EXCITER_FREQUENCY]);
        if (!(flags&DSP_ON) || !(flags&LIMITER_ON)) {
            g.limiter_delay_frames=0;
            atomic_store(&g.levels[4],1.f);
            atomic_store(&g.levels[5],fmaxf(p[P_RELEASE],10.f));
        }
        if (!(flags & DSP_ON) || !(flags & LOUDNESS_ON)) {
            if (g.loudness_was_active) loudness_reset();
            g.loudness_was_active = 0;
        } else {
            g.loudness_was_active = 1;
            int delay_frames = (int)(clampf(p[P_LOUDNESS_LOOKAHEAD], 5.f, 50.f) *
                                     (float)g.rate / 1000.f + 0.5f);
            if (delay_frames < 1) delay_frames = 1;
            if (delay_frames >= LOUDNESS_LOOKAHEAD_CAPACITY)
                delay_frames = LOUDNESS_LOOKAHEAD_CAPACITY - 1;
            if (delay_frames != g.loudness_peak.delay_frames)
                loudness_reset_lookahead(delay_frames);
        }
        ConvolutionReverb *reverb=NULL;
        if((flags&REVERB_ON) && (flags&DSP_ON)) {
            pthread_mutex_lock(&g.reverb_lock);
            reverb=g.reverb;
        }
        for(int i=0;i<got;i++) {
            int first=g.pair*2; if(first>=g.in_channels)first=0;
            int second=first+1; if(second>=g.in_channels)second=first;
            float l, r;
            if (using_network) { l=output[i*2]; r=output[i*2+1]; }
            else if (using_tone) {
                double phase=g.tone_phase;
                double value;
                switch(tone_waveform) {
                    case 1: value=phase<0.5?1.0:-1.0; break;
                    case 2: value=4.0*fabs(phase-0.5)-1.0; break;
                    case 3:
                        g.tone_noise_state = g.tone_noise_state * 1664525u + 1013904223u;
                        value = ((double)(g.tone_noise_state >> 8) / 16777216.0) * 2.0 - 1.0;
                        break;
                    case 4: {
                        uint64_t sweep_frames=(uint64_t)fmax(1.0,(double)tone_duration_seconds*(double)g.rate);
                        double progress=(double)(g.tone_frame_counter%sweep_frames)/(double)sweep_frames;
                        double start=fmax(1.0,(double)tone_frequency);
                        double end=fmax(start,(double)tone_frequency2);
                        double sweep_frequency=start*pow(end/start,progress);
                        value=sin(phase*6.283185307179586);
                        phase+=sweep_frequency/(double)g.rate;
                        break;
                    }
                    case 5: {
                        uint64_t interval=(uint64_t)fmax(1.0,(double)tone_click_interval_ms*(double)g.rate/1000.0);
                        value=(g.tone_frame_counter%interval)==0?1.0:0.0;
                        break;
                    }
                    case 6: {
                        double phase2=g.tone_phase2;
                        value=0.5*(sin(phase*6.283185307179586)+sin(phase2*6.283185307179586));
                        phase2+=(double)tone_frequency2/(double)g.rate;
                        phase2-=floor(phase2);
                        g.tone_phase2=phase2;
                        break;
                    }
                    case 7:
                        value=test_music_render(&g.tone_music_state,tone_music,g.rate);
                        break;
                    default: value=sin(phase*6.283185307179586); break;
                }
                value*=clampf(tone_level,0.f,1.f);
                l=(tone_channels==2)?0.f:(float)value;
                r=(tone_channels==1)?0.f:(float)value;
                if(tone_waveform!=4&&tone_waveform!=5&&tone_waveform!=7)phase += (double)tone_frequency/(double)g.rate;
                phase -= floor(phase);
                g.tone_phase=phase;
                g.tone_frame_counter++;
            } else { l=g.usb_input_host ? input[i*2] : input[i*g.in_channels+first]; r=g.usb_input_host ? input[i*2+1] : input[i*g.in_channels+second]; }
            dry[i*2]=l;dry[i*2+1]=r;
            peaks[0]=fmaxf(peaks[0],fabsf(l)); peaks[1]=fmaxf(peaks[1],fabsf(r));
            if ((flags & DSP_ON) && (flags & EQ_ON)) parametric_eq_bank_process(eq, &l, &r);
            harmonic_exciter_process(&g.exciter, &l, &r);
            if(flags&DSP_ON) {
                if((flags&REVERB_ON) && reverb){float wet_l=0.f,wet_r=0.f,mix=clampf(p[P_MIX]/100.f,0.f,1.f);convolution_reverb_process(reverb,l,r,&wet_l,&wet_r);l=l*(1.f-mix)+wet_l*mix;r=r*(1.f-mix)+wet_r*mix;}
                if(flags&LOUDNESS_ON) loudness_process(&l,&r,p);
                if(flags&LIMITER_ON)limiter_process(&l,&r,p);
            }
            output[i*2]=l;output[i*2+1]=r;peaks[2]=fmaxf(peaks[2],fabsf(l));peaks[3]=fmaxf(peaks[3],fabsf(r));
        }
        if(reverb) pthread_mutex_unlock(&g.reverb_lock);
        for(int i=0;i<4;i++)atomic_store(&g.levels[i],atomic_load(&g.levels[i])*.84f+peaks[i]*.16f);
        uint64_t peak_now=now_ns();
        for(int i=0;i<4;i++) {
            float held=atomic_load(&g.peak_levels[i]);
            if(peaks[i]>=held) { atomic_store(&g.peak_levels[i],peaks[i]); g.peak_hold_until_ns[i]=peak_now+1500000000ull; }
            else if(peak_now>g.peak_hold_until_ns[i]) atomic_store(&g.peak_levels[i],held*.985f);
        }
        pthread_mutex_lock(&g.waveform_lock);
        int wave_start=got>512?got-512:0;
        for(int i=wave_start;i<got;i++) {
            int pos=g.waveform_pos;
            g.waveform_dry[pos]=(dry[i*2]+dry[i*2+1])*0.5f;
            g.waveform_wet[pos]=(output[i*2]+output[i*2+1])*0.5f;
            g.waveform_difference[pos]=(dry[i*2]-dry[i*2+1])*0.5f;
            g.waveform_wet_difference[pos]=(output[i*2]-output[i*2+1])*0.5f;
            g.waveform_pos=(pos+1)&511;
            if(g.waveform_count<512)g.waveform_count++;
        }
        pthread_mutex_unlock(&g.waveform_lock);
        if(g.net_role==1) network_send(output,got);
        if (g.usb_output_host && g.usb_audio) usb_host_audio_write(g.usb_audio, output, got);
        else if (g.output) output_ring_write(output, (uint32_t)got);
        record_samples(dry,output,got);
        unsigned long long block_us = (unsigned long long)(now_ns() / 1000ull - block_begin_us);
        atomic_store_explicit(&g.dsp_last_us, block_us, memory_order_relaxed);
        unsigned long long old_max = atomic_load_explicit(&g.dsp_max_us, memory_order_relaxed);
        while (old_max < block_us && !atomic_compare_exchange_weak_explicit(
                &g.dsp_max_us, &old_max, block_us, memory_order_relaxed, memory_order_relaxed)) {}
    }
    return NULL;
}

static int open_stream(AAudioStream **stream, aaudio_direction_t direction, int channels, int device, int rate, int frames, int input_preset) {
    if (!stream) return 0;
    *stream = NULL;
    AAudioStreamBuilder *b=NULL;
    aaudio_result_t create_result = AAudio_createStreamBuilder(&b);
    if(create_result!=AAUDIO_OK || !b) { LOGE("AAudio_createStreamBuilder failed: %d", create_result); return 0; }
    AAudioStreamBuilder_setDirection(b,direction); AAudioStreamBuilder_setFormat(b,AAUDIO_FORMAT_PCM_FLOAT);
    AAudioStreamBuilder_setSampleRate(b,rate); AAudioStreamBuilder_setChannelCount(b,channels);
    AAudioStreamBuilder_setPerformanceMode(b,AAUDIO_PERFORMANCE_MODE_LOW_LATENCY); AAudioStreamBuilder_setSharingMode(b,AAUDIO_SHARING_MODE_EXCLUSIVE);
    if (direction == AAUDIO_DIRECTION_OUTPUT) {
        typedef void (*set_usage_fn)(AAudioStreamBuilder *, aaudio_usage_t);
        typedef void (*set_content_type_fn)(AAudioStreamBuilder *, aaudio_content_type_t);
        set_usage_fn set_usage = (set_usage_fn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setUsage");
        set_content_type_fn set_content_type = (set_content_type_fn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setContentType");
        if (set_usage) set_usage(b, AAUDIO_USAGE_GAME);
        if (set_content_type) set_content_type(b, AAUDIO_CONTENT_TYPE_MUSIC);
        AAudioStreamBuilder_setDataCallback(b, output_data_callback, &g);
        AAudioStreamBuilder_setErrorCallback(b, output_error_callback, &g);
    } else {
        if (input_preset != 0) {
            typedef void (*set_input_preset_fn)(AAudioStreamBuilder *, aaudio_input_preset_t);
            set_input_preset_fn set_input_preset = (set_input_preset_fn)dlsym(RTLD_DEFAULT, "AAudioStreamBuilder_setInputPreset");
            if (!set_input_preset) {
                LOGE("AAudio input preset unavailable: %d", input_preset);
                AAudioStreamBuilder_delete(b);
                return 0;
            }
            set_input_preset(b, input_preset);
            LOGI("AAudio input preset requested: %d", input_preset);
        }
        AAudioStreamBuilder_setDataCallback(b, input_data_callback, &g);
        AAudioStreamBuilder_setErrorCallback(b, input_error_callback, &g);
    }
    if(device>=0)AAudioStreamBuilder_setDeviceId(b,device);
    aaudio_result_t result=AAudioStreamBuilder_openStream(b,stream);
    if(result!=AAUDIO_OK || !*stream){
        if (*stream) { AAudioStream_close(*stream); *stream = NULL; }
        AAudioStreamBuilder_setSharingMode(b,AAUDIO_SHARING_MODE_SHARED);
        result=AAudioStreamBuilder_openStream(b,stream);
    }
    AAudioStreamBuilder_delete(b);
    if (result != AAUDIO_OK || !*stream) {
        LOGE("AAudioStreamBuilder_openStream failed: %d", result);
        if (*stream) { AAudioStream_close(*stream); *stream = NULL; }
        return 0;
    }
    if (direction == AAUDIO_DIRECTION_OUTPUT) {
        g.output_rate = AAudioStream_getSampleRate(*stream);
        int burst = AAudioStream_getFramesPerBurst(*stream);
        int capacity = AAudioStream_getBufferCapacityInFrames(*stream);
        int requested_buffer = burst > 0 ? burst * 2 : frames * 2;
        if (capacity > 0 && requested_buffer > capacity) requested_buffer = capacity;
        aaudio_result_t actual_buffer = AAudioStream_setBufferSizeInFrames(*stream, requested_buffer);
        if (actual_buffer < 0) LOGE("AAudio output buffer size request failed: %d", actual_buffer);
        if (!output_ring_create(burst, frames, g.rate)) {
            LOGE("AAudio output ring allocation failed");
            AAudioStream_close(*stream);
            *stream = NULL;
            return 0;
        }
        atomic_store(&g.output_error, AAUDIO_OK);
        LOGI("AAudio output opened: rate=%d channels=%d performance=%d sharing=%d burst=%d buffer=%d capacity=%d device=%d ring=%u prefill=%u limit=%u",
             AAudioStream_getSampleRate(*stream), AAudioStream_getChannelCount(*stream),
             AAudioStream_getPerformanceMode(*stream), AAudioStream_getSharingMode(*stream), burst,
             AAudioStream_getBufferSizeInFrames(*stream), capacity, AAudioStream_getDeviceId(*stream),
             g.output_ring_capacity, atomic_load(&g.output_prefill_frames),
             atomic_load(&g.output_queue_limit));
    } else {
        g.input_rate = AAudioStream_getSampleRate(*stream);
        g.in_channels = AAudioStream_getChannelCount(*stream);
        if (g.in_channels < 1 || g.in_channels > MAX_INPUT_CHANNELS) {
            LOGE("AAudio input channel count unsupported: %d", g.in_channels);
            AAudioStream_close(*stream);
            *stream = NULL;
            return 0;
        }
        int burst = AAudioStream_getFramesPerBurst(*stream);
        int capacity = AAudioStream_getBufferCapacityInFrames(*stream);
        int requested_buffer = burst > 0 ? burst * 2 : frames * 2;
        if (capacity > 0 && requested_buffer > capacity) requested_buffer = capacity;
        aaudio_result_t actual_buffer = AAudioStream_setBufferSizeInFrames(*stream, requested_buffer);
        if (actual_buffer < 0) LOGE("AAudio input buffer size request failed: %d", actual_buffer);
        if (!input_ring_create(burst, frames)) {
            LOGE("AAudio input ring allocation failed");
            AAudioStream_close(*stream);
            *stream = NULL;
            return 0;
        }
        atomic_store(&g.input_error, AAUDIO_OK);
        LOGI("AAudio input opened: rate=%d channels=%d performance=%d sharing=%d burst=%d buffer=%d capacity=%d device=%d ring=%u",
             AAudioStream_getSampleRate(*stream), AAudioStream_getChannelCount(*stream),
             AAudioStream_getPerformanceMode(*stream), AAudioStream_getSharingMode(*stream), burst,
             AAudioStream_getBufferSizeInFrames(*stream), capacity, AAudioStream_getDeviceId(*stream),
             g.input_ring_capacity);
    }
    return 1;
}

JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_start(JNIEnv*e,jobject o,jint rate,jint outputRate,jint frames,jint inDev,jint outDev,jboolean enableOutput,jint channels,jint pair,jboolean useNetworkInput,jint usbInputFd,jint usbOutputFd,jboolean usbInputHost,jboolean usbOutputHost,jint usbInputBitDepth,jint usbOutputBitDepth,jint usbInputBurstPackets,jint usbOutputBurstPackets,jint inputPreset){
    (void)e;(void)o;
    if(atomic_load(&g.running))return JNI_TRUE;
    input_clock_reset();
    int input_started=0, output_started=0, audio_thread_started=0;
    input_ring_destroy();
    output_ring_destroy();
    atomic_store(&g.dsp_last_us, 0);
    atomic_store(&g.dsp_max_us, 0);
    for(int i=0;i<4;i++){atomic_store(&g.peak_levels[i],0.f);g.peak_hold_until_ns[i]=0;}
    pthread_mutex_lock(&g.waveform_lock);
    memset(g.waveform_dry,0,sizeof(g.waveform_dry));
    memset(g.waveform_wet,0,sizeof(g.waveform_wet));
    memset(g.waveform_difference,0,sizeof(g.waveform_difference));
    memset(g.waveform_wet_difference,0,sizeof(g.waveform_wet_difference));
    g.waveform_count=g.waveform_pos=0;
    pthread_mutex_unlock(&g.waveform_lock);
    pthread_mutex_lock(&g.param_lock);
    parametric_eq_bank_prepare(g.eq, rate, 0);
    pthread_mutex_unlock(&g.param_lock);
    harmonic_exciter_init(&g.exciter, rate);
    g.rate=rate;g.output_rate=outputRate>0?outputRate:rate;g.output_resample_phase=0.0;g.frames=frames;g.in_channels=channels;g.pair=pair;g.limiter_gain=1.0;g.limiter_delta=0.0;g.limiter_delay_frames=0;g.limiter_next_iter=g.limiter_next_len=0;loudness_init(rate);g.usb_audio=NULL;g.usb_input_host=usbInputHost&&usbInputFd>=0?1:0;g.usb_output_host=usbOutputHost&&usbOutputFd>=0?1:0;atomic_store(&g.use_network_input,useNetworkInput?1:0);if(useNetworkInput)atomic_store(&g.net_last_packet_ns,now_ns());
    atomic_store(&g.reverb_worker_started,0);
    if(g.usb_input_host || g.usb_output_host) {
        g.usb_audio = usb_host_audio_start(usbInputFd, usbOutputFd, rate, rate, usbInputBitDepth, g.output_rate, usbOutputBitDepth, g.usb_input_host, g.usb_output_host,
                                           g.usb_buffer_max_ms,
                                           frames,
                                           usbInputBurstPackets < 1 ? 1 : (usbInputBurstPackets > 128 ? 128 : usbInputBurstPackets),
                                           usbOutputBurstPackets < 1 ? 1 : (usbOutputBurstPackets > 128 ? 128 : usbOutputBurstPackets));
        if (!g.usb_audio) { LOGE("USB Host audio initialization failed"); return JNI_FALSE; }
        usb_host_audio_configure_input_buffer(g.usb_audio, atomic_load(&g.usb_input_buffer_max_ms));
        usb_host_audio_configure_output_dither(g.usb_audio, atomic_load(&g.usb_output_dither_enabled));
        if (g.usb_input_host) g.in_channels = 2;
    }
    if(!g.usb_input_host && !atomic_load(&g.use_network_input) && !atomic_load(&g.tone_enabled) && !open_stream(&g.input,AAUDIO_DIRECTION_INPUT,channels,inDev,rate,frames,inputPreset)){LOGE("AAudio input open failed");usb_host_audio_stop(g.usb_audio);g.usb_audio=NULL;return JNI_FALSE;}
    if(enableOutput && !g.usb_output_host && !open_stream(&g.output,AAUDIO_DIRECTION_OUTPUT,2,outDev,g.output_rate,frames,0)){LOGE("AAudio output open failed");if(g.input){AAudioStream_close(g.input);g.input=NULL;}input_ring_destroy();usb_host_audio_stop(g.usb_audio);g.usb_audio=NULL;return JNI_FALSE;}
    g.reverb=convolution_reverb_create(rate,g.values[P_ROOM],g.values[P_DECAY],g.values[P_DAMP]);
    g.net_jitter=calloc(NET_JITTER_SLOTS,sizeof(*g.net_jitter));
    g.net_aac_jitter=calloc(NET_AAC_JITTER_SLOTS,sizeof(*g.net_aac_jitter));
    g.net_opus_jitter=calloc(NET_OPUS_JITTER_SLOTS,sizeof(*g.net_opus_jitter));
    network_clear_jitter_state();
    network_reset_retransmit_receiver();
    g.look_pos=0;g.look_size=((rate*50+999)/1000+2)*2;g.lookahead=calloc((size_t)g.look_size,sizeof(float));
    g.limiter_next_pos=malloc((size_t)g.look_size*sizeof(*g.limiter_next_pos));
    g.limiter_next_delta=calloc((size_t)g.look_size,sizeof(*g.limiter_next_delta));
    if (!g.reverb || !g.lookahead || !g.limiter_next_pos || !g.limiter_next_delta || !g.net_jitter || !g.net_aac_jitter || !g.net_opus_jitter) { LOGE("DSP or network buffer allocation failed"); goto fail; }
    atomic_store(&g.running,1);
    atomic_store(&g.net_rx_worker_running,1);
    atomic_store(&g.net_rx_worker_started,0);
    if (pthread_create(&g.net_rx_thread,NULL,network_receive_thread,NULL) == 0) {
        atomic_store(&g.net_rx_worker_started,1);
    } else {
        atomic_store(&g.net_rx_worker_running,0);
        LOGE("Wi-Fi receive worker creation failed");
        goto fail;
    }
    if (pthread_create(&g.thread,NULL,audio_thread,NULL) != 0) {
        LOGE("audio thread creation failed");
        atomic_store(&g.running,0);
        goto fail;
    }
    audio_thread_started=1;
    if(g.output) {
        aaudio_result_t output_start_result=AAudioStream_requestStart(g.output);
        if(output_start_result!=AAUDIO_OK) { LOGE("AAudio output requestStart failed: %d",output_start_result); goto fail; }
        output_started=1;
    }
    if(g.input) {
        aaudio_result_t input_start_result=AAudioStream_requestStart(g.input);
        if(input_start_result!=AAUDIO_OK) { LOGE("AAudio input requestStart failed: %d",input_start_result); goto fail; }
        input_started=1;
    }
    atomic_store(&g.reverb_worker_running,1);
    if(pthread_create(&g.reverb_thread,NULL,reverb_worker,NULL)==0) atomic_store(&g.reverb_worker_started,1);
    else { atomic_store(&g.reverb_worker_running,0); LOGE("reverb worker creation failed; live IR updates disabled"); }
    return JNI_TRUE;
fail:
    atomic_store(&g.running,0);
    ring_wake_all();
    atomic_store(&g.net_rx_worker_running,0);
    if (atomic_exchange(&g.net_rx_worker_started,0)) pthread_join(g.net_rx_thread,NULL);
    atomic_store(&g.tone_enabled,0);
    usb_host_audio_request_stop(g.usb_audio);
    if (input_started && g.input) AAudioStream_requestStop(g.input);
    if (audio_thread_started) pthread_join(g.thread,NULL);
    if (output_started && g.output) AAudioStream_requestStop(g.output);
    if (g.input) { AAudioStream_close(g.input); g.input = NULL; }
    if (g.output) { AAudioStream_close(g.output); g.output = NULL; }
    convolution_reverb_destroy(g.reverb); g.reverb=NULL;
    usb_host_audio_stop(g.usb_audio); g.usb_audio=NULL;
    free(g.lookahead); g.lookahead=NULL;
    free(g.limiter_next_pos); g.limiter_next_pos=NULL;
    free(g.limiter_next_delta); g.limiter_next_delta=NULL;
    network_clear_jitter_state();
    free(g.net_jitter); g.net_jitter=NULL;
    free(g.net_aac_jitter); g.net_aac_jitter=NULL;
    free(g.net_opus_jitter); g.net_opus_jitter=NULL;
    input_ring_destroy();
    output_ring_destroy();
    return JNI_FALSE;
}
/* Route changes restart AAudio/DSP, but the Wi-Fi transport can remain alive.
 * Keeping the socket avoids turning a transient input timeout into a server
 * teardown/reconnect cycle. A full stop still closes all network resources. */
static void native_stop_internal(int finalize_recording, int preserve_network) {
    int was_running = atomic_exchange(&g.running,0);
    /* Wake DSP/audio-side producers and consumers before joining the audio
     * thread. They may be sleeping in a futex while waiting for ring data or
     * free space, and running=0 is otherwise not itself a wakeup event. */
    ring_wake_all();
    atomic_store(&g.tone_enabled,0);
    /* A disconnected USB OUT endpoint no longer drains its ring. Wake a DSP
     * thread blocked in usb_host_audio_write() before waiting for that thread;
     * destroying the USB object happens only after the join, when callbacks
     * can no longer race the DSP thread. */
    usb_host_audio_request_stop(g.usb_audio);
    if (!was_running) {
        if (finalize_recording) stop_recording_internal();
        return;
    }
    atomic_store(&g.net_rx_worker_running,0);
    if(g.input)AAudioStream_requestStop(g.input);
    pthread_join(g.thread,NULL);
    input_clock_correction_reset(&g.input_clock);
    g.input_clock_ratio = 1.0;
    input_clock_publish(INPUT_CLOCK_DISABLED, 0, 0, 0, 0);
    if (atomic_exchange(&g.net_rx_worker_started,0)) pthread_join(g.net_rx_thread,NULL);
    atomic_store(&g.reverb_worker_running,0);
    if(atomic_exchange(&g.reverb_worker_started,0))pthread_join(g.reverb_thread,NULL);
    pthread_mutex_lock(&g.stream_lock);
    if(g.output)AAudioStream_requestStop(g.output);
    if(g.input)AAudioStream_close(g.input);
    if(g.output)AAudioStream_close(g.output);
    g.input=g.output=NULL;
    pthread_mutex_unlock(&g.stream_lock);
    if (finalize_recording) stop_recording_internal();
    usb_host_audio_stop(g.usb_audio);g.usb_audio=NULL;g.usb_input_host=g.usb_output_host=0;
    pthread_mutex_lock(&g.reverb_lock);ConvolutionReverb *reverb=g.reverb;g.reverb=NULL;pthread_mutex_unlock(&g.reverb_lock);
    convolution_reverb_destroy(reverb);free(g.lookahead);g.lookahead=NULL;free(g.limiter_next_pos);g.limiter_next_pos=NULL;free(g.limiter_next_delta);g.limiter_next_delta=NULL;network_clear_jitter_state();free(g.net_jitter);g.net_jitter=NULL;free(g.net_aac_jitter);g.net_aac_jitter=NULL;free(g.net_opus_jitter);g.net_opus_jitter=NULL;input_ring_destroy();output_ring_destroy();
    if (!preserve_network) {
        network_close_socket(&g.net_sock);
        network_close_socket(&g.net_listen_sock);
        g.net_tcp_connecting=0;
        g.net_tcp_next_connect_ns=0;
        g.net_rx_used=g.net_tx_used=g.net_tx_offset=0;
        g.net_tx_blocked_since_ns=0;
        atomic_store(&g.net_rx_disconnect_requested,0);
        atomic_store(&g.net_rx_timeout_reported,0);
        atomic_store(&g.net_tx_disconnect_requested,0);
    }
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_stop(JNIEnv*e,jobject o){(void)e;(void)o;native_stop_internal(1,0);}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_stopForRouteChange(JNIEnv*e,jobject o){(void)e;(void)o;native_stop_internal(0,1);}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_update(
        JNIEnv *env, jobject instance, jint flags, jfloatArray values) {
    (void)instance;
    jsize count = (*env)->GetArrayLength(env, values);
    if (count < DSP_VALUE_COUNT || (count - DSP_VALUE_COUNT) % PARAMETRIC_EQ_BAND_VALUES != 0) {
        jclass exception = (*env)->FindClass(env, "java/lang/IllegalArgumentException");
        if (exception) (*env)->ThrowNew(env, exception, "Unexpected DSP parameter count");
        return;
    }
    ParametricEqBank *incoming_eq = parametric_eq_bank_create(
            (size_t)(count - DSP_VALUE_COUNT) / PARAMETRIC_EQ_BAND_VALUES);
    if (!incoming_eq) {
        jclass exception = (*env)->FindClass(env, "java/lang/OutOfMemoryError");
        if (exception) (*env)->ThrowNew(env, exception, "Unable to allocate EQ bands");
        return;
    }
    jfloat *incoming = (*env)->GetFloatArrayElements(env, values, NULL);
    if (!incoming) {
        free(incoming_eq);
        return;
    }
    for (size_t index = 0; index < incoming_eq->count; index++)
        memcpy(incoming_eq->bands[index].values,
                incoming + DSP_VALUE_COUNT + index * PARAMETRIC_EQ_BAND_VALUES,
                sizeof(incoming_eq->bands[index].values));
    pthread_mutex_lock(&g.param_lock);
    int reverb_changed =
            (g.values[P_ROOM] != incoming[P_ROOM] || g.values[P_DECAY] != incoming[P_DECAY] ||
             g.values[P_DAMP] != incoming[P_DAMP]);
    memcpy(g.values, incoming, sizeof(g.values));
    ParametricEqBank *pending = g.eq_pending, *retired = g.eq_retired;
    g.eq_pending = incoming_eq;
    g.eq_retired = NULL;
    atomic_store(&g.flags, flags);
    pthread_mutex_unlock(&g.param_lock);
    (*env)->ReleaseFloatArrayElements(env, values, incoming, JNI_ABORT);
    free(pending);
    free(retired);
    if (reverb_changed) atomic_fetch_add(&g.reverb_generation, 1);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureTone(JNIEnv*e,jobject o,jboolean enabled,jint waveform,jint music,jint channels,jfloat frequency,jfloat frequency2,jfloat durationSeconds,jfloat clickIntervalMs,jfloat level){
    (void)e;(void)o;
    float max_frequency=g.rate>0?(float)g.rate*.45f:20000.f;
    pthread_mutex_lock(&g.param_lock);
    int normalized_waveform=waveform<0?0:(waveform>7?7:waveform);
    int music_count=test_music_track_count();
    int normalized_music=music<0?0:(music>=music_count?music_count-1:music);
    int restart=g.tone_waveform!=normalized_waveform||g.tone_music!=normalized_music||(!atomic_load(&g.tone_enabled)&&enabled);
    if(restart){g.tone_phase=0.0;g.tone_phase2=0.0;g.tone_frame_counter=0;test_music_reset(&g.tone_music_state);}
    g.tone_waveform=normalized_waveform;
    g.tone_music=normalized_music;
    g.tone_channels=channels<0?0:(channels>2?2:channels);
    g.tone_frequency=frequency<1.f?1.f:(frequency>max_frequency?max_frequency:frequency);
    g.tone_frequency2=frequency2<1.f?1.f:(frequency2>max_frequency?max_frequency:frequency2);
    g.tone_duration_seconds=durationSeconds<1.f?1.f:(durationSeconds>60.f?60.f:durationSeconds);
    g.tone_click_interval_ms=clickIntervalMs<50.f?50.f:(clickIntervalMs>5000.f?5000.f:clickIntervalMs);
    g.tone_level=level<0.f?0.f:(level>1.f?1.f:level);
    pthread_mutex_unlock(&g.param_lock);
    atomic_store(&g.tone_enabled,enabled?1:0);
}
JNIEXPORT jfloatArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_levels(JNIEnv*e,jobject o){(void)o;jfloat v[13];for(int i=0;i<6;i++)v[i]=atomic_load(&g.levels[i]);for(int i=0;i<4;i++)v[6+i]=atomic_load(&g.peak_levels[i]);v[10]=atomic_load(&g.loudness_applied_gain);v[11]=atomic_load(&g.loudness_base_gain);v[12]=atomic_load(&g.loudness_peak_gain);jfloatArray a=(*e)->NewFloatArray(e,13);(*e)->SetFloatArrayRegion(e,a,0,13,v);return a;}
JNIEXPORT jfloatArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_waveform(JNIEnv*e,jobject o){
    (void)o; jfloat v[2048]={0};
    pthread_mutex_lock(&g.waveform_lock);
    int n=g.waveform_count<512?g.waveform_count:512;
    int start=(g.waveform_pos-n+512)&511;
    int dst=512-n;
    for(int i=0;i<n;i++) {
        int src=(start+i)&511;
        v[dst+i]=g.waveform_dry[src];
        v[512+dst+i]=g.waveform_wet[src];
        v[1024+dst+i]=g.waveform_difference[src];
        v[1536+dst+i]=g.waveform_wet_difference[src];
    }
    pthread_mutex_unlock(&g.waveform_lock);
    jfloatArray a=(*e)->NewFloatArray(e,2048); (*e)->SetFloatArrayRegion(e,a,0,2048,v); return a;
}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetwork(JNIEnv*e,jobject o,jint role,jint transport,jint codec,jint sampleRate,jint bitrate,jstring host,jint port,jint packetMs,jint minMs,jint maxMs,jint maxHoldMs){
    (void)o;
    if(role!=1&&role!=2){network_set_error(NET_ERROR_INVALID_ROLE,role,0);return JNI_FALSE;}
    if(transport!=NET_TRANSPORT_UDP&&transport!=NET_TRANSPORT_TCP){network_set_error(NET_ERROR_INVALID_TRANSPORT,transport,0);return JNI_FALSE;}
    if(codec!=0&&codec!=1&&codec!=2){network_set_error(NET_ERROR_INVALID_CODEC,codec,0);return JNI_FALSE;}
    if(sampleRate!=44100&&sampleRate!=48000&&sampleRate!=96000){network_set_error(NET_ERROR_INVALID_SAMPLE_RATE,sampleRate,0);return JNI_FALSE;}
    if(codec==2 && sampleRate!=48000){
        network_set_error(NET_ERROR_INVALID_SAMPLE_RATE,sampleRate,48000);
        LOGE("Wi-Fi Opus requires 48000 Hz without resampling, requested=%d",sampleRate);
        return JNI_FALSE;
    }
    if(port<1||port>65535){network_set_error(NET_ERROR_INVALID_PORT,port,0);return JNI_FALSE;}
    int normalized_rate=sampleRate;
    int normalized_bitrate=bitrate<32000?32000:(bitrate>1000000?1000000:bitrate);
    int normalized_packet_ms=packetMs<1?1:(packetMs>100?100:packetMs);
    int pcm_packet_frames=(normalized_rate*normalized_packet_ms + 999)/1000;
    if(pcm_packet_frames<1)pcm_packet_frames=1;
    if(pcm_packet_frames>NET_PCM_MAX_PACKET_FRAMES)pcm_packet_frames=NET_PCM_MAX_PACKET_FRAMES;
    if(transport==NET_TRANSPORT_UDP) {
        int udp_max_frames=(NET_UDP_MAX_PAYLOAD_BYTES-(int)sizeof(NetHeader))/(2*(int)sizeof(float));
        if(pcm_packet_frames>udp_max_frames)pcm_packet_frames=udp_max_frames;
    }
    int aac_frames_per_packet=(normalized_rate*normalized_packet_ms+NET_AAC_FRAMES*500)/(NET_AAC_FRAMES*1000);
    if(aac_frames_per_packet<1)aac_frames_per_packet=1;
    if(aac_frames_per_packet>NET_AAC_MAX_FRAMES_PER_PACKET)aac_frames_per_packet=NET_AAC_MAX_FRAMES_PER_PACKET;
    int opus_frame_ms = g.net_opus_frame_ms > 0 ? g.net_opus_frame_ms : 20;
    if (opus_frame_ms != 5 && opus_frame_ms != 10 && opus_frame_ms != 20 && opus_frame_ms != 40 && opus_frame_ms != 60) opus_frame_ms = 20;
    int opus_frame_size = normalized_rate * opus_frame_ms / 1000;
    int opus_application = g.net_opus_application;
    if (opus_application != WIFI_OPUS_APPLICATION_VOIP && opus_application != WIFI_OPUS_APPLICATION_RESTRICTED_LOWDELAY) opus_application = WIFI_OPUS_APPLICATION_AUDIO;
    wifi_aac_t next_aac=codec==1?wifi_aac_create(normalized_rate,normalized_bitrate):NULL;
    wifi_opus_t next_opus=codec==2?wifi_opus_create(normalized_rate,normalized_bitrate,opus_application,opus_frame_size):NULL;
    int codec_ready=codec==0||(codec==1?(next_aac&&wifi_aac_frame_length(next_aac)==NET_AAC_FRAMES):(next_opus&&wifi_opus_frame_length(next_opus)==opus_frame_size));
    if(!codec_ready){wifi_aac_destroy(next_aac);wifi_opus_destroy(next_opus);network_set_error(codec==2?NET_ERROR_OPUS_INIT:NET_ERROR_AAC_INIT,normalized_rate,normalized_bitrate);LOGE("Wi-Fi codec initialization failed codec=%d rate=%d bitrate=%d",codec,normalized_rate,normalized_bitrate);return JNI_FALSE;}
    const char*h=(*e)->GetStringUTFChars(e,host,NULL);
    struct in_addr requested_addr={0};
    if(!h||inet_pton(AF_INET,h,&requested_addr)!=1){
        if(h)(*e)->ReleaseStringUTFChars(e,host,h);
        wifi_aac_destroy(next_aac);
        wifi_opus_destroy(next_opus);
        network_set_error(NET_ERROR_INVALID_HOST,0,0);
        return JNI_FALSE;
    }
    pthread_mutex_lock(&g.net_rx_lock);
    int current_role=atomic_load(&g.net_role);
    int socket_ready=g.net_sock>=0 || (g.net_transport==NET_TRANSPORT_TCP&&g.net_listen_sock>=0);
    int same_transport=current_role==role && socket_ready && g.net_transport==transport &&
            g.net_codec==codec && g.rate==normalized_rate && g.net_port==port &&
            g.net_addr.sin_addr.s_addr==requested_addr.s_addr &&
            !(codec==2 && (g.net_opus_frame_size!=opus_frame_size ||
                           g.net_opus_application!=opus_application));
    int normalized_min=minMs<0?0:(minMs>200?200:minMs);
    int normalized_max=maxMs<50?50:(maxMs>1000?1000:maxMs);
    int normalized_max_hold=maxHoldMs<0?0:(maxHoldMs>60000?60000:maxHoldMs);
    if (normalized_max<normalized_min) normalized_min=normalized_max;
    if (same_transport) {
        /* Parameter/UI updates must not tear down a live transport. In
         * receive mode, bitrate is carried by each ADTS frame and the
         * decoder must stay alive; only a sender needs a new encoder. */
        g.net_min_ms=normalized_min;
        g.net_max_ms=normalized_max;
        g.net_max_hold_ms=normalized_max_hold;
        if(role==1&&(g.net_packet_ms!=normalized_packet_ms||g.net_pcm_packet_frames!=pcm_packet_frames||g.net_aac_frames_per_packet!=aac_frames_per_packet||g.net_bitrate!=normalized_bitrate||g.net_opus_frame_size!=opus_frame_size)) {
            g.net_send_count=0;
            g.net_aac_send_used=0;
            g.net_aac_send_frames=0;
        }
        g.net_packet_ms=normalized_packet_ms;
        g.net_pcm_packet_frames=pcm_packet_frames;
        g.net_aac_frames_per_packet=aac_frames_per_packet;
        g.net_max_since_ns=0;
        if (codec==1 && role==1 && normalized_bitrate != g.net_bitrate) {
            pthread_mutex_lock(&g.net_codec_lock);
            wifi_aac_t previous=g.net_aac;
            g.net_aac=next_aac;
            g.net_bitrate=normalized_bitrate;
            pthread_mutex_unlock(&g.net_codec_lock);
            wifi_aac_destroy(previous);
            pthread_mutex_unlock(&g.net_rx_lock);
            (*e)->ReleaseStringUTFChars(e,host,h);
            network_set_error(NET_ERROR_NONE,0,0);
            LOGI("Wi-Fi AAC bitrate updated in place: bitrate=%d", normalized_bitrate);
            return JNI_TRUE;
        }
        if (codec==2 && role==1 && normalized_bitrate != g.net_bitrate) {
            pthread_mutex_lock(&g.net_codec_lock);
            wifi_opus_t previous=g.net_opus;
            g.net_opus=next_opus;
            g.net_bitrate=normalized_bitrate;
            pthread_mutex_unlock(&g.net_codec_lock);
            wifi_aac_destroy(next_aac);
            wifi_opus_destroy(previous);
            pthread_mutex_unlock(&g.net_rx_lock);
            (*e)->ReleaseStringUTFChars(e,host,h);
            network_set_error(NET_ERROR_NONE,0,0);
            LOGI("Wi-Fi Opus bitrate updated in place: bitrate=%d", normalized_bitrate);
            return JNI_TRUE;
        }
        wifi_aac_destroy(next_aac);
        wifi_opus_destroy(next_opus);
        pthread_mutex_unlock(&g.net_rx_lock);
        (*e)->ReleaseStringUTFChars(e,host,h);
        return JNI_TRUE;
    }
    pthread_mutex_lock(&g.net_codec_lock);
    wifi_aac_destroy(g.net_aac);g.net_aac=next_aac;
    wifi_opus_destroy(g.net_opus);g.net_opus=next_opus;
    pthread_mutex_unlock(&g.net_codec_lock);
    atomic_store(&g.net_role,0);
    network_close_socket(&g.net_sock);
    network_close_socket(&g.net_listen_sock);
    g.net_transport=transport;g.net_codec=codec;g.net_bitrate=normalized_bitrate;g.net_port=port;
    g.net_packet_ms=normalized_packet_ms;g.net_pcm_packet_frames=pcm_packet_frames;
    g.net_aac_frames_per_packet=aac_frames_per_packet;
    g.net_opus_frame_ms=opus_frame_ms;
    g.net_opus_frame_size=opus_frame_size;
    g.net_opus_application=opus_application;
    g.net_tcp_connecting=0;g.net_tcp_next_connect_ns=0;
    atomic_store(&g.net_tcp_connect_attempts,0);
    network_set_error(NET_ERROR_NONE,0,0);
    if(transport==NET_TRANSPORT_TCP) {
        if(role==2) {
            g.net_listen_sock=socket(AF_INET,SOCK_STREAM,0);
            if(g.net_listen_sock>=0) { int yes=1; setsockopt(g.net_listen_sock,SOL_SOCKET,SO_REUSEADDR,&yes,sizeof(yes)); network_configure_tcp_buffer(g.net_listen_sock,2); network_apply_qos(g.net_listen_sock); fcntl(g.net_listen_sock,F_SETFL,O_NONBLOCK); }
        } else {
            g.net_sock=socket(AF_INET,SOCK_STREAM,0);
            if(g.net_sock>=0) {
                network_configure_tcp_buffer(g.net_sock,1);
                network_apply_qos(g.net_sock);
                atomic_fetch_add(&g.net_tcp_connect_attempts,1);
                struct sockaddr_in target={0};target.sin_family=AF_INET;target.sin_port=htons((uint16_t)port);target.sin_addr=requested_addr;
                fcntl(g.net_sock,F_SETFL,O_NONBLOCK);
                int rc=connect(g.net_sock,(struct sockaddr*)&target,sizeof(target));
                if(rc==0)g.net_tcp_connecting=0;
                else if(errno==EINPROGRESS)g.net_tcp_connecting=1;
                else {int error=errno;network_set_error(NET_ERROR_CONNECT,error,port);close(g.net_sock);g.net_sock=-1;g.net_tcp_next_connect_ns=now_ns()+1000000000ull;}
            }
        }
    } else {
        g.net_sock=socket(AF_INET,SOCK_DGRAM,0);
        if(g.net_sock>=0) {
            network_configure_udp_buffer(g.net_sock,role);
            network_apply_qos(g.net_sock);
            fcntl(g.net_sock,F_SETFL,O_NONBLOCK);
        }
    }
    if((role==1&&g.net_sock<0)||(role==2&&transport==NET_TRANSPORT_TCP&&g.net_listen_sock<0)||(role==2&&transport==NET_TRANSPORT_UDP&&g.net_sock<0)){
        if(atomic_load(&g.net_error)==NET_ERROR_NONE)network_set_error(NET_ERROR_SOCKET,errno,0);
        LOGE("Wi-Fi socket creation failed role=%d transport=%d errno=%d",role,transport,errno);
        atomic_store(&g.net_role,0);pthread_mutex_unlock(&g.net_rx_lock);(*e)->ReleaseStringUTFChars(e,host,h);return JNI_FALSE;
    }
    memset(&g.net_addr,0,sizeof(g.net_addr));g.net_addr.sin_family=AF_INET;g.net_addr.sin_port=htons((uint16_t)port);g.net_addr.sin_addr=requested_addr;
    atomic_store(&g.net_last_packet_ns,now_ns());atomic_store(&g.net_packet_seen,0);
    g.net_min_ms=normalized_min;g.net_max_ms=normalized_max;
    g.net_max_hold_ms=normalized_max_hold;
    g.net_send_count=0;g.net_aac_send_used=0;g.net_aac_send_frames=0;g.net_seq=0;g.net_tx_used=g.net_tx_offset=0;g.net_tx_blocked_since_ns=0;atomic_store(&g.net_rx_disconnect_requested,0);atomic_store(&g.net_rx_timeout_reported,0);atomic_store(&g.net_tx_disconnect_requested,0);g.net_missing_packets=g.net_late_packets=g.net_duplicate_packets=0;network_clear_jitter_state_unlocked();network_reset_retransmit_receiver();
    network_clear_retransmit_cache();
    atomic_store(&g.net_retransmit_requests,0);
    atomic_store(&g.net_retransmitted_packets,0);
    atomic_store(&g.net_min_buffer_events,0);
    atomic_store(&g.net_max_buffer_events,0);
    if(role==2) {
        int bind_sock=transport==NET_TRANSPORT_TCP?g.net_listen_sock:g.net_sock;
        if(bind(bind_sock,(struct sockaddr*)&g.net_addr,sizeof(g.net_addr))<0) {
            int error=errno;
            network_set_error(error==EADDRINUSE?NET_ERROR_ADDRESS_IN_USE:NET_ERROR_BIND,port,error);
            LOGE("Wi-Fi bind failed host=%s port=%d errno=%d",h,port,error);
            network_close_socket(&g.net_sock);network_close_socket(&g.net_listen_sock);atomic_store(&g.net_role,0);pthread_mutex_unlock(&g.net_rx_lock);(*e)->ReleaseStringUTFChars(e,host,h);return JNI_FALSE;
        }
        if(transport==NET_TRANSPORT_TCP&&listen(g.net_listen_sock,1)<0) {
            int error=errno;
            network_set_error(NET_ERROR_LISTEN,port,error);
            LOGE("Wi-Fi listen failed port=%d errno=%d",port,error);
            network_close_socket(&g.net_listen_sock);atomic_store(&g.net_role,0);pthread_mutex_unlock(&g.net_rx_lock);(*e)->ReleaseStringUTFChars(e,host,h);return JNI_FALSE;
        }
        if(transport==NET_TRANSPORT_TCP) LOGI("Wi-Fi TCP server listening on port=%d",port);
        else LOGI("Wi-Fi UDP receiver bound to port=%d",port);
    }
    atomic_store(&g.net_role,role);pthread_mutex_unlock(&g.net_rx_lock);(*e)->ReleaseStringUTFChars(e,host,h);return JNI_TRUE;
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_clearNetwork(JNIEnv*e,jobject o){
    (void)e;(void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_role,0);network_close_socket(&g.net_sock);network_close_socket(&g.net_listen_sock);g.net_tcp_connecting=0;g.net_tcp_next_connect_ns=0;g.net_rx_used=g.net_tx_used=g.net_tx_offset=0;g.net_tx_blocked_since_ns=0;atomic_store(&g.net_rx_disconnect_requested,0);atomic_store(&g.net_rx_timeout_reported,0);atomic_store(&g.net_tx_disconnect_requested,0);g.net_send_count=0;g.net_aac_send_used=0;g.net_aac_send_frames=0;network_clear_jitter_state_unlocked();network_reset_retransmit_receiver();atomic_store(&g.net_min_buffer_events,0);atomic_store(&g.net_max_buffer_events,0);network_set_error(NET_ERROR_NONE,0,0);
    pthread_mutex_lock(&g.net_codec_lock);wifi_aac_destroy(g.net_aac);g.net_aac=NULL;wifi_opus_destroy(g.net_opus);g.net_opus=NULL;pthread_mutex_unlock(&g.net_codec_lock);
    network_clear_retransmit_cache();
    atomic_store(&g.net_retransmit_requests,0);
    atomic_store(&g.net_retransmitted_packets,0);
    pthread_mutex_unlock(&g.net_rx_lock);
}
JNIEXPORT jintArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkErrorInfo(JNIEnv*e,jobject o){
    (void)o;
    jint values[3];
    values[0]=(jint)atomic_load(&g.net_error);
    values[1]=(jint)atomic_load(&g.net_error_detail0);
    values[2]=(jint)atomic_load(&g.net_error_detail1);
    jintArray result=(*e)->NewIntArray(e,3);
    if(result)(*e)->SetIntArrayRegion(e,result,0,3,values);
    return result;
}
JNIEXPORT jlongArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkReceiveStats(JNIEnv*e,jobject o){
    (void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    jlong values[10]={
        (jlong)atomic_load(&g.net_buffer_ms),
        (jlong)atomic_load(&g.net_min_buffer_events),
        (jlong)atomic_load(&g.net_max_buffer_events),
        (jlong)g.net_min_ms,
        (jlong)g.net_max_ms,
        (jlong)network_target_buffer_ms(),
        (jlong)llround(g.net_jitter_ewma_ms * 10.0),
        (jlong)llround(g.net_jitter_max_ms * 10.0),
        atomic_load(&g.net_clock_correction_enabled)
                ? (jlong)llround((g.net_playback_ratio - 1.0) * 1000000.0)
                : 0,
        (jlong)atomic_load(&g.net_retransmit_requests)
    };
    pthread_mutex_unlock(&g.net_rx_lock);
    jlongArray result=(*e)->NewLongArray(e,10);
    if(result)(*e)->SetLongArrayRegion(e,result,0,10,values);
    return result;
}
JNIEXPORT jlongArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkTransmitStats(JNIEnv*e,jobject o){
    (void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    uint64_t now=now_ns();
    uint64_t elapsed=now>g.net_tx_stats_start_ns?now-g.net_tx_stats_start_ns:0;
    jlong values[7]={
        (jlong)g.net_transport,
        (jlong)g.net_codec,
        (jlong)g.net_bitrate,
        elapsed>0?(jlong)((g.net_tx_byte_count*1000000000ull)/elapsed):0,
        elapsed>0?(jlong)((g.net_tx_packet_count*1000000000ull)/elapsed):0,
        (jlong)llround(g.net_tx_jitter_ewma_ms*10.0),
        (jlong)atomic_load(&g.net_retransmitted_packets)
    };
    pthread_mutex_unlock(&g.net_rx_lock);
    jlongArray result=(*e)->NewLongArray(e,7);
    if(result)(*e)->SetLongArrayRegion(e,result,0,7,values);
    return result;
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_clearNetworkReceiveStats(JNIEnv*e,jobject o){
    (void)e;(void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_min_buffer_events,0);
    atomic_store(&g.net_max_buffer_events,0);
    g.net_min_boundary_latched=0;
    g.net_max_boundary_latched=0;
    g.net_jitter_max_ms=0.0;
    atomic_store(&g.net_retransmit_requests,0);
    pthread_mutex_unlock(&g.net_rx_lock);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetworkClockCorrection(JNIEnv*e,jobject o,jboolean enabled){
    (void)e;(void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_clock_correction_enabled,enabled?1:0);
    if(!enabled){g.net_play_phase=0.0;g.net_playback_ratio=1.0;}
    pthread_mutex_unlock(&g.net_rx_lock);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetworkClockCorrectionLimitPpm(JNIEnv*e,jobject o,jint ppm){
    (void)e;(void)o;
    int normalized = (int)ppm;
    if (normalized < 1) normalized = 1;
    if (normalized > 200) normalized = 200;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_clock_correction_limit_ppm, normalized);
    pthread_mutex_unlock(&g.net_rx_lock);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetworkOpus(JNIEnv*e,jobject o,jint frameMs,jint application){
    (void)e;(void)o;
    if(frameMs!=5&&frameMs!=10&&frameMs!=20&&frameMs!=40&&frameMs!=60)frameMs=20;
    if(application!=WIFI_OPUS_APPLICATION_VOIP&&application!=WIFI_OPUS_APPLICATION_RESTRICTED_LOWDELAY)application=WIFI_OPUS_APPLICATION_AUDIO;
    pthread_mutex_lock(&g.net_rx_lock);
    g.net_opus_frame_ms=frameMs;
    g.net_opus_application=application;
    pthread_mutex_unlock(&g.net_rx_lock);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetworkTargetBuffer(JNIEnv*e,jobject o,jboolean dynamic,jint biasPermille){
    (void)e;(void)o;
    int bias = (int)biasPermille;
    if (bias < 0) bias = 0;
    if (bias > 1000) bias = 1000;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_target_dynamic_enabled,dynamic?1:0);
    atomic_store(&g.net_target_bias_permille,bias);
    pthread_mutex_unlock(&g.net_rx_lock);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetworkQos(JNIEnv*e,jobject o,jboolean enabled){
    (void)e;(void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_qos_enabled,enabled?1:0);
    network_apply_qos(g.net_sock);
    network_apply_qos(g.net_listen_sock);
    pthread_mutex_unlock(&g.net_rx_lock);
    LOGI("Wi-Fi QoS marking %s",enabled?"enabled (DSCP EF)":"disabled");
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureNetworkRetransmit(JNIEnv*e,jobject o,jboolean enabled){
    (void)e;(void)o;
    pthread_mutex_lock(&g.net_rx_lock);
    atomic_store(&g.net_retransmit_enabled,enabled?1:0);
    if(!enabled) {
        network_reset_retransmit_receiver();
        atomic_store(&g.net_retransmit_requests,0);
        atomic_store(&g.net_retransmitted_packets,0);
    }
    pthread_mutex_unlock(&g.net_rx_lock);
    LOGI("Wi-Fi retransmission %s",enabled?"enabled":"disabled");
}
JNIEXPORT jobjectArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_logs(JNIEnv*e,jobject o){
    (void)o;
    jclass string_class=(*e)->FindClass(e,"java/lang/String");
    if(!string_class)return NULL;
    char snapshot[NET_LOG_LINES][NET_LOG_LINE_BYTES];
    pthread_mutex_lock(&g_log_lock);
    int count=g_log_count;
    int write=g_log_write;
    for(int i=0;i<count;i++) {
        int index=(write-g_log_count+i+NET_LOG_LINES)%NET_LOG_LINES;
        memcpy(snapshot[i],g_log_lines[index],NET_LOG_LINE_BYTES);
    }
    pthread_mutex_unlock(&g_log_lock);
    jobjectArray result=(*e)->NewObjectArray(e,count,string_class,NULL);
    for(int i=0;i<count&&result;i++) {
        jstring line=(*e)->NewStringUTF(e,snapshot[i]);
        (*e)->SetObjectArrayElement(e,result,i,line);
        (*e)->DeleteLocalRef(e,line);
    }
    return result;
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_clearLogs(JNIEnv*e,jobject o){
    (void)e;(void)o;
    pthread_mutex_lock(&g_log_lock);
    g_log_write=0;g_log_count=0;
    pthread_mutex_unlock(&g_log_lock);
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureUsbOutputBuffer(JNIEnv*e,jobject o,jint maxMs){(void)e;(void)o;g.usb_buffer_max_ms=maxMs<5?5:(maxMs>200?200:maxMs);usb_host_audio_configure_output_buffer(g.usb_audio,g.usb_buffer_max_ms);}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureOutputBufferMaxMs(JNIEnv*e,jobject o,jint maxMs){(void)e;(void)o;int normalized=maxMs<5?5:(maxMs>200?200:maxMs);atomic_store(&g.output_buffer_max_ms,normalized);output_ring_update_limits(g.rate,g.frames);}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureInputBufferMaxMs(JNIEnv*e,jobject o,jint maxMs){(void)e;(void)o;int normalized=maxMs<5?5:(maxMs>200?200:maxMs);atomic_store(&g.input_buffer_max_ms,normalized);}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureUsbInputBuffer(JNIEnv*e,jobject o,jint maxMs){(void)e;(void)o;int normalized=maxMs<5?5:(maxMs>200?200:maxMs);atomic_store(&g.usb_input_buffer_max_ms,normalized);usb_host_audio_configure_input_buffer(g.usb_audio,normalized);}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureUsbOutputDither(JNIEnv*e,jobject o,jboolean enabled){(void)e;(void)o;int value=enabled?1:0;atomic_store(&g.usb_output_dither_enabled,value);usb_host_audio_configure_output_dither(g.usb_audio,value);}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_setUsbVolume(JNIEnv*e,jobject o,jint percent){(void)e;(void)o;return usb_host_audio_set_volume(g.usb_audio,percent)?JNI_TRUE:JNI_FALSE;}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkInputTimedOut(JNIEnv*e,jobject o,jint timeoutMs){
    (void)e;(void)o;
    if(atomic_load(&g.net_role)!=2||timeoutMs<=0)return JNI_FALSE;
    if(g.net_transport==NET_TRANSPORT_TCP&&atomic_load(&g.net_rx_timeout_reported))return JNI_TRUE;
    uint64_t last=atomic_load(&g.net_last_packet_ns),now=now_ns();
    if(g.net_transport==NET_TRANSPORT_TCP&&now>last&&
       now-last>=(uint64_t)timeoutMs*1000000ull) {
        /* Ask the audio thread to drop only the stale client. The listening
         * socket stays open so the sender can reconnect during fallback. */
        LOGI("Wi-Fi TCP input stalled for %d ms; dropping client for fallback",timeoutMs);
        atomic_store(&g.net_rx_timeout_reported,1);
        atomic_store(&g.net_rx_disconnect_requested,1);
        return JNI_TRUE;
    }
    return now>last&&(now-last)>=(uint64_t)timeoutMs*1000000ull?JNI_TRUE:JNI_FALSE;
}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkOutputTimedOut(JNIEnv*e,jobject o,jint timeoutMs){
    (void)e;(void)o;
    if(atomic_load(&g.net_role)!=1||g.net_transport!=NET_TRANSPORT_TCP||timeoutMs<=0||
       g.net_tx_blocked_since_ns==0)return JNI_FALSE;
    uint64_t now=now_ns();
    if(now<=g.net_tx_blocked_since_ns||
       now-g.net_tx_blocked_since_ns<(uint64_t)timeoutMs*1000000ull)return JNI_FALSE;
    atomic_store(&g.net_tx_disconnect_requested,1);
    g.net_tcp_next_connect_ns=0;
    LOGI("Wi-Fi TCP sender stalled for %d ms; reconnecting",timeoutMs);
    return JNI_TRUE;
}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkOutputConnected(JNIEnv*e,jobject o){
    (void)e;(void)o;
    if(atomic_load(&g.net_role)!=1||g.net_transport!=NET_TRANSPORT_TCP||
       g.net_sock<0||g.net_tcp_connecting)return JNI_FALSE;
    int error=0; socklen_t error_len=sizeof(error);
    if(getsockopt(g.net_sock,SOL_SOCKET,SO_ERROR,&error,&error_len)!=0||error!=0)return JNI_FALSE;
    return JNI_TRUE;
}
JNIEXPORT jint JNICALL Java_com_llawsxx_audioprocess_NativeAudio_networkOutputConnectAttempts(JNIEnv*e,jobject o){
    (void)e;(void)o;
    return (jint)atomic_load(&g.net_tcp_connect_attempts);
}
JNIEXPORT jintArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_routeInfo(JNIEnv*e,jobject o){(void)o;jint route[4];pthread_mutex_lock(&g.stream_lock);route[0]=g.usb_input_host?-3:(atomic_load(&g.use_network_input)&&atomic_load(&g.net_role)==2?-2:(g.input?AAudioStream_getDeviceId(g.input):-1));route[1]=g.usb_output_host?-4:(g.output?AAudioStream_getDeviceId(g.output):-1);route[2]=g.usb_input_host?2:(g.input?AAudioStream_getChannelCount(g.input):-1);route[3]=g.usb_output_host?2:(g.output?AAudioStream_getChannelCount(g.output):-1);pthread_mutex_unlock(&g.stream_lock);jintArray result=(*e)->NewIntArray(e,4);(*e)->SetIntArrayRegion(e,result,0,4,route);return result;}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_usbHostFailed(JNIEnv*e,jobject o){(void)e;(void)o;return usb_host_audio_has_failed(g.usb_audio)?JNI_TRUE:JNI_FALSE;}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_configureInputClockCorrection(JNIEnv *env, jobject instance, jboolean enabled) {
    (void)env;
    (void)instance;
    atomic_store(&g.input_clock_enabled, enabled ? 1 : 0);
}

JNIEXPORT jlongArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_inputClockInfo(JNIEnv *env, jobject instance) {
    (void)instance;
    jlong values[9];
    for (int index = 0; index < 9; index++) values[index] = atomic_load(&g.input_clock_stats[index]);
    jlongArray result = (*env)->NewLongArray(env, 9);
    if (result) (*env)->SetLongArrayRegion(env, result, 0, 9, values);
    return result;
}

JNIEXPORT jlongArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_inputInfo(JNIEnv*e,jobject o){
    (void)o;
    jlong values[15]={0};
    values[14]=-1;
    pthread_mutex_lock(&g.stream_lock);
    if(g.input){
        int rate=AAudioStream_getSampleRate(g.input);
        uint32_t app_queued=input_ring_queued_frames();
        values[0]=rate;values[1]=AAudioStream_getPerformanceMode(g.input);values[2]=AAudioStream_getSharingMode(g.input);
        values[3]=AAudioStream_getFramesPerBurst(g.input);values[4]=AAudioStream_getBufferSizeInFrames(g.input);
        values[5]=AAudioStream_getBufferCapacityInFrames(g.input);values[6]=AAudioStream_getDeviceId(g.input);
        values[7]=AAudioStream_getXRunCount(g.input);values[8]=app_queued;
        values[9]=atomic_load(&g.input_callback_overruns);values[10]=AAudioStream_getChannelCount(g.input);
        values[11]=rate>0?(jlong)((int64_t)app_queued*1000000ll/rate):0;
        values[12]=atomic_load(&g.input_error);
        values[13]=atomic_load(&g.input_buffer_clears);
        typedef aaudio_input_preset_t (*get_input_preset_fn)(AAudioStream *);
        get_input_preset_fn get_input_preset = (get_input_preset_fn)dlsym(RTLD_DEFAULT, "AAudioStream_getInputPreset");
        if (get_input_preset) values[14]=get_input_preset(g.input);
    }
    pthread_mutex_unlock(&g.stream_lock);
    jlongArray result=(*e)->NewLongArray(e,15);(*e)->SetLongArrayRegion(e,result,0,15,values);return result;
}
JNIEXPORT jlongArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_outputInfo(JNIEnv*e,jobject o){
    (void)o;
    jlong values[16]={0};
    pthread_mutex_lock(&g.stream_lock);
    if(g.output){
        int rate=AAudioStream_getSampleRate(g.output);
        int64_t written=AAudioStream_getFramesWritten(g.output),read=AAudioStream_getFramesRead(g.output);
        int64_t system_queued=written>read?written-read:0;
        uint32_t app_queued=output_ring_queued_frames();
        values[0]=rate;values[1]=AAudioStream_getPerformanceMode(g.output);values[2]=AAudioStream_getSharingMode(g.output);
        values[3]=AAudioStream_getFramesPerBurst(g.output);values[4]=AAudioStream_getBufferSizeInFrames(g.output);
        values[5]=AAudioStream_getBufferCapacityInFrames(g.output);values[6]=AAudioStream_getDeviceId(g.output);
        values[7]=AAudioStream_getXRunCount(g.output);values[8]=app_queued;values[9]=system_queued;
        values[10]=atomic_load(&g.output_callback_underflows);
        values[11]=rate>0?(jlong)((system_queued+(int64_t)app_queued)*1000000ll/rate):0;
        values[12]=atomic_load(&g.output_error);
        values[13]=atomic_load(&g.output_buffer_clears);
        values[14]=atomic_load(&g.dsp_last_us);
        values[15]=atomic_load(&g.dsp_max_us);
    }
    pthread_mutex_unlock(&g.stream_lock);
    jlongArray result=(*e)->NewLongArray(e,16);(*e)->SetLongArrayRegion(e,result,0,16,values);return result;
}
JNIEXPORT jlongArray JNICALL Java_com_llawsxx_audioprocess_NativeAudio_usbStats(JNIEnv*e,jobject o){(void)o;usb_host_audio_stats_t s={0};usb_host_audio_get_stats(g.usb_audio,&s);s.dsp_last_us=atomic_load(&g.dsp_last_us);s.dsp_max_us=atomic_load(&g.dsp_max_us);jlong values[18]={(jlong)s.input_packet_errors,(jlong)s.input_empty_packets,(jlong)s.input_transfer_errors,(jlong)s.input_ring_overruns,(jlong)s.output_transfer_errors,(jlong)s.output_low_water_events,(jlong)s.input_sample_rate,(jlong)s.input_bit_resolution,(jlong)s.input_channels,(jlong)s.output_sample_rate,(jlong)s.output_bit_resolution,(jlong)s.output_channels,(jlong)s.input_callback_max_us,(jlong)s.output_callback_max_us,(jlong)s.output_ring_overruns,(jlong)s.input_buffer_clears,(jlong)s.dsp_last_us,(jlong)s.dsp_max_us};jlongArray result=(*e)->NewLongArray(e,18);(*e)->SetLongArrayRegion(e,result,0,18,values);return result;}
JNIEXPORT jboolean JNICALL Java_com_llawsxx_audioprocess_NativeAudio_startRecordingFd(JNIEnv*e,jobject o,jint dryFd,jint wetFd){
    (void)e;(void)o;
    stop_recording_internal();
    g.record_rate = g.rate > 0 ? g.rate : 48000;
    g.record_blocks = calloc(RECORD_QUEUE_BLOCKS, sizeof(*g.record_blocks));
    if (!g.record_blocks) return JNI_FALSE;
    pthread_mutex_lock(&g.file_lock);
    g.dry_file=fdopen(dup(dryFd),"wb+"); g.wet_file=fdopen(dup(wetFd),"wb+"); g.dry_bytes=g.wet_bytes=0;
    if(g.dry_file){uint8_t z[44]={0};fwrite(z,1,44,g.dry_file);} if(g.wet_file){uint8_t z[44]={0};fwrite(z,1,44,g.wet_file);}
    int ok=g.dry_file&&g.wet_file;
    if(!ok){if(g.dry_file){fclose(g.dry_file);g.dry_file=NULL;}if(g.wet_file){fclose(g.wet_file);g.wet_file=NULL;}}
    pthread_mutex_unlock(&g.file_lock);
    if (!ok) { free(g.record_blocks); g.record_blocks=NULL; return JNI_FALSE; }
    atomic_store(&g.record_write_block,0); atomic_store(&g.record_read_block,0); atomic_store(&g.record_drops,0);
    atomic_store(&g.record_written_frames, 0);
    atomic_store(&g.recording,1);
    atomic_store(&g.record_worker_running,1);
    if (pthread_create(&g.record_thread,NULL,record_worker,NULL) != 0) {
        atomic_store(&g.record_worker_running,0); stop_recording_internal(); return JNI_FALSE;
    }
    atomic_store(&g.record_worker_started,1); return JNI_TRUE;
}
JNIEXPORT void JNICALL Java_com_llawsxx_audioprocess_NativeAudio_stopRecording(JNIEnv*e,jobject o){(void)e;(void)o;stop_recording_internal();}
