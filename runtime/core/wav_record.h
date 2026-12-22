#ifndef RELIFT_WAV_RECORD_H
#define RELIFT_WAV_RECORD_H

#include <stdint.h>

typedef struct rl_wav_record rl_wav_record;
typedef enum rl_wav_result {
    RL_WAV_OK, RL_WAV_LIMIT, RL_WAV_OPEN_FAILED, RL_WAV_PCM_FAILED, RL_WAV_HEADER_FAILED, RL_WAV_PUBLISH_FAILED
} rl_wav_result;

rl_wav_record *rl_wav_record_open(const char *path, uint32_t rate, uint32_t channels, rl_wav_result *result);
rl_wav_result rl_wav_record_append(rl_wav_record *record, const int16_t *pcm, uint32_t frames);
rl_wav_result rl_wav_record_checkpoint(rl_wav_record *record);
rl_wav_result rl_wav_record_close(rl_wav_record *record);

typedef struct rl_wav_worker rl_wav_worker;
rl_wav_worker *rl_wav_worker_start(const char *path, uint32_t rate, uint32_t channels, uint32_t index);
void rl_wav_worker_queue(rl_wav_worker *worker, const int16_t *pcm, uint32_t frames);
void rl_wav_worker_stop(rl_wav_worker *worker);

#endif
