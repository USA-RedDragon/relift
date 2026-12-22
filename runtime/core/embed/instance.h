/* Private to an embedded product's descriptor translation unit. No default
 * descriptor, signal handlers, thread binding, process exit or global VM. */
#include <errno.h>
#include <fenv.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#else
#include <pthread.h>
#endif
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define PUBLIC __attribute__((visibility("default")))
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
enum { SUCCESS, ARGUMENT, IMPORT, MEMORY, GUEST, BUSY, RESOURCE, THREAD_EXIT };
#ifdef EMBED_SYSV
enum { STACK = 8 * 1024 * 1024 };
#else
enum { STACK = 262144 };
#endif
enum { MAX_THREADS = 16, SPACE = 65536, GATE_BASE = 4096 };
#define TLS_STRIDE_FOR(n) (((n) + 16 + SPACE - 1) & ~(uint64_t)(SPACE - 1))
#define TLS_STRIDE TLS_STRIDE_FOR(sizeof tls_template - 1)
#ifndef EMBED_FRAME
typedef int (*embed_callback)(void *, uint64_t, uint64_t *);
#else
typedef int (*embed_callback)(void *, const char *, EMBED_FRAME *, uint64_t *);
#endif
typedef struct {
    uint64_t lo, hi;
    int writable, executable;
    size_t size;
    const uint8_t *data;
} embed_segment;

typedef struct {
    const embed_segment *regions;
    size_t count;
    uint8_t *mem;
    uint64_t end;
    rl_fn *table;
    uint64_t slots;
    embed_callback *callbacks;
    void *user;
    void (*fault)(void *, int, uint64_t, const char *);
    uint64_t heap_lo, heap_top, heap_hi;
    struct embed_heap_block *heap_blocks, **heap_index, *bins[32];
    size_t heap_count, heap_capacity;
    struct embed_vk *vk;
#ifdef EMBED_WIN64
    void (*touch_heap)(struct embed_vk *, uint8_t *, uint64_t, size_t);
    uint64_t mapped_lo, mapped_hi;
    int drive_c; /* descriptor + 1; zero means no drive mapped */
    int trust_fd;
    struct win_crypto_slot {
        const void *record;
        uint64_t context, store;
        unsigned kind, cert;
    } crypto[64];
    struct win_mutex {
        char name[260];
        uint32_t owner, depth, refs;
    } mutexes[64], *mutex_handles[128];
    struct win_file {
        int fd;
        void *search;
        char pattern[256];
    } files[64];
    struct win_heap {
        int live;
        uint64_t maximum, used;
        struct win_block {
            uint64_t addr, size;
            struct win_block *next;
        } *blocks;
    } heaps[32];
    struct win_worker {
        pthread_t thread;
        pthread_mutex_t start;
        void *owner;
        uint64_t pc, arg, result;
        uint32_t id;
        int run, status, closed;
    } workers[MAX_THREADS];
    unsigned nworkers;
    void *loading;
    uint64_t pointer_cookie;
    uint64_t command_line[2];
    uint64_t tls_used, tls_values[MAX_THREADS][64];
    uint64_t fls_callbacks[128], fls_values[MAX_THREADS][128];
    unsigned char fls_used[128];
#endif
#ifdef EMBED_SYSV
    uint64_t module_name, caller_name;
    struct sysv_exit *exits;
    struct sysv_var {
        uint64_t addr, size;
        struct sysv_var *next;
    } *env;
#endif
} embed_image;

typedef struct {
    int error;
    fenv_t fp;
} embed_host;

static embed_host save_host(void)
{
    embed_host host = {.error = errno};
    fegetenv(&host.fp);
    return host;
}

static void restore_host(const embed_host *host)
{
    fesetenv(&host->fp);
    errno = host->error;
}

struct rl_thread {
    embed_host caller;
    embed_image *image;
    uint64_t stack, scratch, tp, tls_size;
#ifdef EMBED_WIN64
    struct win_exception *exception;
#endif
    size_t length;
    uint32_t exit_code;
};

static int contains(uint64_t lo, uint64_t hi, uint64_t addr, size_t size)
{
    return addr >= lo && addr < hi && size <= hi - addr;
}

static int map_image(embed_image *im, const embed_segment *regions, size_t count, size_t extra,
                     const rl_unit *const *units, size_t n, const uint8_t *id, size_t context, unsigned shift)
{
    im->regions = regions;
    im->count = count;
    im->end = (regions[count - 1].hi + SPACE - 1) & ~(uint64_t)(SPACE - 1);
#ifdef RL_EMBED_CODE
    im->slots = EMBED_CODE_SLOTS;
#else
    uint64_t code_end = SPACE;
    for (size_t i = 0; i < count; ++i)
        if (regions[i].executable && regions[i].hi > code_end)
            code_end = regions[i].hi;
    im->slots = (code_end + ((1u << shift) - 1)) >> shift;
#endif
    im->table = calloc(im->slots, sizeof(rl_fn));
    im->mem = calloc(1, im->end + extra);
    if (!im->table || !im->mem)
        return RESOURCE;
    for (size_t i = 0; i < count; ++i) {
        const embed_segment *s = &regions[i];
        if (s->lo >= s->hi || s->hi > im->end || s->size > s->hi - s->lo || (i && regions[i - 1].hi > s->lo))
            return GUEST;
        memcpy(im->mem + s->lo, s->data, s->size);
    }
    for (size_t i = 0; i < n; ++i) {
        const rl_unit *u = units[i];
        if (u->abi_version != RL_ABI_VERSION || u->ctx_size != context || memcmp(id, u->image_id, RL_IMAGE_ID_BYTES))
            return GUEST;
        for (unsigned j = 0; j < u->fn_count; ++j) {
            const rl_fn_entry *f = &u->fns[j];
            uint64_t pc = f->guest_addr;
#ifdef RL_EMBED_CODE
            size_t slot = embed_code_index(pc);
#else
            size_t slot = pc >> shift;
            if ((slot << shift) != pc)
                return GUEST;
#endif
            size_t k = 0;
            while (k < count && !(regions[k].executable && contains(regions[k].lo, regions[k].hi, pc, 1u << shift)))
                ++k;
            if (k == count || slot >= im->slots || im->table[slot] || !f->fn || (f->flags & RL_FN_RANGE))
                return GUEST;
            im->table[slot] = f->fn;
        }
    }
    return SUCCESS;
}
