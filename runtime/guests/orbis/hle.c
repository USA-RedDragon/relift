/**
 * @file hle.c
 * @brief System library calls served high-level by NID, the miss hook and
 * the Jaguar CPUID answer.
 *
 * A program's PLT slot for an imported function is filled with the address
 * of a stub in the stub window: 16 bytes of guest address space per import
 * with no memory behind it. Lifted code calls through the slot, the
 * dispatch table has nothing there, and the x86-64 layer asks the miss
 * hook, which answers with call_import. That reads the six argument
 * registers, runs the host function for the import's NID, puts the result
 * in RAX and returns to the address the call pushed. An import with no host
 * function stops the process naming its NID text, library and module.
 * Every other miss is a computed call to code that was not lifted: it stops
 * with a report that names the call site and the target. Nothing is
 * interpreted or compiled at run time.
 */
#include "orbis_int.h"
#include "pm4_shadow.h"
#include "rdna_profile.h"
#include "unchanged.h"
#include "orbis_companion.h"
#include "service_import_stops.h"
#include "equeue.h"
#include "compute.h"
#include "draw.h"
#include "graphics.h"
#include <relift/finish.h>
#include <relift/window.h>
#include "agc_tess.h"
#include "hle_handlers.h"
#include "user_service.h"
#include "videoout.h"
#include "pad.h"
#include "fault_exit.h"
#include "wave_report.h"

#include <inttypes.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if !defined(_WIN32)
#include "data_sha256.h"
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

typedef struct bound {
    uint64_t nid;
    char *library;
    char *module;
    const rl_orbis_hle *hle;
} bound;

static bound *g_bound;
static size_t g_nbound;
static const rl_orbis_program *g_agc;
static struct rl_orbis_graphics_index *g_graphics_index;
static bool g_versioned_input;
static const rl_orbis_program *g_gnm;

static _Atomic uint64_t g_thread_dtor;
static atomic_bool g_module_info_warned;
static pthread_mutex_t heap_trace_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t heap_trace_storage;
static const rl_orbis_program *g_data_faults;
static unsigned g_data_fault_readers;
static pthread_mutex_t g_submit = PTHREAD_MUTEX_INITIALIZER;
static bool g_gnm_completed;

static pthread_mutex_t queue_closing = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t queue_generation, accepting_generation;
static atomic_bool queue_cancel, worker_mode;
static atomic_uint worker_outstanding;

typedef enum { AGC_PENDING, AGC_RETIRED, AGC_CLOSED } agc_result;
typedef struct agc_ticket {
    uint64_t number;
    agc_result result;
    struct agc_ticket *next;
} agc_ticket;
typedef struct agc_work { uint64_t addr; uint32_t count; bool synchronous; } agc_work;
typedef struct agc_queue {
    pthread_t thread;
    bool started, done;
    unsigned head, used;
    uint64_t issued, retired, active;
    agc_ticket *waiting;
    agc_work fifo[64];
} agc_queue;
static agc_queue queues[7];
static pthread_cond_t queue_ready = PTHREAD_COND_INITIALIZER;

/** @brief One active walk plus one FIFO per worker. Keep graphics in the
 * low bits so a single atomic update preserves the any-work predicate.
 * Shutdown clears abandoned FIFO entries only after joining every worker.
 */
enum { ACB_CREDIT = 128, QUEUE_BOUND = 1 + sizeof queues[0].fifo / sizeof queues[0].fifo[0] };
_Static_assert(QUEUE_BOUND < ACB_CREDIT, "graphics credits overlap compute");
_Static_assert((sizeof queues / sizeof queues[0] - 1) * QUEUE_BOUND <= UINT_MAX / ACB_CREDIT,
               "compute credits overflow");

unsigned rl_orbis_acb_outstanding(void)
{
    return atomic_load(&worker_outstanding) / ACB_CREDIT;
}

bool rl_orbis_queue_cancelled(void)
{
    return atomic_load(&queue_cancel);
}

#include "ps_draw_submit_impl.h"
#ifdef RL_ORBIS_TEST_LIVE_OWNER
#include "live_owner_impl.h"
#endif


uint64_t h_sceGnmSubmitCommandBuffers(rl_orbis_call *k)
{
    pthread_mutex_lock(&g_submit);
    uint64_t result = rl_orbis_gnm_submit(g_gnm, k);
    g_gnm_completed = result == 0;
    pthread_mutex_unlock(&g_submit);
    return result;
}

uint64_t h_sceGnmSubmitDone(rl_orbis_call *k)
{
    (void)k;
    pthread_mutex_lock(&g_submit);
    bool completed = g_gnm_completed;
    g_gnm_completed = false;
    pthread_mutex_unlock(&g_submit);
    if (!completed)
        rl_orbis_stop("orbis-gnm", "sceGnmSubmitDone: no matching completed submit");
    return 0;
}

static bool data_fault(const rl_fault *f)
{
    if (f->guard_slot)
        return false;
    __atomic_add_fetch(&g_data_fault_readers, 1, __ATOMIC_SEQ_CST);
    const rl_orbis_program *p = __atomic_load_n(&g_data_faults, __ATOMIC_SEQ_CST);
    for (size_t i = 0; p && i < p->missing_data_count; i++) {
        const rl_orbis_missing_data *d = &p->missing_data[i];
        if (f->guest_addr - d->addr >= d->size)
            continue;
#if !defined(_WIN32)
        struct stat st;
        if (fstat(STDERR_FILENO, &st) == 0 && S_ISREG(st.st_mode))
            (void)write(STDERR_FILENO, d->message, d->message_size);
#endif
        rl_signal_stop(d->message, d->message_size);
    }
    __atomic_sub_fetch(&g_data_fault_readers, 1, __ATOMIC_SEQ_CST);
    return false;
}

const rl_orbis_image *rl_orbis_find_image(const rl_orbis_program *p, uint64_t addr)
{
    if (!p)
        return NULL;
    for (size_t i = 0; i < p->image_count; i++) {
        const rl_orbis_image *image = &p->images[i];
        for (size_t j = 0; j < image->segment_count; j++) {
            const rl_orbis_image_segment *segment = &image->segments[j];
            if (addr >= segment->addr && addr - segment->addr < segment->size)
                return image;
        }
    }
    return NULL;
}

const rl_orbis_image *rl_orbis_staged_image(uint64_t addr)
{
    return rl_orbis_find_image(g_agc, addr);
}

/** @brief Stable guest-visible handle for a staged image, independent of TLS and sysmodule IDs. */
int32_t rl_orbis_module_handle(uint64_t addr)
{
    const rl_orbis_image *image = rl_orbis_staged_image(addr);
    if (!image)
        return 0;
    const size_t index = (size_t)(image - g_agc->images);
    return index < INT32_MAX ? (int32_t)(index + 1) : 0;
}

static const rl_orbis_program *whole_program(void)
{
    const rl_orbis_program *p = g_agc ? g_agc : g_gnm;
    return p && p->whole_image ? p : NULL;
}

bool rl_orbis_image_entry(uint64_t addr)
{
    const rl_orbis_program *p = whole_program();
    return p && rl_orbis_find_image(p, addr) && rl_orbis_guest_accessible(addr, 1, RL_VM_X);
}

bool rl_orbis_local_control(const char *name)
{
    if (!name || !*name)
        return false;
    size_t n = strlen(name);
    const char *entry = getenv("RELIFT_ORBIS_ASSUME");
    while (entry && *entry) {
        size_t len = strcspn(entry, ",");
        if (len == n && !memcmp(entry, name, n))
            return true;
        entry += len;
        if (*entry)
            ++entry;
    }
    return false;
}

struct rl_orbis_rdna_profile {
    unsigned bit;
    const char *rule;
};

static const rl_orbis_rdna_profile rdna_isa[] = {
    { RL_RDNA_ENTRY_STATE, "ENTRY_STATE: program address, trap status and mode initialization" },
    { RL_RDNA_DUMMY_EXEC, "DUMMY_EXEC: merged ES+GS starts with nonzero placeholder EXEC" },
    { RL_RDNA_MERGED_LAYOUT, "MERGED_LAYOUT: merged wave field layout, not values" },
    { RL_RDNA_USER_ORDER, "USER_ORDER: enabled scalar input order, not a fixed user base" },
    { RL_RDNA_WORKGROUP_LIMIT, "WORKGROUP_LIMIT: general workgroup ceiling, not actual size" },
    { RL_RDNA_BARRIER, "BARRIER: barrier waits for remaining live waves" },
    { RL_RDNA_ALLOC_REQUEST, "ALLOC_REQUEST: request output space before primitive shader exports" },
    { RL_RDNA_ALLOC_FIELDS, "ALLOC_FIELDS: message 9 vertex and primitive count fields" },
    { RL_RDNA_MESSAGE_SENT, "MESSAGE_SENT: LGKM tracks message send, not acceptance" },
    { RL_RDNA_EXPORT_WAIT, "EXPORT_WAIT: protect EXEC and VGPRs until export data sent; SKIP_EXPORT suppresses exports" },
    { RL_RDNA_EXPORT_ORDER, "EXPORT_ORDER: same-type completion order, not physical slots" },
};

const rl_orbis_rdna_profile *rl_orbis_rdna_profile_get(void)
{
    return rl_orbis_local_control("AgcRdna2Geometry") ? rdna_isa : NULL;
}

bool rl_orbis_rdna_profile_valid(const rl_orbis_rdna_profile *profile)
{
    return profile && profile == rl_orbis_rdna_profile_get();
}

bool rl_orbis_rdna_profile_require(const rl_orbis_rdna_profile *profile, unsigned facts)
{
    if (!facts || !rl_orbis_rdna_profile_valid(profile))
        return false;
    const size_t count = sizeof rdna_isa / sizeof *rdna_isa;
    unsigned allowed = 0;
    for (size_t i = 0; i < count; ++i)
        allowed |= rdna_isa[i].bit;
    if (facts & ~allowed)
        return false;
    static atomic_uint warned;
    unsigned fresh = facts & ~atomic_fetch_or_explicit(&warned, facts, memory_order_relaxed);
    for (size_t i = 0; i < count; ++i)
        if (fresh & rdna_isa[i].bit)
            rl_log(RL_LOG_WARN, "orbis-assume", "AgcRdna2Geometry: RDNA 2 ISA unproven on PS5: %s", rdna_isa[i].rule);
    return true;
}

bool rl_orbis_agc_acquire_range(uint64_t addr, uint64_t bytes)
{
    if (!addr && !bytes) {
        atomic_thread_fence(memory_order_seq_cst);
        return true;
    }
    if (!bytes || addr > UINT64_MAX - bytes || !rl_orbis_mapped(addr, bytes))
        return false;
    for (uint64_t at = addr; at < addr + bytes;) {
        const rl_vm_block b = rl_vm_query(rl_orbis_vm(), at);
        if (!b.size || b.addr > at || at - b.addr >= b.size || b.addr > UINT64_MAX - b.size || !b.tag || b.tag == RL_ORBIS_TAG_GUARD || b.tag == RL_ORBIS_TAG_KERNEL)
            return false;
        at = b.addr + b.size;
    }
    return true;
}

bool rl_orbis_local_prim_topology(uint32_t topology, uint32_t *output)
{
    if (!rl_orbis_local_control("sceAgcCreatePrimState"))
        return false;
    switch (topology) {
    case 3: case 10: case 11: case 18: *output = 1; break;
    case 12: case 13: case 19: case 20: case 21: *output = 2; break;
    default: return false;
    }
    return true;
}

/** Reads a contiguous prefix of the System V stack arguments for an import.
 * call_import has already popped the return address: RSP is argument seven.
 * Supply the bytes consumed by the ABI, including intervening slot padding.
 */
bool rl_orbis_import_stack_read(const rl_orbis_call *k, void *dst, size_t n)
{
    const uint64_t sp = k->c ? k->c->r[RL_X64_RSP] : 0;
    return sp && rl_orbis_guest_accessible(sp, n, RL_VM_R) && rl_orbis_read(sp, dst, n);
}

static bool shadow_copy(rl_shadow_kind kind, uint64_t addr, void *dst, size_t n, bool gpu)
{
    rl_shadow_access(kind, addr, n, false);
    return gpu ? rl_orbis_agc_read(addr, dst, n) : rl_orbis_read(addr, dst, n);
}

static _Noreturn void shader_miss(const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d, const char *reason)
{
    if (p->observe_done)
        p->observe_done(false);
    uint64_t pc = ((uint64_t)rl_orbis_pm4_reg(p, 0x2e0d) << 40) | ((uint64_t)rl_orbis_pm4_reg(p, 0x2e0c) << 8);
    size_t bytes = 0;
    for (size_t i = 0; g_agc->kernels && i < g_agc->kernel_count; i++) {
        const rl_orbis_compute *k = &g_agc->kernels[i];
        if (pc == k->source && k->code_bytes > bytes)
            bytes = k->code_bytes;
    }
    uint64_t hash = UINT64_C(14695981039346656037);
    size_t n = 0;
    while (n < (bytes ? bytes : 256)) {
        uint8_t word[4];
        if (!rl_shadow_read(p, SH_SHADER, pc + n, word, sizeof word))
            break;
        for (size_t i = 0; i < sizeof word; i++)
            hash = (hash ^ word[i]) * UINT64_C(1099511628211);
        n += sizeof word;
    }
    char detail[320];
    snprintf(detail, sizeof detail, "compute at %#" PRIx64 ", code hash fnv1a64=%016" PRIx64
             " (%zu bytes%s), RSRC1=%#x RSRC2=%#x, dispatch at %#" PRIx64,
             pc, hash, n, !n ? ", unreadable" : n == bytes ? "" : ", prefix",
             rl_orbis_pm4_reg(p, 0x2e12), rl_orbis_pm4_reg(p, 0x2e13), d->addr);
    rl_orbis_stop_private("orbis-agc", reason, detail);
}

#ifndef _WIN32
static bool call_private(int fd, bool directory, struct stat *st)
{
    return fd >= 0 && fstat(fd, st) == 0 && st->st_uid == geteuid() && !(st->st_mode & 077) &&
           (directory ? S_ISDIR(st->st_mode) : S_ISREG(st->st_mode) && st->st_nlink == 1);
}

static bool call_match(uint64_t pc, const uint8_t *code, size_t n)
{
    uint8_t buf[4096];
    for (size_t off = 0; off < n;) {
        size_t k = n - off < sizeof buf ? n - off : sizeof buf;
        if (!shadow_copy(SH_SHADER, pc + off, buf, k, true) || memcmp(buf, code + off, k))
            return false;
        off += k;
    }
    return true;
}

enum call_status { CALL_INVALID, CALL_UNMATCHED, CALL_REFUSED, CALL_COMPLETE };

