/** @file wav_tap.c
 * @brief Linux fault, queue, and RIFF-boundary probes for the real audio tap.
 */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#include <relift/audio.h>

#include "core.h"
#include "wav.h"
#if __has_include("wav_record.h")
#include "wav_record.h"
#endif

#include <assert.h>
#include <dirent.h>
#include <errno.h>
#include <linux/fs.h>
#include <pthread.h>
#include <semaphore.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static const char path[] = "tap.wav";
static const char pcm_stage[] = "tap.wav.relift-pcm.part";
static const char wav_stage[] = "tap.wav.relift-wav.part";
static bool crash_before_replace, crash_after_replace, pause_journal;
static bool fail_sync;
static int journal_events[2], release_journal[2];
static bool fail_header, fail_close, crash_header, unblock_xfsz, sparse, hold_pcm, small_limit;
static int entered[2], release_pcm[2];
static uint64_t dropped_frames, bytes_written;
static unsigned close_failures, header_failures, header_warnings, limit_warnings, drop_warnings, warnings;
static char last_warning[256];

size_t __real_fwrite(const void *, size_t, size_t, FILE *);
size_t __wrap_fwrite(const void *, size_t, size_t, FILE *);
int __real_rename(const char *, const char *);
int __wrap_rename(const char *, const char *);
int __real_sem_wait(sem_t *);
int __wrap_sem_wait(sem_t *);
int __real_fclose(FILE *);
int __wrap_fclose(FILE *);
uint32_t __real_rl_wav_max_frames(uint32_t);
uint32_t __wrap_rl_wav_max_frames(uint32_t);
bool __real_rl_wav_write_pcm(FILE *, uint32_t, const int16_t *, size_t);
bool __wrap_rl_wav_write_pcm(FILE *, uint32_t, const int16_t *, size_t);
void __wrap_rl_log(int, const char *, const char *, ...) RL_PRINTF(3, 4);

int __real_fsync(int fd);
int __wrap_fsync(int fd);

int __wrap_fsync(int fd)
{
    if (__atomic_exchange_n(&fail_sync, false, __ATOMIC_ACQ_REL)) {
        errno = EIO;
        return -1;
    }
    return __real_fsync(fd);
}

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

size_t __wrap_fwrite(const void *buf, size_t size, size_t count, FILE *f)
{
    if ((fail_header || crash_header) && size == 1 && count == 44 && memcmp(buf, "RIFF", 4) == 0 &&
        le32((const uint8_t *)buf + 40) != 0) {
        header_failures++;
        assert(__real_fwrite(buf, 1, 12, f) == 12 && fflush(f) == 0);
        if (crash_header)
            raise(SIGKILL);
        errno = EIO;
        return 12;
    }
    size_t got = __real_fwrite(buf, size, count, f);
    bytes_written += size * got;
    return got;
}

int __wrap_rename(const char *src, const char *dst)
{
    if (pause_journal && strcmp(dst, "tap.wav.relift-pcm.commit") == 0) {
        char byte;
        assert(write(journal_events[1], "C", 1) == 1);
        assert(read(release_journal[0], &byte, 1) == 1);
        if (byte == 'F') {
            errno = EIO;
            return -1;
        }
    }
    bool publish = strcmp(src, wav_stage) == 0 && strcmp(dst, path) == 0;
    if (publish && crash_before_replace)
        raise(SIGKILL);
    int rc = __real_rename(src, dst);
    if (publish && rc == 0 && crash_after_replace)
        raise(SIGKILL);
    return rc;
}

int __wrap_sem_wait(sem_t *sem)
{
    if (pause_journal) {
        int pending;
        assert(sem_getvalue(sem, &pending) == 0);
        if (!pending)
            assert(write(journal_events[1], "R", 1) == 1);
    }
    return __real_sem_wait(sem);
}

int __wrap_fclose(FILE *f)
{
    int rc = __real_fclose(f);
    if (fail_close && header_failures && !close_failures) {
        close_failures++;
        errno = EIO;
        return EOF;
    }
    return rc;
}

uint32_t __wrap_rl_wav_max_frames(uint32_t channels)
{
    return small_limit ? 1 : __real_rl_wav_max_frames(channels);
}

