#include "wave_report.h"
#include "compute.h"
#include "finish_file_lock.h"
#include "orbis_int.h"

#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

enum { REPLACEMENT_MAX = 4096, DETAIL_MAX = 4096, CATALOG_MAX = 16384 };
enum { W32, W64, UNKNOWN, WIDTH_COUNT };
enum { UNCHANGED, CHANGED_W32, CHANGED_W64, REPLACEMENT_OTHER, REPLACEMENT_COUNT };
enum { ARG_ZERO, ARG_BIT15, ARG_OTHER, ARG_CLASS_COUNT };
static const char *const forms[] = { "direct", "gfx-indirect", "mec-indirect" };
static const unsigned payload[] = { 4, 2, 3 };
typedef struct shader {
    uint64_t address;
    unsigned seen;
} shader;

static atomic_bool g_enabled;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
    FILE *file;
    shader *catalog;
    size_t catalog_count, details;
    uint64_t replacements[REPLACEMENT_MAX];
    bool replacement_full, catalog_incomplete, changed;
    uint64_t widths[RL_ORBIS_WAVE_FORM_COUNT][WIDTH_COUNT];
    uint64_t comparisons[REPLACEMENT_COUNT];
    uint64_t ignored[RL_ORBIS_WAVE_FORM_COUNT][6][ARG_CLASS_COUNT];
    uint64_t submits, incomplete, ib, replacement, unknown_provenance, unresolved, indirect_unknown, detail_omitted;
} g_wave;

static int by_address(const void *a, const void *b)
{
    const shader *x = a, *y = b;
    return x->address < y->address ? -1 : x->address > y->address;
}

void rl_orbis_wave_start(const rl_orbis_program *program)
{
#ifndef _WIN32
    const char *path = getenv("RELIFT_ORBIS_WAVE_REPORT");
    if (!path || !*path)
        return;
    if (*path != '/') {
        rl_log(RL_LOG_WARN, "orbis-wave", "private report requires an absolute path");
        return;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) {
        rl_log(RL_LOG_WARN, "orbis-wave", "private report not created");
        return;
    }
    if (fchmod(fd, 0600) != 0 || !(g_wave.file = fdopen(fd, "w"))) {
        close(fd);
        rl_log(RL_LOG_WARN, "orbis-wave", "private report not opened");
        return;
    }
    if (program->kernels && program->kernel_count <= CATALOG_MAX && program->kernel_count) {
        g_wave.catalog = calloc(program->kernel_count, sizeof *g_wave.catalog);
        if (g_wave.catalog) {
            for (size_t i = 0; i < program->kernel_count; i++) {
                uint64_t address = program->kernels[i].source;
                if (address)
                    g_wave.catalog[g_wave.catalog_count++].address = address;
                else
                    g_wave.catalog_incomplete = true;
            }
            qsort(g_wave.catalog, g_wave.catalog_count, sizeof *g_wave.catalog, by_address);
            size_t unique = 0;
            for (size_t i = 0; i < g_wave.catalog_count; i++)
                if (!unique || g_wave.catalog[i].address != g_wave.catalog[unique - 1].address)
                    g_wave.catalog[unique++] = g_wave.catalog[i];
            g_wave.catalog_count = unique;
        }
    }
    g_wave.catalog_incomplete |= program->kernel_count && !g_wave.catalog;
    atomic_store(&g_enabled, true);
#else
    (void)program;
#endif
}

static size_t replacement_slot(uint64_t address)
{
    size_t i = (size_t)((address >> 2) * UINT64_C(11400714819323198485) >> 52);
    for (size_t n = 0; n < REPLACEMENT_MAX; n++, i = (i + 1) % REPLACEMENT_MAX)
        if (!g_wave.replacements[i] || g_wave.replacements[i] == address)
            return i;
    return REPLACEMENT_MAX;
}

static bool take_detail(void)
{
    if (g_wave.details < DETAIL_MAX) {
        g_wave.details++;
        return true;
    }
    g_wave.detail_omitted++;
    return false;
}

