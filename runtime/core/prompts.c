/**
 * @file prompts.c
 * @brief Button prompts: picks each place's drawing by the family and inputs in use and writes the files a guest
 * serves (relift/prompts.h).
 */
#include <relift/input.h>
#include <relift/override.h>
#include <relift/ports.h>
#include <relift/prompts.h>

#include "core.h"

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#else
#define MKDIR(p) mkdir((p), 0755)
#endif

typedef struct {
    uint32_t offset, len;
    const uint8_t *bytes;
} p_run;

typedef struct {
    uint8_t family, ninputs;
    const uint8_t *inputs;
    uint32_t code;
    uint32_t nruns;
    p_run *runs;
    /** @brief Runs for a loaded copy of the file (content offsets). */
    uint32_t nlive;
    p_run *live;
} p_variant;

typedef struct {
    char port[32];
    uint8_t ncontrols;
    char control[8][48];
    int8_t half[8];
    uint32_t code, own;
    uint32_t nvariants;
    p_variant *variants;
    int chosen;
    /** @brief The variant the file was served with last, and the one a loaded copy shows now (-1 the game's own). */
    int served, shown;
} p_slot;

typedef struct {
    char path[512], made[256];
    uint64_t size;
    uint32_t nslots;
    p_slot *slots;
    uint8_t *base;
    uint32_t nanchors, nsamples;
    const uint8_t *anchors;
    p_run *samples;
    /** @brief A loaded copy: the guest range it lies in and where its content begins; base 0 when none is known. */
    uint64_t lo, hi, at;
} p_file;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8_t *g_overlay;
static size_t g_overlay_len;
static p_file *g_files;
static size_t g_nfiles;
static char g_made[1024];
static char g_dir[1024];
static bool g_loaded;
static uint32_t g_family_serial = UINT32_MAX;
static uint32_t g_ports_serial = UINT32_MAX;
/** @brief g_serial when the served files were last written. */
static uint32_t g_written;
/** @brief Held for writing while a served file is rewritten; readers of the served files hold it (rl_prompts_read_lock). */
static pthread_rwlock_t g_serve = PTHREAD_RWLOCK_INITIALIZER;
/** @brief Grows each time a slot's chosen variant changes (rl_prompts_serial). */
static uint32_t g_serial;

typedef struct {
    const uint8_t *b;
    size_t n, at;
    bool bad;
} rd;