bool __wrap_rl_wav_write_pcm(FILE *f, uint32_t channels, const int16_t *pcm, size_t frames)
{
    if (unblock_xfsz) {
        sigset_t mask;
        sigemptyset(&mask);
        sigaddset(&mask, SIGXFSZ);
        assert(pthread_sigmask(SIG_UNBLOCK, &mask, NULL) == 0);
    }
    if (hold_pcm) {
        char byte = 1;
        assert(write(entered[1], &byte, 1) == 1);
        assert(read(release_pcm[0], &byte, 1) == 1);
        hold_pcm = false;
    }
    if (sparse && frames > 1000) {
        off_t bytes = (off_t)((uint64_t)frames * channels * 2);
        return fseeko(f, bytes - 1, SEEK_CUR) == 0 && fputc(0, f) != EOF && fflush(f) == 0;
    }
    return __real_rl_wav_write_pcm(f, channels, pcm, frames);
}

void __wrap_rl_log(int level, const char *tag, const char *fmt, ...)
{
    if (level != RL_LOG_WARN || strcmp(tag, "audio") != 0)
        return;
    va_list args;
    va_start(args, fmt);
    char message[256];
    vsnprintf(message, sizeof message, fmt, args);
    va_end(args);
    warnings++;
    if (strstr(message, "WAV header"))
        header_warnings++;
    if (strstr(message, "RIFF"))
        limit_warnings++;
    unsigned index;
    unsigned long long frames;
    if (sscanf(message, "stream %u: WAV queue dropped %llu", &index, &frames) == 2) {
        dropped_frames = frames;
        drop_warnings++;
    } else {
        snprintf(last_warning, sizeof last_warning, "%s", message);
    }
    if (pause_journal && strstr(message, "failed to publish WAV recording"))
        assert(write(journal_events[1], "F", 1) == 1);
}

static rl_audio_out *open_tap_at(uint32_t rate)
{
    assert(setenv("RELIFT_AUDIO_WAV", path, 1) == 0);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_audio_out *out = rl_audio_open(rate, 2);
    assert(out != NULL);
    return out;
}

static rl_audio_out *open_tap(void)
{
    return open_tap_at(48000);
}

#if __has_include("wav_record.h")
static rl_wav_record *open_record(void)
{
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, 48000, 2, &result);
    assert(record && result == RL_WAV_OK);
    return record;
}
#endif

static void check_clean(void)
{
    assert(access(pcm_stage, F_OK) == -1 && errno == ENOENT);
    assert(access(wav_stage, F_OK) == -1 && errno == ENOENT);
    assert(access("tap.wav.relift-pcm.commit", F_OK) == -1 && errno == ENOENT);
    assert(access("tap.wav.relift-pcm.commit.part", F_OK) == -1 && errno == ENOENT);
}

static uint32_t check_wav(void)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    uint8_t h[44];
    assert(fread(h, 1, sizeof h, f) == sizeof h);
    assert(memcmp(h, "RIFF", 4) == 0 && memcmp(h + 8, "WAVEfmt ", 8) == 0);
    assert(memcmp(h + 36, "data", 4) == 0 && h[32] == 4 && h[33] == 0);
    assert(fseeko(f, 0, SEEK_END) == 0);
    uint64_t len = (uint64_t)ftello(f);
    uint32_t bytes = le32(h + 40);
    uint64_t at = (uint64_t)bytes + sizeof h;
    if (len != (uint64_t)le32(h + 4) + 8 || len < at || bytes % 4)
        fprintf(stderr, "inconsistent WAV: length=%llu RIFF=%u data=%u\n",
                (unsigned long long)len, le32(h + 4), bytes);
    assert(len == (uint64_t)le32(h + 4) + 8 && len >= at && bytes % 4 == 0);
    assert(fseeko(f, (off_t)at, SEEK_SET) == 0);
    while (at < len) {
        uint8_t chunk[8];
        assert(len - at >= sizeof chunk && fread(chunk, 1, sizeof chunk, f) == sizeof chunk);
        uint64_t payload = le32(chunk + 4);
        at += sizeof chunk + payload + (payload & 1u);
        assert(at <= len && fseeko(f, (off_t)at, SEEK_SET) == 0);
    }
    assert(fclose(f) == 0);
    return bytes / 4;
}