void rl_orbis_wave_replacement(uint64_t address, enum rl_orbis_wave_form form, const uint64_t args[6])
{
    if (!atomic_load(&g_enabled))
        return;
    pthread_mutex_lock(&g_lock);
    if (g_wave.file) {
        if (!g_wave.replacement_full) {
            size_t slot = replacement_slot(address);
            if (slot < REPLACEMENT_MAX)
                g_wave.replacements[slot] = address;
            else
                g_wave.replacement_full = true;
        }
        const unsigned first = form == RL_ORBIS_WAVE_DIRECT ? 4 : 2;
        bool detail = take_detail();
        if (detail)
            fprintf(g_wave.file, "builder %s packet %" PRIx64, forms[form], address);
        for (unsigned i = first; i < 6; i++) {
            uint64_t value = args[i];
            unsigned cls = !value ? ARG_ZERO : value & (1u << 15) ? ARG_BIT15 : ARG_OTHER;
            g_wave.ignored[form][i][cls]++;
            if (detail)
                fprintf(g_wave.file, " a%u %016" PRIx64, i, value);
        }
        if (detail)
            fputc('\n', g_wave.file);
    }
    pthread_mutex_unlock(&g_lock);
}

static unsigned initiator_width(uint32_t init)
{
    if (!(init & 1u) || (init & ~0xec7fu))
        return UNKNOWN;
    return init & (1u << 15) ? W32 : W64;
}