static enum call_status call_record(int dir, FILE *request, uint64_t len, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d)
{
    uint64_t pc = ((uint64_t)rl_orbis_pm4_reg(p, 0x2e0d) << 40) | ((uint64_t)rl_orbis_pm4_reg(p, 0x2e0c) << 8);
    rl_vm *vm = rl_orbis_vm();
    if (rl_orbis_pm4_reg(p, 0x2e0d) > 255 || !pc || pc >= vm->size)
        return CALL_UNMATCHED;
    uint64_t gen, after;
    rl_vm_changed_since_at(vm, 0, pc, 4, &gen);
    uint64_t hdr[3], match = 0;
    uint8_t digest[32], expected[32], buf[4096];
    rl_data_sha256_state sha;
    rl_data_sha256_init(&sha);
    size_t at = 0, count = 0, bytes = 0;
    bool available = true;
    for (uint64_t pos = 0; pos < len;) {
        if (len - pos < 56 || fread(hdr, sizeof hdr, 1, request) != 1 || hdr[0] != 0x31514552 ||
            !hdr[1] || !hdr[2] || hdr[1] > SIZE_MAX / 4 || hdr[2] > SIZE_MAX / 80 ||
            hdr[1] * 4 < at || hdr[2] > (len - pos - 56) / 32 || fread(expected, 32, 1, request) != 1)
            return CALL_INVALID;
        size_t n = hdr[1] * 4;
        while (available && at < n) {
            size_t k = n - at < sizeof buf ? n - at : sizeof buf;
            if (n > vm->size - pc || !shadow_copy(SH_SHADER, pc + at, buf, k, true)) {
                available = false;
                break;
            }
            rl_data_sha256_add(&sha, buf, k);
            at += k;
        }
        if (available) {
            rl_data_sha256_state prefix = sha;
            uint8_t value[32];
            rl_data_sha256_final(&prefix, value);
            if (!memcmp(value, expected, 32)) {
                if (match)
                    return CALL_REFUSED;
                match = pos + 56;
                bytes = n;
                count = hdr[2];
                memcpy(digest, value, 32);
            }
        }
        pos += 56 + hdr[2] * 32;
        if (fseeko(request, (off_t)pos, SEEK_SET))
            return CALL_INVALID;
    }
    if (!match)
        return CALL_UNMATCHED;
    if (fseeko(request, (off_t)match, SEEK_SET))
        return CALL_REFUSED;
    const char *opt = getenv("RELIFT_ORBIS_CALL_BYTES");
    bool copy = opt && !strcmp(opt, "1");
    uint8_t *code = malloc(bytes);
    uint64_t (*rows)[10] = calloc(count, sizeof *rows);
    uint8_t **bodies = calloc(count, sizeof *bodies);
    bool ok = false;
    if (!code || !rows || !bodies || !shadow_copy(SH_SHADER, pc, code, bytes, true))
        goto done;
    rl_data_sha256_init(&sha);
    rl_data_sha256_add(&sha, code, bytes);
    rl_data_sha256_final(&sha, expected);
    if (memcmp(expected, digest, 32))
        goto done;
    uint32_t r2 = rl_orbis_pm4_reg(p, 0x2e13);
    uint64_t header[] = { 0x314c4143, copy ? bytes / 4 : 0, count, pc, d->addr, gen, d->x, d->y, d->z,
                          d->initiator, rl_orbis_pm4_reg(p, 0x2e12), r2, rl_orbis_pm4_reg(p, 0x2e07),
                          rl_orbis_pm4_reg(p, 0x2e08), rl_orbis_pm4_reg(p, 0x2e09), bytes / 4 };
    for (size_t j = 0; j < count; ++j) {
        uint64_t in[4];
        if (fread(in, sizeof in, 1, request) != 1 || in[0] >= bytes / 4 || (j && in[0] <= rows[j - 1][0]) ||
            in[1] >= 16 || in[1] == 7 || 2 * in[1] + 1 >= ((r2 >> 1) & 31) ||
            (copy ? !in[3] : in[2] || in[3]) || in[3] > SIZE_MAX / 4)
            goto done;
        unsigned s = 2 * (unsigned)in[1];
        uint64_t lo = p->launch_writers[s], hi = p->launch_writers[s + 1];
        uint64_t target = rl_orbis_pm4_reg(p, 0x2e40 + s) | ((uint64_t)rl_orbis_pm4_reg(p, 0x2e41 + s) << 32);
        if (!lo || !hi || !target || (target & 3) || target >= vm->size || target >> 48 || (copy && in[2] != target))
            goto done;
        rl_vm_block b = rl_vm_query(vm, target);
        size_t n = in[3] * 4;
        if (!b.tag || !(b.perm & RL_VM_R) || n > b.size - (target - b.addr))
            goto done;
        uint64_t row[] = { in[0], in[1], target, lo, hi, b.addr, b.size, b.tag, b.perm, in[3] };
        memcpy(rows[j], row, sizeof row);
        if (copy && (!(bodies[j] = malloc(n)) || !shadow_copy(SH_SHADER, target, bodies[j], n, true)))
            goto done;
    }
    for (size_t j = 0; copy && j < count; ++j)
        if (!call_match(rows[j][2], bodies[j], rows[j][9] * 4))
            goto done;
    if (!call_match(pc, code, bytes) || rl_vm_changed_since_at(vm, gen, pc, bytes, &after) || after != gen)
        goto done;
    int fd = openat(dir, "launch", O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600);
    if (fd < 0)
        goto done;
    FILE *out = fdopen(fd, "wb");
    if (!out) {
        close(fd);
    } else {
        ok = fwrite(header, sizeof header, 1, out) == 1 && fwrite(digest, 32, 1, out) == 1 &&
             fwrite(rows, sizeof *rows, count, out) == count &&
             (!copy || fwrite(code, bytes, 1, out) == 1);
        for (size_t j = 0; copy && ok && j < count; ++j)
            ok = fwrite(bodies[j], rows[j][9] * 4, 1, out) == 1;
        if (fclose(out))
            ok = false;
    }
    if (!ok)
        unlinkat(dir, "launch", 0);
done:
    if (bodies)
        for (size_t j = 0; j < count; ++j)
            free(bodies[j]);
    free(bodies);
    free(rows);
    free(code);
    return ok ? CALL_COMPLETE : CALL_REFUSED;
}

static enum call_status call_capture(const char *folder, const rl_orbis_pm4 *p, const rl_orbis_pm4_dispatch *d)
{
    if (*folder != '/')
        return CALL_INVALID;
    int dir = open(folder, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    enum call_status status = CALL_INVALID;
    if (call_private(dir, true, &st)) {
        int sub = openat(dir, "calls", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int fd = call_private(sub, true, &st) ? openat(sub, "request", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK) : -1;
        if (sub >= 0)
            close(sub);
        FILE *input = NULL;
        if (call_private(fd, false, &st) && st.st_size >= 24 && (input = fdopen(fd, "rb"))) {
            status = call_record(dir, input, (uint64_t)st.st_size, p, d);
            fclose(input);
        } else if (fd >= 0) {
            close(fd);
        }
    }
    if (dir >= 0)
        close(dir);
    return status;
}
#endif

static bool agc_dispatch(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *packet, const rl_orbis_pm4_dispatch *d)
{
    if (user) {
#ifndef _WIN32
        enum call_status status = call_capture(user, p, d);
        if (status == CALL_COMPLETE)
            rl_orbis_stop("orbis-agc", "call capture complete");
        if (status == CALL_REFUSED)
            rl_orbis_stop("orbis-agc", "matched call capture refused");
        if (status == CALL_INVALID)
            rl_orbis_stop("orbis-agc", "call manifest refused");
#else
        rl_orbis_stop("orbis-agc", "call capture unavailable");
#endif
    }
    const char *reason = NULL;
    bool ok = rl_orbis_compute_launch(g_agc->kernels, g_agc->kernel_count, p, packet, d, &reason);
    if (reason)
        shader_miss(p, d, reason);
    return ok;
}

static void agc_diagnose(rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    if (p->error[0])
        rl_orbis_draw_catalog(g_agc, p, k, d);
}

static bool agc_draw(void *user, rl_orbis_pm4 *p, const rl_orbis_pm4_packet *k, const rl_orbis_pm4_draw *d)
{
    (void)user;
    return rl_orbis_draw_catalog(g_agc, p, k, d);
}

/** @brief julienhmmt/fork-AnyPS5 151dc7d3, docs/dev/debt/libSceAgcDriver.md:59:
 * FW 13.40 returned zero and executed a label on these six queues. The
 * two arguments and descriptor fields follow Submit/src/Acb.cpp:13 and
 * core/libs/SceTypes.hpp:2439. The single WRITE_DATA form is from authored
 * libSceAgcDriver/tests/Submit.cpp:370,386,439, not a firmware packet dump.
 */
static uint64_t release_100mhz(void *user)
{
    (void)user;
    return h_sceKernelReadTsc(NULL) / 10;
}

static void submit_commands(uint64_t addr, uint32_t count, bool acb, bool worker)
{
    rl_orbis_pm4_callbacks cb = { .flip = rl_orbis_videoout_command_flip, .wait_buffer = rl_orbis_videoout_wait_buffer,
                                  .dispatch = agc_dispatch, .draw = agc_draw };
    cb.acquire_range = rl_orbis_agc_acquire_range;
    if (!acb && rl_orbis_local_control("sceAgcDriverAddEqEvent"))
        cb.agc_eop_event = rl_orbis_agc_eop_event;
    if (rl_orbis_local_control("AgcReleaseClock")) {
        cb.timestamp = release_100mhz;
        cb.realtime = release_100mhz;
    }
    rl_orbis_pm4 *p = rl_orbis_pm4_new(&rl_orbis_pm4_gfx10, cb);
    if (!p)
        rl_orbis_stop("orbis-agc", "cannot allocate command processor");
    p->ordered_memory = true;
    p->diagnose_draw = agc_diagnose;
    p->shadow_draw = true;
    p->graphics_index = g_graphics_index;
    p->read = rl_orbis_agc_read;
    p->write = rl_orbis_agc_write;
    p->publish = rl_orbis_compute_publish;
    p->acb = acb;
    p->worker = worker;
    if (!acb && rl_orbis_local_control("AgcInitialContext"))
        rl_orbis_agc_initial_context(p);
    uint64_t writers[32] = {0};
    const char *folder = getenv("RELIFT_ORBIS_CALLS");
    if (!acb && folder && *folder) {
        p->launch_writers = writers;
        p->cb.user = (void *)folder;
    }
    if (!acb)
        rl_orbis_wave_submit(p);
    p->versioned_input = g_versioned_input && !acb && !p->observe && !p->observe_done && !p->launch_writers &&
                         rl_orbis_versions_allowed();
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    live.pm4 = p;
#endif
    rl_orbis_draw_submit(p, addr, count);
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    live = (struct live_scope){0};
#endif
    rl_orbis_pm4_free(p);
}

static void queue_resolve(agc_queue *q, uint64_t number, agc_result result)
{
    for (agc_ticket **link = &q->waiting; *link; link = &(*link)->next) {
        agc_ticket *ticket = *link;
        if (ticket->number == number) {
            *link = ticket->next;
            ticket->result = result;
            return;
        }
    }
}

static void *queue_loop(void *arg)
{
    agc_queue *q = arg;
    const bool acb = q != &queues[0];
    pthread_mutex_lock(&g_submit);
    for (;;) {
        while (!q->used && !atomic_load(&queue_cancel))
            pthread_cond_wait(&queue_ready, &g_submit);
        if (atomic_load(&queue_cancel))
            break;
        agc_work item = q->fifo[q->head];
        q->head = (q->head + 1) % 64;
        --q->used;
        if (!acb) {
            if (q->active) {
                pthread_mutex_unlock(&g_submit);
                rl_orbis_stop("orbis-agc", "AgcQueueWorkers: overlapping graphics walk");
            }
            q->active = q->retired + 1;
        }
#ifdef RL_ORBIS_TEST_LIVE_OWNER
        live_open_locked(true, acb, q->active);
#endif
        pthread_mutex_unlock(&g_submit);
        bool submitted = !rl_orbis_queue_cancelled();
        if (submitted)
            submit_commands(item.addr, item.count, acb, !item.synchronous);
#ifdef RL_ORBIS_TEST_LIVE_OWNER
        else
            live = (struct live_scope){0};
#endif
        rl_shadow_stop(SH_QUEUE);
        atomic_fetch_sub(&worker_outstanding, acb ? ACB_CREDIT : 1);
        pthread_mutex_lock(&g_submit);
        if (!acb) {
            if (q->active != q->retired + 1) {
                pthread_mutex_unlock(&g_submit);
                rl_orbis_stop("orbis-agc", "AgcQueueWorkers: lost graphics walk ownership");
            }
            q->active = 0;
        }
        if (submitted) {
            const bool closed = item.synchronous && rl_orbis_queue_cancelled();
            ++q->retired;
            if (item.synchronous) {
                queue_resolve(q, q->retired, closed ? AGC_CLOSED : AGC_RETIRED);
                pthread_cond_broadcast(&queue_ready);
            }
        }
    }
    q->done = true;
    pthread_mutex_unlock(&g_submit);
    return NULL;
}

static void queue_push(unsigned id, uint64_t addr, uint32_t count, bool synchronous)
{
    rl_shadow_stop(SH_QUEUE);
    agc_queue *q = &queues[id];
    const char *error = NULL;
    if (!g_agc || atomic_load(&queue_cancel))
        error = "queue closing";
    else if (q->issued == UINT64_MAX)
        error = "queue sequence exhausted";
    else if (q->used == 64)
        error = "queue full";
    else if (!q->started && pthread_create(&q->thread, NULL, queue_loop, q))
        error = "worker creation failed";
    if (error) {
        pthread_mutex_unlock(&g_submit);
        rl_orbis_stop("orbis-agc", "AgcQueueWorkers: %s", error);
    }
    q->started = true;
    agc_ticket ticket = { ++q->issued, AGC_PENDING, q->waiting };
    if (synchronous)
        q->waiting = &ticket;
    q->fifo[(q->head + q->used) % 64] = (agc_work){ addr, count, synchronous };
    ++q->used;
    atomic_fetch_add(&worker_outstanding, id ? ACB_CREDIT : 1);
    pthread_cond_broadcast(&queue_ready);
    while (synchronous && ticket.result == AGC_PENDING)
        if (pthread_cond_wait(&queue_ready, &g_submit)) {
            if (ticket.result == AGC_PENDING)
                queue_resolve(q, ticket.number, AGC_CLOSED);
            error = "queue wait failed";
            break;
        }
    if (ticket.result == AGC_CLOSED && !error)
        error = "queue closing";
    pthread_mutex_unlock(&g_submit);
    if (error)
        rl_orbis_stop("orbis-agc", "AgcQueueWorkers: %s", error);
}

void rl_orbis_queue_shutdown(void)
{
    rl_shadow_stop(SH_QUEUE);
    const uint64_t generation = atomic_load(&queue_generation);
    if (!atomic_load(&worker_mode))
        return;
    pthread_mutex_lock(&queue_closing);
    if (generation != atomic_load(&queue_generation) || !atomic_load(&worker_mode)) {
        pthread_mutex_unlock(&queue_closing);
        return;
    }
    atomic_store(&queue_cancel, true);
    uint64_t start = rl_clock_ns();
    for (;;) {
        pthread_mutex_lock(&g_submit);
        for (unsigned i = 0; i < 7; ++i)
            while (!queues[i].active && queues[i].waiting)
                queue_resolve(&queues[i], queues[i].waiting->number, AGC_CLOSED);
        pthread_cond_broadcast(&queue_ready);
        bool finished = !queues[0].active;
        for (unsigned i = 0; i < 7; ++i)
            finished &= !queues[i].started || queues[i].done;
        pthread_mutex_unlock(&g_submit);
        if (finished)
            break;
        if (rl_clock_ns() - start >= UINT64_C(4000000000))
            rl_orbis_stop("orbis-agc", "AgcQueueWorkers: teardown timeout");
        rl_sleep_ns(100000);
    }
    for (unsigned i = 0; i < 7; ++i) {
        if (!queues[i].started)
            continue;
        if (pthread_join(queues[i].thread, NULL))
            rl_orbis_stop("orbis-agc", "AgcQueueWorkers: join failed");
    }
    pthread_mutex_lock(&g_submit);
    memset(queues, 0, sizeof queues);
    atomic_store(&worker_outstanding, 0);
    pthread_mutex_unlock(&g_submit);
    pthread_mutex_unlock(&queue_closing);
}

/** @brief A guest child inherits the run at creation, even if it first
 * submits after a restart. Host callers without a guest thread are bound at
 * entry. Hold through descriptor fetch and acceptance, not ticket retirement.
 */
static void submission_lock(void)
{
    uint64_t generation = atomic_load(&accepting_generation);
    const rl_orbis_thread *t = rl_orbis_self();
    pthread_mutex_lock(&g_submit);
    if (!generation || generation != atomic_load(&accepting_generation) ||
        (t && t->submit_generation != generation)) {
        pthread_mutex_unlock(&g_submit);
        rl_orbis_stop("orbis-agc", "stale submission generation");
    }
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    if (live_descriptors != UINT64_MAX)
        ++live_descriptors;
#endif
}

uint64_t h_sceAgcDriverSubmitAcb(rl_orbis_call *k)
{
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    if (rl_ps_live_entry() != RL_LIVE_OK)
        return UINT64_MAX;
#endif
    submission_lock();
    rl_shadow_start();
    rl_shadow_stop(SH_ACB);
    const char *name = "sceAgcDriverSubmitAcb";
    switch ((uint32_t)k->a[0]) {
    case 0x20: case 0x30: case 0x40: case 0x50: case 0x57: case 0x58:
        break;
    default:
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported compute queue");
    }
    uint8_t descriptor[16];
    if (!k->a[1] || !rl_orbis_guest_accessible(k->a[1], sizeof descriptor, RL_VM_R) ||
        !shadow_copy(SH_DESCRIPTOR, k->a[1], descriptor, sizeof descriptor, false))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable ACB descriptor");
    uint32_t words[5];
    uint32_t count = rl_ld32(descriptor, 8);
    const bool release = count == 8 && rl_orbis_local_control("AgcReleaseClock");
    const bool stream = rl_orbis_local_control(name);
    if (!count || count > 0xfffff || (!stream && !release && count != sizeof words / sizeof *words))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported ACB dword count");
    if (rl_ld32(descriptor, 12))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported ACB flags or reserved bytes");
    uint64_t addr = rl_ld64(descriptor, 0);
    if (!g_agc || !addr || (addr & 3))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid ACB command buffer");
    if (stream) {
        if (addr > (UINT64_C(1) << 48) - count * 4 || !rl_orbis_agc_accessible(addr, count * 4, RL_VM_R))
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid ACB command span");
    } else if (release) {
        uint32_t packet[8];
        if (!shadow_copy(SH_COMMAND, addr, packet, sizeof packet, true) || packet[0] != 0xc0064900u)
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported ACB release packet");
    } else if (!shadow_copy(SH_COMMAND, addr, words, sizeof words, true)) {
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid ACB command buffer");
    }
    if (!stream && !release && (words[0] != 0xc0033700 || words[1] != 0x00100200))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported ACB packet or control");
    if (atomic_load(&worker_mode)) {
        static const unsigned ids[] = { 0x20, 0x30, 0x40, 0x50, 0x57, 0x58 };
        unsigned i = 0;
        while (ids[i] != (uint32_t)k->a[0])
            ++i;
        queue_push(i + 1, addr, count, false);
        return 0;
    }
    if (stream || release) {
#ifdef RL_ORBIS_TEST_LIVE_OWNER
        live_open_locked(false, true, 0);
#endif
        submit_commands(addr, count, true, false);
        pthread_mutex_unlock(&g_submit);
        return 0;
    }
    uint64_t dst = (uint64_t)words[3] << 32 | words[2];
    if (dst && !(dst & 3))
        rl_shadow_access(SH_LABEL, dst, sizeof words[4], true);
    if (!dst || (dst & 3) || !rl_orbis_agc_write(dst, &words[4], sizeof words[4]))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid ACB label destination");
    pthread_mutex_unlock(&g_submit);
    return 0;
}

/** @brief Single DCB, observed control bytes zero and one. The local caller adjusts
 * the address by bytes and the count by rounded-up dwords. Mihawk's MIT
 * PS5_Mesa 25771336, radv_ps5_platform.c:radv_ps5_submit, independently
 * confirms the word count and zero success. No guest SPIR-V is accepted.
 */
uint64_t h_sceAgcDriverSubmitDcb(rl_orbis_call *k)
{
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    if (rl_ps_live_entry() != RL_LIVE_OK)
        return UINT64_MAX;
#endif
    submission_lock();
    rl_shadow_start();
    rl_shadow_stop(SH_QUEUE);
    uint8_t record[13];
    uint64_t addr;
    uint32_t count;
    if (!rl_orbis_guest_accessible(k->a[0], sizeof record, RL_VM_R) || !shadow_copy(SH_DESCRIPTOR, k->a[0], record, sizeof record, false))
        rl_orbis_stop("orbis-agc", "unreadable DCB descriptor at %#" PRIx64, k->a[0]);
    memcpy(&addr, record, 8);
    memcpy(&count, record + 8, 4);
    if (!count || count > 0xfffff)
        rl_orbis_stop("orbis-agc", "unsupported DCB dword count %u", count);
    if (record[12] > 1)
        rl_orbis_stop("orbis-agc", "unsupported DCB flags %#x", record[12]);
    if ((addr & 3) || !rl_orbis_guest_accessible(addr, count * 4, RL_VM_R))
        rl_orbis_stop("orbis-agc", "unaligned or unreadable command buffer at %#" PRIx64, addr);
    if (!g_agc)
        rl_orbis_stop("orbis-agc", "submission outside a gfx10 program");
    if (atomic_load(&worker_mode)) {
        queue_push(0, addr, count, record[12] != 0);
        return 0;
    }
#ifdef RL_ORBIS_TEST_LIVE_OWNER
    live_open_locked(false, false, 0);
#endif
    submit_commands(addr, count, false, false);
    pthread_mutex_unlock(&g_submit);
    return 0;
}

uint64_t h_sceAgcSuspendPoint(rl_orbis_call *k)
{
    const char *name = "sceAgcSuspendPoint";
    static atomic_bool logged;
    if (!rl_orbis_local_control(name) ||
        (!rl_orbis_videoout_flip_active() && !(atomic_load(&worker_mode) && !rl_orbis_queue_cancelled() && atomic_load(&worker_outstanding)))) {
        rl_orbis_stop_graphics_query(name, k->a);
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "unverified suspension contract");
    }
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; no suspension requested while a submission or flip is pending", name);
    return 0;
}

uint64_t h_sceRandomGetRandomNumber(rl_orbis_call *k)
{
    uint64_t dst = k->a[0], size = k->a[1];
    uint8_t bytes[64];
    if (!size)
        return 0;
    if (!dst || size > sizeof bytes)
        return UINT32_C(0x817c0016);
    if (!rl_orbis_guest_accessible(dst, size, RL_VM_W))
        rl_orbis_stop("orbis-random", "sceRandomGetRandomNumber: unwritable destination");
    if (!rl_host_random(bytes, size))
        rl_orbis_stop("orbis-random", "sceRandomGetRandomNumber: host entropy unavailable");
    if (!rl_orbis_write(dst, bytes, size))
        rl_orbis_stop("orbis-random", "sceRandomGetRandomNumber: destination write failed");
    return 0;
}

const rl_orbis_hle *rl_orbis_hle_find(uint64_t nid)
{
    size_t lo = 0, hi = rl_orbis_hle_count;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2;
        uint64_t v = rl_orbis_hle_table[mid].nid;
        if (v == nid)
            return &rl_orbis_hle_table[mid];
        if (v < nid)
            lo = mid + 1;
        else
            hi = mid;
    }
    return NULL;
}