static void header_failure(void)
{
    fail_header = fail_close = true;
    rl_audio_out *out = open_tap();
    const int16_t pcm[2] = {1, -1};
    for (unsigned i = 0; i < 201; i++)
        rl_audio_write(out, pcm, 1);
    assert(rl_audio_queued(out) == 201);
    rl_audio_close(out);
    assert(header_failures == 1 && close_failures == 1 && header_warnings == 1 && warnings == 2);
    assert(drop_warnings == 1 && dropped_frames == 201);
    assert(strstr(last_warning, path) && strstr(last_warning, strerror(EIO)));
    assert(check_wav() == 0);
    check_clean();
}

static void warning_io(void)
{
    const char *missing = "no-capture-dir/recording.wav";
    assert(setenv("RELIFT_AUDIO_WAV", missing, 1) == 0);
    rl_audio_set_backend(rl_audio_null_backend());
    rl_audio_out *out = rl_audio_open(48000, 2);
    assert(out);
    rl_audio_close(out);
    fprintf(stderr, "%s\n", last_warning);
    assert(warnings == 1 && strstr(last_warning, missing) && strstr(last_warning, strerror(ENOENT)));
}

static void short_write(rlim_t cap, bool crash)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        const int16_t pcm[4096] = {0x1234, -2, 7, 8};
        struct rlimit limit = {cap, cap};
        assert(signal(SIGXFSZ, SIG_DFL) != SIG_ERR);
        assert(setrlimit(RLIMIT_FSIZE, &limit) == 0);
        unblock_xfsz = crash;
        rl_audio_out *out = open_tap();
        rl_audio_write(out, pcm, 2048);
        rl_audio_write(out, pcm, 1);
        assert(rl_audio_queued(out) == 2049);
        rl_audio_close(out);
        assert(warnings == 2 && drop_warnings == 1 && dropped_frames == 2049u - check_wav());
        _exit(0);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid);
    if (crash) {
        assert(WIFSIGNALED(status) && WTERMSIG(status) == SIGXFSZ);
        assert(check_wav() == 0);
        struct stat st;
        assert(stat(pcm_stage, &st) == 0 && (uint64_t)st.st_size == cap);
#if __has_include("wav_record.h")
        assert(rl_wav_record_close(open_record()) == RL_WAV_OK);
        assert(check_wav() == 0);
#endif
    } else {
        assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
        uint32_t frames = check_wav();
        assert(frames == (cap - 44) / 4);
        if (frames) {
            FILE *f = fopen(path, "rb");
            uint8_t first[4];
            assert(f && fseek(f, 44, SEEK_SET) == 0 && fread(first, 1, sizeof first, f) == sizeof first);
            assert(memcmp(first, "\x34\x12\xfe\xff", 4) == 0 && fclose(f) == 0);
        }
    }
    check_clean();
}

static void slow_recorder(void)
{
    assert(pipe(entered) == 0 && pipe(release_pcm) == 0);
    hold_pcm = true;
    alarm(3);
    rl_audio_out *out = open_tap();
    const int16_t pcm[2048] = {0x1234, -2};
    rl_audio_write(out, pcm, 1024);
    char byte;
    assert(read(entered[0], &byte, 1) == 1);
    for (unsigned i = 0; i < 1024; ++i)
        rl_audio_write(out, pcm, 1024);
    const uint32_t played = 1025 * 1024;
    assert(rl_audio_queued(out) == played);
    assert(write(release_pcm[1], &byte, 1) == 1);
    rl_audio_close(out);
    alarm(0);
    uint32_t recorded = check_wav();
    assert(recorded >= 1024 && recorded < played);
    assert(drop_warnings == 1 && dropped_frames == played - recorded);
    check_clean();
}