static void observe(const rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k)
{
    if (k->opcode != RL_PM4_DISPATCH_DIRECT && k->opcode != RL_PM4_DISPATCH_INDIRECT && k->opcode != RL_PM4_INDIRECT_BUFFER)
        return;
    pthread_mutex_lock(&g_lock);
    if (!g_wave.file || k->opcode == RL_PM4_INDIRECT_BUFFER) {
        if (g_wave.file)
            g_wave.ib++;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_wave.changed = true;
    size_t slot = replacement_slot(k->addr);
    bool replaced = slot < REPLACEMENT_MAX && g_wave.replacements[slot] == k->addr;
    bool uncertain = !replaced && g_wave.replacement_full;
    unsigned form = k->opcode == RL_PM4_DISPATCH_DIRECT ? RL_ORBIS_WAVE_DIRECT : k->count == 3 ? RL_ORBIS_WAVE_MEC_INDIRECT : RL_ORBIS_WAVE_GFX_INDIRECT;
    bool has_initiator = k->body && k->count == payload[form] && !(k->header & 0xfcu);
    uint32_t init = has_initiator ? k->body[payload[form] - 1] : 0;
    unsigned width = initiator_width(init);
    if (replaced || uncertain) {
        if (replaced) {
            unsigned cls = init == 0x41 ? UNCHANGED : width == W32 ? CHANGED_W32 : width == W64 ? CHANGED_W64 : REPLACEMENT_OTHER;
            g_wave.replacement++;
            g_wave.comparisons[cls]++;
        } else
            g_wave.unknown_provenance++;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    if (k->opcode == RL_PM4_DISPATCH_INDIRECT && k->count != 2 && k->count != 3) {
        g_wave.indirect_unknown++;
        pthread_mutex_unlock(&g_lock);
        return;
    }
    g_wave.widths[form][width]++;
    const unsigned pgm = 0x2e0c, hi = rl_orbis_pm4_reg(p, pgm + 1);
    const unsigned off = pgm - p->profile->ranges[RL_PM4_SH].first;
    uint64_t pc = 0;
    if (p->written[RL_PM4_SH][off] && p->written[RL_PM4_SH][off + 1] && hi <= 255)
        pc = ((uint64_t)hi << 40) | ((uint64_t)rl_orbis_pm4_reg(p, pgm) << 8);
    const shader key = { .address = pc };
    shader *hit = pc && g_wave.catalog_count ? bsearch(&key, g_wave.catalog, g_wave.catalog_count,
                                                       sizeof key, by_address) : NULL;
    if (hit)
        hit->seen |= 1u << width;
    else
        g_wave.unresolved++;
    if (take_detail())
        fprintf(g_wave.file, "packet %" PRIx64 " %s %u pgm %" PRIx64 " linked %u\n",
                k->addr, forms[form], width == W32 ? 32u : width == W64 ? 64u : 0u, pc, hit != NULL);
    pthread_mutex_unlock(&g_lock);
}

static void ignored_summary(void)
{
    for (unsigned form = 0; form < RL_ORBIS_WAVE_FORM_COUNT; form++) {
        unsigned first = form == RL_ORBIS_WAVE_DIRECT ? 4 : 2;
        const uint64_t *initial = g_wave.ignored[form][first];
        if (!initial[ARG_ZERO] && !initial[ARG_BIT15] && !initial[ARG_OTHER])
            continue;
        char line[384];
        size_t at = (size_t)snprintf(line, sizeof line, "ignored zero/bit15/other %s", forms[form]);
        for (unsigned arg = first; arg < 6; arg++) {
            const uint64_t *counts = g_wave.ignored[form][arg];
            at += (size_t)snprintf(line + at, sizeof line - at, " a%u %" PRIu64 " %" PRIu64 " %" PRIu64,
                                  arg, counts[ARG_ZERO], counts[ARG_BIT15], counts[ARG_OTHER]);
        }
        fprintf(g_wave.file, "%s\n", line);
        rl_log(RL_LOG_WARN, "orbis-wave", "%s", line);
    }
}

static void summary(void)
{
    char text[640];
    snprintf(text, sizeof text, "submits %" PRIu64 " incomplete %" PRIu64 " ib %" PRIu64
             "; direct %" PRIu64 " %" PRIu64 " %" PRIu64 "; gfx-indirect %" PRIu64 " %" PRIu64 " %" PRIu64
             "; mec-indirect %" PRIu64 " %" PRIu64 " %" PRIu64 "; replacement %" PRIu64
             " unchanged/changed-W32/changed-W64/other %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64
             " provenance-unknown %" PRIu64 " unresolved %" PRIu64 " indirect-unknown-form %" PRIu64,
             g_wave.submits, g_wave.incomplete, g_wave.ib,
             g_wave.widths[RL_ORBIS_WAVE_DIRECT][W32], g_wave.widths[RL_ORBIS_WAVE_DIRECT][W64], g_wave.widths[RL_ORBIS_WAVE_DIRECT][UNKNOWN],
             g_wave.widths[RL_ORBIS_WAVE_GFX_INDIRECT][W32], g_wave.widths[RL_ORBIS_WAVE_GFX_INDIRECT][W64], g_wave.widths[RL_ORBIS_WAVE_GFX_INDIRECT][UNKNOWN],
             g_wave.widths[RL_ORBIS_WAVE_MEC_INDIRECT][W32], g_wave.widths[RL_ORBIS_WAVE_MEC_INDIRECT][W64], g_wave.widths[RL_ORBIS_WAVE_MEC_INDIRECT][UNKNOWN],
             g_wave.replacement, g_wave.comparisons[UNCHANGED], g_wave.comparisons[CHANGED_W32],
             g_wave.comparisons[CHANGED_W64], g_wave.comparisons[REPLACEMENT_OTHER], g_wave.unknown_provenance, g_wave.unresolved, g_wave.indirect_unknown);
    size_t linked[4] = { 0 }, width_unknown_only = 0;
    for (size_t i = 0; i < g_wave.catalog_count; i++) {
        unsigned seen = g_wave.catalog[i].seen;
        if (seen == (1u << UNKNOWN))
            width_unknown_only++;
        else
            linked[seen & 3u]++;
    }
    fprintf(g_wave.file, "%s\nlinked-32-only %zu linked-64-only %zu linked-both %zu linked-unknown-only %zu"
            " absent %zu catalog-incomplete %u detail-omitted %" PRIu64 "\n",
            text, linked[1], linked[2], linked[3], width_unknown_only, linked[0], g_wave.catalog_incomplete, g_wave.detail_omitted);
    rl_log(RL_LOG_WARN, "orbis-wave", "%s; absent %zu catalog-incomplete %u", text, linked[0], g_wave.catalog_incomplete);
    ignored_summary();
}

void rl_orbis_wave_submit(rl_orbis_pm4 *p)
{
    if (!atomic_load(&g_enabled))
        return;
    pthread_mutex_lock(&g_lock);
    if (g_wave.file) {
        g_wave.submits++;
        g_wave.changed = false;
        p->observe = observe;
        p->observe_done = rl_orbis_wave_finish;
    }
    pthread_mutex_unlock(&g_lock);
}

void rl_orbis_wave_finish(bool complete)
{
    if (!atomic_load(&g_enabled))
        return;
    pthread_mutex_lock(&g_lock);
    if (g_wave.file) {
        g_wave.incomplete += !complete;
        if (!complete || (g_wave.changed && (g_wave.submits <= 8 || !(g_wave.submits & (g_wave.submits - 1))))) {
            summary();
            fflush(g_wave.file);
        }
    }
    pthread_mutex_unlock(&g_lock);
}

static void close_report(bool final_summary)
{
    if (!atomic_exchange(&g_enabled, false))
        return;
    if (!rl_finish_file_lock(&g_lock)) {
        fputs("relift: wave report may be incomplete (file busy)\n", stderr);
        return;
    }
    if (final_summary)
        summary();
    const int rc = fclose(g_wave.file);
    free(g_wave.catalog);
    memset(&g_wave, 0, sizeof g_wave);
    pthread_mutex_unlock(&g_lock);
    if (rc)
        fputs("relift: wave report may be incomplete (close failed)\n", stderr);
}

void rl_orbis_wave_end(void) { close_report(true); }

void rl_orbis_wave_exit(void) { close_report(false); }