static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-";

void rl_orbis_nid_text(uint64_t nid, char out[12])
{
    unsigned __int128 wide = (unsigned __int128)nid << 2;
    for (int i = 0; i < 11; i++)
        out[i] = ALPHABET[(unsigned)((wide >> (6 * (10 - i))) & 63)];
    out[11] = 0;
}

bool rl_orbis_nid_parse(const char *text, uint64_t *nid)
{
    if (!text || strlen(text) != 11)
        return false;
    unsigned __int128 wide = 0;
    for (int i = 0; i < 11; i++) {
        const char *p = strchr(ALPHABET, text[i]);
        if (!p || !text[i])
            return false;
        wide = (wide << 6) | (unsigned)(p - ALPHABET);
    }
    if (wide & 3)
        return false;
    *nid = (uint64_t)(wide >> 2);
    return true;
}

const char *rl_orbis_or_unknown(const char *s) { return s ? s : "unknown"; }

size_t rl_orbis_import_count(void) { return g_nbound; }

uint64_t rl_orbis_thread_return_address(void) { return rl_orbis_stub_base() + (uint64_t)g_nbound * RL_ORBIS_STUB_SIZE; }

uint64_t rl_orbis_host_return(void) { return rl_orbis_thread_return_address() + RL_ORBIS_STUB_SIZE; }

static bool in_stubs(uint64_t target)
{
    uint64_t base = rl_orbis_stub_base();
    return target >= base && target < base + (uint64_t)g_nbound * RL_ORBIS_STUB_SIZE && (target - base) % RL_ORBIS_STUB_SIZE == 0;
}

uint64_t rl_orbis_stub_address(size_t i) { return i < g_nbound ? rl_orbis_stub_base() + (uint64_t)i * RL_ORBIS_STUB_SIZE : 0; }

static void clear_bound(void)
{
    for (size_t i = 0; i < g_nbound; i++) {
        free(g_bound[i].library);
        free(g_bound[i].module);
    }
    free(g_bound);
    g_bound = NULL;
    g_nbound = 0;
}

static bool hle_library_matches(const rl_orbis_hle *hle, const char *library, unsigned profile)
{
    static const struct { uint64_t nid; const char *source, *alias; unsigned profile; } aliases[] = {
        { UINT64_C(0x9fcf2fc770b99d6f), "libkernel", "libScePosix", RL_ORBIS_HLE_PS5 },
        { UINT64_C(0x13a6a8df8c0fc3e5), "libkernel", "libScePosix", RL_ORBIS_HLE_PS5 },
        { UINT64_C(0x148b37fd4413f6c8), "libkernel", "libScePosix", RL_ORBIS_HLE_PS5 },
        { UINT64_C(0x5ecf617620fbb000), "libkernel", "libScePosix", RL_ORBIS_HLE_PS5 },
    };
    if (!hle->library)
        return true;
    if (!library)
        return false;
    if (!strcmp(hle->library, library))
        return true;
    for (size_t i = 0; i < sizeof aliases / sizeof aliases[0]; ++i)
        if (aliases[i].nid == hle->nid && aliases[i].profile == profile &&
            !strcmp(aliases[i].source, hle->library) && !strcmp(aliases[i].alias, library))
            return true;
    return false;
}

bool rl_orbis_is_ps5(void) { return g_agc != NULL; }

int rl_orbis_bind_imports(const rl_orbis_import *imports, size_t count)
{
    clear_bound();
    uint64_t capacity = (rl_orbis_vm()->size - rl_orbis_stub_base()) / RL_ORBIS_STUB_SIZE;
    if (count && (!imports || capacity < 2 || count > capacity - 2))
        return -1;
    if (count) {
        g_bound = calloc(count, sizeof *g_bound);
        if (!g_bound)
            return -1;
    }
    const unsigned profile = rl_orbis_is_ps5() ? RL_ORBIS_HLE_PS5 : RL_ORBIS_HLE_PS4;
    for (size_t i = 0; i < count; i++) {
        g_bound[i].nid = imports[i].nid;
        g_bound[i].library = imports[i].library ? strdup(imports[i].library) : NULL;
        g_bound[i].module = imports[i].module ? strdup(imports[i].module) : NULL;
        const rl_orbis_hle *hle = rl_orbis_hle_find(imports[i].nid);
        if (hle && (!(hle->profiles & profile) || !hle_library_matches(hle, imports[i].library, profile)))
            hle = NULL;
        g_bound[i].hle = hle;
        g_nbound = i + 1;
        uint64_t stub = rl_orbis_stub_address(i);
        if (!rl_orbis_write(imports[i].slot, &stub, 8))
            return -1;
    }
    return 0;
}

static uint64_t pop_return(rl_ctx *c, uint8_t *mem)
{
    uint64_t ra = rl_ld64(mem, c->r[RL_X64_RSP]);
    c->r[RL_X64_RSP] += 8;
    return ra;
}

static const char *const detail_libraries[] = {
    "libSceAudioOut2", "libSceAjm", "libSceAcm", "libSceSaveData_native", "libSceAppContent",
    "libSceAgc", "libSceAgcDriver", "libSceVideoOut",
    "libSceAmpr", "libSceAvPlayer", "libSceContentDelete", "libSceContentExport",
    "libSceFont", "libSceHttp", "libSceHttp2", "libSceLibcInternal",
    "libSceLibcInternalExt", "libScePlayGo", "libSceRandom", "libSceRtc",
    "libSceShare", "libSceSigninDialog", "libSceSsl", "libSceSysmodule",
    "libSceUserService", "libSceWebBrowserDialog", "libkernel",
};