static void riff_limit(void)
{
    const uint32_t max_frames = (UINT32_MAX - 36u - 24u) / 4u;
    const int16_t pcm[] = {0x1234, -2, 7, 8};
    sparse = true;
#if __has_include("wav_record.h")
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, UINT32_MAX / 4u, 2, &result);
    assert(record && result == RL_WAV_OK);
    assert(rl_wav_record_append(record, pcm, max_frames - 1) == RL_WAV_OK);
    assert(check_wav() == 0);
    assert(rl_wav_record_append(record, pcm, 2) == RL_WAV_LIMIT);
    assert(rl_wav_record_close(record) == RL_WAV_OK);
#else
    rl_audio_out *out = open_tap();
    rl_audio_write(out, pcm, max_frames - 1);
    assert(check_wav() <= max_frames - 1);
    rl_audio_write(out, pcm, 2);
    rl_audio_close(out);
#endif
    assert(check_wav() == max_frames);
    FILE *f = fopen(path, "rb");
    uint8_t tail[4];
    assert(f && fseeko(f, -4, SEEK_END) == 0 && fread(tail, 1, sizeof tail, f) == sizeof tail);
    assert(memcmp(tail, "\x34\x12\xfe\xff", 4) == 0 && fclose(f) == 0);
    check_clean();
}

static void playback_limit(void)
{
    small_limit = hold_pcm = true;
    assert(pipe(entered) == 0 && pipe(release_pcm) == 0);
    alarm(3);
    rl_audio_out *out = open_tap();
    const int16_t pcm[] = {0x1234, -2, 7, 8};
    rl_audio_write(out, pcm, 2);
    rl_audio_write(out, pcm, 2);
    assert(rl_audio_queued(out) == 4);
    char byte;
    assert(read(entered[0], &byte, 1) == 1);
    assert(write(release_pcm[1], &byte, 1) == 1);
    rl_audio_close(out);
    alarm(0);
    assert(limit_warnings == 1 && warnings == 2);
    assert(drop_warnings == 1 && dropped_frames == 3 && check_wav() == 1);
    check_clean();
}

static void interrupted_checkpoint(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        const int16_t pcm[16384] = {0x1234, -2};
#if __has_include("wav_record.h")
        rl_wav_record *record = open_record();
        for (unsigned i = 0; i < 8; i++) {
            assert(rl_wav_record_append(record, pcm, 8192) == RL_WAV_OK);
            crash_header = i != 0;
            assert(rl_wav_record_checkpoint(record) == RL_WAV_OK);
        }
#else
        rl_audio_out *out = open_tap();
        rl_audio_write(out, pcm, 8192);
        crash_header = true;
        for (unsigned i = 0; i < 200; i++)
            rl_audio_write(out, pcm, 8192);
        rl_audio_close(out);
#endif
        _exit(127);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    assert(check_wav() == 8192);
    assert(access(pcm_stage, F_OK) == 0 && access(wav_stage, F_OK) == 0);
#if __has_include("wav_record.h")
    assert(rl_wav_record_close(open_record()) == RL_WAV_OK);
#endif
    check_clean();
}

static void one_shot_crash(void)
{
    const int16_t pcm[4096] = {0x1234, -2};
    assert(rl_wav_write(path, 48000, 2, pcm, 1));
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        const struct rlimit limit = {47, 47};
        assert(signal(SIGXFSZ, SIG_DFL) != SIG_ERR && setrlimit(RLIMIT_FSIZE, &limit) == 0);
        (void)rl_wav_write(path, 48000, 2, pcm, 2048);
        _exit(127);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGXFSZ);
    assert(check_wav() == 1);
    assert(rl_wav_write(path, 48000, 2, pcm, 2));
    assert(check_wav() == 2);
    DIR *dir = opendir(".");
    assert(dir);
    for (struct dirent *entry; (entry = readdir(dir));) {
        const char *name = entry->d_name;
        if (strncmp(name, "tap.wav.", 8) == 0 && strcmp(name, "tap.wav.relift-wav.lock") != 0)
            fprintf(stderr, "leaked WAV staging name: %s\n", name);
        assert(strncmp(name, "tap.wav.", 8) != 0 || strcmp(name, "tap.wav.relift-wav.lock") == 0);
    }
    assert(closedir(dir) == 0);
}