static const uint8_t *take(rd *r, size_t n)
{
    if (r->bad || n > r->n - r->at) {
        r->bad = true;
        return NULL;
    }
    const uint8_t *p = r->b + r->at;
    r->at += n;
    return p;
}
static uint32_t u8_(rd *r)
{
    const uint8_t *p = take(r, 1);
    return p ? p[0] : 0;
}
static uint32_t u16_(rd *r)
{
    const uint8_t *p = take(r, 2);
    return p ? (uint32_t)(p[0] | p[1] << 8) : 0;
}
static uint32_t u32_(rd *r)
{
    const uint8_t *p = take(r, 4);
    return p ? (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24 : 0;
}
static void str_(rd *r, char *out, size_t cap)
{
    uint32_t n = u16_(r);
    const uint8_t *p = take(r, n);
    if (!p || n >= cap) {
        r->bad = true;
        if (cap)
            out[0] = 0;
        return;
    }
    memcpy(out, p, n);
    out[n] = 0;
}

/** @brief A u32 count then that many runs (offset, length, bytes), each within limit; false when malformed. */
static bool read_runs(rd *r, uint32_t *n, p_run **out, uint64_t limit)
{
    *n = u32_(r);
    if (r->bad || *n > 1u << 20)
        return false;
    *out = calloc(*n ? *n : 1, sizeof **out);
    if (!*out)
        return false;
    for (uint32_t k = 0; k < *n && !r->bad; k++) {
        (*out)[k].offset = u32_(r);
        (*out)[k].len = u32_(r);
        (*out)[k].bytes = take(r, (*out)[k].len);
        if (!r->bad && (uint64_t)(*out)[k].offset + (*out)[k].len > limit)
            r->bad = true;
    }
    return !r->bad;
}

static void free_all(void)
{
    for (size_t i = 0; i < g_nfiles; i++) {
        for (uint32_t s = 0; s < g_files[i].nslots; s++) {
            for (uint32_t v = 0; v < g_files[i].slots[s].nvariants; v++) {
                free(g_files[i].slots[s].variants[v].runs);
                free(g_files[i].slots[s].variants[v].live);
            }
            free(g_files[i].slots[s].variants);
        }
        free(g_files[i].slots);
        free(g_files[i].samples);
        free(g_files[i].base);
    }
    free(g_files);
    free(g_overlay);
    g_files = NULL;
    g_overlay = NULL;
    g_nfiles = 0;
}

static bool parse(void)
{
    rd r = { g_overlay, g_overlay_len, 0, false };
    const uint8_t *magic = take(&r, 8);
    if (!magic || memcmp(magic, "RLPROMPT", 8) || u32_(&r) != 3)
        return false;
    uint32_t n = u32_(&r);
    if (r.bad || n > 4096)
        return false;
    g_files = calloc(n ? n : 1, sizeof *g_files);
    if (!g_files)
        return false;
    g_nfiles = n;
    for (uint32_t i = 0; i < n && !r.bad; i++) {
        p_file *f = &g_files[i];
        str_(&r, f->path, sizeof f->path);
        str_(&r, f->made, sizeof f->made);
        f->size = (uint64_t)u32_(&r);
        f->size |= (uint64_t)u32_(&r) << 32;
        f->nanchors = u32_(&r);
        if (r.bad || f->nanchors > 16)
            return false;
        f->anchors = take(&r, 4u * f->nanchors);
        if (!read_runs(&r, &f->nsamples, &f->samples, UINT64_MAX))
            return false;
        f->nslots = u32_(&r);
        if (r.bad || f->nslots > 1u << 16)
            return false;
        f->slots = calloc(f->nslots ? f->nslots : 1, sizeof *f->slots);
        if (!f->slots)
            return false;
        for (uint32_t s = 0; s < f->nslots && !r.bad; s++) {
            p_slot *sl = &f->slots[s];
            sl->chosen = -2;
            sl->served = sl->shown = -1;
            str_(&r, sl->port, sizeof sl->port);
            sl->ncontrols = (uint8_t)u8_(&r);
            if (sl->ncontrols > 8)
                return false;
            for (uint8_t c = 0; c < sl->ncontrols; c++) {
                str_(&r, sl->control[c], sizeof sl->control[c]);
                sl->half[c] = (int8_t)u8_(&r);
            }
            sl->code = u32_(&r);
            sl->own = u32_(&r);
            sl->nvariants = u32_(&r);
            if (r.bad || sl->nvariants > 1u << 16)
                return false;
            sl->variants = calloc(sl->nvariants ? sl->nvariants : 1, sizeof *sl->variants);
            if (!sl->variants)
                return false;
            for (uint32_t v = 0; v < sl->nvariants && !r.bad; v++) {
                p_variant *va = &sl->variants[v];
                va->family = (uint8_t)u8_(&r);
                va->ninputs = (uint8_t)u8_(&r);
                va->inputs = take(&r, 4u * va->ninputs);
                va->code = u32_(&r);
                va->nruns = u32_(&r);
                if (r.bad || va->nruns > 1u << 16)
                    return false;
                va->runs = calloc(va->nruns ? va->nruns : 1, sizeof *va->runs);
                if (!va->runs)
                    return false;
                for (uint32_t k = 0; k < va->nruns && !r.bad; k++) {
                    va->runs[k].offset = u32_(&r);
                    va->runs[k].len = u32_(&r);
                    va->runs[k].bytes = take(&r, va->runs[k].len);
                    if (!r.bad && (uint64_t)va->runs[k].offset + va->runs[k].len > f->size)
                        r.bad = true;
                }
                if (!r.bad && !read_runs(&r, &va->nlive, &va->live, UINT64_MAX))
                    return false;
            }
        }
    }
    return !r.bad && r.at == r.n;
}

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;
    uint8_t *b = NULL;
    long n = -1;
    if (fseek(f, 0, SEEK_END) == 0)
        n = ftell(f);
    if (n >= 0 && fseek(f, 0, SEEK_SET) == 0 && (b = malloc((size_t)n + 1)) != NULL &&
        fread(b, 1, (size_t)n, f) != (size_t)n) {
        free(b);
        b = NULL;
    }
    fclose(f);
    if (b)
        *len = (size_t)n;
    return b;
}

static void load_made(void)
{
    for (size_t i = 0; i < g_nfiles; i++) {
        char p[1600];
        size_t n = 0;
        uint8_t *b = NULL;
        if (g_made[0]) {
            snprintf(p, sizeof p, "%s/%s", g_made, g_files[i].made);
            b = read_file(p, &n);
        } else {
            snprintf(p, sizeof p, "prompts/%s", g_files[i].made);
            b = rl_asset_load(p, &n);
        }
        if (b && n != g_files[i].size) {
            rl_log(RL_LOG_WARN, "prompts", "%s: %zu bytes, the overlay says %llu: the game's own buttons stay", p, n,
                   (unsigned long long)g_files[i].size);
            free(b);
            b = NULL;
        }
        g_files[i].base = b;
    }
}