static const struct {
    uint64_t nid;
    unsigned library;
    const char *name;
} detail_imports[] = {
    { UINT64_C(0x64fe1eeeb9733949), 3, "sceSaveDataMount3" },
    { UINT64_C(0xb96e2f7d3c0c415a), 3, "sceSaveDataUmount2" },
    { UINT64_C(0x47d940f363ab68db), 4, "sceAppContentInitialize" },
    { UINT64_C(0xf7d6fcd88297a47e), 4, "sceAppContentAppParamGetInt" },
    { UINT64_C(0x75ad529bcfd00e85), 5, "sceAgcAcbAtomicMemGetSize" },
    { UINT64_C(0xab23366f16053c09), 5, "sceAgcAcbCondExec" },
    { UINT64_C(0xa332b304fe1a922e), 5, "sceAgcAcbCondExecGetSize" },
    { UINT64_C(0xd19386d2373d9d18), 5, "sceAgcAcbRewindGetSize" },
    { UINT64_C(0x93f269c91d9d6003), 5, "sceAgcAsyncCondExecPatchSetEnd" },
    { UINT64_C(0x3915acc486e4e131), 5, "sceAgcCondExecPatchSetEnd" },
    { UINT64_C(0xa33eb342ad49c021), 5, "sceAgcDcbAtomicMemGetSize" },
    { UINT64_C(0xabcf2543e18fe589), 5, "sceAgcDcbDrawIndex" },
    { UINT64_C(0x0b897d7c1d7bb7cc), 5, "sceAgcDcbEventWriteGetSize" },
    { UINT64_C(0x4fac6e570d0a509a), 5, "sceAgcDebugRaiseException" },
    { UINT64_C(0x325130d5f7977238), 5, "sceAgcQueueEndOfPipeActionPatchData" },
    { UINT64_C(0xce2540df0869de9e), 5, "sceAgcRewindPatchSetRewindState" },
    { UINT64_C(0x2b699c88d5715021), 5, "sceAgcSetNop" },
    { UINT64_C(0x87dcfafb4844c9d9), 5, "sceAgcSuspendPoint" },
    { UINT64_C(0x4f4ca7418de61ffd), 7, "sceVideoOutClearFlipMaster" },
    { UINT64_C(0xa40f31c5ac9297b0), 7, "sceVideoOutSetGlobalBlendSpace" },
    { UINT64_C(0x379283b642238c9e), 7, "sceVideoOutUnregisterBuffers" },
    { UINT64_C(0x6bcb8bcd863ffed3), 8, "sceAmprAprCommandBufferConstructor" },
    { UINT64_C(0x42cd71b6994aa345), 8, "sceAmprAprCommandBufferDestructor" },
    { UINT64_C(0x990d7afd074abfb9), 8, "sceAmprAprCommandBufferReadFile" },
    { UINT64_C(0xf1a23b47b59a3a57), 8, "sceAmprCommandBufferConstructor" },
    { UINT64_C(0x1ae72109379fb99c), 8, "sceAmprCommandBufferDestructor" },
    { UINT64_C(0x1a7c4a38711ac219), 8, "sceAmprCommandBufferGetCurrentOffset" },
    { UINT64_C(0x6da40ef5ecf680be), 8, "sceAmprCommandBufferReset" },
    { UINT64_C(0x37f1523c0e12de72), 8, "sceAmprCommandBufferSetBuffer" },
    { UINT64_C(0x8f4fb7b893316096), 8, "sceAmprCommandBufferWriteAddress_04_00" },
    { UINT64_C(0x28c7046beac7b08a), 9, "sceAvPlayerAddSource" },
    { UINT64_C(0x3642700f32a6225c), 9, "sceAvPlayerClose" },
    { UINT64_C(0x38324adac9fdc380), 9, "sceAvPlayerEnableStream" },
    { UINT64_C(0x5a7a7539572b6609), 9, "sceAvPlayerGetAudioData" },
    { UINT64_C(0x77c15c6f37c0750c), 9, "sceAvPlayerGetStreamInfo" },
    { UINT64_C(0x25d92c42ef2935d4), 9, "sceAvPlayerGetVideoDataEx" },
    { UINT64_C(0xa3d79646448bf8ce), 9, "sceAvPlayerInitEx" },
    { UINT64_C(0x51b42861ac0eb1f6), 9, "sceAvPlayerIsActive" },
    { UINT64_C(0x5c2f7033ec542f3f), 9, "sceAvPlayerJumpToTime" },
    { UINT64_C(0xf72e6ff9f18de169), 9, "sceAvPlayerPause" },
    { UINT64_C(0x1c3d58295536ebf3), 9, "sceAvPlayerPostInit" },
    { UINT64_C(0xc399a80013709d16), 9, "sceAvPlayerResume" },
    { UINT64_C(0x113e06aff52ed3bb), 9, "sceAvPlayerStart" },
    { UINT64_C(0x642d7bc37bc1e4ba), 9, "sceAvPlayerStop" },
    { UINT64_C(0x85d4f247309741e4), 9, "sceAvPlayerStreamCount" },
    { UINT64_C(0xe83154902c102daf), 12, "sceFontCharacterGetBidiLevel" },
    { UINT64_C(0xbf31ecdc2f255899), 12, "sceFontCloseFont" },
    { UINT64_C(0x03d715314b44a786), 13, "sceHttpInit" },
    { UINT64_C(0x224fcaa4b4e57fb4), 13, "sceHttpTerm" },
    { UINT64_C(0x62e396ddd0c02987), 13, "sceHttpUriEscape" },
    { UINT64_C(0xdc909ede509b43c0), 14, "sceHttp2Init" },
    { UINT64_C(0x653e0e0c3d93b3da), 15, "Need_sceLibcInternal" },
    { UINT64_C(0xce57c41fc166c940), 15, "_Stoul" },
    { UINT64_C(0xcfe3fec429d62c19), 15, "_ZdlPv" },
    { UINT64_C(0xb6cbc49a77a7cf8f), 15, "__cxa_atexit" },
    { UINT64_C(0x1f67bcb7949c4067), 15, "__cxa_finalize" },
    { UINT64_C(0xcebd3de04437f56c), 15, "__cxa_pure_virtual" },
    { UINT64_C(0x2f54814e40be0afc), 15, "abort" },
    { UINT64_C(0x99f1dd25322f86ea), 15, "sceLibcMspaceMallocStats" },
    { UINT64_C(0x356b53375d1c2731), 16, "sceLibcHeapGetTraceInfo" },
    { UINT64_C(0x51ca352347650e2f), 17, "scePlayGoClose" },
    { UINT64_C(0xef77c5d4c154f210), 17, "scePlayGoGetChunkId" },
    { UINT64_C(0x367ef32b09c0e6ad), 17, "scePlayGoGetToDoList" },
    { UINT64_C(0xb6ce8695938a46b1), 17, "scePlayGoInitialize" },
    { UINT64_C(0x3351a66b5a1cac61), 17, "scePlayGoOpen" },
    { UINT64_C(0xe0001c4d4f51dd73), 17, "scePlayGoSetInstallSpeed" },
    { UINT64_C(0x30f7b411e04633f1), 17, "scePlayGoTerminate" },
    { UINT64_C(0xd7c076352d72f545), 19, "sceRtcGetCurrentTick" },
    { UINT64_C(0x6c311554fe1b4e34), 19, "sceRtcSetTime_t" },
    { UINT64_C(0x9a56067e6a84ddf4), 21, "sceSigninDialogInitialize" },
    { UINT64_C(0x2d79664ba3ef25d5), 21, "sceSigninDialogTerminate" },
    { UINT64_C(0x070df59624c54f70), 21, "sceSigninDialogUpdateStatus" },
    { UINT64_C(0x85da551140c55b7b), 22, "sceSslInit" },
    { UINT64_C(0xd0ad7243a2effd87), 22, "sceSslTerm" },
    { UINT64_C(0xe1f539caf3a4546e), 23, "sceSysmoduleGetModuleInfoForUnwind" },
    { UINT64_C(0x7cc3f934750e68c9), 23, "sceSysmoduleIsLoaded" },
    { UINT64_C(0x83c70cdfd11467aa), 23, "sceSysmoduleLoadModule" },
    { UINT64_C(0x791d9b6450005344), 23, "sceSysmoduleUnloadModule" },
    { UINT64_C(0xc28369bbee3944b9), 24, "sceUserServiceGetAgeLevel" },
    { UINT64_C(0xfec0f4da6143061e), 24, "sceUserServiceGetGamePresets" },
    { UINT64_C(0x0299186876fc49e9), 26, "sceKernelAprGetFileStat" },
    { UINT64_C(0xc397dc086faddf58), 26, "sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizes" },
    { UINT64_C(0x0be2a1b5b6f1da0f), 26, "sceKernelAprResolveFilepathsWithPrefixToIdsAndFileSizesForEach" },
    { UINT64_C(0x784e12ce5f2c8a5f), 26, "sceKernelAprSubmitCommandBuffer" },
    { UINT64_C(0x012a16e5613f50fa), 26, "sceKernelAprSubmitCommandBufferAndGetResult" },
    { UINT64_C(0xaaf3140b2c9a0922), 26, "sceKernelAprSubmitCommandBufferAndGetId" },
    { UINT64_C(0x3a6afd5fe6264fb2), 26, "sceKernelAprSubmitCommandBuffer_TEST" },
    { UINT64_C(0xd1eaecd4de02f426), 26, "sceKernelAprSubmitCommandBufferAndGetResult_TEST" },
    { UINT64_C(0xaeac05288e0f0223), 26, "sceKernelAprWaitCommandBuffer" },
    { UINT64_C(0xd0d4c737534a38d2), 26, "sceKernelConvertLocaltimeToUtc" },
    { UINT64_C(0xfe8e6e103a4dfa86), 26, "sceKernelConvertUtcToLocaltime" },
    { UINT64_C(0x38c0d128a019f08e), 26, "sceKernelDebugRaiseException" },
    { UINT64_C(0xcc4ff05c86632e83), 26, "sceKernelDebugRaiseExceptionOnReleaseMode" },
    { UINT64_C(0xa72e8bf2389500df), 26, "sceKernelGetSanitizerMallocReplaceExternal" },
    { UINT64_C(0x6e7671620005780d), 26, "sceKernelGetSanitizerNewReplaceExternal" },
    { UINT64_C(0x8e1fbc5e22b82de1), 26, "sceKernelIsAddressSanitizerEnabled" },
    { UINT64_C(0xde4ea4c7fcce3924), 26, "sceKernelMlock" },
    { UINT64_C(0xf5b7dd2c8caec026), 26, "sceKernelMtypeprotect" },
    { UINT64_C(0x108ff9fe396ad9d1), 26, "scePthreadGetthreadid" },
    { UINT64_C(0x163738fe7d7ecb68), 26, "__elf_phdr_match_addr" },
    { UINT64_C(0x91bc385071d2632d), 26, "__pthread_cxa_finalize" },
    { UINT64_C(0x3aede22f569bbe78), 26, "__stack_chk_fail" },
    { UINT64_C(0x72b6f98fb9a49357), 26, "_is_signal_return" },
    { UINT64_C(0xa7911c41e11e2401), 26, "_sceKernelRtldSetApplicationHeapAPI" },
    { UINT64_C(0xf0e9d65e581096fa), 26, "_sceKernelRtldThreadAtexitDecrement" },
    { UINT64_C(0x4f3e113540816c62), 26, "_sceKernelRtldThreadAtexitIncrement" },
    { UINT64_C(0xa41ff2199da743da), 26, "_sceKernelSetThreadAtexitCount" },
    { UINT64_C(0x5a109cd70dc48522), 26, "_sceKernelSetThreadAtexitReport" },
    { UINT64_C(0xacd856cfe96f38c5), 26, "_sceKernelSetThreadDtors" },
    { UINT64_C(0x8479594149e5c523), 26, "getrusage" },
    { UINT64_C(0x4694092552938853), 26, "sceKernelGetModuleInfoForUnwind" },
    { UINT64_C(0x7fb28139a7f2b17a), 26, "sceKernelGetModuleInfoFromAddr" },
    { UINT64_C(0xfd84d6faa5dcdc24), 26, "sceKernelInternalMemoryGetModuleSegmentInfo" },
};

static const char *detail_import_name(const bound *b)
{
    if (!g_agc || !b->library)
        return NULL;
    for (size_t i = 0; i < sizeof detail_imports / sizeof detail_imports[0]; i++)
        if (detail_imports[i].nid == b->nid && !strcmp(b->library, detail_libraries[detail_imports[i].library]))
            return detail_imports[i].name;
    for (size_t i = 0; i < sizeof service_import_stops / sizeof service_import_stops[0]; i++)
        if (service_import_stops[i].nid == b->nid && !strcmp(b->library, service_import_stops[i].library))
            return service_import_stops[i].name;
    return NULL;
}

void rl_orbis_stop_graphics_query(const char *name, const uint64_t args[6])
{
    static const struct { const char *api, *check; } checks[] = {
        { "sceAgcAcbAtomicMemGetSize", "atomic reservation inputs" },
        { "sceAgcAcbCondExec", "compute predicate and skip span" },
        { "sceAgcAcbCondExecGetSize", "compute predicate reservation" },
        { "sceAgcAcbRewindGetSize", "compute rewind reservation" },
        { "sceAgcAcbWaitRegMem", "compute compare and mask" },
        { "sceAgcAcbWriteData", "compute destination and payload" },
        { "sceAgcAcquireMemSetEngine", "engine patch mask" },
        { "sceAgcAsyncCondExecPatchSetEnd", "compute skip origin" },
        { "sceAgcCbSetShRegistersDirect", "sparse SH list and count" },
        { "sceAgcCondExecPatchSetEnd", "draw skip origin" },
        { "sceAgcDcbAtomicMemGetSize", "atomic reservation inputs" },
        { "sceAgcDcbContextStateOp_0100", "context operation and packet payload" },
        { "sceAgcDcbEventWriteGetSize", "event reservation" },
        { "sceAgcDcbSetIndexSize_0600", "width and restart encoding" },
        { "sceAgcDcbWaitRegMem", "draw compare and mask" },
        { "sceAgcDebugRaiseException", "exception contract" },
        { "sceAgcFuseShaderHalves_0200", "fusion register merge" },
        { "sceAgcGetFusedShaderSize_0080", "fusion size and alignment" },
        { "sceAgcInit_0090", "version and initialization state" },
        { "sceAgcJumpPatchSetTarget_0300", "target and length masks" },
        { "sceAgcQueueEndOfPipeActionPatchAddress", "address patch mask" },
        { "sceAgcQueueEndOfPipeActionPatchData", "data patch mask" },
        { "sceAgcRewindPatchSetRewindState", "rewind state mask" },
        { "sceAgcSetNop", "in-place packet length" },
        { "sceAgcSuspendPoint", "suspension contract" },
        { "sceVideoOutClearFlipMaster", "port ownership transition" },
        { "sceVideoOutLatencyControlWaitBeforeInput", "input wait condition" },
        { "sceVideoOutLatencyMeasureSetStartPoint", "clock and timestamp effect" },
        { "sceVideoOutSetGlobalBlendSpace", "blend-space selector" },
        { "sceVideoOutUnregisterBuffers", "registered slot lifetime" },
    };
    for (unsigned i = 0; i < sizeof checks / sizeof checks[0]; ++i) {
        if (strcmp(name, checks[i].api))
            continue;
        unsigned nonzero = 0, small = 0;
        for (unsigned j = 0; j < 6; ++j) {
            nonzero += args[j] != 0;
            small += args[j] != 0 && args[j] <= 255;
        }
        char event[24] = "";
        if (!strcmp(name, "sceAgcDcbEventWriteGetSize")) {
            if (args[0] <= 255)
                snprintf(event, sizeof event, " event=%u", (unsigned)args[0]);
            else
                snprintf(event, sizeof event, " event=large");
        }
        char reason[144];
        snprintf(reason, sizeof reason, "import is not implemented: unverified %s; nonzero=%u small=%u%s",
                 checks[i].check, nonzero, small, event);
        rl_orbis_stop_import_args(args, "orbis-import-abi", name, reason);
    }
}

static void stop_module_query(const char *name, const uint64_t args[6])
{
    rl_orbis_stop_graphics_query(name, args);
    if (!strcmp(name, "sceAgcCreateInterpolantMapping_10000"))
        rl_orbis_stop_interpolants(args, name);
    if (!strncmp(name, "sceKernelAprSubmitCommandBuffer", sizeof "sceKernelAprSubmitCommandBuffer" - 1) ||
        !strcmp(name, "sceKernelAprWaitCommandBuffer"))
        rl_orbis_stop("orbis-apr", "%s: unsupported submit or wait variant", name);
    const char *reason;
    if (!strcmp(name, "sceKernelGetModuleInfoForUnwind"))
        reason = "unverified module name/visibility";
    else if (!strcmp(name, "sceKernelInternalMemoryGetModuleSegmentInfo"))
        rl_orbis_stop_import_args(args, "orbis-import-abi", name, "unverified libkernel text address/size");
    else
        return;

    char match[168] = "no staged image segment";
    uint64_t addr = args[0];
    const rl_orbis_image *image = rl_orbis_staged_image(addr);
    if (image) {
        for (size_t i = 0; i < image->segment_count; i++) {
            const rl_orbis_image_segment *segment = &image->segments[i];
            if (addr >= segment->addr && addr - segment->addr < segment->size) {
                snprintf(match, sizeof match, "staged image[%zu] segment[%zu] base=%#" PRIx64 " address=%#" PRIx64 " size=%#" PRIx64,
                         (size_t)(image - g_agc->images), i, image->base, segment->addr, segment->size);
                break;
            }
        }
    }
    char size_text[28];
    uint64_t size;
    if (args[2] && rl_orbis_guest_accessible(args[2], sizeof size, RL_VM_R) && rl_orbis_read(args[2], &size, sizeof size))
        snprintf(size_text, sizeof size_text, "0x%016" PRIx64, size);
    else
        snprintf(size_text, sizeof size_text, "%s", args[2] ? "unreadable" : "null");
    char detail[224];
    snprintf(detail, sizeof detail, "%s; caller st_size=%s", match, size_text);
    rl_orbis_stop_import_args_detail(args, "orbis-import-abi", name, reason, detail);
}

