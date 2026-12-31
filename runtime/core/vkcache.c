/** @file vkcache.c
 * @brief Process-lifetime pipeline cache of the shared Vulkan device.
 */
#include "core.h"
#include "data_sha256.h"
#include "driver_cache.h"
#include "vkdev.h"

#include <relift/finish.h>
#include <relift/settings.h>

#if !defined(_WIN32) && !defined(__wasi__)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { CACHE_LIMIT = 256 * 1024 * 1024, CACHE_HEADER = 32, CACHE_CREATE_INFO = 17 };

typedef struct cache_info {
    uint32_t type;
    const void *next;
    uint32_t flags;
    size_t bytes;
    const void *data;
} cache_info;

typedef rlvk_result(RLVK_CALL *create_fn)(rlvk_handle, const cache_info *, const void *, rlvk_handle *);
typedef rlvk_result(RLVK_CALL *query_fn)(rlvk_handle, rlvk_handle, size_t *, void *);
typedef rlvk_result(RLVK_CALL *compute_fn)(rlvk_handle, rlvk_handle, uint32_t, const rlvk_compute_pipeline_create_info *,
                                           const void *, rlvk_handle *);

static struct {
    const rlvk_dev *dev;
    compute_fn compute;
    query_fn query;
    char path[4096];
    uint32_t identity[4];
    uint8_t header[CACHE_HEADER];
    char digest[65];
    uint8_t key[32];
    uint64_t checkpoint, generation, saved;
    pthread_t worker;
    bool running, queued, stopping, disabled;
#if !defined(_WIN32) && !defined(__wasi__)
    pid_t owner;
#endif
} cache;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t wake = PTHREAD_COND_INITIALIZER;

/** @brief A fork child inherits the lock and exit handlers but not the writer. */
static bool owner(void)
{
#if !defined(_WIN32) && !defined(__wasi__)
    return cache.owner == getpid();
#else
    return true;
#endif
}

static bool cache_path(void)
{
    char base[4096], key[65];
    const char *dir = getenv("RELIFT_PIPELINE_CACHE");
    bool custom = dir && *dir;
    if (!custom) {
        if (!rl_settings_local_user_dir(base, sizeof base, "relift"))
            return false;
        dir = base;
    }
    const char *game = rl_driver_cache_game();
    if (!game)
        game = rl_settings_app();
    if (!game)
        game = "shared";
    rl_data_sha256_state sha;
    rl_data_sha256_init(&sha);
    rl_data_sha256_add(&sha, (const uint8_t *)cache.identity, sizeof cache.identity);
    rl_data_sha256_add(&sha, cache.header, sizeof cache.header);
    rl_data_sha256_add(&sha, (const uint8_t *)game, strlen(game));
    rl_data_sha256_final(&sha, cache.key);
    for (size_t i = 0; i < sizeof cache.key; i++)
        snprintf(key + 2 * i, 3, "%02x", (unsigned)cache.key[i]);
    int n = snprintf(cache.path, sizeof cache.path, "%s%s/vk-%s.bin", dir, custom ? "" : "/pipeline-cache", key);
    return n > 0 && (size_t)n < sizeof cache.path;
}

static void checksum(const void *data, size_t bytes, char out[65])
{
    rl_data_sha256_state sha;
    uint8_t digest[32];
    rl_data_sha256_init(&sha);
    rl_data_sha256_add(&sha, cache.key, sizeof cache.key);
    rl_data_sha256_add(&sha, data, bytes);
    rl_data_sha256_final(&sha, digest);
    for (size_t i = 0; i < sizeof digest; i++)
        snprintf(out + 2 * i, 3, "%02x", (unsigned)digest[i]);
}