static void ensure_loaded(void)
{
    if (g_loaded)
        return;
    g_loaded = true;
    size_t n = 0;
    g_overlay = rl_asset_load("prompts/overlay.bin", &n);
    g_overlay_len = n;
    if (!g_overlay)
        return;
    if (!parse()) {
        rl_log(RL_LOG_WARN, "prompts", "prompts/overlay.bin is malformed: the game's own buttons stay");
        free_all();
        return;
    }
    load_made();
}

bool rl_prompts_load(const void *overlay, size_t len, const char *made)
{
    pthread_mutex_lock(&g_lock);
    free_all();
    g_loaded = true;
    g_family_serial = UINT32_MAX;
    g_ports_serial = UINT32_MAX;
    g_overlay = malloc(len ? len : 1);
    bool ok = g_overlay != NULL;
    if (ok) {
        memcpy(g_overlay, overlay, len);
        g_overlay_len = len;
        snprintf(g_made, sizeof g_made, "%s", made ? made : "");
        ok = parse();
        if (ok)
            load_made();
        else
            free_all();
    }
    pthread_mutex_unlock(&g_lock);
    return ok;
}

size_t rl_prompts_count(void)
{
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    size_t n = g_nfiles;
    pthread_mutex_unlock(&g_lock);
    return n;
}

/** @brief The variant to draw slot sl with: the exact inputs bound now for the family, else the family's own, else -1. */
static int choose(const p_slot *sl, unsigned family)
{
    uint8_t want[8][4];
    bool have = true;
    for (uint8_t c = 0; c < sl->ncontrols; c++) {
        rl_prompt p;
        if (!rl_ports_prompt_half(sl->port, sl->control[c], family == RL_FAMILY_KEYBOARD, sl->half[c], &p)) {
            have = false;
            break;
        }
        uint16_t v = p.value;
        want[c][0] = p.kind;
        want[c][1] = p.kind == RL_PROMPT_PAD_AXIS ? (uint8_t)p.half : 0;
        want[c][2] = (uint8_t)v;
        want[c][3] = (uint8_t)(v >> 8);
    }
    int own = -1;
    for (uint32_t v = 0; v < sl->nvariants; v++) {
        const p_variant *va = &sl->variants[v];
        if (va->family != family && va->family != 0xff)
            continue;
        if (va->ninputs == 0) {
            if (own < 0)
                own = (int)v;
            continue;
        }
        if (have && va->ninputs == sl->ncontrols && !memcmp(va->inputs, want, 4u * sl->ncontrols))
            return (int)v;
    }
    return own;
}

/** @brief The current content of file f (base with the chosen variants' runs) into out (f->size bytes). */
static void compose(p_file *f, uint8_t *out)
{
    for (uint32_t s = 0; s < f->nslots; s++)
        f->slots[s].served = f->slots[s].chosen;
    memcpy(out, f->base, (size_t)f->size);
    for (uint32_t s = 0; s < f->nslots; s++) {
        const p_slot *sl = &f->slots[s];
        if (sl->chosen < 0)
            continue;
        const p_variant *va = &sl->variants[sl->chosen];
        for (uint32_t k = 0; k < va->nruns; k++)
            memcpy(out + va->runs[k].offset, va->runs[k].bytes, va->runs[k].len);
    }
}

/** @brief Picks every slot's variant again; true when any changed. */
static bool rechoose(void)
{
    unsigned family = rl_input_family();
    bool changed = false;
    for (size_t i = 0; i < g_nfiles; i++)
        for (uint32_t s = 0; s < g_files[i].nslots; s++) {
            p_slot *sl = &g_files[i].slots[s];
            int c = choose(sl, family);
            if (c != sl->chosen) {
                sl->chosen = c;
                changed = true;
            }
        }
    if (changed)
        __atomic_add_fetch(&g_serial, 1, __ATOMIC_RELAXED);
    return changed;
}

static bool mkdirs(char *path)
{
    for (char *p = path + 1; *p; p++)
        if (*p == '/') {
            *p = 0;
            int r = MKDIR(path);
            *p = '/';
            if (r != 0 && errno != EEXIST)
                return false;
        }
    return true;
}