static void checkpoint_cost(void)
{
    const int16_t pcm[16384] = {0x1234, -2};
#if __has_include("wav_record.h")
    rl_wav_record *record = open_record();
    for (unsigned i = 0; i < 512; ++i) {
        assert(rl_wav_record_append(record, pcm, 8192) == RL_WAV_OK);
        assert(rl_wav_record_checkpoint(record) == RL_WAV_OK);
    }
    assert(check_wav() == 512 * 8192);
    assert(rl_wav_record_close(record) == RL_WAV_OK);
#else
    rl_audio_out *out = open_tap();
    for (unsigned i = 0; i < 512; ++i)
        rl_audio_write(out, pcm, 8192);
    assert(check_wav() == 512 * 8192);
    rl_audio_close(out);
#endif
    uint64_t bytes = (uint64_t)check_wav() * 4;
    printf("checkpoint writes: %llu bytes for %llu PCM bytes\n",
           (unsigned long long)bytes_written, (unsigned long long)bytes);
    assert(bytes_written <= bytes * 215 / 100);
    check_clean();
}

static bool can_clone(void)
{
    FILE *source = fopen("probe-clone-source", "w+bx");
    FILE *target = fopen("probe-clone-target", "w+bx");
    assert(source && target && fputc(1, source) == 1 && fflush(source) == 0);
    bool supported = ioctl(fileno(target), FICLONE, fileno(source)) == 0;
    assert(fclose(source) == 0 && fclose(target) == 0);
    assert(unlink("probe-clone-source") == 0 && unlink("probe-clone-target") == 0);
    return supported;
}

static void checkpoint_recovery(void)
{
    enum { rate = 8000, frames = 8192, chunks = 1400 };
    bool clone = can_clone();
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        rl_wav_result result;
        rl_wav_record *record = rl_wav_record_open(path, rate, 2, &result);
        assert(record && result == RL_WAV_OK);
        int16_t pcm[frames * 2] = {0};
        for (unsigned i = 0; i < chunks; ++i) {
            pcm[0] = (int16_t)i;
            assert(rl_wav_record_append(record, pcm, frames) == RL_WAV_OK);
            assert(rl_wav_record_checkpoint(record) == RL_WAV_OK);
        }
        fprintf(stderr, "long stream: %llu bytes written for %u PCM bytes\n",
                (unsigned long long)bytes_written, chunks * frames * 4);
        assert(bytes_written <= (uint64_t)chunks * frames * 4 * 215 / 100);
        raise(SIGKILL);
        _exit(127);
    }
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
    uint32_t published = check_wav();
    fprintf(stderr, "published %u of %u frames (filesystem reflink: %s)\n",
            published, chunks * frames, clone ? "yes" : "no");
    assert(published <= chunks * frames && (!clone || chunks * frames - published <= rate * 60u));
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, rate, 2, &result);
    assert(record && result == RL_WAV_OK);
    uint32_t recovered = check_wav();
    fprintf(stderr, "recovered %u of %u frames\n", recovered, chunks * frames);
    assert(recovered <= chunks * frames && chunks * frames - recovered <= rate * 60u);
    FILE *f = fopen(path, "rb");
    unsigned last_chunk = (recovered - 1) / frames;
    uint8_t pcm[4];
    assert(f && fseeko(f, 44 + last_chunk * frames * 4, SEEK_SET) == 0);
    assert(fread(pcm, 1, sizeof pcm, f) == sizeof pcm && le32(pcm) == last_chunk);
    assert(fclose(f) == 0);
    assert(rl_wav_record_close(record) == RL_WAV_OK && check_wav() == recovered);
    check_clean();
}

enum { recovery_rate = 8000, recovery_frames = 120 * recovery_rate };

static void expect_killed(pid_t pid)
{
    int status;
    assert(waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
}

static void leave_committed_recording(void)
{
    fprintf(stderr, "filesystem reflink: %s\n", can_clone() ? "yes" : "no");
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        rl_wav_result result;
        rl_wav_record *record = rl_wav_record_open(path, recovery_rate, 2, &result);
        assert(record && result == RL_WAV_OK);
        const int16_t pcm[recovery_rate * 2] = {0x1234, -2};
        for (unsigned i = 0; i < 120; i++)
            assert(rl_wav_record_append(record, pcm, recovery_rate) == RL_WAV_OK);
        raise(SIGKILL);
        _exit(127);
    }
    expect_killed(pid);
}

