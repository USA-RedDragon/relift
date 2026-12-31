/** @file clone.c
 * @brief Exercise required and opportunistic WAV snapshots without filesystem reflink support.
 */
#include "wav_record.h"

#include <assert.h>
#include <errno.h>
#include <linux/fs.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { frames = 60 };
static const char path[] = "clone.wav";
static int clone_error, attempts;

int __wrap_ioctl(int dst, unsigned long request, ...);

int __wrap_ioctl(int dst, unsigned long request, ...)
{
    assert(request == FICLONE);
    ++attempts;
    if (clone_error) {
        errno = clone_error;
        return -1;
    }
    va_list args;
    va_start(args, request);
    int src = va_arg(args, int);
    va_end(args);
    uint8_t data[44 + frames * 2];
    assert(pread(src, data, sizeof data, 0) == sizeof data);
    assert(pwrite(dst, data, sizeof data, 0) == sizeof data);
    return 0;
}

static void check_pcm(unsigned blocks)
{
    FILE *f = fopen(path, "rb");
    assert(f && fseek(f, 40, SEEK_SET) == 0);
    assert(fgetc(f) == (int)(blocks * frames * 2));
    assert(fgetc(f) == 0 && fgetc(f) == 0 && fgetc(f) == 0);
    for (unsigned i = 0; i < blocks; ++i) {
        for (unsigned j = 0; j < frames; ++j) {
            assert(fgetc(f) == (j == 0 ? (int)i + 1 : 0));
            assert(fgetc(f) == 0);
        }
    }
    assert(fclose(f) == 0);
}

static void snapshot(int error, bool optional)
{
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, 1, 1, &result);
    assert(record && result == RL_WAV_OK);
    int16_t pcm[frames] = {1};
    attempts = 0;
    clone_error = optional ? 0 : error;
    result = rl_wav_record_append(record, pcm, frames);
    assert(attempts == 1);
    if (error == EACCES || error == EPERM) {
        assert(result == RL_WAV_OK);
        check_pcm(1);
        clone_error = error;
        pcm[0] = 2;
        assert(rl_wav_record_append(record, pcm, frames) == RL_WAV_OK);
        assert(attempts == (optional ? 2 : 1));
        check_pcm(1);
        assert(access("clone.wav.relift-wav.part", F_OK) == -1 && errno == ENOENT);
    } else {
        assert(result == RL_WAV_PCM_FAILED && errno == error);
    }
    assert(rl_wav_record_close(record) == RL_WAV_OK);
    check_pcm(error == EACCES || error == EPERM ? 2 : 0);
    assert(unlink(path) == 0);
}

int main(void)
{
    snapshot(ENOSPC, false);
    snapshot(EIO, false);
    snapshot(EDQUOT, false);
    snapshot(EROFS, false);
    snapshot(EACCES, false);
    snapshot(EPERM, false);
    snapshot(EACCES, true);
    snapshot(EPERM, true);
    return 0;
}