static int write_all(void)
{
    /* (each served file's variants: what a copy the game loads from now on shows, rl_prompts_loaded) */
    int n = 0;
    for (size_t i = 0; i < g_nfiles; i++) {
        p_file *f = &g_files[i];
        if (!f->base)
            continue;
        uint8_t *buf = malloc(f->size ? (size_t)f->size : 1);
        if (!buf)
            return -1;
        compose(f, buf);
        char path[1600];
        snprintf(path, sizeof path, "%s/%s", g_dir, f->path);
        size_t have_len = 0;
        uint8_t *have = read_file(path, &have_len);
        bool same = have && have_len == f->size && !memcmp(have, buf, (size_t)f->size);
        free(have);
        if (!same) {
            pthread_rwlock_wrlock(&g_serve);
            FILE *o = mkdirs(path) ? fopen(path, "r+b") : NULL;
            if (!o || have_len != f->size) {
                if (o)
                    fclose(o);
                o = fopen(path, "wb");
            }
            bool ok = o && fwrite(buf, 1, (size_t)f->size, o) == f->size;
            if (o)
                ok &= fclose(o) == 0;
            pthread_rwlock_unlock(&g_serve);
            if (!ok) {
                rl_log(RL_LOG_WARN, "prompts", "%s: cannot be written: the game's own buttons stay", path);
                free(buf);
                return -1;
            }
        }
        free(buf);
        n++;
    }
    return n;
}

/**
 * @brief Picks every slot's variant again when the family or any binding may have changed since the last pick; an
 * unchanged call costs two loads. Lock held.
 */
static void refresh_locked(void)
{
    uint32_t fam = rl_input_family_serial(), ports = rl_ports_binding_serial();
    if (fam == g_family_serial && ports == g_ports_serial)
        return;
    g_family_serial = fam;
    g_ports_serial = ports;
    rechoose();
}

int rl_prompts_install(const char *dir)
{
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    int n = 0;
    if (g_nfiles) {
        snprintf(g_dir, sizeof g_dir, "%s", dir);
        refresh_locked();
        g_written = __atomic_load_n(&g_serial, __ATOMIC_RELAXED);
        n = write_all();
        if (n > 0) {
            const char *names[] = { "keyboard", "xbox", "playstation4", "playstation5", "switch", "steam" };
            unsigned f = rl_input_family();
            rl_log(RL_LOG_INFO, "prompts", "%d files with the %s buttons in %s", n, f < 6 ? names[f] : "?", dir);
        }
    }
    pthread_mutex_unlock(&g_lock);
    return n;
}

static rl_prompts_write_fn *g_writer;
static void *g_writer_user;

void rl_prompts_set_writer(rl_prompts_write_fn *fn, void *user)
{
    pthread_mutex_lock(&g_lock);
    g_writer = fn;
    g_writer_user = user;
    pthread_mutex_unlock(&g_lock);
}

/** @brief Whether every sample of f lies in [lo, hi) and reads as in the file, its content starting at guest at. */
static bool samples_match(const p_file *f, const uint8_t *mem, uint64_t lo, uint64_t hi, uint64_t at)
{
    for (uint32_t k = 0; k < f->nsamples; k++) {
        uint64_t a = at + f->samples[k].offset;
        if (a < lo || a + f->samples[k].len > hi || memcmp(mem + a, f->samples[k].bytes, f->samples[k].len))
            return false;
    }
    return f->nsamples > 0;
}

void rl_prompts_loaded(const uint8_t *mem, uint64_t addr, uint64_t size)
{
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    for (size_t i = 0; i < g_nfiles; i++) {
        p_file *f = &g_files[i];
        if (f->at || !f->nsamples)
            continue;
        for (uint32_t a = 0; a < f->nanchors; a++) {
            uint32_t off = (uint32_t)f->anchors[4 * a] | (uint32_t)f->anchors[4 * a + 1] << 8 |
                           (uint32_t)f->anchors[4 * a + 2] << 16 | (uint32_t)f->anchors[4 * a + 3] << 24;
            if (addr < off || !samples_match(f, mem, addr, addr + size, addr - off))
                continue;
            f->lo = addr;
            f->hi = addr + size;
            f->at = addr - off;
            for (uint32_t s = 0; s < f->nslots; s++)   /* (it holds the file as last served) */
                f->slots[s].shown = f->slots[s].served;
            rl_log(RL_LOG_INFO, "prompts", "%s loaded at %#llx (+%#llx): a new family shows in it at once", f->path,
                   (unsigned long long)addr, (unsigned long long)size);
            break;
        }
    }
    pthread_mutex_unlock(&g_lock);
}

void rl_prompts_unloaded(uint64_t addr)
{
    pthread_mutex_lock(&g_lock);
    for (size_t i = 0; i < g_nfiles; i++)
        if (g_files[i].at && g_files[i].lo == addr) {
            g_files[i].at = 0;
            rl_log(RL_LOG_INFO, "prompts", "%s at %#llx let go: written again only once the game loads it again",
                   g_files[i].path, (unsigned long long)addr);
        }
    pthread_mutex_unlock(&g_lock);
}

