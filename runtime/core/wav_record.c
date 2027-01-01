/** @file wav_record.c
 * @brief Crash-consistent streaming PCM capture, independent of playback I/O.
 */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif
#include "core.h"
#include "wav.h"
#include "wav_record.h"

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <relift/thread_name.h>
#if !defined(__wasi__)
#include <signal.h>
#endif
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <io.h>
#include <windows.h>
#define wav_seek _fseeki64
#define wav_tell _ftelli64
#else
#include <unistd.h>
#if defined(__linux__)
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif
#if !defined(__wasi__)
#include <sys/file.h>
#endif
#define wav_seek fseeko
#define wav_tell ftello
#endif
#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#elif !defined(_WIN32) && !defined(__wasi__)
#include <semaphore.h>
#endif

#define WAV_HEADER_BYTES 44u
#define WAV_QUEUE_BYTES (256u * 1024u)
#define WAV_FIRST_CHECKPOINT (32u * 1024u)
#define WAV_CHECKPOINT_GROWTH 8u
#define WAV_JOURNAL_SECONDS 60u
#define WAV_ID_BYTES 16u
#define WAV_ID_CHUNK_BYTES (8u + WAV_ID_BYTES)
#define WAV_JOURNAL_FIELDS 20u
#define WAV_JOURNAL_BYTES (WAV_JOURNAL_FIELDS + WAV_ID_BYTES)

static const uint8_t wav_id_chunk[8] = {'r', 'l', 'I', 'D', WAV_ID_BYTES};

struct rl_wav_record {
    rl_file_save stage;
    char *snapshot_path, *journal_path, *journal_tmp;
    uint32_t rate, channels, limit;
    uint64_t frames, published, committed, checkpoint_bytes;
    uint8_t generation[WAV_ID_BYTES];
    bool anchored;
#if defined(FICLONE)
    bool clone_unavailable;
#endif
#if defined(_WIN32)
    HANDLE lock;
#else
    int lock;
#endif
};

static char *sidecar(const char *path, const char *suffix)
{
    size_t a = strlen(path), b = strlen(suffix) + 1;
    if (a > SIZE_MAX - b) {
        errno = ENAMETOOLONG;
        return NULL;
    }
    char *s = malloc(a + b);
    if (s) {
        memcpy(s, path, a);
        memcpy(s + a, suffix, b);
    }
    return s;
}

#if defined(_WIN32)
static int record_win_error(DWORD error)
{
    switch (error) {
    case ERROR_FILE_NOT_FOUND: case ERROR_PATH_NOT_FOUND: return ENOENT;
    case ERROR_ACCESS_DENIED: return EACCES;
    case ERROR_LOCK_VIOLATION: case ERROR_SHARING_VIOLATION: return EBUSY;
    case ERROR_DISK_FULL: return ENOSPC;
    case ERROR_FILENAME_EXCED_RANGE: return ENAMETOOLONG;
    default: return EIO;
    }
}
#endif

static bool record_lock(rl_wav_record *record, const char *path)
{
#if defined(_WIN32)
    wchar_t *wide = rl_file_save_wide_path(path);
    HANDLE lock = wide ? CreateFileW(wide, GENERIC_READ | GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, FILE_FLAG_OPEN_REPARSE_POINT, NULL) : INVALID_HANDLE_VALUE;
    if (wide && lock == INVALID_HANDLE_VALUE)
        errno = record_win_error(GetLastError());
    free(wide);
    if (lock == INVALID_HANDLE_VALUE)
        return false;
    OVERLAPPED at = {0};
    if (!LockFileEx(lock, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 1, 0, &at)) {
        int error = record_win_error(GetLastError());
        CloseHandle(lock);
        errno = error;
        return false;
    }
    record->lock = lock;
#elif defined(__wasi__)
    (void)record;
    (void)path;
    errno = ENOTSUP;
    return false;
#else
    int lock = open(path, O_CREAT | O_RDWR | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK, 0600);
    if (lock < 0)
        return false;
    if (flock(lock, LOCK_EX | LOCK_NB) != 0) {
        int error = errno;
        close(lock);
        errno = error;
        return false;
    }
    record->lock = lock;
#endif
    return true;
}

static void record_unlock(rl_wav_record *record)
{
    int error = errno;
#if defined(_WIN32)
    CloseHandle(record->lock);
#else
    close(record->lock);
#endif
    errno = error;
}

