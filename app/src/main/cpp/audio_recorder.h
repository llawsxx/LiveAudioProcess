#pragma once

#ifdef __cplusplus
extern "C" {
#endif

enum {
    AUDIO_RECORD_OK = 0,
    AUDIO_RECORD_OVERFLOW = 1,
    AUDIO_RECORD_IO_ERROR = 2,
    AUDIO_RECORD_SIZE_LIMIT = 3
};

int audio_recorder_start(int dry_fd, int wet_fd, int rate, int dry_bits, int wet_bits);
void audio_recorder_stop(void);
int audio_recorder_error(void);
void audio_recorder_push_dry(const float *samples, int frames, int channels, int pair, int rate);
void audio_recorder_push_wet(const float *samples, int frames, int rate);

#ifdef __cplusplus
}
#endif