/** @brief Adds variant va's live runs of file f to the segments (within its loaded range only). */
static void add_live(const p_file *f, const p_variant *va, rl_prompts_seg **segs, size_t *n, size_t *cap)
{
    for (uint32_t k = 0; k < va->nlive; k++) {
        uint64_t a = f->at + va->live[k].offset;
        if (a < f->lo || a + va->live[k].len > f->hi)
            continue;
        if (*n == *cap) {
            size_t c = *cap ? *cap * 2 : 256;
            rl_prompts_seg *g = realloc(*segs, c * sizeof *g);
            if (!g)
                return;
            *segs = g;
            *cap = c;
        }
        (*segs)[(*n)++] = (rl_prompts_seg){ a, va->live[k].len, va->live[k].bytes };
    }
}

/** @brief Loaded copies brought to the variants chosen now: the game's own bytes back, then the new ones. Lock held. */
static void write_loaded(void)
{
    for (size_t i = 0; i < g_nfiles && g_writer; i++) {
        p_file *f = &g_files[i];
        if (!f->at)
            continue;
        rl_prompts_seg *segs = NULL;
        size_t n = 0, cap = 0;
        for (uint32_t s = 0; s < f->nslots; s++) {
            p_slot *sl = &f->slots[s];
            int want = sl->chosen >= 0 ? sl->chosen : -1;
            if (want == sl->shown)
                continue;
            for (uint32_t v = 0; v < sl->nvariants; v++)
                if (sl->variants[v].family == RL_PROMPTS_OWN)
                    add_live(f, &sl->variants[v], &segs, &n, &cap);
            if (want >= 0)
                add_live(f, &sl->variants[want], &segs, &n, &cap);
            sl->shown = want;
        }
        if (n) {
            g_writer(g_writer_user, segs, n);
            rl_log(RL_LOG_INFO, "prompts", "%s: %zu runs written where the game loaded it", f->path, n);
        }
        free(segs);
    }
}

bool rl_prompts_update(void)
{
    if (pthread_mutex_trylock(&g_lock) != 0)
        return false;
    bool wrote = false;
    if (g_nfiles && g_dir[0]) {
        refresh_locked();
        uint32_t now = __atomic_load_n(&g_serial, __ATOMIC_RELAXED);
        if (now != g_written) {   /* (a drawing changed since the files were written) */
            g_written = now;
            wrote = write_all() > 0;
            write_loaded();
        }
    }
    pthread_mutex_unlock(&g_lock);
    return wrote;
}

void *rl_prompts_file(const char *path, size_t *len)
{
    void *out = NULL;
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    for (size_t i = 0; i < g_nfiles && !out; i++) {
        p_file *f = &g_files[i];
        if (!f->base || strcmp(f->path, path))
            continue;
        refresh_locked();
        out = malloc(f->size ? (size_t)f->size : 1);
        if (out) {
            compose(f, out);
            *len = (size_t)f->size;
        }
    }
    pthread_mutex_unlock(&g_lock);
    return out;
}
uint32_t rl_prompts_serial(void)
{
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    if (g_nfiles)
        refresh_locked();
    uint32_t n = __atomic_load_n(&g_serial, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_lock);
    return n;
}

uint32_t rl_prompts_code(uint32_t code)
{
    uint32_t out = 0;
    pthread_mutex_lock(&g_lock);
    ensure_loaded();
    for (size_t i = 0; i < g_nfiles && !out; i++)
        for (uint32_t s = 0; s < g_files[i].nslots && !out; s++) {
            p_slot *sl = &g_files[i].slots[s];
            bool mine = (sl->code && sl->code == code) || (sl->own && sl->own == code);
            for (uint32_t v = 0; v < sl->nvariants && !mine; v++)
                mine = sl->variants[v].code && sl->variants[v].code == code;
            if (!mine)
                continue;
            refresh_locked();
            uint32_t c = sl->chosen >= 0 ? sl->variants[sl->chosen].code : sl->own;
            out = c ? c : code;
        }
    pthread_mutex_unlock(&g_lock);
    return out ? out : code;
}

uint32_t relift_prompts_code(uint32_t code) { return rl_prompts_code(code); }

uint32_t relift_prompts_serial(void) { return rl_prompts_serial(); }
void rl_prompts_read_lock(void) { pthread_rwlock_rdlock(&g_serve); }

void rl_prompts_read_unlock(void) { pthread_rwlock_unlock(&g_serve); }