static void expect_recovery(uint32_t expected, uint32_t first)
{
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, recovery_rate, 2, &result);
    assert(record && result == RL_WAV_OK);
    uint32_t frames = check_wav();
    fprintf(stderr, "after reopen: %u frames (expected %u)\n", frames, expected);
    assert(frames == expected);
    assert(rl_wav_record_close(record) == RL_WAV_OK && check_wav() == expected);
    FILE *f = fopen(path, "rb");
    uint8_t sample[4];
    assert(f && fseeko(f, 44, SEEK_SET) == 0 && fread(sample, 1, sizeof sample, f) == sizeof sample);
    assert(le32(sample) == first && fclose(f) == 0);
    check_clean();
}

enum { budget_seconds = 60, offered_frames = (budget_seconds + 1) * recovery_rate };

static rl_audio_out *open_journal_tap(uint32_t rate)
{
    assert(pipe(journal_events) == 0 && pipe(release_journal) == 0);
    pause_journal = true;
    alarm(10);
    return open_tap_at(rate);
}

static char journal_event(void)
{
    char event;
    assert(read(journal_events[0], &event, 1) == 1);
    return event;
}

static void expect_journal_event(char expected)
{
    assert(journal_event() == expected);
}

static void queue_pattern(rl_audio_out *out, uint32_t first, uint32_t count)
{
    int16_t pcm[903 * 2];
    assert(count <= 903);
    for (uint32_t i = 0; i < count; i++) {
        pcm[2 * i] = (int16_t)(first + i);
        pcm[2 * i + 1] = (int16_t)((first + i) >> 16);
    }
    rl_audio_write(out, pcm, count);
}

static void worker_continuity(uint32_t rate)
{
    rl_audio_out *out = open_journal_tap(rate);
    alarm(90);
    uint32_t offered = 0, commits = 0, packet = 0;
    expect_journal_event('R');
    while (offered < 600 * rate) {
        uint32_t count = packet++ % 2 ? 858 : 903;
        queue_pattern(out, offered, count);
        offered += count;
        char event = journal_event();
        if (event == 'C') {
            commits++;
            queue_pattern(out, offered, 903);
            offered += 903;
            assert(write(release_journal[1], "R", 1) == 1);
            event = journal_event();
        }
        assert(event == 'R');
    }
    rl_audio_close(out);
    alarm(0);
    uint32_t saved = check_wav();
    fprintf(stderr, "rate=%u commits=%u offered=%u saved=%u dropped=%llu\n",
            rate, commits, offered, saved, (unsigned long long)dropped_frames);
    assert(commits >= 10 && saved == offered && warnings == 0);
    FILE *f = fopen(path, "rb");
    uint8_t header[44];
    assert(f && fread(header, 1, sizeof header, f) == sizeof header);
    assert(le32(header + 24) == rate && header[22] == 2 && header[34] == 16);
    for (uint32_t i = 0; i < saved;) {
        uint8_t bytes[4096];
        size_t n = fread(bytes, 4, sizeof bytes / 4, f);
        assert(n && n <= saved - i);
        for (size_t j = 0; j < n; j++)
            assert(le32(bytes + 4 * j) == i + j);
        i += (uint32_t)n;
    }
    assert(fclose(f) == 0);
    check_clean();
}

static rl_audio_out *fill_crash_budget(void)
{
    rl_audio_out *out = open_journal_tap(recovery_rate);
    const int16_t pcm[recovery_rate * 2] = {7, 8};
    unsigned sec = 0;
    char event;
    while ((event = journal_event()) == 'R') {
        assert(sec < budget_seconds);
        rl_audio_write(out, pcm, recovery_rate);
        sec++;
    }
    assert(event == 'C');
    for (; sec <= budget_seconds; sec++)
        rl_audio_write(out, pcm, recovery_rate);
    assert(rl_audio_queued(out) == offered_frames);
    return out;
}