static FILE *record_existing(const char *path, bool update)
{
#if defined(_WIN32)
    wchar_t *wide = rl_file_save_wide_path(path);
    if (!wide)
        return NULL;
    HANDLE handle = CreateFileW(wide, GENERIC_READ | (update ? GENERIC_WRITE : 0), FILE_SHARE_READ,
                                NULL, OPEN_EXISTING, FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    DWORD error = GetLastError();
    free(wide);
    if (handle == INVALID_HANDLE_VALUE) {
        errno = record_win_error(error);
        return NULL;
    }
    BY_HANDLE_FILE_INFORMATION info;
    if (!GetFileInformationByHandle(handle, &info) || GetFileType(handle) != FILE_TYPE_DISK ||
        (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
        (update && info.nNumberOfLinks != 1)) {
        CloseHandle(handle);
        errno = EINVAL;
        return NULL;
    }
    int fd = _open_osfhandle((intptr_t)handle, _O_BINARY | _O_NOINHERIT | (update ? _O_RDWR : _O_RDONLY));
    if (fd < 0) {
        int failure = errno;
        CloseHandle(handle);
        errno = failure;
        return NULL;
    }
    FILE *file = _fdopen(fd, update ? "r+b" : "rb");
    if (!file) {
        int failure = errno;
        _close(fd);
        errno = failure;
    }
    return file;
#elif defined(__wasi__)
    (void)path;
    (void)update;
    errno = ENOTSUP;
    return NULL;
#else
    int fd = open(path, (update ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return NULL;
    struct stat st;
    FILE *file = NULL;
    if (fstat(fd, &st) == 0) {
        if (S_ISREG(st.st_mode) && (!update || st.st_nlink == 1))
            file = fdopen(fd, update ? "r+b" : "rb");
        else
            errno = EINVAL;
    }
    if (!file) {
        int error = errno;
        close(fd);
        errno = error;
    }
    return file;
#endif
}

static void put_u32(uint8_t *p, uint32_t n)
{
    for (unsigned i = 0; i < 4; ++i)
        p[i] = (uint8_t)(n >> (8u * i));
}

static uint32_t get_u32(const uint8_t *p)
{
    uint32_t n = 0;
    for (unsigned i = 0; i < 4; ++i)
        n |= (uint32_t)p[i] << (8u * i);
    return n;
}

static uint32_t record_max_frames(uint32_t channels)
{
    uint32_t limit = rl_wav_max_frames(channels);
    if (!limit)
        return 0;
    uint32_t tagged = (UINT32_MAX - (WAV_HEADER_BYTES - 8u) - WAV_ID_CHUNK_BYTES) / (channels * 2u);
    return limit < tagged ? limit : tagged;
}

static rl_wav_result record_snapshot(rl_wav_record *record, bool allow_copy, bool tagged);

static rl_wav_result record_commit(rl_wav_record *record)
{
    if (record->committed == record->frames)
        return RL_WAV_OK;
    if (!rl_file_save_sync(record->stage.file))
        return RL_WAV_PCM_FAILED;
    if (!record->anchored) {
        rl_wav_result result = record_snapshot(record, true, true);
        if (result != RL_WAV_OK)
            return result;
    }
    rl_file_save mark;
    FILE *f = rl_file_save_begin_recoverable(&mark, record->journal_path, record->journal_tmp);
    if (!f)
        return RL_WAV_OPEN_FAILED;
    mark.quiet = true;
    uint8_t bytes[WAV_JOURNAL_BYTES] = "RLWAVPC2";
    put_u32(bytes + 8, record->rate);
    put_u32(bytes + 12, record->channels);
    put_u32(bytes + 16, (uint32_t)record->frames);
    memcpy(bytes + WAV_JOURNAL_FIELDS, record->generation, WAV_ID_BYTES);
    rl_file_save_result result = rl_file_save_end(&mark, fwrite(bytes, 1, sizeof bytes, f) == sizeof bytes);
    if (rl_file_save_complete(result)) {
        record->committed = record->frames;
        record->stage.retain_on_failure = true;
    }
    return result == RL_FILE_SAVE_COMMITTED ? RL_WAV_OK : RL_WAV_PUBLISH_FAILED;
}

static bool record_truncate(FILE *f, uint64_t bytes)
{
#if defined(_WIN32)
    errno_t error = _chsize_s(_fileno(f), bytes);
    if (error)
        errno = error;
    return error == 0;
#else
    int rc;
    do { rc = ftruncate(fileno(f), (off_t)bytes); } while (rc != 0 && errno == EINTR);
    return rc == 0;
#endif
}

static bool record_clear_journal(const rl_wav_record *record);

bool rl_wav_write(const char *path, uint32_t rate, uint32_t channels, const int16_t *pcm, size_t frames)
{
    uint32_t limit = rl_wav_max_frames(channels);
    if (!path || !*path || !limit || !rate || rate > UINT32_MAX / (channels * 2u) ||
        frames > limit || (frames && !pcm))
        return false;
    rl_file_save save;
#if defined(__wasi__)
    FILE *file = rl_file_save_begin(&save, path, NULL);
#else
#if defined(_WIN32)
    char utf8[4096 * 3];
    if (!rl_file_save_cli_path(utf8, sizeof utf8, path))
        return false;
    path = utf8;
#endif
    rl_wav_record record;
    char *lock = sidecar(path, ".relift-wav.lock");
    char *stage = sidecar(path, ".relift-wav.part");
    char *pcm_stage = sidecar(path, ".relift-pcm.part");
    record.journal_path = sidecar(path, ".relift-pcm.commit");
    record.journal_tmp = sidecar(path, ".relift-pcm.commit.part");
    bool locked = lock && stage && pcm_stage && record.journal_path && record.journal_tmp && record_lock(&record, lock);
    FILE *file = locked ? rl_file_save_begin_recoverable(&save, path, stage) : NULL;
#endif
    bool ok = false;
    if (file) {
        bool written = rl_wav_write_header(file, rate, channels, frames) &&
                       rl_wav_write_pcm(file, channels, pcm, frames);
        rl_file_save_result result = rl_file_save_end(&save, written);
        ok = rl_file_save_complete(result);
#if !defined(__wasi__)
        if (result == RL_FILE_SAVE_COMMITTED)
            ok = record_clear_journal(&record) && rl_file_save_clear_recoverable(pcm_stage);
#endif
    }
#if !defined(__wasi__)
    if (locked)
        record_unlock(&record);
    free(record.journal_path);
    free(record.journal_tmp);
    free(pcm_stage);
    free(stage);
    free(lock);
#endif
    return ok;
}

static rl_wav_result record_publish(rl_wav_record *record, rl_file_save *save, bool tagged)
{
    FILE *f = save->file;
    errno = 0;
    bool ok = true;
    if (tagged) {
        uint8_t chunk[WAV_ID_CHUNK_BYTES];
        memcpy(chunk, wav_id_chunk, sizeof wav_id_chunk);
        memcpy(chunk + sizeof wav_id_chunk, record->generation, WAV_ID_BYTES);
        ok = wav_seek(f, 0, SEEK_END) == 0 && fwrite(chunk, 1, sizeof chunk, f) == sizeof chunk;
    }
    ok = ok && wav_seek(f, 0, SEEK_SET) == 0 &&
         rl_wav_write_header_with_tail(f, record->rate, record->channels, record->frames,
                                       tagged ? WAV_ID_CHUNK_BYTES : 0) &&
         fflush(f) == 0 && !ferror(f);
    int error = errno;
    rl_file_save_result published = rl_file_save_end(save, ok);
    if (!ok) {
        errno = error ? error : EIO;
        return RL_WAV_HEADER_FAILED;
    }
    if (rl_file_save_complete(published)) {
        record->published = record->frames;
        record->anchored = tagged;
    }
    return published == RL_FILE_SAVE_COMMITTED ? RL_WAV_OK : RL_WAV_PUBLISH_FAILED;
}

static rl_wav_result record_snapshot(rl_wav_record *record, bool allow_copy, bool tagged)
{
#if defined(FICLONE)
    if (!allow_copy && record->clone_unavailable)
        return RL_WAV_OK;
#else
    if (!allow_copy)
        return RL_WAV_OK;
#endif
    rl_file_save snapshot;
    FILE *f = rl_file_save_begin_recoverable(&snapshot, record->stage.path, record->snapshot_path);
    if (!f)
        return RL_WAV_OPEN_FAILED;
    snapshot.quiet = true;
#if defined(FICLONE)
    if (record->frames && !record->clone_unavailable) {
        int rc;
        do { rc = ioctl(fileno(f), FICLONE, fileno(record->stage.file)); } while (rc != 0 && errno == EINTR);
        if (rc == 0)
            return record_publish(record, &snapshot, tagged);
        if (errno != EOPNOTSUPP && errno != ENOTTY && errno != EINVAL && errno != EXDEV && errno != ENOSYS &&
            errno != EACCES && errno != EPERM)
            goto failed;
        record->clone_unavailable = true;
        if (!allow_copy) {
            errno = 0;
            return rl_file_save_end(&snapshot, false) == RL_FILE_SAVE_CLEANUP_FAILED
                 ? RL_WAV_PUBLISH_FAILED : RL_WAV_OK;
        }
    }
#endif
    const uint8_t blank[WAV_HEADER_BYTES] = {0};
    if (fwrite(blank, 1, sizeof blank, f) != sizeof blank)
        goto failed;
    uint64_t left = record->frames * record->channels * 2u;
    if (left) {
        FILE *src = record->stage.file;
        if (wav_seek(src, WAV_HEADER_BYTES, SEEK_SET) != 0)
            goto failed;
        uint8_t bytes[32768];
        size_t frame_size = record->channels * 2u;
        uint8_t *copy = frame_size > sizeof bytes ? malloc(frame_size) : bytes;
        if (!copy)
            goto failed;
        size_t block = frame_size > sizeof bytes ? frame_size : sizeof bytes / frame_size * frame_size;
        while (left) {
            size_t n = left < block ? (size_t)left : block;
            if (fread(copy, 1, n, src) != n || fwrite(copy, frame_size, n / frame_size, f) != n / frame_size)
                break;
            left -= n;
        }
        if (copy != bytes)
            free(copy);
        if (left || wav_seek(src, 0, SEEK_END) != 0)
            goto failed;
    }
    return record_publish(record, &snapshot, tagged);
failed: {
    int error = errno;
    rl_file_save_end(&snapshot, false);
    errno = error ? error : EIO;
    return RL_WAV_PCM_FAILED;
}
}

static bool record_clear_journal(const rl_wav_record *record)
{
    return rl_file_save_clear_recoverable(record->journal_path) &&
           rl_file_save_clear_recoverable(record->journal_tmp);
}

static bool record_read_public(const char *path, bool *exists, bool *tagged, uint8_t generation[WAV_ID_BYTES])
{
    FILE *f = record_existing(path, false);
    if (!f)
        return errno == ENOENT;
    uint8_t h[WAV_HEADER_BYTES];
    bool ok = true;
    if (fread(h, 1, sizeof h, f) == sizeof h && memcmp(h, "RIFF", 4) == 0 &&
        memcmp(h + 8, "WAVE", 4) == 0) {
        int64_t length = wav_seek(f, 0, SEEK_END) == 0 ? wav_tell(f) : -1;
        ok = length >= 0;
        *exists = ok && (uint64_t)length == (uint64_t)get_u32(h + 4) + 8u;
        uint64_t tail = (uint64_t)get_u32(h + 40) + WAV_HEADER_BYTES;
        if (*exists && memcmp(h + 36, "data", 4) == 0 && (uint64_t)length == tail + WAV_ID_CHUNK_BYTES) {
            uint8_t chunk[WAV_ID_CHUNK_BYTES];
            ok = wav_seek(f, (int64_t)tail, SEEK_SET) == 0 && fread(chunk, 1, sizeof chunk, f) == sizeof chunk;
            if (ok && memcmp(chunk, wav_id_chunk, sizeof wav_id_chunk) == 0) {
                memcpy(generation, chunk + sizeof wav_id_chunk, WAV_ID_BYTES);
                *tagged = true;
            }
        }
    }
    ok = ok && !ferror(f);
    int error = errno;
    if (fclose(f) != 0)
        return false;
    if (!ok)
        errno = error ? error : EIO;
    return ok;
}

static bool record_recover(rl_wav_record *record, const char *path, const char *stage, bool *public_wav)
{
    bool tagged = false;
    uint8_t generation[WAV_ID_BYTES];
    if (!record_read_public(path, public_wav, &tagged, generation))
        return false;
    FILE *mark = record_existing(record->journal_path, false);
    if (!mark)
        return errno == ENOENT;
    uint8_t bytes[WAV_JOURNAL_BYTES];
    errno = 0;
    size_t count = fread(bytes, 1, sizeof bytes, mark);
    bool read = fgetc(mark) == EOF && !ferror(mark);
    int error = errno;
    if (fclose(mark) != 0 && read)
        return false;
    if (read && count == WAV_JOURNAL_FIELDS && memcmp(bytes, "RLWAVPCM", 8) == 0)
        return true;
    if (!read || count != sizeof bytes || memcmp(bytes, "RLWAVPC2", 8) != 0) {
        errno = error ? error : EINVAL;
        return false;
    }
    if (!tagged || memcmp(bytes + WAV_JOURNAL_FIELDS, generation, WAV_ID_BYTES) != 0)
        return true;
    uint32_t rate = get_u32(bytes + 8), channels = get_u32(bytes + 12), frames = get_u32(bytes + 16);
    uint32_t limit = record_max_frames(channels);
    if (!limit || !rate || rate > UINT32_MAX / (channels * 2u) || frames > limit) {
        errno = EINVAL;
        return false;
    }
    FILE *f = record_existing(stage, true);
    if (!f)
        return errno == ENOENT;
    errno = 0;
    uint64_t bytes_kept = WAV_HEADER_BYTES + (uint64_t)frames * channels * 2u;
    bool ready = setvbuf(f, NULL, _IONBF, 0) == 0 && wav_seek(f, 0, SEEK_END) == 0;
    int64_t length = ready ? wav_tell(f) : -1;
    if (length < 0 || (uint64_t)length < bytes_kept ||
        ((uint64_t)length > bytes_kept && !record_truncate(f, bytes_kept)) ||
        wav_seek(f, 0, SEEK_END) != 0 || !rl_file_save_resume_recoverable(&record->stage, path, stage, f)) {
        error = errno;
        fclose(f);
        errno = error ? error : EIO;
        return false;
    }
    record->rate = rate;
    record->channels = channels;
    record->limit = limit;
    record->frames = record->committed = frames;
    memcpy(record->generation, generation, WAV_ID_BYTES);
    record->anchored = true;
    record->stage.retain_on_failure = record->stage.quiet = true;
    return true;
}

rl_wav_record *rl_wav_record_open(const char *path, uint32_t rate, uint32_t channels, rl_wav_result *result)
{
    *result = RL_WAV_OPEN_FAILED;
    uint32_t limit = record_max_frames(channels);
    if (!path || !*path || !limit || !rate || rate > UINT32_MAX / (channels * 2u)) {
        errno = EINVAL;
        return NULL;
    }
    rl_wav_record *record = calloc(1, sizeof *record);
    if (!record)
        return NULL;
    char *stage = sidecar(path, ".relift-pcm.part");
    char *lock = sidecar(path, ".relift-wav.lock");
    record->snapshot_path = sidecar(path, ".relift-wav.part");
    record->journal_path = sidecar(path, ".relift-pcm.commit");
    record->journal_tmp = sidecar(path, ".relift-pcm.commit.part");
    if (!stage || !lock || !record->snapshot_path || !record->journal_path || !record->journal_tmp ||
        !record_lock(record, lock))
        goto failed;
    bool public_wav = false;
    if (!record_recover(record, path, stage, &public_wav))
        goto unlock;
    if (record->stage.file) {
        if (record->rate != rate || record->channels != channels || record->frames == record->limit) {
            *result = record_publish(record, &record->stage, false);
            if (*result == RL_WAV_OK) {
                if (!record_clear_journal(record))
                    *result = RL_WAV_PUBLISH_FAILED;
                else if (record->rate != rate || record->channels != channels) {
                    errno = EINVAL;
                    *result = RL_WAV_OPEN_FAILED;
                } else
                    *result = RL_WAV_LIMIT;
            }
            goto unlock;
        }
        *result = record_snapshot(record, true, true);
        if (*result != RL_WAV_OK) {
            rl_file_save_end(&record->stage, false);
            goto unlock;
        }
        record->checkpoint_bytes = record->frames * record->channels * 2u * WAV_CHECKPOINT_GROWTH;
    } else {
        if (!record_clear_journal(record))
            goto unlock;
        record->rate = rate;
        record->channels = channels;
        record->limit = limit;
        if (!rl_host_random(record->generation, sizeof record->generation)) {
            errno = EIO;
            goto unlock;
        }
        FILE *f = rl_file_save_begin_recoverable(&record->stage, path, stage);
        const uint8_t blank[WAV_HEADER_BYTES] = {0};
        if (!f)
            goto unlock;
        record->stage.quiet = true;
        errno = 0;
        if (setvbuf(f, NULL, _IONBF, 0) == 0 && fwrite(blank, 1, sizeof blank, f) == sizeof blank)
            *result = public_wav ? RL_WAV_OK : record_snapshot(record, true, false);
        if (*result != RL_WAV_OK) {
            int error = errno;
            rl_file_save_end(&record->stage, false);
            errno = error ? error : EIO;
            goto unlock;
        }
        record->checkpoint_bytes = WAV_FIRST_CHECKPOINT;
    }
    free(stage);
    free(lock);
    return record;
unlock:
    record_unlock(record);
failed: {
    int error = errno;
    free(stage);
    free(lock);
    free(record->snapshot_path);
    free(record->journal_path);
    free(record->journal_tmp);
    free(record);
    errno = error ? error : EIO;
    return NULL;
}
}

static rl_wav_result record_finish(rl_wav_record *record)
{
    if (!record->stage.file)
        return RL_WAV_OK;
    if (record->frames == record->published) {
        record->stage.retain_on_failure = false;
        if (rl_file_save_end(&record->stage, false) == RL_FILE_SAVE_CLEANUP_FAILED)
            return RL_WAV_PUBLISH_FAILED;
    } else {
        rl_wav_result result = record_publish(record, &record->stage, false);
        if (result != RL_WAV_OK)
            return result;
    }
    return record_clear_journal(record) ? RL_WAV_OK : RL_WAV_PUBLISH_FAILED;
}

static bool record_trim(rl_wav_record *record, uint32_t attempted)
{
    FILE *f = record->stage.file;
    clearerr(f);
    if (wav_seek(f, 0, SEEK_END) != 0)
        return false;
    int64_t end = wav_tell(f);
    uint64_t frame_size = record->channels * 2u;
    if (end < WAV_HEADER_BYTES)
        return false;
    uint64_t whole = ((uint64_t)end - WAV_HEADER_BYTES) / frame_size;
    if (whole < record->frames || whole > record->frames + attempted)
        return false;
    uint64_t trimmed = WAV_HEADER_BYTES + whole * frame_size;
    if (trimmed != (uint64_t)end && !record_truncate(f, trimmed))
        return false;
    record->frames = whole;
    return true;
}

rl_wav_result rl_wav_record_append(rl_wav_record *record, const int16_t *pcm, uint32_t frames)
{
    FILE *f = record->stage.file;
    if (!f) {
        errno = EIO;
        return RL_WAV_PCM_FAILED;
    }
    uint64_t room = record->limit - record->frames;
    uint32_t left = frames < room ? frames : (uint32_t)room;
    while (left) {
        uint64_t until = (uint64_t)record->rate * WAV_JOURNAL_SECONDS - (record->frames - record->committed);
        uint32_t count = left < until ? left : (uint32_t)until;
        errno = 0;
        if (!rl_wav_write_pcm(f, record->channels, pcm, count) || fflush(f) != 0 || ferror(f)) {
            int error = errno;
            if (record_trim(record, count))
                (void)record_finish(record);
            else
                rl_file_save_end(&record->stage, false);
            errno = error ? error : EIO;
            return RL_WAV_PCM_FAILED;
        }
        record->frames += count;
        if (record->frames == record->limit) {
            rl_wav_result result = record_finish(record);
            return result == RL_WAV_OK ? RL_WAV_LIMIT : result;
        }
        if (count == until) {
            rl_wav_result result = record_commit(record);
            if (result == RL_WAV_OK && record->published != record->frames)
                result = record_snapshot(record, false, true);
            if (result != RL_WAV_OK) {
                rl_file_save_end(&record->stage, false);
                return result;
            }
        }
        left -= count;
        if (left)
            pcm += (size_t)count * record->channels;
    }
    return RL_WAV_OK;
}

static rl_wav_result record_checkpoint(rl_wav_record *record, uint64_t reserve)
{
    uint64_t bytes = record->frames * record->channels * 2u;
    bool publish = bytes >= record->checkpoint_bytes;
    if (!publish && record->frames - record->committed + reserve < (uint64_t)record->rate * WAV_JOURNAL_SECONDS)
        return RL_WAV_OK;
    rl_wav_result result = record_commit(record);
    if (result == RL_WAV_OK && record->published != record->frames)
        result = record_snapshot(record, publish, true);
    if (result != RL_WAV_OK)
        rl_file_save_end(&record->stage, false);
    else if (publish)
        record->checkpoint_bytes = bytes * WAV_CHECKPOINT_GROWTH;
    return result;
}

rl_wav_result rl_wav_record_checkpoint(rl_wav_record *record)
{
    return record_checkpoint(record, 0);
}

static rl_wav_result record_close(rl_wav_record *record, uint64_t *retained)
{
    rl_wav_result result = record_finish(record);
    int error = errno;
    if (retained)
        *retained = record->published > record->committed ? record->published : record->committed;
    record_unlock(record);
    free(record->snapshot_path);
    free(record->journal_path);
    free(record->journal_tmp);
    free(record);
    errno = error;
    return result;
}

rl_wav_result rl_wav_record_close(rl_wav_record *record)
{
    return record_close(record, NULL);
}

#if !defined(__wasi__)
struct rl_wav_worker {
    pthread_t thread;
#if defined(_WIN32)
    HANDLE wake;
#elif defined(__APPLE__)
    dispatch_semaphore_t wake;
#else
    sem_t wake;
#endif
    char *path;
    uint32_t rate, channels, index, capacity;
    _Atomic uint32_t read, write, committed;
    _Atomic bool pending, stop, failed;
    uint64_t dropped;
    uint32_t retained;
    int16_t queue[];
};

static bool wake_init(rl_wav_worker *worker)
{
#if defined(_WIN32)
    worker->wake = CreateSemaphoreW(NULL, 0, 1, NULL);
    if (!worker->wake)
        errno = record_win_error(GetLastError());
    return worker->wake != NULL;
#elif defined(__APPLE__)
    worker->wake = dispatch_semaphore_create(0);
    if (!worker->wake)
        errno = ENOMEM;
    return worker->wake != NULL;
#else
    return sem_init(&worker->wake, 0, 0) == 0;
#endif
}

static void wake_free(rl_wav_worker *worker)
{
#if defined(_WIN32)
    CloseHandle(worker->wake);
#elif defined(__APPLE__)
    dispatch_release(worker->wake);
#else
    sem_destroy(&worker->wake);
#endif
}

static void notify(rl_wav_worker *worker)
{
    if (atomic_exchange_explicit(&worker->pending, true, memory_order_acq_rel))
        return;
#if defined(_WIN32)
    ReleaseSemaphore(worker->wake, 1, NULL);
#elif defined(__APPLE__)
    dispatch_semaphore_signal(worker->wake);
#else
    sem_post(&worker->wake);
#endif
}

static void await_work(rl_wav_worker *worker)
{
#if defined(_WIN32)
    WaitForSingleObject(worker->wake, INFINITE);
#elif defined(__APPLE__)
    dispatch_semaphore_wait(worker->wake, DISPATCH_TIME_FOREVER);
#else
    while (sem_wait(&worker->wake) != 0 && errno == EINTR) {}
#endif
    atomic_exchange_explicit(&worker->pending, false, memory_order_acq_rel);
}

static void record_log(const rl_wav_worker *worker, rl_wav_result result, int error)
{
    static const char *const messages[] = {
        [RL_WAV_LIMIT] = "reached WAV RIFF size limit; recording stopped",
        [RL_WAV_OPEN_FAILED] = "cannot open WAV recording or its staging files",
        [RL_WAV_PCM_FAILED] = "failed to write WAV samples; recording stopped",
        [RL_WAV_HEADER_FAILED] = "failed to refresh WAV header; recording stopped",
        [RL_WAV_PUBLISH_FAILED] = "failed to publish WAV recording",
    };
    if (result == RL_WAV_LIMIT)
        rl_log(RL_LOG_WARN, "audio", "stream %u: %s: %s", worker->index, worker->path, messages[result]);
    else if (result != RL_WAV_OK)
        rl_log(RL_LOG_WARN, "audio", "stream %u: %s: %s: %s", worker->index, worker->path,
               messages[result], strerror(error ? error : EIO));
}

static void *record_main(void *arg)
{
    rl_wav_worker *worker = arg;
    rl_thread_number("rl-wav", worker->index);
#if defined(SIGXFSZ)
    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGXFSZ);
    pthread_sigmask(SIG_BLOCK, &mask, NULL);
#endif
    rl_wav_result result;
    rl_wav_record *record = rl_wav_record_open(worker->path, worker->rate, worker->channels, &result);
    if (record)
        rl_log(RL_LOG_INFO, "audio", "stream %u: recording to %s", worker->index, worker->path);
    uint64_t recovered = record ? record->committed : 0;
    uint64_t budget = (uint64_t)worker->rate * WAV_JOURNAL_SECONDS;
    /** @brief Start the journal commit one queue ahead of the crash limit, at most halfway early for low rates. */
    uint64_t reserve = worker->capacity < budget / 2 ? worker->capacity : budget / 2;
    uint32_t read_at = 0;
    while (result == RL_WAV_OK) {
        bool stop = atomic_load_explicit(&worker->stop, memory_order_acquire);
        uint32_t available = atomic_load_explicit(&worker->write, memory_order_acquire) - read_at;
        if (!available) {
            if (stop)
                break;
            await_work(worker);
            continue;
        }
        uint32_t at = read_at & (worker->capacity - 1);
        uint32_t count = worker->capacity - at;
        if (count > available)
            count = available;
        uint64_t before_commit = record->committed;
        result = rl_wav_record_append(record, worker->queue + (size_t)at * worker->channels, count);
        read_at += count;
        atomic_store_explicit(&worker->read, read_at, memory_order_release);
        if (!stop && result == RL_WAV_OK)
            result = record_checkpoint(record, reserve);
        if (result == RL_WAV_OK && record->committed != before_commit)
            atomic_store_explicit(&worker->committed, (uint32_t)(record->committed - recovered), memory_order_release);
    }
    int error = errno;
    atomic_store_explicit(&worker->failed, true, memory_order_relaxed);
    if (record) {
        uint64_t retained;
        rl_wav_result closed = record_close(record, &retained);
        worker->retained = (uint32_t)(retained - recovered);
        if (result == RL_WAV_OK) {
            result = closed;
            error = errno;
        }
    }
    record_log(worker, result, error);
    return NULL;
}

rl_wav_worker *rl_wav_worker_start(const char *path, uint32_t rate, uint32_t channels, uint32_t index)
{
    if (!rl_wav_max_frames(channels)) {
        errno = EINVAL;
        return NULL;
    }
    uint32_t capacity = 1;
    while (capacity <= WAV_QUEUE_BYTES / (4u * channels))
        capacity *= 2;
    rl_wav_worker *worker = calloc(1, sizeof *worker + (size_t)capacity * channels * 2u);
    if (!worker)
        return NULL;
    worker->rate = rate;
    worker->channels = channels;
    worker->index = index;
    worker->capacity = capacity;
    atomic_init(&worker->read, 0);
    atomic_init(&worker->write, 0);
    atomic_init(&worker->committed, 0);
    atomic_init(&worker->pending, false);
    atomic_init(&worker->stop, false);
    atomic_init(&worker->failed, false);
    size_t path_cap = strlen(path) + 12;
#if defined(_WIN32)
    path_cap *= 3;
#endif
    worker->path = malloc(path_cap);
    if (!worker->path)
        goto failed;
    errno = 0;
    if (!rl_file_save_cli_path(worker->path, path_cap, path) || !wake_init(worker))
        goto failed;
    int create_error = pthread_create(&worker->thread, NULL, record_main, worker);
    if (!create_error)
        return worker;
    wake_free(worker);
    errno = create_error;
failed: {
    int error = errno;
    free(worker->path);
    free(worker);
    errno = error ? error : EINVAL;
    return NULL;
}
}

void rl_wav_worker_queue(rl_wav_worker *worker, const int16_t *pcm, uint32_t frames)
{
    if (atomic_load_explicit(&worker->failed, memory_order_relaxed)) {
        worker->dropped += frames;
        return;
    }
    uint32_t write_at = atomic_load_explicit(&worker->write, memory_order_relaxed);
    uint32_t queued = write_at - atomic_load_explicit(&worker->read, memory_order_acquire);
    uint32_t count = worker->capacity - queued;
    uint32_t uncommitted = write_at - atomic_load_explicit(&worker->committed, memory_order_acquire);
    uint64_t budget_left = (uint64_t)worker->rate * WAV_JOURNAL_SECONDS - uncommitted;
    if (count > budget_left)
        count = (uint32_t)budget_left;
    if (count > frames)
        count = frames;
    worker->dropped += frames - count;
    if (!count)
        return;
    uint32_t at = write_at & (worker->capacity - 1);
    uint32_t first = worker->capacity - at;
    if (first > count)
        first = count;
    size_t stride = worker->channels;
    memcpy(worker->queue + at * stride, pcm, first * stride * 2u);
    if (first < count)
        memcpy(worker->queue, pcm + first * stride, (count - first) * stride * 2u);
    atomic_store_explicit(&worker->write, write_at + count, memory_order_release);
    notify(worker);
}

void rl_wav_worker_stop(rl_wav_worker *worker)
{
    atomic_store_explicit(&worker->stop, true, memory_order_release);
    notify(worker);
    pthread_join(worker->thread, NULL);
    uint32_t accepted = atomic_load_explicit(&worker->write, memory_order_relaxed);
    worker->dropped += accepted - worker->retained;
    if (worker->dropped)
        rl_log(RL_LOG_WARN, "audio", "stream %u: WAV queue dropped %llu recording frames", worker->index,
               (unsigned long long)worker->dropped);
    wake_free(worker);
    free(worker->path);
    free(worker);
}
#else
rl_wav_worker *rl_wav_worker_start(const char *path, uint32_t rate, uint32_t channels, uint32_t index)
{
    (void)path;
    (void)rate;
    (void)channels;
    (void)index;
    errno = ENOTSUP;
    return NULL;
}
void rl_wav_worker_queue(rl_wav_worker *worker, const int16_t *pcm, uint32_t frames)
{
    (void)worker;
    (void)pcm;
    (void)frames;
}
void rl_wav_worker_stop(rl_wav_worker *worker) { (void)worker; }
#endif