static void *load(size_t *bytes)
{
#if defined(_WIN32) || defined(__wasi__)
    FILE *f = rl_file_save_open(cache.path);
    if (!f)
        return NULL;
#else
    int fd = open(cache.path, O_RDONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
    if (fd < 0)
        return NULL;
    struct stat st;
    FILE *f = NULL;
    if (!fstat(fd, &st) && S_ISREG(st.st_mode))
        f = fdopen(fd, "rb");
    if (!f) {
        close(fd);
        return NULL;
    }
#endif
    uint32_t identity[4];
    char expected[64], digest[65];
    void *data = NULL;
    if (fread(identity, 1, sizeof identity, f) == sizeof identity && !memcmp(identity, cache.identity, sizeof identity) &&
        fread(expected, 1, sizeof expected, f) == sizeof expected && !fseek(f, 0, SEEK_END)) {
        long end = ftell(f);
        long prefix = sizeof identity + sizeof expected;
        if (end >= prefix + CACHE_HEADER && end <= prefix + CACHE_LIMIT && !fseek(f, prefix, SEEK_SET)) {
            size_t n = (size_t)(end - prefix);
            data = malloc(n);
            if (data && fread(data, 1, n, f) == n && fgetc(f) == EOF && !ferror(f) &&
                !memcmp(data, cache.header, CACHE_HEADER)) {
                checksum(data, n, digest);
                if (!memcmp(digest, expected, sizeof expected)) {
                    memcpy(cache.digest, digest, sizeof digest);
                    *bytes = n;
                    fclose(f);
                    return data;
                }
            }
        }
    }
    fclose(f);
    free(data);
    return NULL;
}

typedef enum { SNAPSHOT_DONE, SNAPSHOT_RETRY, SNAPSHOT_DISABLE } snapshot_result;

static snapshot_result save(void)
{
    const rlvk_dev *d = cache.dev;
    size_t n = 0;
    if (rl_vkdev_lost() || rl_vkdev_result(cache.query(d->device, d->pipeline_cache, &n, NULL)))
        return SNAPSHOT_RETRY;
    if (n < CACHE_HEADER || n > CACHE_LIMIT) {
        rl_log(RL_LOG_INFO, "vulkan", "Vulkan pipeline cache size refused (%zu bytes); not saved", n);
        return SNAPSHOT_DISABLE;
    }
    size_t capacity = n;
    void *data = malloc(n);
    if (!data)
        return SNAPSHOT_RETRY;
    snapshot_result outcome = SNAPSHOT_RETRY;
    rlvk_result result = rl_vkdev_result(cache.query(d->device, d->pipeline_cache, &n, data));
    if (!result && n < CACHE_HEADER) {
        rl_log(RL_LOG_INFO, "vulkan", "short Vulkan pipeline cache (%zu of %zu bytes); not saved", n, capacity);
        outcome = SNAPSHOT_DISABLE;
    } else if (!result && n <= capacity && !memcmp(data, cache.header, CACHE_HEADER)) {
        char digest[65];
        checksum(data, n, digest);
        bool ok = !strcmp(cache.digest, digest);
        if (!ok) {
            rl_file_save txn;
            FILE *f = rl_file_save_begin_mkdirs(&txn, cache.path);
            if (f) {
                bool wrote = fwrite(cache.identity, 1, sizeof cache.identity, f) == sizeof cache.identity &&
                             fwrite(digest, 1, 64, f) == 64 && fwrite(data, 1, n, f) == n;
                ok = rl_file_save_complete(rl_file_save_end(&txn, wrote));
                if (ok)
                    memcpy(cache.digest, digest, sizeof digest);
            }
        }
        outcome = ok ? SNAPSHOT_DONE : SNAPSHOT_DISABLE;
    }
    free(data);
    return outcome;
}

/** @brief One snapshot at a time. The default Vulkan cache is internally synchronized.
 * A later creation can advance generation during either query or the file transaction.
 */
static void *writer(void *unused)
{
    (void)unused;
    pthread_mutex_lock(&lock);
    for (;;) {
        while (!cache.queued && !cache.stopping)
            pthread_cond_wait(&wake, &lock);
        bool last = cache.stopping;
        uint64_t generation = cache.generation;
        cache.queued = false;
        if (generation != cache.saved) {
            pthread_mutex_unlock(&lock);
            snapshot_result outcome = save();
            pthread_mutex_lock(&lock);
            if (outcome == SNAPSHOT_DISABLE) {
                cache.disabled = true;
                break;
            }
            if (outcome == SNAPSHOT_DONE)
                cache.saved = generation;
        }
        if (last)
            break;
    }
    pthread_mutex_unlock(&lock);
    return NULL;
}

/** @brief Drain before the process-wide device and its loader go away. */
static void drain(void)
{
    if (!owner())
        return;
    pthread_mutex_lock(&lock);
    if (!cache.stopping) {
        cache.stopping = true;
        if (cache.running) {
            pthread_cond_signal(&wake);
            pthread_mutex_unlock(&lock);
            pthread_join(cache.worker, NULL);
            pthread_mutex_lock(&lock);
            cache.running = false;
            pthread_cond_broadcast(&wake);
        }
    }
    while (cache.running)
        pthread_cond_wait(&wake, &lock);
    pthread_mutex_unlock(&lock);
}

void rl_vkdev_cache_updated(void)
{
    if (!owner())
        return;
    pthread_mutex_lock(&lock);
    if (cache.running && !cache.stopping && !cache.disabled) {
        uint64_t now = rl_clock_ns();
        if (!cache.generation || now - cache.checkpoint >= UINT64_C(5000000000)) {
            cache.queued = true;
            cache.checkpoint = now;
            pthread_cond_signal(&wake);
        }
        cache.generation++;
    }
    pthread_mutex_unlock(&lock);
}

static rlvk_result RLVK_CALL compute(rlvk_handle dev, rlvk_handle supplied, uint32_t count,
                                     const rlvk_compute_pipeline_create_info *info, const void *alloc, rlvk_handle *out)
{
    if (supplied || dev != cache.dev->device || !owner())
        return cache.compute(dev, supplied, count, info, alloc, out);
    rlvk_result result = cache.compute(dev, cache.dev->pipeline_cache, count, info, alloc, out);
    if (!result)
        rl_vkdev_cache_updated();
    return result;
}

void rl_vkdev_cache_init(rlvk_dev *d, uint32_t vendor, uint32_t device, uint32_t driver, const uint8_t uuid[16])
{
    create_fn create = (create_fn)d->vkGetDeviceProcAddr(d->device, "vkCreatePipelineCache");
    cache.query = (query_fn)d->vkGetDeviceProcAddr(d->device, "vkGetPipelineCacheData");
    memcpy(cache.identity, "RLVKC002", 8);
    cache.identity[2] = driver;
    cache.identity[3] = sizeof(void *);
    uint32_t prefix[4] = { CACHE_HEADER, 1, vendor, device };
    memcpy(cache.header, prefix, sizeof prefix);
    memcpy(cache.header + sizeof prefix, uuid, 16);
    if (!create || !cache.query || !cache_path())
        return;
    cache_info info = { .type = CACHE_CREATE_INFO };
    void *data = load(&info.bytes);
    info.data = data;
    rlvk_handle handle = 0;
    rlvk_result result = rl_vkdev_result(create(d->device, &info, NULL, &handle));
    free(data);
    if (result && info.bytes && !rl_vkdev_lost()) {
        cache.digest[0] = 0;
        info = (cache_info){ .type = CACHE_CREATE_INFO };
        result = rl_vkdev_result(create(d->device, &info, NULL, &handle));
    }
    if (result || !handle)
        return;
    if (info.bytes)
        rl_log(RL_LOG_INFO, "vulkan", "restored Vulkan pipeline cache (%zu bytes)", info.bytes);
#if !defined(_WIN32) && !defined(__wasi__)
    cache.owner = getpid();
#endif
    cache.dev = d;
    cache.compute = d->vkCreateComputePipelines;
    d->pipeline_cache = handle;
    d->vkCreateComputePipelines = compute;
    pthread_mutex_lock(&lock);
    if (!cache.stopping && !atexit(drain) && rl_at_runtime_finish(drain))
        cache.running = !pthread_create(&cache.worker, NULL, writer, NULL);
    pthread_mutex_unlock(&lock);
}