static void queue_at_journal(bool crash)
{
    leave_committed_recording();
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        rl_audio_out *out = fill_crash_budget();
        const int16_t pcm[2] = {7, 8};
        if (crash) {
            raise(SIGKILL);
            _exit(127);
        }
        assert(write(release_journal[1], "R", 1) == 1);
        expect_journal_event('R');
        rl_audio_write(out, pcm, 1);
        assert(rl_audio_queued(out) == offered_frames + 1u);
        rl_audio_close(out);
        uint32_t accepted = check_wav() - recovery_frames;
        assert(accepted >= budget_seconds * recovery_rate + 1u && accepted <= offered_frames + 1u);
        assert(dropped_frames == offered_frames + 1u - accepted);
        assert(drop_warnings == (dropped_frames != 0));
        _exit(0);
    }
    if (crash)
        expect_killed(pid);
    else {
        int status;
        assert(waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    }
}

static void worker_recovery_budget(void)
{
    queue_at_journal(false);
    uint32_t accepted = check_wav() - recovery_frames - 1;
    check_clean();
    assert(unlink(path) == 0);

    queue_at_journal(true);
    assert(check_wav() <= recovery_frames);
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, recovery_rate, 2, &result);
    assert(record && result == RL_WAV_OK);
    uint32_t recovered = check_wav();
    assert(recovered == recovery_frames);
    uint32_t lost = recovery_frames + accepted - recovered;
    fprintf(stderr, "accepted %u while recording; crash lost %u frames (budget %u)\n",
            accepted, lost, budget_seconds * recovery_rate);
    assert(lost <= budget_seconds * recovery_rate);
    assert(rl_wav_record_close(record) == RL_WAV_OK);
    check_clean();
}

static void worker_checkpoint_failure(bool seeded)
{
    enum { snapshot_frames = 8192 };
    const int16_t pcm[snapshot_frames * 2] = {7, 8};
    rl_audio_out *out;
    if (seeded) {
        leave_committed_recording();
        out = fill_crash_budget();
    } else {
        out = open_journal_tap(recovery_rate);
        expect_journal_event('R');
        rl_audio_write(out, pcm, snapshot_frames);
        expect_journal_event('C');
        rl_audio_write(out, pcm, recovery_rate);
    }
    assert(write(release_journal[1], "F", 1) == 1);
    expect_journal_event('F');
    rl_audio_write(out, pcm, recovery_rate);
    uint32_t offered = seeded ? offered_frames + recovery_rate : snapshot_frames + 2 * recovery_rate;
    assert(rl_audio_queued(out) == offered);
    rl_audio_close(out);
    alarm(0);

    uint32_t initial = seeded ? recovery_frames : 0;
    uint32_t expected = seeded ? recovery_frames : snapshot_frames;
    assert(check_wav() == expected);
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(path, recovery_rate, 2, &result);
    assert(record && result == RL_WAV_OK);
    uint32_t recovered = check_wav();
    assert(recovered == expected && rl_wav_record_close(record) == RL_WAV_OK);
    uint32_t missing = offered - (recovered - initial);
    fprintf(stderr, "offered %u, recovered %u new frames, missing %u, reported drops %llu\n",
            offered, recovered - initial, missing, (unsigned long long)dropped_frames);
    assert(dropped_frames == missing);
    assert(warnings == 2 && drop_warnings == 1 && strstr(last_warning, strerror(EIO)));
    check_clean();
}

static void publication_sync_failure(void)
{
    enum { checkpoint_frames = 8192, checkpoint_size = 44 + 4 * checkpoint_frames + 24 };
    const int16_t pcm[2 * checkpoint_frames] = {0x1234, -2};
    uint8_t before[checkpoint_size + 1], after[checkpoint_size + 1];
    rl_audio_out *out = open_journal_tap(recovery_rate);
    expect_journal_event('R');
    rl_audio_write(out, pcm, checkpoint_frames);
    expect_journal_event('C');
    assert(write(release_journal[1], "R", 1) == 1);
    expect_journal_event('R');
    FILE *file = fopen(path, "rb");
    assert(file && fread(before, 1, sizeof before, file) == checkpoint_size && fclose(file) == 0);
    assert(check_wav() == checkpoint_frames);
    __atomic_store_n(&fail_sync, true, __ATOMIC_RELEASE);
    rl_audio_write(out, pcm, 1);
    assert(rl_audio_queued(out) == checkpoint_frames + 1);
    rl_audio_close(out);
    alarm(0);
    assert(!__atomic_load_n(&fail_sync, __ATOMIC_ACQUIRE));
    file = fopen(path, "rb");
    assert(file && fread(after, 1, sizeof after, file) == checkpoint_size && fclose(file) == 0);
    assert(memcmp(before, after, checkpoint_size) == 0);
    assert(dropped_frames == 1 && drop_warnings == 1 && strstr(last_warning, strerror(EIO)));
    expect_recovery(checkpoint_frames, 0xfffe1234);
}