_Noreturn void rl_orbis_stop_named_import(const char *name, const uint64_t args[6])
{
    char slots[7] = {0}, extra[64] = {0};
    unsigned nonzero = 0, small = 0;
    for (unsigned j = 0; j < 6; ++j) {
        slots[j] = !args[j] ? '0' : args[j] <= UINT8_MAX ? 's' : args[j] <= UINT16_MAX ? 'm' : 'W';
        nonzero += args[j] != 0;
        small += slots[j] == 's';
    }
    if ((!strcmp(name, "scePlayGoGetChunkId") || !strcmp(name, "scePlayGoGetToDoList")) && args[2] <= UINT16_MAX)
        snprintf(extra, sizeof extra, " count=%u", (unsigned)args[2]);
    else if ((!strcmp(name, "sceHttpInit") || !strcmp(name, "sceNpWebApi2ReadData") ||
              !strcmp(name, "_ZN3sce4Json6Parser5parseERNS0_5ValueEPKcm")) && args[2] <= UINT16_MAX)
        snprintf(extra, sizeof extra, " size=%u", (unsigned)args[2]);
    else if ((!strcmp(name, "sceNpGameIntentGetPropertyValueString") || !strcmp(name, "sceSaveDataSetParam")) &&
             args[3] <= UINT16_MAX)
        snprintf(extra, sizeof extra, " size=%u", (unsigned)args[3]);
    else if (!strcmp(name, "sceNetResolverStartNtoa") && args[4] <= UINT8_MAX && args[5] <= UINT8_MAX)
        snprintf(extra, sizeof extra, " retry=%u flags=%u", (unsigned)args[4], (unsigned)args[5]);
    else if (!strcmp(name, "sceNetResolverCreate") && args[2] <= UINT8_MAX)
        snprintf(extra, sizeof extra, " flags=%u", (unsigned)args[2]);
    else if (!strcmp(name, "sceNetGetMacAddress") && args[1] <= UINT8_MAX)
        snprintf(extra, sizeof extra, " flags=%u", (unsigned)args[1]);
    char reason[128];
    snprintf(reason, sizeof reason, "import is not implemented; nonzero=%u small=%u slots=%s%s",
             nonzero, small, slots, extra);
    rl_orbis_stop_import_args(args, "orbis-import-abi", name, reason);
}

uint64_t h__sceKernelRtldThreadAtexitIncrement(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *name = "_sceKernelRtldThreadAtexitIncrement";
    if (!rl_orbis_local_control(name) || !k->a[0] || !rl_orbis_guest_accessible(k->a[0], 8, RL_VM_R))
        rl_orbis_stop_named_import(name, k->a);
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: assumed success; no thread atexit count increment", name);
    return 0;
}

static uint64_t startup_registration(rl_orbis_call *k, const char *name, bool valid, atomic_bool *used, const char *effect)
{
    if (!rl_orbis_local_control(name) || !valid || atomic_exchange(used, true))
        rl_orbis_stop_named_import(name, k->a);
    rl_log(RL_LOG_WARN, "orbis-assume", "%s: %s (inferred, not measured)", name, effect);
    return 0;
}

uint64_t h__sceKernelSetThreadAtexitCount(rl_orbis_call *k)
{
    static atomic_bool used;
    return startup_registration(k, "_sceKernelSetThreadAtexitCount", rl_orbis_guest_accessible(k->a[0], 1, RL_VM_X), &used,
                                "assumed success; no count callback registered");
}

uint64_t h__sceKernelSetThreadAtexitReport(rl_orbis_call *k)
{
    static atomic_bool used;
    return startup_registration(k, "_sceKernelSetThreadAtexitReport", rl_orbis_guest_accessible(k->a[0], 1, RL_VM_X), &used,
                                "assumed success; no report callback registered");
}

static _Atomic uint64_t application_heap_table;

uint64_t h__sceKernelRtldSetApplicationHeapAPI(rl_orbis_call *k)
{
    static atomic_bool used;
    const uint64_t addr = k->a[0];
    const uint64_t result = startup_registration(k, "_sceKernelRtldSetApplicationHeapAPI",
                                                 addr && rl_orbis_guest_accessible(addr, 1, RL_VM_R), &used,
                                                 "assumed success; loader does not use the application heap table");
    atomic_store(&application_heap_table, addr);
    return result;
}

uint64_t h_sceKernelGetSanitizerNewReplaceExternal(rl_orbis_call *k)
{
    static atomic_bool used;
    return startup_registration(k, "sceKernelGetSanitizerNewReplaceExternal", true, &used,
                                "assumed null result; no replacement supplied");
}

uint64_t h_sceKernelGetSanitizerMallocReplaceExternal(rl_orbis_call *k)
{
    static atomic_bool used;
    return startup_registration(k, "sceKernelGetSanitizerMallocReplaceExternal", true, &used,
                                "assumed null result; no replacement supplied");
}

uint64_t h_sceTextToSpeech2Initialize(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *name = "sceTextToSpeech2Initialize";
    if (!rl_orbis_local_control(name))
        rl_orbis_stop_named_import(name, k->a);
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred EOPNOTSUPP; no speech engine started", name);
    return UINT32_C(0x8002002d);
}

uint64_t h_sceVideoOutSetGlobalBlendSpace(rl_orbis_call *k)
{
    static atomic_bool warned;
    const char *name = "sceVideoOutSetGlobalBlendSpace";
    if (!rl_orbis_local_control(name) || k->a[0] != 1) {
        rl_orbis_stop_graphics_query(name, k->a);
        rl_orbis_stop_named_import(name, k->a);
    }
    if (!atomic_exchange(&warned, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: inferred success for first argument 1; no blend-space change applied", name);
    return 0;
}

static bool local_unbound_service(const char *name, uint64_t *result)
{
    static const struct {
        const char *name;
        uint32_t error;
    } calls[] = {
        { "sceFontCharacterGetBidiLevel", UINT32_C(0x8002002d) },
        { "sceSigninDialogOpen", UINT32_C(0x80550006) },
        { "sceNpCommerceDialogInitialize", UINT32_C(0x80550006) },
        { "sceNpCommerceDialogOpen", UINT32_C(0x80550006) },
        { "sceNpCommerceShowPsStoreIcon", UINT32_C(0x80550006) },
        { "sceNpEntitlementAccessGetAddcontEntitlementInfo", UINT32_C(0x80550006) },
        { "sceSaveDataDialogInitialize", UINT32_C(0x8002002d) },
        { "sceSaveDataDialogOpen", UINT32_C(0x8002002d) },
        { "sceMsgDialogInitialize", UINT32_C(0x8002002d) },
        { "sceMsgDialogOpen", UINT32_C(0x8002002d) },
        { "sceImeDialogGetPanelSizeExtended", UINT32_C(0x8002002d) },
    };
    if (!rl_orbis_local_control(name))
        return false;
    for (size_t i = 0; i < sizeof calls / sizeof calls[0]; ++i) {
        if (!strcmp(name, calls[i].name)) {
            *result = calls[i].error;
            return true;
        }
    }
    return false;
}

static uint64_t call_import(rl_ctx *c, uint8_t *mem)
{
    size_t i = (size_t)((c->pc - rl_orbis_stub_base()) / RL_ORBIS_STUB_SIZE);
    const bound *b = &g_bound[i];
    uint64_t site = rl_ld64(mem, c->r[RL_X64_RSP]);
    rl_orbis_call k = { .c = c, .mem = mem, .a = { c->r[RL_X64_RDI], c->r[RL_X64_RSI], c->r[RL_X64_RDX], c->r[RL_X64_RCX], c->r[RL_X64_R8], c->r[RL_X64_R9] } };
    rl_orbis_thread *self = rl_orbis_self();
    const char *name = b->hle ? b->hle->name : detail_import_name(b);
    if (self)
        __atomic_store_n(&self->last_import, name ? name : "unknown", __ATOMIC_RELAXED);
    if (!b->hle) {
        if (name) {
            uint64_t result;
            if (local_unbound_service(name, &result)) {
                c->r[RL_X64_RAX] = result;
                return pop_return(c, mem);
            }
            stop_module_query(name, k.a);
            rl_orbis_stop_named_import(name, k.a);
        }
        char text[12];
        rl_orbis_nid_text(b->nid, text);
        rl_orbis_stop("orbis-nid", "import %s (nid %#" PRIx64 ") of library %s, module %s is not implemented; called from %#" PRIx64,
                      text, b->nid, rl_orbis_or_unknown(b->library), rl_orbis_or_unknown(b->module), site);
    }
    uint64_t ret = pop_return(c, mem);
    uint64_t v = b->hle->fn(&k);
    if (k.leave || rl_orbis_pending(c))
        return RL_PENDING;
    c->r[RL_X64_RAX] = v;
    return ret;
}

_Noreturn void rl_orbis_native_fault(const rl_ctx *c, const rl_x64_image_stop *stop)
{
    char summary[128], detail[1024];
    snprintf(summary, sizeof summary, "guest signal %d at pc %#" PRIx64, stop->signal_number, c->pc);
    snprintf(detail, sizeof detail, "vector=%" PRIu64 " code=%d error=0x%" PRIx64 " fault_address=0x%" PRIx64 "\nregisters:\n",
             stop->vector, stop->signal_code, stop->error, stop->address);
    size_t used = strlen(detail);
    rl_x64_cpu()->regs(c, detail + used, sizeof detail - used);
    rl_stop_local("orbis-native-fault", summary, detail);
}

static uint64_t thread_return(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return (uint64_t)rl_guest_fatal(c, "orbis", "a guest function returned to the host return address %#" PRIx64 " outside a host call", c->pc);
}

#if defined(RL_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__)
static int trap(rl_ctx *c, uint8_t *mem, uint32_t code);
static atomic_uint_fast64_t crossings;

static void report_crossings(void)
{
    fprintf(stderr, "native-x64-crossings: %" PRIuFAST64 "\n", atomic_load(&crossings));
}

static uint64_t whole_step(rl_ctx *c, uint8_t *mem)
{
    rl_orbis_thread *self = rl_orbis_self();
    rl_x64_image_stop stop = {
        .watch = rl_orbis_signal_image_watch,
        .trace_retry = self && self->retry_signal && self->retry_pc == c->pc && !self->signal_depth,
    };
    if (!rl_orbis_guest_accessible(c->pc, 1, RL_VM_X))
        rl_stop("orbis-native-fault", "entry outside executable guest memory");
    int entered = rl_x64_native_image(c, &stop);
    if (entered == -2)
        rl_stop("native-x64-capacity", "all 128 alternate stacks in use");
    if (entered)
        rl_stop("native-x64-unavailable", "need FSGSBASE, AVX state, signal delivery and Syscall User Dispatch");
    atomic_fetch_add_explicit(&crossings, 1, memory_order_relaxed);
    if (stop.event == RL_X64_IMAGE_RETIRED && self) {
        self->retry_signal = 0;
        return c->pc;
    }
    if (self && self->signal_depth &&
        (c->r[RL_X64_RSP] >= self->handler_top || c->r[RL_X64_RSP] < self->handler_bottom))
        rl_stop("orbis-signal-escape", "left the guest signal stack without sigreturn");
    if (stop.event == RL_X64_IMAGE_INTERRUPT) {
        rl_orbis_signals_deliver(c);
        return rl_orbis_pending(c) ? RL_PENDING : c->pc;
    }
    if (stop.event == RL_X64_IMAGE_SYSCALL || (stop.event == RL_X64_IMAGE_FETCH && in_stubs(c->pc))) {
        if (self && !self->signal_depth)
            self->retry_signal = 0;
    }
    if (stop.event == RL_X64_IMAGE_SYSCALL) {
        c->r[RL_X64_RCX] = c->pc;
        c->r[RL_X64_R11] = rl_x64_rflags(c);
        return trap(c, mem, RL_X64_TRAP_SYSCALL) == RL_OK ? c->pc : RL_PENDING;
    }
    if (stop.event == RL_X64_IMAGE_FETCH) {
        if (in_stubs(c->pc)) {
            if (!rl_orbis_guest_accessible(c->r[RL_X64_RSP], 8, RL_VM_R))
                rl_stop("orbis-stack", "import return address is inaccessible");
            return call_import(c, mem);
        }
        if (c->entry_set && c->pc == c->entry_ra)
            return c->pc;
        if (c->pc == rl_orbis_thread_return_address())
            return thread_return(c, mem);
    }
    const rl_orbis_program *p = whole_program();
    for (size_t i = 0; i < p->missing_data_count; ++i) {
        const rl_orbis_missing_data *d = &p->missing_data[i];
        if (stop.address - d->addr < d->size)
            rl_stop("orbis-data", "%s", d->message);
    }
    rl_orbis_fault fault = {0};
    if (stop.vector == 0 && stop.signal_number == 8)
        fault = (rl_orbis_fault){8, 2, 18, c->pc, 0};
    else if (stop.vector == 13 && stop.signal_number == 11)
        fault = (rl_orbis_fault){10, 3, 9, c->pc, stop.error};
    else if (stop.vector == 14 && stop.signal_number == 11 && (stop.signal_code == 1 || stop.signal_code == 2))
        fault = (rl_orbis_fault){11, (unsigned)stop.signal_code, 12, stop.address, stop.error};
    else if (stop.vector == 6 && stop.signal_number == 4)
        fault = (rl_orbis_fault){4, 5, 1, c->pc, 0};
    else if (stop.vector == 3 && stop.signal_number == 5)
        fault = (rl_orbis_fault){5, 1, 3, c->pc, 0};
    if (fault.sig && rl_orbis_signal_fault(c, &fault))
        return rl_orbis_pending(c) ? RL_PENDING : c->pc;
    rl_orbis_native_fault(c, &stop);
}

static void map_image(const rl_orbis_program *p)
{
    unsigned different;
    const char *mode = getenv("RELIFT_ORBIS_HOST_FP");
    bool permit = mode && !strcmp(mode, "1");
    rl_report_info("RELIFT_ORBIS_HOST_FP", permit ? "1" : "0");
    const char *missing = rl_x64_image_profile(p->gfx10, &different);
    if (missing)
        rl_stop("native-x64-feature", "missing %s", missing);
    const char *families[] = {"none", "RCP", "RSQRT", "RCP/RSQRT"};
    if (different && !permit)
        rl_stop("native-x64-profile", "Zen 2 mismatch: %s", families[different]);
    fprintf(stderr, "native-x64-profile: RELIFT_ORBIS_HOST_FP=%d mismatch=%s host CPUID/TSC\n", permit, families[different]);
    rl_vm *vm = rl_orbis_vm();
    if (!vm->native_exec || !vm->linked_only)
        rl_stop("native-x64-address", "exact image space unavailable");
    for (size_t i = 0; i < p->segment_count; i++) {
        const rl_orbis_segment *s = &p->segments[i];
        if (!(s->prot & RL_ORBIS_PROT_EXEC))
            continue;
        rl_vm_block block;
        if ((s->prot & RL_ORBIS_PROT_WRITE) || s->size != s->data_size || !s->data ||
            !rl_vm_uniform(vm, s->addr, s->size, &block) || block.perm != (RL_VM_R | RL_VM_X) ||
            memcmp((const void *)(uintptr_t)s->addr, s->data, s->size) ||
            rl_vm_map_host_file(vm, s->addr, s->data, s->size, NULL, 0))
            rl_stop("native-x64-address", "cannot place immutable linked text");
    }
    atomic_store(&crossings, 0);
    if (!rl_at_runtime_finish(report_crossings))
        rl_stop("native-x64-unavailable", "cannot register crossing counter");
}
#endif

rl_fn rl_orbis_miss(rl_ctx *c, uint64_t target)
{
    if (in_stubs(target))
        return call_import;
    if (target == rl_orbis_thread_return_address())
        return thread_return;
#if defined(RL_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__)
    if (whole_program())
        return whole_step;
#endif
    rl_fn f = rl_dispatch_find(target);
    if (f)
        return f;
    char where[64] = "";
    rl_report_place(target, where, sizeof where);
    const char *destination = where[0] ? where : "not in any module";
    const uint64_t site = c->pend.kind == RL_PEND_NONE ? c->pend.pc : RL_SITE_NONE;
    if (site != RL_SITE_NONE) {
        char origin[64] = "";
        rl_report_place(site, origin, sizeof origin);
        rl_stop("orbis-unlifted", "computed %s from 0x%" PRIx64 " to 0x%" PRIx64
                " (%s): the target is not a lifted function entry%s%s",
                c->pend.code == RL_CALL_MARK ? "call" : "jump", site, target, destination,
                origin[0] ? "; transfer site" : "", origin);
    }
    rl_stop("orbis-unlifted", "transfer to 0x%" PRIx64 " (site unknown) (%s): the target is not a lifted function entry",
            target, destination);
}

uint64_t rl_orbis_call_guest(rl_ctx *c, uint64_t fn, uint64_t a0, uint64_t a1, uint64_t a2)
{
    uint64_t saved_sp = c->r[RL_X64_RSP], saved_pc = c->pc;
    uint64_t sp = (saved_sp - 256) & ~15ull;
    uint64_t ra = rl_orbis_host_return();
    sp -= 8;
    if (saved_sp < 272 || !rl_orbis_guest_accessible(sp, sizeof ra, RL_VM_W) ||
        !rl_orbis_write(sp, &ra, sizeof ra))
        rl_orbis_stop("orbis-stack", "cannot write the guest callback return slot");
    c->r[RL_X64_RSP] = sp;
    c->r[RL_X64_RDI] = a0;
    c->r[RL_X64_RSI] = a1;
    c->r[RL_X64_RDX] = a2;
    int rc = rl_x64_call_guest(c, rl_orbis_mem(), fn);
    uint64_t v = c->r[RL_X64_RAX];
    if (rc == RL_OK || rl_common(c)->pend.kind == RL_PEND_EXIT_THREAD) {
        c->r[RL_X64_RSP] = saved_sp;
        c->pc = saved_pc;
    }
    return v;
}

enum { CPUID_VENDOR_EBX = 0x68747541u, CPUID_VENDOR_EDX = 0x69746e65u, CPUID_VENDOR_ECX = 0x444d4163u, JAGUAR_EAX = 0x00700f01u };

enum { LEAF7_EBX_AVX2 = 1u << 5, LEAF7_EBX_BMI2 = 1u << 8, LEAF7_EBX_ADX = 1u << 19, LEAF7_EBX_SHA = 1u << 29, LEAF7_EBX_AVX512 = 0xd0030000u, XSAVEC = 1u << 1 };

uint32_t rl_orbis_jaguar_cpuid(uint32_t leaf, uint32_t sub, unsigned reg, uint32_t value)
{
    if (leaf == 0) {
        if (reg == 1)
            return CPUID_VENDOR_EBX;
        if (reg == 2)
            return CPUID_VENDOR_ECX;
        if (reg == 3)
            return CPUID_VENDOR_EDX;
    }
    if (leaf == 1 && reg == 0)
        return JAGUAR_EAX;
    if (leaf == 7 && sub == 0) {
        if (reg == 1)
            return value & ~(LEAF7_EBX_AVX2 | LEAF7_EBX_BMI2 | LEAF7_EBX_ADX | LEAF7_EBX_SHA | LEAF7_EBX_AVX512);
        return reg == 0 ? value : 0;
    }
    if (leaf == 0xd && sub == 1 && reg == 0)
        return value & ~XSAVEC;
    return value;
}

#if !defined(_WIN32)
enum { SYSCALL_COUNTS_LEN = 1024 };
static atomic_bool syscall_counts_enabled;
static atomic_uint_fast64_t syscall_counts[SYSCALL_COUNTS_LEN];

static void write_syscall_counts(void)
{
    if (!atomic_exchange_explicit(&syscall_counts_enabled, false, memory_order_relaxed))
        return;
    static const char header[] = "# Raw syscall traps only; imported library calls are not counted.\nnumber\tcount\n";
    char text[sizeof header + SYSCALL_COUNTS_LEN * 26];
    memcpy(text, header, sizeof header);
    size_t len = sizeof header - 1;
    for (unsigned nr = 0; nr < SYSCALL_COUNTS_LEN; ++nr) {
        uint_fast64_t count = atomic_load_explicit(&syscall_counts[nr], memory_order_relaxed);
        if (!count)
            continue;
        int n = snprintf(text + len, sizeof text - len, "%u\t%" PRIuFAST64 "\n", nr, count);
        if (n < 0 || (size_t)n >= sizeof text - len)
            return;
        len += (size_t)n;
    }
    (void)rl_report_write_private("relift-syscall-counts", text, len);
}

static void start_syscall_counts(void)
{
    const char *value = getenv("RELIFT_ORBIS_SYSCALL_COUNTS");
    if (!value || strcmp(value, "1") || !rl_at_runtime_finish(write_syscall_counts))
        return;
    for (unsigned nr = 0; nr < SYSCALL_COUNTS_LEN; ++nr)
        atomic_store_explicit(&syscall_counts[nr], 0, memory_order_relaxed);
    atomic_store_explicit(&syscall_counts_enabled, true, memory_order_relaxed);
}
#endif

static int trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
#if defined(RL_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__)
    if (code == RL_X64_FAULT_BASE + 6 && g_gnm && !g_gnm->whole_image) {
        rl_orbis_fault fault = {4, 5, 1, c->pc, 0};
        if (rl_orbis_signal_fault(c, &fault)) {
            if (!rl_orbis_pending(c))
                rl_x64_ret_elsewhere(c, c->pc, fault.address);
            return RL_PENDING;
        }
    }
#endif
    if (code != RL_X64_TRAP_SYSCALL)
        return rl_guest_fatal(c, "orbis-trap", "trap %#x at guest pc %#" PRIx64, code, c->pc);
    rl_orbis_call k = { .c = c, .mem = mem, .a = {
        c->r[RL_X64_RDI], c->r[RL_X64_RSI], c->r[RL_X64_RDX],
        c->r[RL_X64_R10], c->r[RL_X64_R8], c->r[RL_X64_R9],
    }, .raw = true };
    const uint32_t nr = (uint32_t)c->r[RL_X64_RAX];
#if !defined(_WIN32)
    if (atomic_load_explicit(&syscall_counts_enabled, memory_order_relaxed) && nr < SYSCALL_COUNTS_LEN)
        atomic_fetch_add_explicit(&syscall_counts[nr], 1, memory_order_relaxed);
#endif
    int64_t result;
    uint32_t target = nr;
    if (nr == 0 || nr == 198) {
        target = (uint32_t)k.a[0];
        memmove(k.a, k.a + 1, sizeof k.a - sizeof k.a[0]);
        k.a[5] = 0;
        /** FreeBSD amd64 takes a sixth indirect argument after the veneer return address. */
        if (target == 202 || target == 477 || target == 522) {
            uint64_t sp = c->r[RL_X64_RSP];
            const size_t word = sizeof k.a[5];
            if (sp > UINT64_MAX - word || !rl_orbis_guest_accessible(sp + word, word, RL_VM_R) ||
                !rl_orbis_read(sp + word, &k.a[5], word)) {
                result = -RL_ORBIS_EFAULT;
                goto completed;
            }
        }
    }
    switch (target) {
    case 1:
        (void)h__exit(&k);
        return RL_PENDING;
    case 0: case 198:
        result = -RL_ORBIS_ENOSYS;
        break;
    case 7: case 20: case 24: case 25: case 37: case 39: case 43: case 47: case 60: case 79: case 81:
    case 82: case 96: case 100: case 117: case 147: case 310: case 327: case 329: case 677:
    case 23: case 80: case 126: case 127: case 181: case 182: case 183: case 311: case 312:
    case 194: case 195: case 202: case 207: case 253: case 328: case 330: case 331: case 332: case 333: case 334: case 360: case 361: {
        if (target == 677 && !rl_orbis_ps5_space())
            goto unsupported;
        const char *stop = rl_orbis_proc_syscall(&k, target, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-syscall", "%s", stop);
        break;
    }
    case 6: result = -rl_orbis_fd_close((int32_t)k.a[0]); break;
    case 32: result = rl_orbis_sys_getsockname(&k); break;
    case 65: case 73: case 74: case 477: {
        const char *stop = rl_orbis_sys_vm(&k, target, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-memory", "%s", stop);
        break;
    }
    case 89: result = rl_orbis_fd_limit(); break;
    case 93: result = rl_orbis_sys_select(&k, false); break;
    case 95: result = rl_orbis_fd_sync((int32_t)k.a[0]); break;
    case 97: {
        const char *stop = rl_orbis_sys_socket(&k, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-syscall", "%s", stop);
        break;
    }
    case 104: {
        const char *stop = rl_orbis_sys_bind(&k, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-syscall", "%s", stop);
        break;
    }
    case 247:
        if (!rl_orbis_ps5_space())
            goto unsupported;
        result = rl_orbis_sys_clock_getcpuclockid2(&k);
        break;
    case 232: result = rl_orbis_sys_clock(&k, false); break;
    case 234: result = rl_orbis_sys_clock(&k, true); break;
    case 83: case 86: case 235: case 236: case 237: case 238: case 239: {
        const char *stop = rl_orbis_sys_timer(&k, target, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-time", "%s", stop);
        break;
    }
    case 240: result = rl_orbis_sys_nanosleep(&k); break;
    case 340: result = rl_orbis_sys_sigprocmask(&k); break;
    case 341: result = rl_orbis_sys_sigsuspend(&k); break;
    case 343: result = rl_orbis_sys_sigpending(&k); break;
    case 345: case 346: case 429: {
        const char *stop = rl_orbis_sys_sigwait(&k, target, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-signal", "%s", stop);
        break;
    }
    case 401: case 402: case 403: case 404: case 407: case 408: case 441:
        result = rl_orbis_sys_ksem(&k, target);
        break;
    case 53: result = rl_orbis_sys_sigaltstack(&k); break;
    case 417: {
        rl_orbis_thread *t = rl_orbis_self();
        if (!t || !t->signal_context || k.a[0] != t->signal_context || !c->entry_set)
            return rl_guest_fatal(c, "orbis-sigreturn", "not the active signal context");
        c->pc = c->entry_ra;
        return RL_OK;
    }
    case 416: {
        const char *stop = rl_orbis_sys_sigaction(&k, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-signal", "%s", stop);
        break;
    }
    case 431: return rl_orbis_sys_thr_exit(&k);
    case 432: result = rl_orbis_sys_thr_self(&k); break;
    case 442: result = rl_orbis_sys_thr_suspend(&k); break;
    case 443: result = rl_orbis_sys_thr_wake(k.a[0]); break;
    case 455: result = rl_orbis_sys_thr_new(&k); break;
    case 454: result = rl_orbis_sys_umtx(&k); break;
    case 464: result = rl_orbis_sys_thr_set_name(&k); break;
    case 456: case 481: {
        const char *stop = rl_orbis_proc_syscall(&k, target, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-signal", "%s", stop);
        break;
    }
    case 433:
        if (k.a[0] == UINT64_MAX)
            result = rl_orbis_signal_peers((int32_t)k.a[1]);
        else if (!(uint32_t)k.a[1])
            result = rl_orbis_guest_thread_live(k.a[0]) ? 0 : -RL_ORBIS_ESRCH;
        else if (whole_program())
            result = rl_orbis_signal_thread(k.a[0], (int32_t)k.a[1]);
        else
            goto unsupported;
        break;
    case 116: result = rl_orbis_sys_gettimeofday(&k); break;
    case 3: result = rl_orbis_sys_transfer(&k, false, false, false); break;
    case 4: result = rl_orbis_sys_transfer(&k, true, false, false); break;
    case 5: result = rl_orbis_sys_open(&k); break;
    case 10: case 128:
        if (!rl_orbis_ps5_space())
            goto unsupported;
        result = rl_orbis_sys_mutate_file(&k, target == 128);
        break;
    case 41: result = rl_orbis_sys_dup(&k, false); break;
    case 90: result = rl_orbis_sys_dup(&k, true); break;
    case 92: result = rl_orbis_sys_fcntl(&k); break;
    case 120: result = rl_orbis_sys_transfer(&k, false, true, false); break;
    case 121: result = rl_orbis_sys_transfer(&k, true, true, false); break;
    case 135: {
        const char *stop = rl_orbis_sys_socketpair(&k, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-net", "%s", stop);
        break;
    }
    case 136: case 137:
        if (!rl_orbis_ps5_space())
            goto unsupported;
        result = rl_orbis_sys_mutate_directory(&k, target == 137);
        break;
    case 138: {
        const char *stop = rl_orbis_sys_utimes(&k, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-fs", "%s", stop);
        break;
    }
    case 188: result = rl_orbis_sys_stat(&k); break;
    case 189: result = rl_orbis_sys_fstat(&k); break;
    case 289: result = rl_orbis_sys_transfer(&k, false, true, true); break;
    case 290: result = rl_orbis_sys_transfer(&k, true, true, true); break;
    case 321: result = (int64_t)h_sched_yield(&k); break;
    case 475: result = rl_orbis_sys_pread(&k); break;
    case 476: result = rl_orbis_sys_transfer(&k, true, false, true); break;
    case 687: {
        if (!rl_orbis_ps5_space())
            goto unsupported;
        const char *stop = rl_orbis_sys_pipe2(&k, &result);
        if (stop)
            return rl_guest_fatal(c, "orbis-fs", "%s", stop);
        break;
    }
    case 478: result = rl_orbis_sys_lseek(&k); break;
    case 480: result = rl_orbis_sys_ftruncate(&k); break;
    case 209: result = rl_orbis_sys_poll(&k, false); break;
    case 252:
        if (rl_orbis_ps5_space())
            goto unsupported;
        result = rl_orbis_sys_poll(&k, false);
        break;
    case 522: result = rl_orbis_sys_select(&k, true); break;
    case 690:
        if (!rl_orbis_ps5_space())
            goto unsupported;
        result = rl_orbis_sys_poll(&k, true);
        break;
    default:
    unsupported:
        return rl_guest_fatal(c, "orbis-syscall", "unimplemented syscall %" PRIu32 " at guest pc %#" PRIx64,
                              target, c->pc);
    }
completed:
    c->cf = result < 0;
    c->r[RL_X64_RAX] = (uint64_t)(result < 0 ? -result : result);
    if (target == 0 || target == 198 || k.pipe_sigpipe) {
        enum { ORBIS_SIGSYS = 12, ORBIS_SIGPIPE = 13 };
        rl_orbis_thread *t = rl_orbis_self();
        if (t) {
            (void)rl_orbis_signal_post(t, k.pipe_sigpipe ? ORBIS_SIGPIPE : ORBIS_SIGSYS, false);
            rl_orbis_signals_deliver(c);
        }
    }
    rl_orbis_signal_finish(&k);
    rl_orbis_timer_signal_deliver(c);
    return rl_orbis_pending(c) ? RL_PENDING : RL_OK;
}

void rl_orbis_install_hooks(void)
{
    rl_report_set_local_writer(rl_orbis_thread_report);
    rl_x64_set_miss_hook(rl_orbis_miss);
    rl_x64_set_cpuid_hook(rl_orbis_jaguar_cpuid);
    rl_x64_set_trap_hook(trap);
}

static uint64_t push_string(uint64_t *top, const char *s)
{
    size_t n = strlen(s) + 1;
    *top -= n;
    (void)rl_orbis_write(*top, s, n);
    return *top;
}

typedef struct companion_run {
    const rl_orbis_program *program;
    const rl_orbis_companion *rows;
    size_t count;
    atomic_uchar *state;
    size_t *order, ready;
    rl_ctx *main_ctx;
} companion_run;

enum { COMP_PENDING, COMP_READY, COMP_FAILED, COMP_LATE, COMP_STARTING };

static pthread_mutex_t companion_lock = PTHREAD_MUTEX_INITIALIZER;
static companion_run *companion_inventory;

static void companion_warning(const rl_orbis_companion *m, const char *reason, uint64_t address)
{
    const char *name = m->name ? m->name : "unnamed companion";
    char detail[256];
    snprintf(detail, sizeof detail, "%s: %s (image=%#" PRIx64 ", callback=%#" PRIx64 ")", name, reason, m->image_base, address);
    rl_report_info("companion startup", detail);
    rl_log(RL_LOG_WARN, "orbis-companion", "%s: %s", name, reason);
}

static bool lifted_target(const rl_orbis_program *p, uint64_t addr)
{
    if (!rl_orbis_guest_accessible(addr, 1, RL_VM_X))
        return false;
    if (p->whole_image)
        return true;
    rl_fn bound = rl_dispatch_find(addr);
    if (!bound)
        return false;
    for (uint32_t u = 0; u < p->unit_count; u++)
        for (uint32_t i = 0; i < p->units[u]->fn_count; i++) {
            const rl_fn_entry *f = &p->units[u]->fns[i];
            if (f->guest_addr != addr || (f->flags & (RL_FN_FRAGMENT | RL_FN_RANGE)))
                continue;
            if ((f->flags & (RL_FN_OVERRIDE | RL_FN_LIFTED)) == RL_FN_OVERRIDE)
                continue;
            if (f->fn == bound)
                return true;
        }
    return false;
}

static bool companion_target(const rl_orbis_program *p, const rl_orbis_companion *m, uint64_t addr)
{
    const rl_orbis_image *image = rl_orbis_find_image(p, addr);
    return image && image->base == m->image_base && lifted_target(p, addr);
}

/** @brief Model Kyty 4733b7e1 LibC.cpp's LibcInternalExt trace record and zeroed trace storage.
 * obSCEne de5efc40 did not resolve the native export. Keep RAX unchanged as a void-model
 * policy; this is not a claim about the native return register.
 */
uint64_t h_sceLibcHeapGetTraceInfo(rl_orbis_call *k)
{
    enum { TRACE_RECORD_SIZE = 32, TRACE_OUTPUT = 16, TRACE_WORDS = 1 + 64 };
    const uint64_t addr = k->a[0];
    const char *name = "sceLibcHeapGetTraceInfo";
    uint64_t size;
    if (!addr || !rl_orbis_guest_accessible(addr, TRACE_RECORD_SIZE, RL_VM_R) ||
        !rl_orbis_guest_accessible(addr + TRACE_OUTPUT, 2 * sizeof(uint64_t), RL_VM_W) ||
        !rl_orbis_read(addr, &size, sizeof size))
        rl_orbis_stop_import_args(k->a, "orbis-heap-trace", name, "trace record is not readable and writable");
    if (size != TRACE_RECORD_SIZE)
        rl_orbis_stop_import_args(k->a, "orbis-heap-trace", name, "expected a 32-byte trace record");

    pthread_mutex_lock(&heap_trace_lock);
    if (!heap_trace_storage)
        heap_trace_storage = rl_orbis_kernel_alloc(TRACE_WORDS * sizeof(uint64_t));
    const uint64_t storage = heap_trace_storage;
    pthread_mutex_unlock(&heap_trace_lock);
    if (!storage)
        rl_orbis_stop_import_args(k->a, "orbis-heap-trace", name, "could not allocate trace storage");
    const uint64_t outputs[2] = { storage, storage + sizeof(uint64_t) };
    if (!rl_orbis_write(addr + TRACE_OUTPUT, outputs, sizeof outputs))
        rl_orbis_stop_import_args(k->a, "orbis-heap-trace", name, "could not write trace pointers");
    return k->c->r[RL_X64_RAX];
}

/** @brief Model the flags-2 handle field from Kyty 4733b7e1, LibKernel.cpp.
 * A real caller's 424-byte size and sole 32-bit field use at +0x108 agree with that model.
 * The handle is a Relift ID; native miss status and other fields are unverified.
 */
uint64_t h_sceKernelGetModuleInfoFromAddr(rl_orbis_call *k)
{
    enum { RECORD_SIZE = 0x1a8, HANDLE_OFFSET = 0x108 };
    const char *name = "sceKernelGetModuleInfoFromAddr";
    const uint64_t addr = k->a[2];
    uint64_t size;
    if (k->a[1] != 2)
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "expected module info flags 2");
    if (!addr || !rl_orbis_guest_accessible(addr, sizeof size, RL_VM_R) || !rl_orbis_read(addr, &size, sizeof size))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "module info size is unreadable");
    if (size != RECORD_SIZE)
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "expected a 424-byte module info record");
    if (!rl_orbis_guest_accessible(addr, RECORD_SIZE, RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "module info record is not writable");
    const int32_t handle = rl_orbis_module_handle(k->a[0]);
    if (!handle)
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "address is outside all staged images or has no representable handle");
    if (!rl_orbis_mapped(k->a[0], 1))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "address is not mapped");
    if (!rl_orbis_write(addr + HANDLE_OFFSET, &handle, sizeof handle))
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "could not write the module handle");
    if (!atomic_exchange(&g_module_info_warned, true))
        rl_log(RL_LOG_WARN, "orbis-module", "%s: other module info fields are not filled", name);
    return 0;
}

/** @brief Register one PS5 libc thread destructor callback. obSCEne's native libc-startup-hooks
 * probe observed zero in the return register for null and valid callbacks; the C return type is not established.
 */
uint64_t h__sceKernelSetThreadDtors(rl_orbis_call *k)
{
    const uint64_t addr = k->a[0];
    if (addr && (!rl_orbis_staged_image(addr) || !lifted_target(g_agc, addr)))
        rl_orbis_stop_import_args(k->a, "orbis-thread", "_sceKernelSetThreadDtors", "callback is not executable lifted image code");
    atomic_store(&g_thread_dtor, addr);
    return 0;
}

/** @brief obSCEne observed one callback on the terminating worker before join, on return and on pthread_exit.
 * Ordering ahead of pthread key destructors follows Kyty's cleanup handler and FreeBSD libthr.
 */
void rl_orbis_run_thread_dtor(rl_ctx *c)
{
    const uint64_t addr = atomic_load(&g_thread_dtor);
    if (!addr)
        return;
    if (!rl_orbis_staged_image(addr) || !lifted_target(g_agc, addr)) {
        const uint64_t args[6] = { addr };
        rl_orbis_stop_import_args(args, "orbis-thread", "_sceKernelSetThreadDtors", "registered callback is no longer executable lifted image code");
    }
    (void)rl_orbis_call_guest(c, addr, 0, 0, 0);
}

void rl_orbis_thread_dtor_not_run(void)
{
    if (atomic_exchange(&g_thread_dtor, 0))
        rl_log(RL_LOG_WARN, "orbis-thread", "_sceKernelSetThreadDtors: callback not run on process exit");
}

static bool companion_call(rl_ctx *c, const rl_orbis_companion *m, uint64_t addr, bool result)
{
    unsigned char saved[offsetof(rl_ctx, pend)];
    memcpy(saved, c, sizeof saved);
    int32_t value = (int32_t)rl_orbis_call_guest(c, addr, 0, 0, 0);
    if (rl_common(c)->pend.kind != RL_PEND_NONE)
        return false;
    memcpy(c, saved, sizeof saved);
    if (result && value) {
        char reason[80];
        snprintf(reason, sizeof reason, "initializer returned %" PRId32, value);
        companion_warning(m, reason, addr);
        return false;
    }
    return true;
}

static bool companion_has_tls(const rl_orbis_program *p, const rl_ctx *c, const rl_orbis_companion *m)
{
    const size_t id = m->tls_module_id;
    const rl_orbis_thread *t = rl_orbis_self();
    if (id < 2 || id > p->tls_count || id > p->image_count || !p->tls_templates || !p->images ||
        !t || t->ctx != c || t->tp != c->fs_base || t->tls_templates != p->tls_templates)
        return false;
    const rl_orbis_image *image = &p->images[id - 1];
    const rl_orbis_tls_template *tls = &p->tls_templates[id - 1];
    if (image->base != m->image_base || !tls->size)
        return false;
    return !tls->init_size ||
           (tls->init_size - 1 <= UINT64_MAX - tls->addr && rl_orbis_find_image(p, tls->addr) == image &&
            rl_orbis_find_image(p, tls->addr + tls->init_size - 1) == image);
}

static bool companion_read_slot(const rl_orbis_program *p, const rl_orbis_companion *m, uint64_t addr, uint64_t *target, bool fini)
{
    const rl_orbis_image *image = rl_orbis_find_image(p, addr);
    if (!image || image->base != m->image_base || rl_orbis_find_image(p, addr + 7) != image ||
        !rl_orbis_guest_accessible(addr, sizeof *target, RL_VM_R) || !rl_orbis_read(addr, target, sizeof *target)) {
        companion_warning(m, fini ? "fini array is not readable companion storage" : "init array is not readable companion storage", addr);
        return false;
    }
    return true;
}

static bool companion_shared_image(const rl_orbis_program *p, const rl_orbis_companion *m)
{
    bool found = false;
    for (size_t i = 0; p->images && i < p->image_count; i++) {
        if (p->images[i].base != m->image_base)
            continue;
        if (!i || found || !p->images[i].segment_count)
            return false;
        found = true;
    }
    return found;
}

/** @brief Infer dependency-first initialization on the main thread from generic ELF rtld.
 * Native PS5 LoadStart observations do not establish this callback ABI. For an isolated
 * module entry or DT_INIT we supply no startup block (zero integer arguments).
 * The ELF gABI (Dynamic Section), FreeBSD rtld (preinit_main) and Kyty (StartModule)
 * do not run shared-object preinit arrays; native PS5 behavior is not established.
 */
static bool companion_init(const rl_orbis_program *p, rl_ctx *c, const rl_orbis_companion *m)
{
    const uint64_t first = m->init ? m->init : m->entry;
    if (m->preinit.size) {
        if (!p->gfx10 || !companion_shared_image(p, m)) {
            companion_warning(m, "companion DT_PREINIT_ARRAY is not verified", m->preinit.addr);
            return false;
        }
        companion_warning(m, "ignoring shared object DT_PREINIT_ARRAY", m->preinit.addr);
    }
    if ((m->needs_tls || m->tls_module_id) && !companion_has_tls(p, c, m)) {
        companion_warning(m, "companion TLS is not initialized", first);
        return false;
    }
    if ((m->entry && m->init && m->entry != m->init) || (first && m->init_array.size)) {
        companion_warning(m, "initializer ownership is ambiguous", first);
        return false;
    }
    if (first && !companion_target(p, m, first)) {
        companion_warning(m, "initializer is not a mapped lifted entry", first);
        return false;
    }
    const rl_orbis_image_range a = m->init_array;
    if (a.size && (a.size % 8 || a.size > UINT64_MAX - a.addr)) {
        companion_warning(m, "init array is not readable companion storage", a.addr);
        return false;
    }
    for (uint64_t at = 0; at < a.size; at += 8) {
        uint64_t target;
        if (!companion_read_slot(p, m, a.addr + at, &target, false))
            return false;
        if (target && !companion_target(p, m, target)) {
            companion_warning(m, "init array entry is not a mapped lifted entry", target);
            return false;
        }
    }
    if (first && !companion_call(c, m, first, true))
        return false;
    for (uint64_t at = 0; at < a.size; at += 8) {
        uint64_t target;
        if (!companion_read_slot(p, m, a.addr + at, &target, false))
            return false;
        if (target && (!companion_target(p, m, target) || !companion_call(c, m, target, false))) {
            if (rl_common(c)->pend.kind == RL_PEND_NONE)
                companion_warning(m, "init array entry changed during startup", target);
            return false;
        }
    }
    return true;
}

static bool companion_fini(const rl_orbis_program *p, rl_ctx *c, const rl_orbis_companion *m)
{
    const rl_orbis_image_range a = m->fini_array;
    if (!a.size && !m->fini)
        return true;
    if (!companion_shared_image(p, m) || (m->fini && !companion_target(p, m, m->fini))) {
        companion_warning(m, "finalizer is not a mapped lifted entry", m->fini);
        return false;
    }
    if (a.size % 8 || a.size > UINT64_MAX - a.addr) {
        companion_warning(m, "fini array is not readable companion storage", a.addr);
        return false;
    }
    for (unsigned pass = 0; pass < 2; pass++) {
        for (uint64_t end = a.size; end; end -= 8) {
            uint64_t target;
            if (!companion_read_slot(p, m, a.addr + (end - 8), &target, true))
                return false;
            if (!target)
                continue;
            if (!companion_target(p, m, target)) {
                companion_warning(m, "fini array entry is not a mapped lifted entry", target);
                return false;
            }
            if (pass && !companion_call(c, m, target, false))
                return false;
        }
    }
    if (m->fini && !companion_target(p, m, m->fini)) {
        companion_warning(m, "finalizer is no longer executable", m->fini);
        return false;
    }
    return !m->fini || companion_call(c, m, m->fini, false);
}

static bool fail_companion_start(companion_run *run, rl_ctx *c, size_t which)
{
    for (size_t i = 0; i < run->count; i++)
        if (atomic_load(&run->state[i]) == COMP_LATE)
            atomic_store(&run->state[i], COMP_FAILED);
    while (run->ready) {
        const size_t i = run->order[--run->ready];
        atomic_store(&run->state[i], COMP_FAILED);
        if (!companion_fini(run->program, c, &run->rows[i])) {
            if (rl_common(c)->pend.kind != RL_PEND_NONE)
                return false;
            rl_orbis_stop("orbis-companion", "cannot finalize companion %zu during startup rollback", i + 1);
        }
    }
    const char *name = run->rows[which].name;
    rl_orbis_stop("orbis-companion", "required companion %s failed to start", name ? name : "(unnamed)");
}

static bool companion_web_api(const companion_run *run, const rl_orbis_companion *m)
{
    if (m->sysmodule_id != 0x0115)
        return true;
    if (!m->name || strcmp(m->name, "libSceNpCppWebApi") || !m->init || m->entry || m->init_array.size)
        return false;
    for (size_t i = 0; i < run->count; i++)
        if (&run->rows[i] != m && run->rows[i].sysmodule_id == m->sysmodule_id)
            return false;
    return true;
}

enum rl_orbis_companion_load rl_orbis_sysmodule_companion(uint32_t id, const char **name, rl_ctx *c)
{
    pthread_mutex_lock(&companion_lock);
    companion_run *run = companion_inventory;
    size_t which = SIZE_MAX;
    enum rl_orbis_companion_load status = RL_COMPANION_ABSENT;
    for (size_t i = 0; run && id && i < run->count; i++) {
        if (run->rows[i].sysmodule_id != id)
            continue;
        if (status == RL_COMPANION_UNVERIFIED || !*name || !run->rows[i].name || strcmp(*name, run->rows[i].name)) {
            which = SIZE_MAX;
            status = RL_COMPANION_UNVERIFIED;
            break;
        }
        status = RL_COMPANION_UNVERIFIED;
        which = i;
    }
    if (which == SIZE_MAX || !run->state) {
        pthread_mutex_unlock(&companion_lock);
        return id == 0x0115 ? RL_COMPANION_UNVERIFIED : status;
    }
    const rl_orbis_companion *m = &run->rows[which];
    atomic_uchar *slot = &run->state[which];
    const unsigned char state = atomic_load(slot);
    const bool has_init = companion_web_api(run, m) && (m->entry || m->init || m->init_array.size);
    if (state == COMP_READY && has_init)
        status = RL_COMPANION_READY;
    if (state != COMP_LATE || !c || c != run->main_ctx || id != 0x0115 || !has_init ||
        (m->dependency_count && !m->dependencies)) {
        pthread_mutex_unlock(&companion_lock);
        return status;
    }
    for (size_t j = 0; j < m->dependency_count; j++) {
        const size_t d = m->dependencies[j];
        if (d >= run->count || atomic_load(&run->state[d]) != COMP_READY) {
            pthread_mutex_unlock(&companion_lock);
            companion_warning(m, "companion dependency was not initialized", 0);
            return status;
        }
    }
    unsigned char expected = COMP_LATE;
    const bool enter = atomic_compare_exchange_strong(slot, &expected, COMP_STARTING);
    pthread_mutex_unlock(&companion_lock);
    if (!enter)
        return status;
    const bool ready = companion_init(run->program, c, m);
    if (ready && run->order)
        run->order[run->ready++] = which;
    atomic_store(slot, ready ? COMP_READY : COMP_FAILED);
    if (rl_common(c)->pend.kind != RL_PEND_NONE)
        return RL_COMPANION_LEAVING;
    return ready ? RL_COMPANION_READY : status;
}

static bool start_companions(companion_run *run, rl_ctx *c)
{
    if (!run->count)
        return true;
    atomic_uchar *state = run->state;
    const bool strict = run->program->gfx10;
    if (strict) {
        run->order = calloc(run->count, sizeof *run->order);
        if (!state || !run->order)
            rl_orbis_stop("orbis-companion", "cannot allocate initializer state");
    }
    if (!state) {
        for (size_t i = 0; i < run->count; i++)
            companion_warning(&run->rows[i], "cannot allocate initializer state", 0);
        return true;
    }
    for (size_t i = 0; i < run->count; i++) {
        const rl_orbis_companion *m = &run->rows[i];
        if (m->unavailable) {
            companion_warning(m, m->unavailable, 0);
            atomic_store(&state[i], COMP_FAILED);
        } else if (!companion_web_api(run, m)) {
            companion_warning(m, "companion identity or DT_INIT is not verified", 0);
            atomic_store(&state[i], COMP_FAILED);
        } else if (!m->startup) {
            atomic_store(&state[i], COMP_LATE);
        }
        if (strict && m->startup && atomic_load(&state[i]) == COMP_FAILED)
            return fail_companion_start(run, c, i);
    }
    bool advanced;
    do {
        advanced = false;
        for (size_t i = 0; i < run->count; i++) {
            if (atomic_load(&state[i]) != COMP_PENDING)
                continue;
            const rl_orbis_companion *m = &run->rows[i];
            bool waiting = false, failed = m->dependency_count && !m->dependencies;
            for (size_t j = 0; !failed && j < m->dependency_count; j++) {
                const size_t d = m->dependencies[j];
                if (d >= run->count || atomic_load(&state[d]) == COMP_FAILED || atomic_load(&state[d]) == COMP_LATE)
                    failed = true;
                else if (atomic_load(&state[d]) != COMP_READY)
                    waiting = true;
            }
            if (failed) {
                companion_warning(m, "companion dependency was not initialized", 0);
                atomic_store(&state[i], COMP_FAILED);
            } else if (waiting) {
                continue;
            } else {
                atomic_store(&state[i], COMP_STARTING);
                const bool ready = companion_init(run->program, c, m);
                atomic_store(&state[i], ready ? COMP_READY : COMP_FAILED);
                if (rl_common(c)->pend.kind != RL_PEND_NONE)
                    return false;
                if (ready && strict)
                    run->order[run->ready++] = i;
            }
            if (strict && atomic_load(&state[i]) == COMP_FAILED)
                return fail_companion_start(run, c, i);
            advanced = true;
        }
    } while (advanced);
    for (size_t i = 0; i < run->count; i++)
        if (atomic_load(&state[i]) == COMP_PENDING) {
            atomic_store(&state[i], COMP_FAILED);
            companion_warning(&run->rows[i], "companion dependency cycle", 0);
            if (strict)
                return fail_companion_start(run, c, i);
        }
    return true;
}

static int start(companion_run *run)
{
    const rl_orbis_program *p = run->program;
    if (!p->gfx10 && p->kernel_count && !rl_orbis_compute_require())
        return 64 + 9;
    if (!p->gfx10 && p->graphics_count && !rl_orbis_ci_require())
        return 64 + 9;
    if (p->gfx10 && (!rl_orbis_compute_require() || !rl_orbis_draw_require()))
        return 64 + 9;
    if ((p->whole_image || p->native_unit) && !rl_cfg()->loaded)
        rl_config_load();
    const bool want_native = p->whole_image || p->native_unit != NULL;
    int space = p->gfx10 ? rl_orbis_init_ps5_space(p->app0, want_native, p->import_count) : rl_orbis_init_space(p->app0, want_native);
    if (space != 0)
        return 64 + 1;
    rl_orbis_exit_reset();
    rl_orbis_graphics_reset();
    atomic_store(&g_thread_dtor, 0);
    atomic_store(&g_module_info_warned, false);
    pthread_mutex_lock(&heap_trace_lock);
    heap_trace_storage = 0;
    pthread_mutex_unlock(&heap_trace_lock);
    if (p->gfx10)
        rl_orbis_agc_tess_reset();
    rl_orbis_pad_reset();
    for (size_t i = 0; i < p->segment_count; i++) {
        const rl_orbis_segment *s = &p->segments[i];
        if (rl_orbis_map_fixed(s->addr, s->size, RL_ORBIS_PROT_READ | RL_ORBIS_PROT_WRITE) != 0)
            return 64 + 2;
        if (s->data_size && (!s->data || !rl_orbis_write(s->addr, s->data, s->data_size)))
            return 64 + 2;
    }
    for (size_t i = 0; i < p->missing_data_count; i++) {
        const rl_orbis_missing_data *d = &p->missing_data[i];
        if (rl_orbis_map_fixed(d->addr, d->size, 0) != 0)
            rl_stop("orbis-data", "could not reserve inaccessible data import: %s", d->message);
    }
    if (p->missing_data_count) {
        if (!rl_fault_installed() || !rl_fault_add_hook(data_fault))
            rl_stop("orbis-data", "could not install the missing data fault handler");
        __atomic_store_n(&g_data_faults, p, __ATOMIC_SEQ_CST);
    }
    if (p->stack_guard) {
        uint8_t guard[64];
        if (!rl_host_random(guard, sizeof guard))
            rl_stop("orbis-data", "could not initialize __stack_chk_guard with host entropy");
        if (!rl_orbis_write(p->stack_guard, guard, sizeof guard))
            rl_stop("orbis-data", "could not write the guest __stack_chk_guard object");
    }
    if (!rl_orbis_configure_tls(p))
        return 64 + 7;
    rl_orbis_set_proc_param(p->proc_param);
    g_gnm = p->gfx10 ? NULL : p;
    g_agc = p->gfx10 ? p : NULL;
    if (g_agc) {
        g_graphics_index = rl_orbis_graphics_index_new(g_agc);
        atomic_store(&accepting_generation, atomic_load(&queue_generation));
    }
    rl_orbis_startup_services_reset();
    if (rl_orbis_bind_imports(p->imports, p->import_count) != 0)
        return 64 + 3;
    for (size_t i = 0; i < p->segment_count; i++)
        if (rl_orbis_protect(p->segments[i].addr, p->segments[i].size, p->segments[i].prot) != 0)
            return 64 + 2;
    if (p->gfx10)
        rl_orbis_set_image_headers(p->segments, p->segment_count);
    if (p->whole_image) {
#if defined(RL_NATIVE_EXEC) && defined(__linux__) && defined(__x86_64__)
        map_image(p);
#else
        rl_stop("native-x64-unavailable", "development Linux x86-64 build required");
#endif
    }
    rl_startup *tx = rl_startup_begin();
    bool direct = p->native_unit && rl_orbis_vm()->native_exec;
    if (rl_startup_flat(tx, p->code_lo, p->whole_image ? p->code_lo + 1 : p->code_hi, p->units, p->unit_count, NULL) != 0 ||
        (direct && rl_startup_units(tx, &p->native_unit, 1) != 0)) {
        rl_startup_abort(tx);
        return 64 + 4;
    }
    struct rl_thread *rt = rl_thread_alloc();
    if (!rt) {
        rl_startup_abort(tx);
        return 64 + 5;
    }
    if (rl_startup_commit(tx) != 0)
        return 64 + 6;
    rl_thread_bind(rt);
    rl_orbis_thread *t = rl_orbis_thread_main(rt, p->stack_size);
    if (!t)
        return 64 + 7;
    t->submit_generation = atomic_load(&queue_generation);
    rl_orbis_install_hooks();
    rl_ctx *c = rl_orbis_thread_ctx(t);
    uint64_t top = c->r[RL_X64_RSP];
    int argc = p->argc;
    uint64_t strs[64];
    if (argc < 0 || argc > 63)
        return 64 + 8;
    for (int i = 0; i < argc; i++)
        strs[i] = push_string(&top, p->argv[i]);
    if (p->progname) {
        uint64_t name = argc ? strs[0] : push_string(&top, "");
        if (!rl_orbis_write(p->progname, &name, sizeof name))
            rl_stop("orbis-data", "could not write the guest __progname object");
    }
    uint64_t words = 1 + (uint64_t)argc + 1 + 1 + 1;
    top = (top - words * 8) & ~15ull;
    uint64_t block = top;
    uint64_t w[70] = { 0 };
    w[0] = (uint64_t)argc;
    for (int i = 0; i < argc; i++)
        w[1 + i] = strs[i];
    if (!rl_orbis_write(block, w, words * 8))
        return 64 + 8;
    uint64_t no_return = 0;
    if (!rl_orbis_write(block - 8, &no_return, 8))
        return 64 + 8;
    c->r[RL_X64_RSP] = block - 8;
    c->r[RL_X64_RDI] = block;
    c->r[RL_X64_RDX] = 0;
    rl_orbis_process_set_args(argc, block + 8);
    pthread_mutex_lock(&companion_lock);
    run->main_ctx = c;
    pthread_mutex_unlock(&companion_lock);
    int rc = start_companions(run, c) ? rl_x64_start_guest(c, rl_orbis_mem(), p->entry) : RL_PENDING;
    fflush(stdout);
    fflush(stderr);
    int status = 0;
    if (rl_orbis_exited(&status))
        return status;
    rl_orbis_thread_dtor_not_run();
    fprintf(stderr, "orbis: the program %s without _exit\n", rc == RL_OK ? "returned" : "stopped");
    return 1;
}

static int run_program(void *arg)
{
#if !defined(_WIN32)
    start_syscall_counts();
#endif
    companion_run *run = arg;
    const rl_orbis_program *p = run->program;
    if (run->count) {
        run->state = calloc(run->count, sizeof *run->state);
        if (run->state)
            for (size_t i = 0; i < run->count; i++)
                atomic_init(&run->state[i], COMP_PENDING);
    }
    pthread_mutex_lock(&companion_lock);
    companion_inventory = run;
    pthread_mutex_unlock(&companion_lock);
    bool versioned_input = p->gfx10 && rl_orbis_versions_start();
    pthread_mutex_lock(&queue_closing);
    pthread_mutex_lock(&g_submit);
    g_versioned_input = versioned_input;
    if (atomic_load(&queue_generation) == UINT64_MAX) {
        pthread_mutex_unlock(&g_submit);
        pthread_mutex_unlock(&queue_closing);
        rl_orbis_stop("orbis-agc", "queue generation exhausted");
    }
    atomic_fetch_add(&queue_generation, 1);
    atomic_store(&queue_cancel, false);
    atomic_store(&worker_mode, p->gfx10 && rl_orbis_local_control("AgcQueueWorkers"));
    pthread_mutex_unlock(&g_submit);
    pthread_mutex_unlock(&queue_closing);
    if (p->gfx10)
        rl_orbis_wave_start(p);
    rl_orbis_videoout_title(p->name);
    int r = start(run);
    pthread_mutex_lock(&g_submit);
    atomic_store(&accepting_generation, 0);
    pthread_mutex_unlock(&g_submit);
    rl_orbis_queue_shutdown();
    rl_orbis_versions_enable(false);
    rl_report_set_local_writer(NULL);
    if (p->missing_data_count) {
        __atomic_store_n(&g_data_faults, NULL, __ATOMIC_SEQ_CST);
        while (__atomic_load_n(&g_data_fault_readers, __ATOMIC_SEQ_CST))
            rl_host_yield();
    }
    rl_orbis_videoout_reset();
    pthread_mutex_lock(&g_submit);
    rl_orbis_wave_end();
    rl_orbis_draw_reset();
    rl_orbis_compute_reset();
    g_gnm = NULL;
    g_gnm_completed = false;
    g_agc = NULL;
    g_versioned_input = false;
    free(g_graphics_index);
    g_graphics_index = NULL;
    atomic_store(&worker_mode, false);
    pthread_mutex_unlock(&g_submit);
    rl_orbis_pad_reset();
    if (p->gfx10) {
        rl_orbis_defaults_reset();
        rl_orbis_netctl_reset();
        rl_orbis_system_service_reset();
        rl_orbis_app_content_reset();
        rl_orbis_playgo_reset();
    }
    rl_orbis_timers_reset();
    rl_orbis_equeue_reset();
    rl_orbis_kernel_sync_reset();
    rl_orbis_flex_names_reset();
    rl_orbis_direct_reset();
    rl_orbis_fs_reset();
    rl_orbis_uds_reset();
    rl_orbis_np_callbacks_reset();
    rl_orbis_user_service_reset();
    rl_orbis_acm_reset();
    rl_orbis_ajm_reset();
    rl_orbis_audio_out_reset();
    rl_orbis_voice_reset();
    rl_orbis_share_reset();
    rl_orbis_avplayer_reset();
    rl_orbis_cxx_reset();
    rl_orbis_coredump_reset();
    rl_orbis_offline_web_reset();
    rl_orbis_game_intent_reset();
    rl_orbis_sysmodule_reset();
    rl_orbis_dialogs_reset();
    atomic_store(&application_heap_table, 0);
    rl_orbis_save_data_reset();
    rl_orbis_ime_reset();
    rl_orbis_process_set_args(-1, 0);
    pthread_mutex_lock(&companion_lock);
    companion_inventory = NULL;
    pthread_mutex_unlock(&companion_lock);
    free(run->order);
    free(run->state);
    return r;
}

static int run_exclusive(companion_run *run)
{
    static atomic_flag active = ATOMIC_FLAG_INIT;
    if (atomic_flag_test_and_set(&active)) {
        fprintf(stderr, "orbis: another Orbis run is still active\n");
        return 64;
    }
    int result = rl_window_main(run_program, run);
    atomic_flag_clear(&active);
    return result;
}

int rl_orbis_run(const rl_orbis_program *p)
{
    companion_run run = { .program = p };
    return run_exclusive(&run);
}

int rl_orbis_run_with_companions(const rl_orbis_program *p, const rl_orbis_companion *companions, size_t count)
{
    if (count && !companions)
        return 64;
    companion_run run = { .program = p, .rows = companions, .count = count };
    return run_exclusive(&run);
}