static void one_shot_handoff(bool replaced)
{
    leave_committed_recording();
    uint32_t published = check_wav();
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        crash_before_replace = !replaced;
        crash_after_replace = replaced;
        const int16_t pcm[2] = {7, 8};
        (void)rl_wav_write(path, recovery_rate, 2, pcm, 1);
        _exit(127);
    }
    expect_killed(pid);
    assert(check_wav() == (replaced ? 1 : published));
    expect_recovery(replaced ? 1 : recovery_frames, replaced ? 0x00080007 : 0xfffe1234);
}

static void replaced_recording(void)
{
    leave_committed_recording();
    (void)check_wav();
    enum { other_frames = 8192 };
    const int16_t pcm[other_frames * 2] = {7, 8};
    rl_wav_result result;
    rl_wav_record *other = rl_wav_record_open("replacement.wav", recovery_rate, 2, &result);
    assert(other && result == RL_WAV_OK);
    assert(rl_wav_record_append(other, pcm, other_frames) == RL_WAV_OK);
    assert(rl_wav_record_checkpoint(other) == RL_WAV_OK);
    assert(rl_wav_record_close(other) == RL_WAV_OK);
    assert(rename("replacement.wav", path) == 0 && unlink("replacement.wav.relift-wav.lock") == 0);
    assert(check_wav() == other_frames);
    expect_recovery(other_frames, 0x00080007);
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    if (strcmp(argv[1], "header_failure") == 0)
        header_failure();
    else if (strcmp(argv[1], "riff_limit") == 0)
        riff_limit();
    else if (strcmp(argv[1], "playback_limit") == 0)
        playback_limit();
    else if (strcmp(argv[1], "sigxfsz") == 0)
        short_write(47, true);
    else if (strcmp(argv[1], "checkpoint_crash") == 0)
        interrupted_checkpoint();
    else if (strcmp(argv[1], "checkpoint_cost") == 0)
        checkpoint_cost();
    else if (strcmp(argv[1], "one_shot_crash") == 0)
        one_shot_crash();
    else if (strcmp(argv[1], "checkpoint_recovery") == 0)
        checkpoint_recovery();
    else if (strcmp(argv[1], "one_shot_before_replace") == 0)
        one_shot_handoff(false);
    else if (strcmp(argv[1], "one_shot_after_replace") == 0)
        one_shot_handoff(true);
    else if (strcmp(argv[1], "replaced_recording") == 0)
        replaced_recording();
    else if (strcmp(argv[1], "worker_44100") == 0)
        worker_continuity(44100);
    else if (strcmp(argv[1], "worker_48000") == 0)
        worker_continuity(48000);
    else if (strcmp(argv[1], "worker_recovery_budget") == 0)
        worker_recovery_budget();
    else if (strcmp(argv[1], "worker_checkpoint_failure") == 0)
        worker_checkpoint_failure(true);
    else if (strcmp(argv[1], "worker_first_checkpoint_failure") == 0)
        worker_checkpoint_failure(false);
    else if (strcmp(argv[1], "publication_sync_failure") == 0)
        publication_sync_failure();
    else if (strcmp(argv[1], "warning_io") == 0)
        warning_io();
    else if (strcmp(argv[1], "slow_recorder") == 0)
        slow_recorder();
    else if (strncmp(argv[1], "short_", 6) == 0)
        short_write((rlim_t)strtoul(argv[1] + 6, NULL, 10), false);
    else
        return 2;
    printf("PASS %s\n", argv[1]);
    return 0;
}
