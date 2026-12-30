#include "hle_handlers.h"
#include "orbis_int.h"
#include "pm4.h"
#include "wave_report.h"
#include "videoout.h"
#include "agc_flip.h"

#include "fault_exit.h"
#include "agc_defaults.inc"
#include <inttypes.h>
#include <stdatomic.h>
#include <stdio.h>

typedef struct defaults_table {
    const uint32_t *words;
    size_t length, count;
} defaults_table;

#define AGC_TABLE(a, n) { (a), sizeof(a) / sizeof *(a), (n) }
static const defaults_table default_tables[] = {
    AGC_TABLE(public_defaults, 137), AGC_TABLE(internal_defaults, 24),
    AGC_TABLE(public_defaults_v12, 128), AGC_TABLE(internal_defaults_v12, 28),
    AGC_TABLE(public_defaults_v8, 127), AGC_TABLE(internal_defaults_v8, 22),
};
#undef AGC_TABLE

enum { DEFAULTS_COUNT = sizeof default_tables / sizeof *default_tables };
static uint64_t defaults_base[DEFAULTS_COUNT];
static pthread_mutex_t defaults_lock = PTHREAD_MUTEX_INITIALIZER;

static pthread_mutex_t sh_lock = PTHREAD_MUTEX_INITIALIZER;
static struct fetch_record { uint64_t header, sh, code; } fetch_records[4096];
static unsigned fetch_count;
static struct geometry_entry {
    uint64_t front, back, result, source;
    unsigned char original[96], fused[96], scratch[80];
} geometry_entries[4096];
static unsigned geometry_count;

bool rl_orbis_local_fetch(uint64_t addr)
{
    if (!rl_orbis_local_control("AgcFetchShader"))
        return false;
    pthread_mutex_lock(&sh_lock);
    bool found = !addr && fetch_count;
    for (unsigned i = 0; i < fetch_count && !found; ++i) {
        const struct fetch_record *f = &fetch_records[i];
        found = addr == f->header || addr == f->code || addr - f->sh < 80;
    }
    pthread_mutex_unlock(&sh_lock);
    return found;
}

static void reject_fetch(uint64_t addr, const char *name)
{
    if (addr && rl_orbis_local_fetch(addr))
        rl_orbis_stop("orbis-agc", "%s: unsupported type 8 fetch shader", name);
}

void rl_orbis_defaults_reset(void)
{
    pthread_mutex_lock(&sh_lock);
    fetch_count = geometry_count = 0;
    pthread_mutex_unlock(&sh_lock);
    pthread_mutex_lock(&defaults_lock);
    for (unsigned i = 0; i < DEFAULTS_COUNT; ++i) {
        uint64_t base = __atomic_exchange_n(&defaults_base[i], 0, __ATOMIC_ACQ_REL);
        if (base)
            rl_orbis_release(base, 2 * RL_ORBIS_PAGE);
    }
    pthread_mutex_unlock(&defaults_lock);
}

void rl_orbis_check_defaults_guard(uint64_t addr)
{
    for (unsigned i = 0; i < DEFAULTS_COUNT; ++i) {
        uint64_t base = __atomic_load_n(&defaults_base[i], __ATOMIC_ACQUIRE);
        if (base && addr - (base + RL_ORBIS_PAGE) < RL_ORBIS_PAGE)
            rl_orbis_stop("orbis-agc", "%s: unmeasured entry tail",
                          (i & 1) ? "sceAgcGetRegisterDefaults2Internal" : "sceAgcGetRegisterDefaults2");
    }
}

static bool defaults_fault(const rl_fault *f)
{
    if (f->guard_slot)
        return false;
    for (unsigned i = 0; i < DEFAULTS_COUNT; ++i) {
        uint64_t base = __atomic_load_n(&defaults_base[i], __ATOMIC_ACQUIRE);
        if (!base || f->guest_addr - (base + RL_ORBIS_PAGE) >= RL_ORBIS_PAGE)
            continue;
        static const char public_tail[] = "orbis-agc: sceAgcGetRegisterDefaults2: unmeasured viewport tail\n";
        static const char internal_tail[] = "orbis-agc: sceAgcGetRegisterDefaults2Internal: unmeasured entry tail\n";
        if (i & 1)
            rl_signal_stop(internal_tail, sizeof internal_tail - 1);
        rl_signal_stop(public_tail, sizeof public_tail - 1);
    }
    return false;
}

typedef struct defaults_descriptor {
    uint64_t table[4];
    uint32_t pairs[4];
    uint64_t records, count;
} defaults_descriptor;

_Static_assert(sizeof(defaults_descriptor) == 64, "AGC defaults descriptor");

/** @brief Measured v13, v12 and v8 descriptors and 12-byte records (obSCEne de5efc40,
 * agc.c:26562-26716, report-20261013-172400.log:14484-17849).
 * The pair count product reconciles every descriptor total. Guest storage
 * and guard placement are runtime choices, not measured pointer identities. */
static uint64_t build_defaults(unsigned index)
{
    const bool internal = index & 1;
    const uint32_t *src = default_tables[index].words;
    size_t left = default_tables[index].length;
    uint64_t base = rl_orbis_kernel_alloc(2 * RL_ORBIS_PAGE);
    if (!base || !rl_fault_installed() || !rl_fault_add_hook(defaults_fault) ||
        rl_orbis_protect(base + RL_ORBIS_PAGE, RL_ORBIS_PAGE, 0))
        rl_orbis_stop("orbis-agc", "cannot guard unmeasured register defaults");
    defaults_descriptor d = { .records = base + sizeof d, .count = default_tables[index].count };
    uint64_t slots = d.records + ((d.count * 12 + 7) & ~UINT64_C(7));
    uint64_t data = slots + d.count * 8;
    uint64_t limit = base + RL_ORBIS_PAGE - (internal ? 16 : 1024);
    for (uint64_t j = 0; j < d.count; ++j) {
        if (left < 3)
            rl_orbis_stop("orbis-agc", "incomplete register defaults record");
        uint32_t loc = src[1], group = loc & 3, slot = (loc >> 2) & 255;
        uint32_t count = (loc >> 18) * ((loc >> 10) & 255);
        d.pairs[group] += count;
        if (!slot)
            d.table[group] = slots + 8 * j;
        bool short_entry = src[0] == (internal ? 0x929fd95du : 0x7690af6fu);
        uint64_t entry = short_entry ? limit : data;
        size_t bytes = short_entry ? base + RL_ORBIS_PAGE - limit : count * 8;
        if (d.table[group] + slot * 8 != slots + j * 8 || bytes / 4 > left - 3 ||
            (!short_entry && data + bytes > limit) || !rl_orbis_write(d.records + j * 12, src, 12) ||
            !rl_orbis_write(slots + j * 8, &entry, 8) || !rl_orbis_write(entry, src + 3, bytes))
            rl_orbis_stop("orbis-agc", "invalid register defaults entry");
        if (!short_entry)
            data += bytes;
        src += 3 + bytes / 4;
        left -= 3 + bytes / 4;
    }
    if (left || !rl_orbis_write(base, &d, sizeof d) || rl_orbis_protect(base, RL_ORBIS_PAGE, RL_ORBIS_PROT_READ))
        rl_orbis_stop("orbis-agc", "cannot publish register defaults");
    return base;
}

void rl_orbis_agc_initial_context(rl_orbis_pm4 *p)
{
    if (!rl_orbis_local_control("AgcInitialContext"))
        return;
    const defaults_table *table = &default_tables[0];
    const uint32_t *src = table->words;
    size_t left = table->length;
    while (left >= 3 && !(src[1] & 3)) {
        const unsigned count = src[0] == 0x7690af6fu ? 128 : (src[1] >> 18) * ((src[1] >> 10) & 255);
        if (count > (left - 3) / 2)
            rl_orbis_stop("orbis-agc", "AgcInitialContext: truncated public context defaults");
        src += 3;
        left -= 3 + 2 * count;
        for (unsigned i = 0; i < count; ++i, src += 2) {
            const uint32_t first = p->profile->ranges[RL_PM4_CONTEXT].first;
            if (!rl_orbis_pm4_set(p, RL_PM4_CONTEXT, first + src[0], src + 1, 1))
                rl_orbis_stop("orbis-agc", "AgcInitialContext: invalid public context offset");
        }
    }
}


static uint64_t get_defaults(rl_orbis_call *k, unsigned internal, const char *name)
{
    unsigned index;
    switch ((uint32_t)k->a[0]) {
    case 13: index = internal; break;
    case 12: index = 2 + internal; break;
    case 8: index = 4 + internal; break;
    default: rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported register defaults version");
    }
    pthread_mutex_lock(&defaults_lock);
    uint64_t base = __atomic_load_n(&defaults_base[index], __ATOMIC_ACQUIRE);
    if (!base) {
        base = build_defaults(index);
        __atomic_store_n(&defaults_base[index], base, __ATOMIC_RELEASE);
    }
    pthread_mutex_unlock(&defaults_lock);
    return base;
}

uint64_t h_sceAgcGetRegisterDefaults2(rl_orbis_call *k)
{
    return get_defaults(k, 0, "sceAgcGetRegisterDefaults2");
}

uint64_t h_sceAgcGetRegisterDefaults2Internal(rl_orbis_call *k)
{
    return get_defaults(k, 1, "sceAgcGetRegisterDefaults2Internal");
}

typedef struct agc_shader_header {
    uint32_t magic, version;
    uint64_t user, code, cx, sh, specials, inputs, outputs;
    uint32_t size, length, constants, target, input_count;
    uint16_t scratch, output_count, special_size;
    uint8_t stage, cx_count, sh_count, padding[3];
} agc_shader_header;

typedef struct agc_shader_user {
    uint64_t tables[5];
    uint16_t eud, srt, counts[5], padding;
} agc_shader_user;

_Static_assert(sizeof(agc_shader_header) == 96 && sizeof(agc_shader_user) == 56, "AGC header layout");

static bool interpolant_header(uint64_t base, unsigned stage, agc_shader_header *h)
{
    return base && !(base & 7) && rl_orbis_guest_accessible(base, sizeof *h, RL_VM_R) &&
           rl_orbis_read(base, h, sizeof *h) && h->magic == 0x34333231 && h->version == 24 && h->stage == stage &&
           h->size >= sizeof *h && h->size <= UINT64_MAX - base && rl_orbis_guest_accessible(base, h->size, RL_VM_R);
}

static bool prim_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn);

static const char *shader_owner(uint64_t base, const agc_shader_header *h, uint64_t *owner, agc_shader_header *original)
{
    struct geometry_entry record = { 0 };
    *owner = base;
    *original = *h;
    if (!rl_orbis_local_control("AgcGeometryFusion"))
        return NULL;
    pthread_mutex_lock(&sh_lock);
    for (unsigned i = 0; i < geometry_count; ++i)
        if (geometry_entries[i].result == base) {
            record = geometry_entries[i];
            break;
        }
    pthread_mutex_unlock(&sh_lock);
    if (!record.source)
        return NULL;
    agc_shader_header expected;
    memcpy(&expected, record.fused, sizeof expected);
    if (h->sh != expected.sh)
        return "fused SH pointer changed";
    if (memcmp(h, record.fused, sizeof *h))
        return "fused header changed";
    if (!interpolant_header(record.source, 6, original))
        return "back header unreadable or invalid";
    if (original->specials != h->specials)
        return "back specials pointer changed";
    if (memcmp(original, record.original, sizeof *original))
        return "back header changed";
    unsigned char scratch[80];
    if (!rl_orbis_guest_accessible(h->sh, sizeof scratch, RL_VM_R) || !rl_orbis_read(h->sh, scratch, sizeof scratch))
        return "SH scratch unreadable";
    if (memcmp(scratch, record.scratch, sizeof scratch))
        return "SH scratch contents changed";
    *owner = record.source;
    return NULL;
}

static bool interpolant_table(uint64_t base, uint32_t size, uint64_t addr, size_t bytes, uint32_t *dst)
{
    return !bytes || (!(addr & 3) && addr >= base + sizeof(agc_shader_header) && addr <= base + size &&
                      bytes <= base + size - addr && rl_orbis_read(addr, dst, bytes));
}

/** @brief obSCEne de5efc40 census.c:2351-2369 and report-20261013-172400:26445-26448
 * establish eight identity pairs for empty semantics, not the write extent. Interpret
 * v24 semantic fields per Kyty 4733b7e1 Shader.h:957-995 for private diagnostics only. */
_Noreturn void rl_orbis_stop_interpolants(const uint64_t a[6], const char *name)
{
    agc_shader_header vs, ps;
    uint32_t outputs[32], inputs[32], cx[2 * UINT8_MAX];
    if (!interpolant_header(a[1], 2, &vs))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified vertex header");
    if (!interpolant_header(a[2], 1, &ps))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified pixel header");
    if (vs.output_count > 32 || ps.input_count > 32)
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "semantic count exceeds 32");
    if (!interpolant_table(a[1], vs.size, vs.outputs, 4 * vs.output_count, outputs))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified vertex output table");
    if (!interpolant_table(a[2], ps.size, ps.inputs, 4 * ps.input_count, inputs))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified pixel input table");
    if (!interpolant_table(a[2], ps.size, ps.cx, 8 * ps.cx_count, cx))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified pixel context table");
    unsigned matched = 0, ordered = 0, flat = 0;
    for (unsigned i = 0; i < ps.input_count; ++i) {
        flat += (inputs[i] >> 22) & 1;
        ordered += i < vs.output_count && (uint8_t)inputs[i] == (uint8_t)outputs[i];
        for (unsigned j = 0; j < vs.output_count; ++j) {
            if ((uint8_t)inputs[i] == (uint8_t)outputs[j]) {
                ++matched;
                break;
            }
        }
    }
    unsigned controls = 0, vertex = 0, primitive = 0, enables = 0;
    for (unsigned i = 0; i < ps.cx_count; ++i) {
        if (cx[2 * i] == 0x1b6) {
            ++controls;
            vertex = cx[2 * i + 1] & 63;
            primitive = (cx[2 * i + 1] >> 9) & 31;
        }
        enables += cx[2 * i] == 0x1b3 && (cx[2 * i + 1] & 127);
    }
    char detail[192];
    snprintf(detail, sizeof detail, "interpolants: out=%u in=%u matched=%u ordered=%u flat=%u control=%u vertex=%u primitive=%u barycentric=%u",
             (unsigned)vs.output_count, ps.input_count, matched, ordered, flat, controls, vertex, primitive, enables);
    rl_orbis_stop_import_args_detail(a, "orbis-import-abi", name, "unverified interpolant mapping and record extent", detail);
}

uint64_t h_sceAgcCreateInterpolantMapping_10000(rl_orbis_call *k)
{
    const char *name = "sceAgcCreateInterpolantMapping_10000";
    const uint64_t *a = k->a;
    if (RL_HOST_BE || !rl_orbis_local_control(name))
        rl_orbis_stop_interpolants(a, name);
    reject_fetch(a[1], name);
    reject_fetch(a[2], name);
    agc_shader_header vs, ps = { 0 };
    uint32_t outputs[32], inputs[32], cx[2 * UINT8_MAX];
    if (!a[1] || (a[1] & 7) || !rl_orbis_guest_accessible(a[1], sizeof vs, RL_VM_R) ||
        !rl_orbis_read(a[1], &vs, sizeof vs) || vs.magic != 0x34333231 || vs.version != 24 || vs.stage != 2 ||
        vs.size < sizeof vs || vs.size > UINT64_MAX - a[1])
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified vertex header");
    if (a[2] && !interpolant_header(a[2], 1, &ps))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified pixel header");
    uint64_t owner;
    agc_shader_header original;
    const char *failure = shader_owner(a[1], &vs, &owner, &original);
    if (failure)
        rl_orbis_stop_import_args(a, "orbis-agc", name, failure);
    if (owner == a[1] && !rl_orbis_guest_accessible(owner, original.size, RL_VM_R))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified vertex header");
    if (original.output_count > 32 || ps.input_count > 32)
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "semantic count exceeds 32");
    if (!interpolant_table(owner, original.size, original.outputs, 4 * original.output_count, outputs))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified vertex output table");
    if (!interpolant_table(a[2], ps.size, ps.inputs, 4 * ps.input_count, inputs))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified pixel input table");
    if (!interpolant_table(a[2], ps.size, ps.cx, 8 * ps.cx_count, cx))
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified pixel context table");
    unsigned controls = 0, vertex = 0, primitive = 0;
    for (unsigned i = 0; i < ps.cx_count; ++i) {
        if (cx[2 * i] == 0x1b6) {
            ++controls;
            vertex = cx[2 * i + 1] & 63;
            primitive = (cx[2 * i + 1] >> 9) & 31;
        }
    }
    if (controls > 1 || (controls && (primitive || vertex != ps.input_count)))
        rl_orbis_stop_import_args(a, "orbis-agc", name, "inconsistent pixel interpolation count");
    uint32_t pairs[64];
    const size_t span = sizeof pairs;
    if (!a[0] || (a[0] & 3) || a[0] > UINT64_MAX - span || !rl_orbis_guest_accessible(a[0], span, RL_VM_W))
        rl_orbis_stop_import_args(a, "orbis-agc", name, "invalid record");
    if (owner != a[1] && (prim_overlap(a[0], span, owner, original.size) || prim_overlap(a[0], span, vs.sh, 80)))
        rl_orbis_stop_import_args(a, "orbis-agc", name, "record overlaps a fused input");
    const size_t lengths[] = { span, owner == a[1] ? vs.size : sizeof vs, ps.size };
    for (unsigned i = 1; i < 3; ++i)
        if (a[i] < a[0] + lengths[0] && a[0] < a[i] + lengths[i])
            rl_orbis_stop_import_args(a, "orbis-agc", name, "record overlaps an interpolant input");
    for (unsigned i = 0; i < ps.input_count; ++i) {
        const uint32_t p = inputs[i];
        unsigned index = original.output_count;
        for (unsigned j = 0; j < original.output_count; ++j) {
            if ((uint8_t)p != (uint8_t)outputs[j])
                continue;
            if (index != original.output_count)
                rl_orbis_stop_import_args(a, "orbis-agc", name, "ambiguous vertex output");
            index = j;
        }
        if (index == original.output_count)
            rl_orbis_stop_import_args(a, "orbis-agc", name, "unmatched pixel semantic");
        const uint32_t v = outputs[index];
        const unsigned halves = (p >> 20) & 3;
        const bool custom = (p >> 24) & 1;
        if (((v >> 20) & halves) != halves)
            rl_orbis_stop_import_args(a, "orbis-agc", name, "unsupported half mapping");
        uint32_t control = (v >> 8) & 31;
        if (halves) {
            const unsigned primary = halves == 2 ? p >> 30 : (p >> 28) & 3;
            control |= (halves << 24) | (1u << 19) | (primary << 8) | ((p >> 30) << 21);
            if (custom || (p & (1u << 22)))
                control |= 1u << 10;
            if (halves == 1)
                control |= 1u << 20;
        } else {
            control |= ((p >> 28) & 3) << 8;
            if (p & (1u << 22))
                control |= 1u << 10;
            if (custom)
                control |= (1u << 10) | (1u << 5);
        }
        pairs[2 * i] = 0x191 + i;
        pairs[2 * i + 1] = control;
    }
    for (unsigned i = ps.input_count; i < 32; ++i) {
        pairs[2 * i] = 0x191 + i;
        pairs[2 * i + 1] = i;
    }
    if (!rl_orbis_write(a[0], pairs, span))
        rl_orbis_stop_import_args(a, "orbis-agc", name, "interpolant publication failed");
    static atomic_bool logged;
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; assumed 32 interpolant pairs, identity tail and five-bit slots", name);
    return 0;
}

typedef struct shader_ranges {
    uint64_t base, size;
    struct { uint64_t start, end; } spans[11];
    unsigned count;
} shader_ranges;

static void shader_pointer(shader_ranges *r, uint64_t field, uint64_t *delta, uint64_t bytes, unsigned align)
{
    if (!*delta && !bytes)
        return;
    uint64_t at = field + *delta;
    if (!*delta || at < 96 || at > r->size || bytes > r->size - at || (at & (align - 1)))
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: invalid relative range at header offset %llu", (unsigned long long)field);
    if (bytes) {
        for (unsigned i = 0; i < r->count; ++i)
            if (at < r->spans[i].end && at + bytes > r->spans[i].start)
                rl_orbis_stop("orbis-agc", "sceAgcCreateShader: overlapping shader tables");
        r->spans[r->count].start = at;
        r->spans[r->count++].end = at + bytes;
    }
    *delta = r->base + at;
}

/** @brief Relocate a v24 shader in guest memory, without compiling its code.
 * Kyty 4733b7e1 (MIT), Shader.h:905-995 and Graphics.cpp:1432-1507.
 * obSCEne de5efc40 agc.c:3831-3845, report-20261013-172400.log:19364-19382,
 * 22884-22963 measure CS and mutated PS/ES headers, including five nested pointers.
 * Nonempty graphics context and semantic fields are Kyty-only, not native measurements. */
uint64_t h_sceAgcCreateShader(rl_orbis_call *k)
{
    uint64_t out = k->a[0], base = k->a[1], code = k->a[2];
    agc_shader_header h;
    if (!base || (base & 7) || !rl_orbis_guest_accessible(base, sizeof h, RL_VM_R) || !rl_orbis_read(base, &h, sizeof h))
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unreadable header");
    if (h.magic != 0x34333231 || h.version != 24)
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: invalid magic or version");
    if (h.code)
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: already relocated or nonzero code field");
    if (!code || (code & UINT64_C(0xffff0000000000ff)) || !h.length || (h.length & 3) ||
        !rl_orbis_guest_accessible(code, h.length, RL_VM_R))
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: invalid payload address or size");
    if (h.size < sizeof h || !rl_orbis_guest_accessible(base, h.size, RL_VM_R | RL_VM_W) ||
        !out || (out & 7) || !rl_orbis_guest_accessible(out, 8, RL_VM_W) ||
        (out < base + h.size && base < out + 8) || (code < base + h.size && base < code + h.length) ||
        (out < code + h.length && code < out + 8))
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: invalid header or output span");
    bool half = (h.stage == 4 || h.stage == 6) && h.special_size == 48 && rl_orbis_local_control("AgcExportHalf");
    bool es = half && h.stage == 4 && h.sh_count == 5 && !h.cx_count && !h.cx && h.inputs && !h.outputs && !h.output_count;
    bool gs = half && h.stage == 6 && h.sh_count == 10 && h.cx_count == 10;
    bool fetch = h.stage == 8 && h.sh_count == 10 && h.special_size == 48 && h.user && h.sh && h.specials &&
                 !h.cx && !h.cx_count && !h.inputs && !h.input_count && !h.outputs && !h.output_count &&
                 rl_orbis_local_control("AgcFetchShader");
    if ((h.stage > 2 && !es && !gs && !fetch) || h.sh_count < 2 || h.special_size < 20)
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unsupported stage or incomplete register tables");
    shader_ranges ranges = { .base = base, .size = h.size };
    agc_shader_user user;
    shader_pointer(&ranges, 8, &h.user, sizeof user, 8);
    shader_pointer(&ranges, 24, &h.cx, 8 * h.cx_count, 4);
    shader_pointer(&ranges, 32, &h.sh, 8 * h.sh_count, 4);
    shader_pointer(&ranges, 40, &h.specials, h.special_size, 4);
    shader_pointer(&ranges, 48, &h.inputs, 4ull * h.input_count, 4);
    shader_pointer(&ranges, 56, &h.outputs, 4 * h.output_count, 4);
    uint32_t pair[4];
    uint64_t program_pair = h.sh + (gs ? 6 * 8 : 0);
    if (!rl_orbis_read(h.user, &user, sizeof user) || !rl_orbis_read(program_pair, pair, sizeof pair))
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unreadable shader tables");
    for (unsigned i = 0; i < 5; ++i)
        shader_pointer(&ranges, h.user - base + i * 8, &user.tables[i], 2 * user.counts[i], 2);
    const uint32_t pgm[] = { 0x20c, 8, 0xc8 };
    if (fetch || es || gs) {
        static const uint32_t offsets[3][10] = {
            { 0, 1, 2, 5, 3, 4, 6, 7, 8, 9 },
            { 0x8a, 0x8b, 0xca, 0x80, 0x80 },
            { 0xc8, 0xc9, 0x80, 0x80, 0x8a, 0x8b, 0x88, 0x89, 0x80, 0x80 },
        };
        uint32_t sh[20];
        unsigned layout = gs ? 2 : es ? 1 : 0;
        if (!rl_orbis_read(h.sh, sh, 8 * h.sh_count))
            rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unreadable local SH table");
        for (unsigned i = 0; i < h.sh_count; ++i)
            if (sh[2 * i] != offsets[layout][i])
                rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unsupported local SH layout");
        if (gs && (sh[1] || sh[3] || sh[13] || sh[15]))
            rl_orbis_stop("orbis-agc", "sceAgcCreateShader: nonzero local GS program register");
        if (es && (!user.tables[0] || !user.tables[1] || !user.tables[2] || !user.tables[3] || !user.tables[4]))
            rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unsupported local ES user layout");
    } else if (pair[0] != pgm[h.stage] || pair[2] != pair[0] + 1 || pair[1] || pair[3])
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: unsupported program register pair");
    h.code = code;
    pair[1] = (uint32_t)(code >> 8);
    pair[3] = (uint32_t)(code >> 40);
    if (fetch) {
        pthread_mutex_lock(&sh_lock);
        if (fetch_count == sizeof fetch_records / sizeof fetch_records[0]) {
            pthread_mutex_unlock(&sh_lock);
            rl_orbis_stop("orbis-agc", "sceAgcCreateShader: type 8 record limit");
        }
        fetch_records[fetch_count++] = (struct fetch_record){ base, h.sh, code };
        pthread_mutex_unlock(&sh_lock);
    }
    if ((!es && !fetch && !rl_orbis_write(program_pair, pair, sizeof pair)) || !rl_orbis_write(h.user, user.tables, sizeof user.tables) ||
        !rl_orbis_write(base + 8, (const uint8_t *)&h + 8, 56) || !rl_orbis_write(out, &base, 8))
        rl_orbis_stop("orbis-agc", "sceAgcCreateShader: publication failed");
    return 0;
}

static bool prim_overlap(uint64_t a, uint64_t an, uint64_t b, uint64_t bn)
{
    return a <= b ? b - a < an : a - b < bn;
}

/** @brief The original ordered pair in obSCEne de5efc40 census.c:1176-1429.
 * Only pointers relocate. Matching stages or register counts alone do not
 * determine the resource merge, the auxiliary size, or even acceptance. */
static bool fusion_body(uint64_t a, uint64_t b)
{
    const uint64_t left[] = {
        0, 0x2d5, 0x4000000000000, 0xa0000000, 0, 0x262,
        0x40c0100030900, 0x3120300021002, 0x41504,
        0x433a3a0000010a, 0x740000010b, 0x30000050000014a, 0x1d0003e000000100, 0x5624e9ee00000100,
        a + 0x108, a + 0x120, a + 0x120, a + 0x120, a + 0x120,
        0xb00000000, 0, UINT64_MAX, UINT64_MAX, 0x2ffff0000,
    };
    const uint64_t right[] = {
        0x1fe380000025b, 0x105000002d5, 0xa000000000000, 0, 0x20000029b, 0x262,
        0x5b732000000148, 0x7400000149, 0x100, 0x100, 0x312c01d10000010a, 0x6c00940000010b,
        0x108, 0x109, 0x47000df000000100, 0x8f0fcc1100000100,
        0x40049000002db, 0x4170000000000286, 0x3f80000000000287, 0xc338000002d6,
        b + 0x138, b + 0x150, b + 0x150, b + 0x150, b + 0x150,
        0xb00000000, 0x200000000, UINT64_MAX, 0xffffffffffff0008, 0xffffffffffff, 0x80048000,
    };
    uint8_t data[sizeof right];
    return rl_orbis_read(a + 96, data, sizeof left) && !memcmp(data, left, sizeof left) &&
           rl_orbis_read(b + 96, data, sizeof right) && !memcmp(data, right, sizeof right);
}

static bool fusion_code(uint64_t code, size_t bytes)
{
    static const uint8_t zero[0xe20];
    uint8_t data[sizeof zero];
    return code && !(code & 255) && code <= (UINT64_C(1) << 40) - bytes && bytes <= sizeof data &&
           rl_orbis_read(code, data, bytes) && !memcmp(data, zero, bytes);
}

static bool prim_tables(uint64_t shader, const agc_shader_header *h);

static unsigned larger(unsigned x, unsigned y)
{
    return x > y ? x : y;
}

static void geometry_resources(uint32_t *front, uint32_t *back)
{
    uint32_t f1 = front[1], f2 = front[3], b1 = back[9], b2 = back[11];
    unsigned vgprs = larger(f1 & 63, b1 & 63);
    unsigned a = 4 * ((f1 & 63) + 1) + 8 * (f2 >> 28);
    unsigned b = 4 * ((b1 & 63) + 1) + 8 * (b2 >> 28);
    unsigned delta = a > b ? a - b : b - a;
    unsigned shared = larger(a, b) > 4 * (vgprs + 1) ? (delta + 7) / 64 : 0;
    back[9] = (b1 & ~0x6000003fu) | vgprs | larger(f1 & 0x60000000u, b1 & 0x60000000u);
    back[11] = (b2 & ~0xf807003eu) | (f2 & 0x0804003eu) | (shared << 28) | larger(f2 & 0x30000, b2 & 0x30000);
}

static bool publish_geometry(const uint64_t *p, const agc_shader_header h[2], uint32_t sh[2][20])
{
    const uint64_t spans[] = { p[0], p[3], p[1], p[2], h[0].code, h[1].code };
    const size_t lengths[] = { sizeof *h, 8u * h[1].sh_count, h[0].size, h[1].size, h[0].length, h[1].length };
    if (!rl_orbis_local_control("AgcGeometryFusion") || !p[3] || (p[3] & 3) ||
        !rl_orbis_guest_accessible(p[0], lengths[0], RL_VM_W) || !rl_orbis_guest_accessible(p[3], lengths[1], RL_VM_W))
        return false;
    for (unsigned i = 1; i < 6; ++i)
        for (unsigned j = 0; j < i; ++j)
            if (prim_overlap(spans[i], lengths[i], spans[j], lengths[j]))
                return false;
    agc_shader_header result = h[1];
    result.stage = 2;
    result.user = 0;
    result.sh = p[3];
    sh[1][1] = (uint32_t)(h[0].code >> 8);
    sh[1][3] = (uint32_t)(h[0].code >> 40);
    sh[1][5] = sh[0][7];
    sh[1][7] = sh[0][9];
    geometry_resources(sh[0], sh[1]);
    pthread_mutex_lock(&sh_lock);
    unsigned slot = 0;
    while (slot < geometry_count && (geometry_entries[slot].result != p[0] || geometry_entries[slot].front != h[0].code ||
                                     geometry_entries[slot].back != h[1].code))
        ++slot;
    bool room = slot < sizeof geometry_entries / sizeof geometry_entries[0];
    if (room) {
        room = rl_orbis_write(p[3], sh[1], 80) && rl_orbis_write(p[0], &result, sizeof result);
        if (room) {
            if (slot == geometry_count)
                ++geometry_count;
            for (unsigned i = 0; i < geometry_count; ++i)
                if (geometry_entries[i].result == p[0])
                    geometry_entries[i].result = 0;
            struct geometry_entry *entry = &geometry_entries[slot];
            entry->front = h[0].code;
            entry->back = h[1].code;
            entry->result = p[0];
            entry->source = p[2];
            memcpy(entry->original, &h[1], sizeof h[1]);
            memcpy(entry->fused, &result, sizeof result);
            memcpy(entry->scratch, sh[1], sizeof entry->scratch);
        }
    }
    pthread_mutex_unlock(&sh_lock);
    return room;
}

static uint64_t geometry_call(const uint64_t *p, const agc_shader_header h[2], const char *name, bool size)
{
    static const uint32_t layout[2][10] = {
        { 0x8a, 0x8b, 0xca, 0x80, 0x80 },
        { 0xc8, 0xc9, 0x80, 0x80, 0x8a, 0x8b, 0x88, 0x89, 0x80, 0x80 },
    };
    uint32_t sh[2][20], special[2][4];
    bool exact = true;
    for (unsigned i = 0; i < 2; ++i) {
        const agc_shader_header *v = h + i;
        uint64_t base = p[i + 1];
        if (v->magic != 0x34333231 || v->version != 24 || v->size < sizeof *v || v->size > UINT64_MAX - base ||
            !v->code || (v->code & UINT64_C(0xffff0000000000ff)) || !v->length || (v->length & 3) ||
            v->special_size != 48 || !v->sh_count || v->sh_count > 10 || !rl_orbis_guest_accessible(base, v->size, RL_VM_R) ||
            !rl_orbis_guest_accessible(v->code, v->length, RL_VM_R) || !prim_tables(base, v) ||
            !rl_orbis_read(v->specials, special[i], sizeof special[i]) || !rl_orbis_read(v->sh, sh[i], 8 * v->sh_count))
            goto unsupported;
        exact = exact && v->sh_count == (i ? 10 : 5) && v->cx_count == (i ? 10 : 0);
        for (unsigned j = 0; j < v->sh_count; ++j) {
            uint32_t reg = sh[i][2 * j];
            if (reg >= 0x400)
                goto unsupported;
            exact = exact && reg == layout[i][j];
        }
    }
    bool wave_equal = !((special[0][3] ^ special[1][3]) & (1u << 22));
    if (!exact || sh[1][1] || sh[1][3] || sh[1][13] != (uint32_t)(h[1].code >> 8) ||
        sh[1][15] != h[1].code >> 40 || !p[0] || (p[0] & 7) || !rl_orbis_guest_accessible(p[0], 16, RL_VM_W))
        goto unsupported;
    for (unsigned i = 0; i < 2; ++i) {
        if (prim_overlap(p[0], 16, p[i + 1], h[i].size) || prim_overlap(p[0], 16, h[i].code, h[i].length) ||
            prim_overlap(p[i + 1], h[i].size, h[0].code, h[0].length) || prim_overlap(p[i + 1], h[i].size, h[1].code, h[1].length))
            goto unsupported;
    }
    if (!size) {
        if (wave_equal && publish_geometry(p, h, sh))
            return 0;
        goto unsupported;
    }
    const uint64_t result[] = { 8u * h[1].sh_count, 4 };
    if (!prim_overlap(p[1], h[0].size, p[2], h[1].size) && rl_orbis_write(p[0], result, sizeof result))
        return 0;
unsupported:
    rl_orbis_stop("orbis-agc", "%s: unsupported local geometry fusion layout", name);
}

/** @brief report-20261014-004800:17690-17764 and report-20261013-184500:26137-26252.
 * Size has two captured modes; actual fused bytes were only captured for 4.
 * The low program register tracks the first code address in units of 256. */
static uint64_t fusion_call(rl_orbis_call *k, const char *name, bool size)
{
    const uint64_t *p = k->a;
    reject_fetch(p[1], name);
    reject_fetch(p[2], name);
    agc_shader_header h[2] = { 0 };
    unsigned headers = 0;
    for (unsigned i = 0; i < 2; ++i)
        if (p[i + 1] && !(p[i + 1] & 7) && rl_orbis_read(p[i + 1], &h[i], sizeof h[i]))
            ++headers;
    if (headers == 2 && h[0].stage == 4 && h[1].stage == 6 && rl_orbis_local_control("AgcExportHalf"))
        return geometry_call(p, h, name, size);
    bool reverse = h[0].stage == 7;
    uint64_t a = p[1 + reverse], b = p[2 - reverse];
    agc_shader_header x = { .magic = 0x34333231, .version = 24, .user = a + 0xd0, .code = h[reverse].code,
                            .sh = a + 0xa8, .specials = a + 96, .inputs = a + 0x90, .size = 0x120, .length = 0x410,
                            .target = 11, .input_count = 5, .special_size = 48, .stage = 5, .sh_count = 5 };
    agc_shader_header y = { .magic = 0x34333231, .version = 24, .user = b + 0x100, .code = h[!reverse].code,
                            .cx = b + 0xe0, .sh = b + 0x90, .specials = b + 96, .size = 0x158, .length = 0xe20,
                            .target = 11, .special_size = 48, .stage = 7, .cx_count = 4, .sh_count = 10 };
    const uint64_t addr[] = { a, b, x.code, y.code, p[0], p[3] };
    const size_t bytes[] = { x.size, y.size, x.length, y.length, size ? 16 : sizeof y, 80 };
    if (headers != 2 || p[5] || (p[4] != 4 && !(p[4] == 1 && (size || reverse))) ||
        memcmp(&h[reverse], &x, sizeof x) || memcmp(&h[!reverse], &y, sizeof y))
        goto unsupported;
    for (unsigned i = 0; i < 6; ++i) {
        if (!addr[i] || (addr[i] & 7) || !rl_orbis_guest_accessible(addr[i], bytes[i], i < 4 ? RL_VM_R : RL_VM_W))
            goto unsupported;
        for (unsigned j = 0; j < i; ++j)
            if (prim_overlap(addr[i], bytes[i], addr[j], bytes[j]))
                goto unsupported;
    }
    if (!fusion_body(a, b) || !fusion_code(x.code, x.length) || !fusion_code(y.code, y.length))
        goto unsupported;
    if (reverse)
        return 0x8a6c0008u;
    if (size) {
        const uint64_t result[] = { 80, 4 };
        if (!rl_orbis_write(p[0], result, sizeof result))
            goto unsupported;
        return 0;
    }
    const uint32_t pairs[] = {
        0x148, (uint32_t)(x.code >> 8), 0x149, 0, 0x100, 0x1d0003e0, 0x100, 0x5624e9ee,
        0x10a, 0x312c01fa, 0x10b, 0x006c00b4, 0x108, 0, 0x109, 0, 0x100, 0x47000df0, 0x100, 0x8f0fcc11,
    };
    y.user = 0;
    y.sh = p[3];
    y.stage = 3;
    if (rl_orbis_write(p[3], pairs, sizeof pairs) && rl_orbis_write(p[0], &y, sizeof y))
        return 0;
unsupported:
    rl_orbis_stop("orbis-agc", "%s: unsupported fusion counts: headers=%u sh=%u,%u cx=%u,%u", name, headers,
                  (unsigned)h[0].sh_count, (unsigned)h[1].sh_count, (unsigned)h[0].cx_count, (unsigned)h[1].cx_count);
}

uint64_t h_sceAgcGetFusedShaderSize_0080(rl_orbis_call *k)
{
    return fusion_call(k, "sceAgcGetFusedShaderSize_0080", true);
}

uint64_t h_sceAgcFuseShaderHalves_0200(rl_orbis_call *k)
{
    return fusion_call(k, "sceAgcFuseShaderHalves_0200", false);
}

static bool prim_table(shader_ranges *r, uint64_t addr, uint64_t bytes, unsigned alignment)
{
    if (!addr && !bytes)
        return true;
    uint64_t at = addr - r->base;
    if (at < sizeof(agc_shader_header) || at > r->size || bytes > r->size - at || (addr & (alignment - 1)))
        return false;
    if (bytes) {
        for (unsigned i = 0; i < r->count; ++i)
            if (at < r->spans[i].end && at + bytes > r->spans[i].start)
                return false;
        r->spans[r->count].start = at;
        r->spans[r->count++].end = at + bytes;
    }
    return true;
}

static bool prim_tables(uint64_t shader, const agc_shader_header *h)
{
    shader_ranges ranges = { .base = shader, .size = h->size };
    agc_shader_user user;
    if (!prim_table(&ranges, h->user, sizeof user, 8) || !prim_table(&ranges, h->cx, 8 * h->cx_count, 4) ||
        !prim_table(&ranges, h->sh, 8 * h->sh_count, 4) || !prim_table(&ranges, h->specials, h->special_size, 4) ||
        !prim_table(&ranges, h->inputs, 4ull * h->input_count, 4) || !prim_table(&ranges, h->outputs, 4 * h->output_count, 4) ||
        !rl_orbis_read(h->user, &user, sizeof user))
        return false;
    for (unsigned i = 0; i < 5; ++i)
        if (!prim_table(&ranges, user.tables[i], 2 * user.counts[i], 2))
            return false;
    return true;
}

/** @brief Native obSCEne de5efc40, agc.c:4394-4497 and report-20261013-172400.log:23254-23287.
 * Zeroed output observations cover eight topologies for this ES and null HS;
 * the sentinel observations cover 4 and 17 only.
 * For null HS, KytyPS5 d3e325159e agc.cpp:1058-1084 and OpenAGC 3c7e8072
 * game_compat.c:1209-1250 agree (independence unproven), as does AnyPS5
 * d665cd2956 PrimState.cpp:55-71. STAGES_EN bit 5 selects the shader's
 * complete GS_OUT value. Otherwise derive the whole register from the input. */
uint64_t h_sceAgcCreatePrimState(rl_orbis_call *k)
{
    const uint64_t cx = k->a[0], uc = k->a[1], shader = k->a[3];
    reject_fetch(shader, "sceAgcCreatePrimState");
    reject_fetch(k->a[2], "sceAgcCreatePrimState");
    const uint32_t topology = (uint32_t)k->a[4];
    uint32_t output;
    switch (k->a[2] ? UINT32_MAX : topology) {
    case 1: output = 0; break;
    case 2: output = 1; break;
    case 0: case 4: case 5: case 6: case 9: output = 2; break;
    case 7: output = 3; break;
    case 17: output = 4; break;
    default: {
        if (!k->a[2] && rl_orbis_local_prim_topology(topology, &output))
            break;
        agc_shader_header info;
        unsigned stage = 256;
        if (shader && !(shader & 7) && rl_orbis_guest_accessible(shader, sizeof info, RL_VM_R) &&
            rl_orbis_read(shader, &info, sizeof info) && info.magic == 0x34333231 && info.version == 24)
            stage = info.stage;
        rl_orbis_stop("orbis-agc", "sceAgcCreatePrimState: unmeasured HS or topology (hs_null=%u stage=%u topology=%u)",
                      (unsigned)!k->a[2], stage, topology);
    }
    }

    agc_shader_header h;
    uint32_t specials[12];
    const uint32_t measured_specials[] = { 0, 0, 0, 0, 1, 0x90000, 0, 0, 0, 0, 0x262, 0 };
    if (!shader || (shader & 7) || !rl_orbis_guest_accessible(shader, sizeof h, RL_VM_R) ||
        !rl_orbis_read(shader, &h, sizeof h) || h.magic != 0x34333231 || h.version != 24 || h.stage != 2 ||
        h.size < sizeof h || h.size > UINT64_MAX - shader || !h.code || !h.length || (h.length & 3) ||
        (h.code & UINT64_C(0xffff0000000000ff)) || h.sh_count < 2 || h.special_size < sizeof specials ||
        !rl_orbis_guest_accessible(h.code, h.length, RL_VM_R))
        rl_orbis_stop("orbis-agc", "sceAgcCreatePrimState: invalid shader tables");

    uint64_t owner;
    agc_shader_header original;
    const char *failure = shader_owner(shader, &h, &owner, &original);
    const uint64_t extent = owner == shader ? h.size : sizeof h;
    if (failure || !rl_orbis_guest_accessible(shader, extent, RL_VM_R) || prim_overlap(shader, extent, h.code, h.length) ||
        !prim_tables(owner, &original) || !rl_orbis_read(h.specials, specials, sizeof specials))
        rl_orbis_stop("orbis-agc", "sceAgcCreatePrimState: invalid shader tables: %s", failure ? failure : "table or span");

    const bool measured = h.size == 304 && !h.cx_count && !h.input_count && !h.output_count && h.sh_count == 10 &&
                          h.sh == shader + 144 && h.user == shader + 224 && h.special_size == sizeof specials &&
                          h.specials == shader + sizeof h && !memcmp(specials, measured_specials, sizeof specials);
    unsigned known = (specials[0] == 0x25b) + (specials[2] == 0x2d5) + (specials[8] == 0x29b) + (specials[10] == 0x262);
    if (!measured && (known != 4 || (specials[9] & ~0x8fff3f3fu)))
        rl_orbis_stop("orbis-agc", "sceAgcCreatePrimState: unmeasured shader specials (recognized=%u outputs=%u)",
                      known, (unsigned)h.output_count);
    const uint32_t cx_pairs[] = { specials[2], specials[3], 0x29b, (specials[3] & 0x20u) ? specials[9] : output };
    const uint32_t uc_pairs[] = { specials[0], specials[1], specials[10], specials[11], 0x242, topology };
    if (!cx || !uc || ((cx | uc) & 3) || !rl_orbis_guest_accessible(cx, sizeof cx_pairs, RL_VM_W) ||
        !rl_orbis_guest_accessible(uc, sizeof uc_pairs, RL_VM_W) || prim_overlap(cx, sizeof cx_pairs, uc, sizeof uc_pairs) ||
        prim_overlap(cx, sizeof cx_pairs, shader, extent) || prim_overlap(uc, sizeof uc_pairs, shader, extent) ||
        (owner != shader && (prim_overlap(cx, sizeof cx_pairs, owner, original.size) || prim_overlap(uc, sizeof uc_pairs, owner, original.size) ||
                             prim_overlap(cx, sizeof cx_pairs, h.sh, 80) || prim_overlap(uc, sizeof uc_pairs, h.sh, 80))) ||
        prim_overlap(cx, sizeof cx_pairs, h.code, h.length) || prim_overlap(uc, sizeof uc_pairs, h.code, h.length))
        rl_orbis_stop_import_args(k->a, "orbis-agc", "sceAgcCreatePrimState", "invalid or overlapping output spans");
    if (!rl_orbis_write(cx, cx_pairs, sizeof cx_pairs) || !rl_orbis_write(uc, uc_pairs, sizeof uc_pairs))
        rl_orbis_stop_import_args(k->a, "orbis-agc", "sceAgcCreatePrimState", "output write failed");
    return 0;
}

uint64_t h_sceAgcCbNopGetSize(rl_orbis_call *k)
{
    return 4u * (uint32_t)k->a[0];
}

uint64_t h_sceAgcCbQueueEndOfPipeActionGetSize(rl_orbis_call *k)
{
    (void)k;
    return 32;
}

uint64_t h_sceAgcAcbJumpGetSize(rl_orbis_call *k)
{
    (void)k;
    return 16;
}

uint64_t h_sceAgcDcbJumpGetSize(rl_orbis_call *k)
{
    (void)k;
    return 16;
}

uint64_t h_sceAgcDcbCondExecGetSize(rl_orbis_call *k)
{
    (void)k;
    return 20;
}

uint64_t h_sceAgcDcbRewindGetSize(rl_orbis_call *k)
{
    (void)k;
    return 8;
}

#define AGC_FIXED_BYTES(handler, bytes) \
    uint64_t handler(rl_orbis_call *k) { (void)k; return (bytes); }

AGC_FIXED_BYTES(h_sceAgcAcbAtomicGdsGetSize, 44)
AGC_FIXED_BYTES(h_sceAgcAcbCopyDataGetSize, 24)
AGC_FIXED_BYTES(h_sceAgcAcbDmaDataGetSize, 28)
AGC_FIXED_BYTES(h_sceAgcAcbPrimeUtcl2GetSize, 20)
AGC_FIXED_BYTES(h_sceAgcAcbQueueEndOfShaderActionGetSize, 32)
AGC_FIXED_BYTES(h_sceAgcCbBranchGetSize, 56)
AGC_FIXED_BYTES(h_sceAgcCbCondWriteGetSize, 36)
AGC_FIXED_BYTES(h_sceAgcCbDispatchGetSize, 20)
AGC_FIXED_BYTES(h_sceAgcDcbAtomicGdsGetSize, 44)
AGC_FIXED_BYTES(h_sceAgcDcbCopyDataGetSize, 24)
AGC_FIXED_BYTES(h_sceAgcDcbDrawIndexAutoGetSize, 12)
AGC_FIXED_BYTES(h_sceAgcDcbDrawIndexGetSize, 24)
AGC_FIXED_BYTES(h_sceAgcDcbDrawIndexIndirectMultiGetSize, 64)
AGC_FIXED_BYTES(h_sceAgcDcbDrawIndexMultiInstancedGetSize, 60)
AGC_FIXED_BYTES(h_sceAgcDcbDrawIndexOffsetGetSize, 20)
AGC_FIXED_BYTES(h_sceAgcDcbDrawIndirectMultiGetSize, 64)
AGC_FIXED_BYTES(h_sceAgcDcbEndOcclusionQueryGetSize, 16)
AGC_FIXED_BYTES(h_sceAgcDcbPrimeUtcl2GetSize, 20)
AGC_FIXED_BYTES(h_sceAgcDcbQueueEndOfShaderActionGetSize, 32)
AGC_FIXED_BYTES(h_sceAgcDcbSetBaseDispatchIndirectArgsGetSize, 16)
AGC_FIXED_BYTES(h_sceAgcDcbSetBaseDrawIndirectArgsGetSize, 16)
AGC_FIXED_BYTES(h_sceAgcDcbSetBoolPredicationEnableGetSize, 16)
AGC_FIXED_BYTES(h_sceAgcDcbSetCxRegisterDirectGetSize, 12)
AGC_FIXED_BYTES(h_sceAgcDcbSetIndexBufferGetSize, 12)
AGC_FIXED_BYTES(h_sceAgcDcbSetIndexIndirectArgsGetSize, 16)
AGC_FIXED_BYTES(h_sceAgcDcbSetIndexSizeGetSize, 12)
AGC_FIXED_BYTES(h_sceAgcDcbSetNumInstancesGetSize, 8)
AGC_FIXED_BYTES(h_sceAgcDcbSetPredicationDisableGetSize, 16)
AGC_FIXED_BYTES(h_sceAgcDcbSetShRegisterDirectGetSize, 12)
AGC_FIXED_BYTES(h_sceAgcDcbSetZPassPredicationEnableGetSize, 16)

#undef AGC_FIXED_BYTES

uint64_t h_sceAgcGetPacketSize(rl_orbis_call *k)
{
    uint64_t addr = k->a[0];
    if (!addr)
        return 0;
    uint32_t header;
    if ((addr & 3) || !rl_orbis_guest_accessible(addr, sizeof header, RL_VM_R) ||
        !rl_orbis_read(addr, &header, sizeof header))
        rl_orbis_stop_import_args(k->a, "orbis-agc", "sceAgcGetPacketSize", "invalid packet header");
    unsigned count = (header >> 16) & 0x3fff;
    return count == 0x3fff && ((header >> 8) & 0xff) == 0x10 ? 1 : count + 2;
}

uint64_t h_sceAgcDriverUserDataGetPacketSize(rl_orbis_call *k)
{
    uint64_t bytes = (uint32_t)k->a[0];
    if (bytes <= 4)
        return bytes ? 4 : 3;
    return 7 + (bytes + 3) / 4;
}

static unsigned wait_packet_bytes(uint32_t selector)
{
    return selector < 2 ? 56 + 8 * selector : 0;
}

uint64_t h_sceAgcAcbWaitOnAddressGetSize(rl_orbis_call *k)
{
    return wait_packet_bytes((uint8_t)k->a[0]);
}

uint64_t h_sceAgcDcbWaitOnAddressGetSize(rl_orbis_call *k)
{
    return wait_packet_bytes((uint32_t)k->a[0]);
}

uint64_t h_sceAgcDcbBeginOcclusionQueryGetSize(rl_orbis_call *k)
{
    uint32_t query = (uint32_t)k->a[0];
    if (!query)
        return 16;
    return (uint8_t)query == 1 ? 288 : 0;
}

uint64_t h_sceAgcDcbContextStateOpGetSize(rl_orbis_call *k)
{
    switch ((uint32_t)k->a[0]) {
    case 0: return 20;
    case 1:
    case 2: return 108;
    case 3: return 128;
    default: return 0;
    }
}

uint64_t h_sceAgcCbSetShRegisterRangeDirectGetSize(rl_orbis_call *k)
{
    return 8u + 4u * (uint32_t)k->a[0];
}

uint64_t h_sceAgcCbSetUcRegisterRangeDirectGetSize(rl_orbis_call *k)
{
    return h_sceAgcCbSetShRegisterRangeDirectGetSize(k);
}

uint64_t h_sceAgcCbSetShRegistersDirectGetSize(rl_orbis_call *k)
{
    return 12u * (uint32_t)k->a[0];
}

uint64_t h_sceAgcCbSetUcRegistersDirectGetSize(rl_orbis_call *k)
{
    return h_sceAgcCbSetShRegistersDirectGetSize(k);
}

uint64_t h_sceAgcDcbGetLodStatsGetSize(rl_orbis_call *k)
{
    return 16 + UINT64_C(4) * (uint32_t)k->a[0];
}

uint64_t h_sceAgcDcbSetIndexCountGetSize(rl_orbis_call *k)
{
    (void)k;
    return 8;
}

uint64_t h_sceAgcDcbSetUcRegisterDirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 12;
}

uint64_t h_sceAgcAcbDispatchIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 16;
}

uint64_t h_sceAgcDcbDispatchIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 12;
}

uint64_t h_sceAgcDcbDrawIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 20;
}

uint64_t h_sceAgcDcbSetCxRegistersIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 20;
}

uint64_t h_sceAgcDcbSetShRegistersIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 20;
}

uint64_t h_sceAgcDcbSetUcRegistersIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 20;
}

typedef struct {
    uint64_t start, end, up, down, callback, user;
    uint32_t held;
} agc_cursors;

static bool builder_entry(uint64_t addr)
{
    return addr && (rl_dispatch_find(addr) || (rl_orbis_staged_image(addr) && rl_orbis_guest_accessible(addr, 1, RL_VM_X)));
}

static _Noreturn void cursor_stop(const char *name, const char *reason)
{
    rl_orbis_stop("orbis-agc", "%s: invalid builder cursor: %s", name, reason);
}

static bool indirect_offsets(uint64_t table, size_t bytes, unsigned limit)
{
    if (!rl_orbis_guest_accessible(table, bytes, RL_VM_R))
        return false;
    for (size_t i = 0; i < bytes; i += 8) {
        uint32_t offset;
        if (!rl_orbis_read(table + i, &offset, sizeof offset) || offset >= limit)
            return false;
    }
    return true;
}

static _Thread_local bool growing_builder;

static uint64_t grow_dcb(rl_orbis_call *k, const uint32_t *words, size_t bytes, size_t reserved,
                         const char *name, uint64_t source, size_t source_bytes, unsigned source_limit)
{
    const uint64_t dcb = k->a[0];
    const size_t span = offsetof(agc_cursors, held) + sizeof(uint32_t);
    agc_cursors b = { 0 };
    if (!dcb || dcb > UINT64_MAX - span)
        cursor_stop(name, "invalid builder span");
    if (source_bytes && prim_overlap(dcb, span, source, source_bytes))
        cursor_stop(name, "register table overlaps builder");
    for (unsigned pass = 0; ; ++pass) {
        if (!rl_orbis_guest_accessible(dcb, span, RL_VM_R) || !rl_orbis_read(dcb, &b, span))
            rl_orbis_stop("orbis-agc", "%s: unreadable command buffer builder need=%zu", name, reserved);
        if (!b.down && b.end)
            b.down = b.end;
        const char *bad = !b.start && (b.end || b.up || b.down) ? "null start" :
                          (b.start | b.end | b.up | b.down) & 3 ? "misaligned builder" :
                          b.up < b.start ? "backward cursor" : b.down > b.end ? "limit above end" :
                          b.up > b.down ? "cursor past limit" : NULL;
        if (bad)
            cursor_stop(name, bad);
        if (b.down - b.up >= reserved + (uint64_t)b.held * 4)
            break;
        if (pass)
            cursor_stop(name, "callback returned insufficient space");
        if (!b.callback)
            cursor_stop(name, "overflow callback required");
        if (!builder_entry(b.callback) || b.held > UINT32_MAX - reserved / 4 || growing_builder)
            cursor_stop(name, "invalid callback, recursion or size overflow");
        growing_builder = true;
        uint8_t ok = (uint8_t)rl_orbis_call_guest(k->c, b.callback, dcb, reserved / 4 + b.held, b.user);
        growing_builder = false;
        if (rl_orbis_pending(k->c)) {
            k->leave = true;
            return 0;
        }
        if (!ok)
            cursor_stop(name, "callback failed");
    }
    uint64_t next = b.up + reserved;
    if (source_bytes && (prim_overlap(b.up, reserved, source, source_bytes) || !indirect_offsets(source, source_bytes, source_limit)))
        cursor_stop(name, "indirect register table is unavailable after growth");
    if (prim_overlap(dcb, span, b.up, reserved) || !rl_orbis_guest_accessible(b.up, reserved, RL_VM_W) ||
        !rl_orbis_guest_accessible(dcb + 16, sizeof next, RL_VM_W) || !rl_orbis_write(b.up, words, bytes) ||
        !rl_orbis_write(dcb + 16, &next, sizeof next))
        cursor_stop(name, "command buffer write is unavailable");
    return b.up;
}

static uint64_t reserve_dcb_span(rl_orbis_call *k, const uint32_t *words, size_t bytes, size_t reserved,
                                 const char *name, uint64_t source, size_t source_bytes, unsigned source_limit)
{
    const uint64_t dcb = k->a[0];
    uint64_t limits[4];
    if (!dcb || !rl_orbis_guest_accessible(dcb, sizeof limits, RL_VM_R) || !rl_orbis_read(dcb, limits, sizeof limits))
        rl_orbis_stop("orbis-agc", "%s: unreadable command buffer builder", name);
    uint64_t at = limits[2];
    if (!limits[0] || (at & 3) || at < limits[0] || limits[1] < limits[3] || at > limits[3] || limits[3] - at < reserved) {
        if (rl_orbis_local_control(name))
            return grow_dcb(k, words, bytes, reserved, name, source, source_bytes, source_limit);
        rl_orbis_stop("orbis-agc", "%s: invalid builder cursor or overflow callback required", name);
    }
    uint64_t next = at + reserved;
    if (!rl_orbis_guest_accessible(at, bytes, RL_VM_W) || !rl_orbis_guest_accessible(dcb + 16, sizeof next, RL_VM_W) ||
        !rl_orbis_write(at, words, bytes) || !rl_orbis_write(dcb + 16, &next, sizeof next))
        rl_orbis_stop("orbis-agc", "%s: command buffer write is unavailable", name);
    return at;
}

static uint64_t reserve_dcb(rl_orbis_call *k, const uint32_t *words, size_t bytes, size_t reserved, const char *name)
{
    return reserve_dcb_span(k, words, bytes, reserved, name, 0, 0, 0);
}

static uint64_t append_dcb(rl_orbis_call *k, const uint32_t *words, size_t bytes, const char *name)
{
    return reserve_dcb(k, words, bytes, bytes, name);
}

/** @brief Both empty probes returned null without advancing the writer.
 * obSCEne de5efc40 agc.c:22401,22426-22432,23845-23853;
 * report-20261013-172400:24453-24458. A PS5 caller passed ten offset/value
 * pairs. Populated runs, duplicate handling and return follow KytyPS5
 * 569ec04d src/libs/agc.cpp:1889-1941 and AnyPS5 cd120ec5 libSceAgc
 * Command/src/Packet.cpp:349-385, not a measured console packet. */
uint64_t h_sceAgcCbSetShRegistersDirect(rl_orbis_call *k)
{
    const char *name = "sceAgcCbSetShRegistersDirect";
    const uint32_t count = (uint32_t)k->a[2];
    if (count) {
        enum { MAX_PAIRS = 64 };
        uint32_t pairs[MAX_PAIRS][2], words[MAX_PAIRS * 3];
        if (count > MAX_PAIRS || !k->a[1] || !rl_orbis_guest_accessible(k->a[1], count * sizeof pairs[0], RL_VM_R) ||
            !rl_orbis_read(k->a[1], pairs, count * sizeof pairs[0]))
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid direct SH array or count");
        unsigned used = 0;
        for (uint32_t start = 0; start < count;) {
            uint32_t end = start + 1;
            while (end < count && pairs[end][0] == pairs[end - 1][0] + 1u)
                ++end;
            uint32_t length = end - start;
            if (pairs[start][0] >= 0x400 || length > 0x400 - pairs[start][0])
                rl_orbis_stop_import_args(k->a, "orbis-agc", name, "direct SH offset outside register space");
            words[used++] = 0xc0007600u | (length << 16);
            words[used++] = pairs[start][0];
            while (start < end)
                words[used++] = pairs[start++][1];
        }
        return append_dcb(k, words, used * sizeof words[0], name);
    }
    uint64_t writer[4];
    if ((k->a[1] != 0 && k->a[1] != 0x1000) || k->a[2] || k->a[3] || k->a[4] || k->a[5])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured direct SH register arguments");
    if (!k->a[0] || !rl_orbis_guest_accessible(k->a[0], sizeof writer, RL_VM_R) ||
        !rl_orbis_read(k->a[0], writer, sizeof writer) || !writer[0] || writer[2] != writer[0] ||
        writer[1] != writer[3] || writer[1] <= writer[0] || ((writer[0] | writer[1]) & 3) ||
        !rl_orbis_guest_accessible(writer[0], writer[1] - writer[0], RL_VM_W))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid empty SH writer");
    return 0;
}

/** @brief obSCEne de5efc40 agc.c:27458-27575 probes three successful tuples
 * for the exact versioned NID. report-20261013-172400:25211-25235 gives
 * SET_UCONFIG_REG_INDEX and a twelve-byte advance, not a general mode rule. */
uint64_t h_sceAgcDcbSetIndexSize_0600(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbSetIndexSize_0600";
    const uint32_t values[] = { 0x400, 0x441, 0x480 };
    uint32_t value;
    if (k->a[2] > 2 || k->a[1] != (uint64_t)(k->a[2] == 1) || k->a[3] || k->a[4] || k->a[5]) {
        if (!rl_orbis_local_control(name) || k->a[1] > 2 || k->a[2] > 3 || (uint8_t)k->a[3])
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured index size or policy tuple");
        value = 0x400 | (uint32_t)k->a[1] | ((uint32_t)k->a[2] << 6);
    } else {
        value = values[k->a[2]];
    }
    const uint32_t packet[] = { 0xc0017a00, 0x20000243, value };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief obSCEne de5efc40 agc.c:22372-22445 uses the writer, 0 or 4096,
 * and zero trailing registers. SetBase uses 0 or 1 instead (2734-2784,
 * 23913-23932). Only serialize the captured placeholders, never execute them.
 * report-20261013-172400:23565-23576,23628-23639,23766-23778,24466-24479,
 * 24576-24585,24998-25011. The two size queries are at 23501-4 and 23695-8. */
static uint32_t control_operand(rl_orbis_call *k, const char *name, unsigned marker)
{
    if (k->a[1] && k->a[1] != marker)
        rl_orbis_stop("orbis-agc", "%s: unmeasured selector (expected 0 or %u)", name, marker);
    unsigned trailing = 0;
    for (unsigned i = 2; i < 6; ++i)
        trailing += k->a[i] != 0;
    if (trailing)
        rl_orbis_stop("orbis-agc", "%s: nonzero trailing operands=%u", name, trailing);
    return (uint32_t)k->a[1];
}

static void agc_local_require(rl_orbis_call *k, const char *name, const char *check)
{
    if (rl_orbis_local_control(name))
        return;
    unsigned nonzero = 0, small = 0;
    for (unsigned i = 0; i < 6; ++i) {
        nonzero += k->a[i] != 0;
        small += k->a[i] != 0 && k->a[i] <= 255;
    }
    char reason[144];
    snprintf(reason, sizeof reason, "import is not implemented: unverified %s; nonzero=%u small=%u", check, nonzero, small);
    rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, reason);
}

static void agc_local_warn(atomic_bool *logged, const char *name, const char *model)
{
    if (!atomic_exchange(logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; %s", name, model);
}

static bool measured_control(const rl_orbis_call *k, unsigned marker)
{
    return (!k->a[1] || k->a[1] == marker) && !(k->a[2] | k->a[3] | k->a[4] | k->a[5]);
}

static bool jump_range(uint64_t target, uint32_t words)
{
    return !(target & 3) && !(target >> 48) && words <= 0xfffff && (!words || target) &&
           target <= (UINT64_C(1) << 48) - (uint64_t)words * 4;
}

static uint64_t append_local_jump(rl_orbis_call *k, const char *name, bool compute)
{
    unsigned chain = compute ? 1 : (uint8_t)k->a[1];
    unsigned policy = (uint8_t)k->a[compute ? 1 : 2];
    uint64_t target = k->a[compute ? 2 : 3];
    uint32_t words = (uint32_t)k->a[compute ? 3 : 4];
    if (chain > 1 || policy > 3 || !jump_range(target, words))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid chain, cache policy, target or dword count");
    uint32_t flags = (compute ? 0x0f800000u : 0x0f200000u) | (chain << 20) | (policy << 28);
    const uint32_t packet[] = { 0xc0023f00, (uint32_t)target, (uint32_t)(target >> 32), flags | words };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcAcbJump(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbJump";
    if (!measured_control(k, 4096) && rl_orbis_local_control(name))
        return append_local_jump(k, name, true);
    control_operand(k, name, 4096);
    const uint32_t packet[] = { 0xc0023f00u, 0, 0, 0x0f900000 };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcDcbJump(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbJump";
    if (!measured_control(k, 4096) && rl_orbis_local_control(name))
        return append_local_jump(k, name, false);
    control_operand(k, name, 4096);
    const uint32_t packet[] = { 0xc0023f00u, 0, 0, 0x0f200000 };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcJumpPatchSetTarget_0300(rl_orbis_call *k)
{
    static atomic_bool logged;
    const char *name = "sceAgcJumpPatchSetTarget_0300";
    agc_local_require(k, name, "target and length masks");
    uint64_t at = k->a[0], policy = k->a[1], target = k->a[2];
    uint32_t words = (uint32_t)k->a[3], packet[4];
    if (!at || (at & 3) || at > UINT64_MAX - sizeof packet ||
        !rl_orbis_guest_accessible(at, sizeof packet, RL_VM_RW) || !rl_orbis_read(at, packet, sizeof packet) ||
        packet[0] != 0xc0023f00 || policy > 3 || !jump_range(target, words)) {
        char why[128];
        snprintf(why, sizeof why, "invalid jump packet, policy, target or count: policy=%" PRIu64 " words=%u", policy, words);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, why);
    }
    uint32_t preserved = packet[3] & ~0x300fffffu;
    if (preserved != 0x0f200000 && preserved != 0x0f300000 && preserved != 0x0f900000)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unknown jump producer");
    uint32_t body[] = { (uint32_t)target, (uint32_t)(target >> 32), preserved | ((uint32_t)policy << 28) | words };
    if (!rl_orbis_write(at + 4, body, sizeof body))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unwritable jump body");
    agc_local_warn(&logged, name, "assumed direct IB patch");
    return 0;
}

uint64_t h_sceAgcAcbCondExec(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbCondExec";
    agc_local_require(k, name, "compute predicate and skip span");
    const uint64_t out = k->a[0], addr = k->a[2];
    const uint32_t count = k->a[3];
    const uint32_t words[] = { 0xc0032200, addr, addr >> 32, 0, count };
    if ((uint32_t)k->a[1] < 5 || !addr || (addr & 3) || addr >> 48 || count > 0x3fff || !out || (out & 3) ||
        !rl_orbis_guest_accessible(out, sizeof words, RL_VM_W) || !rl_orbis_write(out, words, sizeof words))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid ACB condition, count or command buffer");
    return 5;
}

uint64_t h_sceAgcDcbSetPredication(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbSetPredication";
    agc_local_require(k, name, "boolean predicate arguments");
    const uint64_t addr = k->a[1];
    const uint32_t op = k->a[2], positive = (uint8_t)k->a[4];
    if ((uint32_t)k->a[3] || positive > 1 || addr >> 40 || (op && op != 3 && op != 4) ||
        (op ? (!addr || (addr & (op == 3 ? 7 : 3))) : addr != 0))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported predicate operation, continuation or address");
    const uint32_t words[] = { 0xc0022000, (op << 16) | (positive << 8), addr, addr >> 32 };
    return append_dcb(k, words, sizeof words, name);
}

uint64_t h_sceAgcDcbCondExec(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbCondExec";
    if (!measured_control(k, 4096) && rl_orbis_local_control(name)) {
        uint64_t addr = k->a[1];
        uint32_t count = (uint32_t)k->a[2];
        if (!addr || (addr & 3) || addr >> 48 || count > 0x3fff)
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid condition address or count");
        const uint32_t packet[] = { 0xc0032200u, (uint32_t)addr, (uint32_t)(addr >> 32), 0, count };
        return append_dcb(k, packet, sizeof packet, name);
    }
    uint32_t value = control_operand(k, name, 4096);
    const uint32_t packet[] = { 0xc0032200u, value, 0, 0, 0 };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcDcbRewind(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbRewind";
    uint32_t state = 0;
    if (!measured_control(k, 4096) && rl_orbis_local_control(name)) {
        static atomic_bool logged;
        uint32_t selector = (uint32_t)k->a[1];
        if (selector > 1 && selector != 4096) {
            char why[64];
            snprintf(why, sizeof why, "invalid rewind state=%u", selector);
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, why);
        }
        if (selector != k->a[1])
            agc_local_warn(&logged, name, "inferred 32-bit rewind state");
        state = (selector & 1) << 31;
    } else {
        control_operand(k, name, 4096);
    }
    const uint32_t packet[] = { 0xc0005900u, state };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcDcbSetBaseIndirectArgs(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbSetBaseIndirectArgs";
    uint64_t base = 0;
    uint32_t value;
    if (!measured_control(k, 1) && rl_orbis_local_control(name)) {
        base = k->a[2];
        static atomic_bool logged;
        value = (uint32_t)k->a[1];
        if (value > 1 || (base & 7) || base >> 48) {
            char why[80];
            snprintf(why, sizeof why, "invalid shader type or base address: shader=%u", value);
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, why);
        }
        if (value != k->a[1])
            agc_local_warn(&logged, name, "inferred 32-bit shader type");
    } else {
        value = control_operand(k, name, 1);
    }
    const uint32_t packet[] = { 0xc0021100u | (value << 1), 1, (uint32_t)base, (uint32_t)(base >> 32) };
    return append_dcb(k, packet, sizeof packet, name);
}

static bool local_draw(rl_orbis_call *k, const char *name, bool indexed, bool indirect)
{
    if (!rl_orbis_local_control(name))
        return false;
    uint64_t modifier = k->a[indexed && !indirect ? 3 : 2];
    uint64_t mask = UINT64_C(0x140000100) | (indirect ? 0 : 3);
    return !(modifier & ~mask) && ((modifier >> 32) || !(modifier & 0x100)) &&
           (!indirect || (!(k->a[1] & 3) && k->a[1] <= UINT32_MAX));
}

static uint64_t draw_multi(rl_orbis_call *k, bool indexed)
{
    const char *name = indexed ? "sceAgcDcbDrawIndexIndirectMulti" : "sceAgcDcbDrawIndirectMulti";
    agc_local_require(k, name, "multi draw argument and count layout");
    const uint32_t offset = k->a[1], indirect = k->a[2], count = k->a[3], stride = k->a[5];
    uint64_t counter = k->a[4], modifier;
    if (!rl_orbis_import_stack_read(k, &modifier, sizeof modifier) || modifier || (offset & 3) ||
        indirect != (counter != 0) || counter >> 48 || (counter & 3) || count > 65536 ||
        (stride & 3) || (count > 1 && stride < (indexed ? 20u : 16u)))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported multi draw modifier, counter, stride or limit");
    const uint32_t words[] = {
        0xc0017904, 0x342, 0xc6000005,
        indexed ? 0xc0083800 : 0xc0082c00, offset, 0x280, 0x280, 0x280 | (indirect << 30),
        count, counter, counter >> 32, stride, indexed ? 0 : 2,
        0xc0017904, 0x342, 0xc6000000,
    };
    return append_dcb(k, words, sizeof words, name);
}

uint64_t h_sceAgcDcbDrawIndexIndirectMulti(rl_orbis_call *k)
{
    return draw_multi(k, true);
}

uint64_t h_sceAgcDcbDrawIndirectMulti(rl_orbis_call *k)
{
    return draw_multi(k, false);
}

uint64_t h_sceAgcDcbDrawIndexIndirect(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDrawIndexIndirect";
    uint32_t value = (!measured_control(k, 4096) && local_draw(k, name, true, true)) ? (uint32_t)k->a[1] : control_operand(k, name, 4096);
    const uint32_t packet[] = { 0xc0032500u, value, 0x280, 0x280, 0 };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcDcbDrawIndexIndirectGetSize(rl_orbis_call *k)
{
    (void)k;
    return 20;
}

/** @brief obSCEne de5efc40 agc.c:22785-22801,22852-22856 and report-20261013-172400:23804-23889
 * isolate fields; the combined L2 copy is predicted, not captured. AMD PAL c5e80007
 * gfx9_plus_merged_f32_me_pm4_packets.h:1153-1292 and gfx9CmdUtil.h:157-176 define
 * ME, L2 destination LRU, L2 source stream, RAW_WAIT, write confirm and CP_SYNC. */
static uint64_t copy_data_builder(rl_orbis_call *k, bool acb)
{
    const char *name = acb ? "sceAgcAcbCopyData" : "sceAgcDcbCopyData";
    agc_local_require(k, name, "COPY_DATA arguments");
    const uint64_t src = k->a[3 + acb], dst = k->a[4 + acb];
    const uint32_t sel = k->a[1 + acb];
    uint64_t length = k->a[5];
    if (acb && ((uint32_t)k->a[1] < 6 || !rl_orbis_import_stack_read(k, &length, sizeof length)))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid COPY_DATA capacity or count slot");
    const uint32_t n = (uint32_t)length;
    if ((sel != 2 && (acb || sel != 5)) || (uint32_t)k->a[2 + acb] != 2 || (n != 4 && n != 8) ||
        (dst & (n - 1)) || (sel == 2 && (src & (n - 1))) || (sel == 5 && n == 4 && src >> 32))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported COPY_DATA selector, width or alignment");
    const char *why = rl_orbis_dma_ranges(src, dst, n, sel == 5);
    if (why)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, why);
    const uint32_t words[] = { 0xc0044000, 0x100200 | sel | (n == 8 ? 0x10000 : 0), src, src >> 32, dst, dst >> 32 };
    if (!acb)
        return append_dcb(k, words, sizeof words, name);
    if (!k->a[0] || (k->a[0] & 3) || !rl_orbis_guest_accessible(k->a[0], sizeof words, RL_VM_W) ||
        !rl_orbis_write(k->a[0], words, sizeof words))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unwritable COPY_DATA command");
    return 6;
}

uint64_t h_sceAgcDcbCopyData(rl_orbis_call *k)
{
    return copy_data_builder(k, false);
}

uint64_t h_sceAgcAcbCopyData(rl_orbis_call *k)
{
    return copy_data_builder(k, true);
}

uint64_t h_sceAgcDcbDmaData(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDmaData";
    unsigned nonzero = 0, small = 0;
    for (unsigned i = 1; i < 6; ++i) {
        nonzero += k->a[i] != 0;
        small += k->a[i] != 0 && k->a[i] <= 255;
    }
    if (!k->a[1] && k->a[2] == 3 && !k->a[3] && k->a[5] == 3 && rl_orbis_local_control(name)) {
        uint64_t s[6];
        if (!rl_orbis_import_stack_read(k, s, sizeof s))
            rl_orbis_stop("orbis-agc", "%s: unreadable DMA stack operands", name);
        if (s[0] != 1 || !s[2] || s[2] > 0x3ffffff || s[3] != 1 || s[4] || s[5] != 1)
            rl_orbis_stop("orbis-agc", "%s: unverified DMA transfer operands", name);
        uint64_t src = s[1], dst = k->a[4];
        const char *why = rl_orbis_dma_ranges(src, dst, s[2], false);
        if (why)
            rl_orbis_stop("orbis-agc", "%s: %s", name, why);
        const uint32_t copy[] = { 0xc0055000, 0xe0302000, src, src >> 32, dst, dst >> 32, 0x40000000u | (uint32_t)s[2] };
        return append_dcb(k, copy, sizeof copy, name);
    }
    if (nonzero && !(nonzero == 1 && k->a[1] == 0x1000)) {
        char reason[96];
        snprintf(reason, sizeof reason, "unverified DMA register operands; nonzero=%u small=%u", nonzero, small);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, reason);
    }
    uint64_t stack[6];
    if (!rl_orbis_import_stack_read(k, stack, sizeof stack))
        rl_orbis_stop("orbis-agc", "%s: unreadable DMA stack operands", name);
    unsigned occupied = 0;
    for (unsigned i = 0; i < 6; ++i)
        occupied += stack[i] != 0;
    if (occupied && !(occupied == 1 && stack[1] == UINT64_MAX && !nonzero))
        rl_orbis_stop("orbis-agc", "%s: unverified DMA stack operands; nonzero=%u", name, occupied);
    const uint32_t packet[] = { 0xc0055000u, 0, (uint32_t)stack[1], (uint32_t)(stack[1] >> 32), 0, 0, 0 };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcDcbDmaDataGetSize(rl_orbis_call *k)
{
    (void)k;
    return 28;
}

/** @brief Type 1 points past two command words. Implementation reference only:
 * Kyty 4733b7e1 (MIT), LibGraphicsDriver.cpp and Graphics.cpp:1699-1713. */
uint64_t h_sceAgcGetDataPacketPayloadAddress_0090(rl_orbis_call *k)
{
    const char *name = "sceAgcGetDataPacketPayloadAddress_0090";
    uint64_t out = k->a[0], cmd = k->a[1];
    if ((uint32_t)k->a[2] != 1)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported payload type");
    if (!cmd || (cmd & 3) || !rl_orbis_guest_accessible(cmd, 12, RL_VM_R))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid packet prefix or payload");
    uint64_t payload = cmd + 8;
    if (!out || !rl_orbis_guest_accessible(out, 8, RL_VM_W) || (out < cmd + 12 && cmd < out + 8) ||
        !rl_orbis_write(out, &payload, 8))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid output slot");
    return 0;
}

/** @brief obSCEne de5efc40 agc.c:22874-22923 and report-20261013-172400.log:24060-24077.
 * Count two reserves a payload word without writing it. For larger counts,
 * the 14-bit n - 2 field must stay below 0x3fff (the one-word NOP). */
uint64_t h_sceAgcCbNop(rl_orbis_call *k)
{
    const char *name = "sceAgcCbNop";
    const uint64_t n = k->a[1];
    if (n > 2) {
        const char *reason = !rl_orbis_local_control(name) ? "unmeasured NOP count" :
                             n - 2 >= 0x3fff ? "count exceeds the PM4 NOP encoding" : NULL;
        if (reason) {
            char detail[96];
            snprintf(detail, sizeof detail, "%s: %" PRIu64, reason, n);
            rl_orbis_stop_import_args(k->a, "orbis-agc", name, detail);
        }
    }
    if (!n)
        return 0;
    const uint32_t header = n == 1 ? 0xffff1000u : 0xc0001000u | ((uint32_t)(n - 2) << 16);
    const uint64_t reserved = n * 4;
    return reserve_dcb(k, &header, sizeof header, (size_t)reserved, name);
}

/** @brief Appends the observed GFX10 NUM_INSTANCES packet.
 * obSCEne de5efc40 report-20261013-172400.log:23422-23426.
 */
uint64_t h_sceAgcDcbSetNumInstances(rl_orbis_call *k)
{
    uint32_t words[] = { 0xc0002f00u, (uint32_t)k->a[1] };
    return append_dcb(k, words, sizeof words, "sceAgcDcbSetNumInstances");
}

/** @brief Appends the observed GFX10 INDEX_BASE packet.
 * obSCEne de5efc40 report-20261013-172400.log:23331-23336.
 */
uint64_t h_sceAgcDcbSetIndexBuffer(rl_orbis_call *k)
{
    if (k->a[1] > UINT32_MAX) {
        if (!rl_orbis_local_control("sceAgcDcbSetIndexBuffer") || k->a[1] >> 48 || (k->a[1] & 1))
            rl_orbis_stop("orbis-agc", "sceAgcDcbSetIndexBuffer: unmeasured upper address word");
    }
    uint32_t words[] = { 0xc0012600u, (uint32_t)k->a[1], (uint32_t)(k->a[1] >> 32) };
    return append_dcb(k, words, sizeof words, "sceAgcDcbSetIndexBuffer");
}

/** @brief Appends the observed GFX10 INDEX_BUFFER_SIZE packet.
 * obSCEne de5efc40 report-20261013-172400.log:23382-23386,23521-23537.
 */
uint64_t h_sceAgcDcbSetIndexCount(rl_orbis_call *k)
{
    uint32_t words[] = { 0xc0001300u, (uint32_t)k->a[1] };
    return append_dcb(k, words, sizeof words, "sceAgcDcbSetIndexCount");
}

/** @brief Appends the GFX10 parser-stall packet without interpreting it.
 * obSCEne de5efc40 report-20261013-172400.log:25014-25030.
 */
uint64_t h_sceAgcDcbStallCommandBufferParser(rl_orbis_call *k)
{
    uint32_t words[] = { 0xc0004200u, 0 };
    return append_dcb(k, words, sizeof words, "sceAgcDcbStallCommandBufferParser");
}

uint64_t h_sceAgcDcbStallCommandBufferParserGetSize(rl_orbis_call *k)
{
    (void)k;
    return 2 * sizeof(uint32_t);
}

static uint64_t append_packed_register(rl_orbis_call *k, uint32_t header, uint32_t limit, const char *name)
{
    uint32_t offset = (uint32_t)k->a[1];
    if (offset >= limit)
        rl_orbis_stop("orbis-agc", "%s: unsupported register offset", name);
    uint32_t words[] = { header, offset, (uint32_t)(k->a[1] >> 32) };
    return append_dcb(k, words, sizeof words, name);
}

/** @brief Writes the observed packed offset/value as SET_CONTEXT_REG.
 * obSCEne de5efc40 report-20261013-172400.log:23225-23229.
 */
uint64_t h_sceAgcDcbSetCxRegisterDirect(rl_orbis_call *k)
{
    return append_packed_register(k, 0xc0016900u, 0x2000u, "sceAgcDcbSetCxRegisterDirect");
}

/** @brief Writes the observed packed offset/value as SET_UCONFIG_REG.
 * obSCEne de5efc40 report-20261013-172400.log:23232-23236.
 */
uint64_t h_sceAgcDcbSetUcRegisterDirect(rl_orbis_call *k)
{
    return append_packed_register(k, 0xc0017900u, 0x4000u, "sceAgcDcbSetUcRegisterDirect");
}

/** @brief Copies the observed contiguous value array into a SET_SH_REG packet.
 * obSCEne de5efc40 report-20261013-172400.log:23239-23244.
 */
uint64_t h_sceAgcCbSetShRegisterRangeDirect(rl_orbis_call *k)
{
    enum { SH_REGS = 0x400 };
    uint32_t offset = (uint32_t)k->a[1], count = (uint32_t)k->a[3];
    if (offset >= SH_REGS || !count || count > SH_REGS - offset)
        rl_orbis_stop("orbis-agc", "sceAgcCbSetShRegisterRangeDirect: unsupported register range");
    uint32_t words[SH_REGS + 2] = { 0xc0007600u | (count << 16), offset };
    size_t bytes = (size_t)count * sizeof words[0];
    uint64_t src = k->a[2];
    if (!src && rl_orbis_local_control("AgcReserveShRange"))
        return append_dcb(k, words, bytes + 2 * sizeof words[0], "sceAgcCbSetShRegisterRangeDirect");
    if (!src || !rl_orbis_guest_accessible(src, bytes, RL_VM_R) || !rl_orbis_read(src, words + 2, bytes))
        rl_orbis_stop("orbis-agc", "sceAgcCbSetShRegisterRangeDirect: unreadable register values");
    return append_dcb(k, words, bytes + 2 * sizeof words[0], "sceAgcCbSetShRegisterRangeDirect");
}

/** @brief Emits the empty forms from obSCEne de5efc40 agc.c:22425-22432.
 * The second probe supplies 0x1000; it is not a Boolean input.
 */
static uint64_t append_empty_indirect_regs(rl_orbis_call *k, uint32_t header, const char *name)
{
    uint64_t selector = k->a[1];
    if ((selector != 0 && selector != 0x1000) || (uint32_t)k->a[2])
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured indirect register selector or populated table");
    uint32_t packet[] = { header, (uint32_t)selector, 0, 0x80000000u, 0 };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief Kyty 4733b7e1 Graphics.cpp:1874,1899,1924 gives table/count order.
 * obSCEne de5efc40 report-20261013-172400:19438-19471,24642-24653,
 * 24775-24809,25036-25101 establishes the five-word headers, direct
 * address and pair count. Validate offsets in the consumer's register space. */
static uint64_t append_indirect_regs(rl_orbis_call *k, uint32_t header, rl_orbis_pm4_space space, const char *name)
{
    uint64_t dcb = k->a[0], table = k->a[1];
    if (space == RL_PM4_SH)
        reject_fetch(table, name);
    uint32_t count = (uint32_t)k->a[2];
    if (!count)
        return append_empty_indirect_regs(k, header, name);
    if (count > 0x3fff)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "register pair count exceeds packet field");
    size_t bytes = count * 8;
    uint64_t builder[4];
    if (!table || (table & 3) || table > (UINT64_C(1) << 48) - bytes || !rl_orbis_guest_accessible(table, bytes, RL_VM_R) ||
        !dcb || !rl_orbis_guest_accessible(dcb, sizeof builder, RL_VM_R) || !rl_orbis_read(dcb, builder, sizeof builder) ||
        prim_overlap(dcb, sizeof builder, table, bytes) || prim_overlap(builder[2], 20, table, bytes) ||
        prim_overlap(dcb, sizeof builder, builder[2], 20))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid or overlapping register table");
    const unsigned limit = rl_orbis_pm4_gfx10.ranges[space].count;
    if (!indirect_offsets(table, bytes, limit))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid indirect register offset");
    uint32_t packet[] = { header, (uint32_t)table, (uint32_t)(table >> 32), 0x80000000u, count };
    return reserve_dcb_span(k, packet, sizeof packet, sizeof packet, name, table, bytes, limit);
}

uint64_t h_sceAgcDcbSetCxRegistersIndirect(rl_orbis_call *k)
{
    return append_indirect_regs(k, 0xc0039f00u, RL_PM4_CONTEXT, "sceAgcDcbSetCxRegistersIndirect");
}

uint64_t h_sceAgcDcbSetShRegistersIndirect(rl_orbis_call *k)
{
    return append_indirect_regs(k, 0xc0036300u, RL_PM4_SH, "sceAgcDcbSetShRegistersIndirect");
}

uint64_t h_sceAgcDcbSetUcRegistersIndirect(rl_orbis_call *k)
{
    return append_indirect_regs(k, 0xc0036400u, RL_PM4_UCONFIG, "sceAgcDcbSetUcRegistersIndirect");
}

static void read_indirect_packet(uint64_t at, uint32_t header, uint32_t packet[5], const char *name)
{
    const size_t bytes = 5 * sizeof packet[0];
    if (!at || (at & 3) || !rl_orbis_guest_accessible(at, bytes, RL_VM_R) || !rl_orbis_read(at, packet, bytes))
        rl_orbis_stop("orbis-agc", "%s: unreadable indirect register packet", name);
    if (packet[0] != header || (packet[1] & 3u) || packet[3] != 0x80000000u)
        rl_orbis_stop("orbis-agc", "%s: unsupported indirect register packet form", name);
}

static uint64_t patch_indirect_address(rl_orbis_call *k, uint32_t header, const char *name)
{
    uint64_t at = k->a[0], address = k->a[1];
    uint32_t packet[5];
    read_indirect_packet(at, header, packet, name);
    if ((address & 3) || address >> 48)
        rl_orbis_stop("orbis-agc", "%s: unsupported indirect register address", name);
    uint32_t value[] = { (uint32_t)address, (uint32_t)(address >> 32) };
    if (!rl_orbis_guest_accessible(at + 4, sizeof value, RL_VM_W) || !rl_orbis_write(at + 4, value, sizeof value))
        rl_orbis_stop("orbis-agc", "%s: indirect register address is not writable", name);
    return 0;
}

/** @brief Patch only the measured directly addressed Cx packet fields.
 * obSCEne de5efc40 report-20261013-172400.log:19460-19466,25036-25045.
 */
uint64_t h_sceAgcSetCxRegIndirectPatchSetAddress(rl_orbis_call *k)
{
    return patch_indirect_address(k, 0xc0039f00u, "sceAgcSetCxRegIndirectPatchSetAddress");
}

/** @brief obSCEne de5efc40 report-20261013-172400.log:25063-25073, SH packet form. */
uint64_t h_sceAgcSetShRegIndirectPatchSetAddress(rl_orbis_call *k)
{
    return patch_indirect_address(k, 0xc0036300u, "sceAgcSetShRegIndirectPatchSetAddress");
}

/** @brief Patch only the measured directly addressed Uc packet fields.
 * obSCEne de5efc40 report-20261013-172400.log:25092-25101.
 */
uint64_t h_sceAgcSetUcRegIndirectPatchSetAddress(rl_orbis_call *k)
{
    return patch_indirect_address(k, 0xc0036400u, "sceAgcSetUcRegIndirectPatchSetAddress");
}

static uint64_t patch_indirect_add_one(rl_orbis_call *k, uint32_t header, const char *name)
{
    uint64_t at = k->a[0];
    uint32_t packet[5];
    read_indirect_packet(at, header, packet, name);
    if ((uint32_t)k->a[1] != 1 || packet[4] >= 0x3fffu)
        rl_orbis_stop("orbis-agc", "%s: unmeasured register count increment or count overflow", name);
    uint32_t count = packet[4] + 1;
    if (!rl_orbis_guest_accessible(at + 16, sizeof count, RL_VM_W) || !rl_orbis_write(at + 16, &count, sizeof count))
        rl_orbis_stop("orbis-agc", "%s: indirect register count is not writable", name);
    return 0;
}

/** @brief Increment the Cx register count by the observed one entry.
 * obSCEne de5efc40 report-20261013-172400.log:19447-19471.
 */
uint64_t h_sceAgcSetCxRegIndirectPatchAddRegisters(rl_orbis_call *k)
{
    return patch_indirect_add_one(k, 0xc0039f00u, "sceAgcSetCxRegIndirectPatchAddRegisters");
}

/** @brief obSCEne de5efc40 report-20261013-172400.log:25048-25060, SH packet form. */
uint64_t h_sceAgcSetShRegIndirectPatchAddRegisters(rl_orbis_call *k)
{
    return patch_indirect_add_one(k, 0xc0036300u, "sceAgcSetShRegIndirectPatchAddRegisters");
}

/** @brief Increment the Uc register count by the observed one entry.
 * obSCEne de5efc40 report-20261013-172400.log:25077-25088.
 */
uint64_t h_sceAgcSetUcRegIndirectPatchAddRegisters(rl_orbis_call *k)
{
    return patch_indirect_add_one(k, 0xc0036400u, "sceAgcSetUcRegIndirectPatchAddRegisters");
}

enum { ACQUIRE_DWORDS = 8 };

static uint64_t append_acquire(rl_orbis_call *k, uint32_t control, const char *name)
{
    uint32_t packet[ACQUIRE_DWORDS] = { 0xc0065800u, 0, 0, 0, 0, 0, 0, control };
    return append_dcb(k, packet, sizeof packet, name);
}

static _Noreturn void cache_stop(rl_orbis_call *k, const char *name, uint32_t gcr, bool full, const char *why)
{
    char reason[160];
    snprintf(reason, sizeof reason, "%s GCR=0x%x range=%s", why, gcr, full ? "full" : "finite");
    rl_orbis_stop_import_args(k->a, "orbis-agc", name, reason);
}

static uint64_t append_local_acquire(rl_orbis_call *k, uint32_t gcr, uint64_t base, uint64_t size,
    uint32_t poll, bool dcb, const char *name)
{
    const uint64_t limit = UINT64_C(1) << 48;
    const bool full = !base && !size;
    const uint32_t engine = dcb ? (uint8_t)k->a[1] : 0, cbdb = dcb ? (uint32_t)k->a[2] : 0;
    if (engine > 1)
        cache_stop(k, name, gcr, full, "unsupported engine");
    if (cbdb & ~0x06007fc0u)
        cache_stop(k, name, gcr, full, "unsupported CB/DB control");
    const char *why = rl_orbis_gcr_error(gcr, false, full);
    if (why)
        cache_stop(k, name, gcr, full, why);
    if (poll > (dcb ? 0xfffffu : 0xffffu))
        cache_stop(k, name, gcr, full, "unsupported poll interval");
    if (!full && (!base || !size || base >= limit || size >= limit - base))
        cache_stop(k, name, gcr, full, "unsupported finite memory range");
    const bool db = (cbdb & 0x04004000u) != 0;
    const uint64_t first = db ? 1 : base >> 8;
    const uint64_t blocks = db ? (limit >> 8) - 2 : (size + (base & 0xff) + 0xff) >> 8;
    if (!full && !db && (blocks >= (limit >> 8) || !rl_orbis_agc_acquire_range(first << 8, blocks << 8)))
        cache_stop(k, name, gcr, full, "unmapped aligned memory range");
    const uint32_t packet[ACQUIRE_DWORDS] = { 0xc0065800u, (engine << 31) | cbdb, (uint32_t)blocks, (uint32_t)(blocks >> 32),
        (uint32_t)first, (uint32_t)(first >> 32), poll >> 4, gcr | ((gcr & 0x4000) << 1) };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief The observed zero-range ACB barrier, including the GCR selector.
 * obSCEne de5efc40 agc.c:22425-22432, report-20261013-172400.log:23581-23597.
 * The selector and a4 use 32-bit caller writes; a2 and a3 have full-width writes.
 * R9 is not consumed by this wrapper; its role is not measured.
 */
uint64_t h_sceAgcAcbAcquireMem(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbAcquireMem";
    uint32_t selector = (uint32_t)k->a[1];
    if ((selector != 0 && selector != 0x1000) || k->a[2] || k->a[3] || (uint32_t)k->a[4]) {
        if (rl_orbis_local_control(name))
            return append_local_acquire(k, selector, k->a[2], k->a[3], (uint32_t)k->a[4], false, name);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured cache control, memory range or poll interval");
    }
    return append_acquire(k, selector, name);
}

/** @brief The observed zero-range DCB barrier; selectors 0 and 0x1000 emit the same packet.
 * obSCEne de5efc40 report-20261013-172400.log:23675-23691,24168-24174.
 * The poll-400 calls use the observed engine, CB/DB and GCR combinations.
 * Encoding follows AnyPS5 cd120ec5 libSceAgc/Command/src/Memory.cpp:10-18
 * and tests/Commands.cpp:1832-1875, not a console packet capture. AMD
 * gc_10_1_0_sh_mask.h:27381-27382 names the CP_COHER_CNTL action bits.
 */
uint64_t h_sceAgcDcbAcquireMem(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbAcquireMem";
    uint32_t poll;
    if (!rl_orbis_import_stack_read(k, &poll, sizeof poll))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable poll interval argument");
    enum { CB_ACTION_ENA = 0x02000000, DB_ACTION_ENA = 0x04000000 };
    const uint64_t engine = k->a[1], base = k->a[4], size = k->a[5];
    const uint32_t action = (uint32_t)k->a[2], gcr = (uint32_t)k->a[3];
    if (!poll && (engine == 0 || engine == 0x1000) && !action && !gcr && !base && !size)
        return append_acquire(k, 0, name);
    const bool full = !base && !size && !action &&
        ((engine == 1 && (gcr == 0x203a0 || gcr == 0x20380 || gcr == 0x2c280)) || (engine == 0 && gcr == 0x2c380));
    const uint64_t limit = UINT64_C(1) << 48;
    const bool range = base && size && !((base | size) & 255) && base < limit && size <= limit - base &&
        ((engine == 1 && (action == CB_ACTION_ENA || action == DB_ACTION_ENA) && !gcr) ||
         (!action && ((engine == 1 && gcr == 0x9000) || (engine == 0 && gcr == 0x2d388))));
    if (poll != 400 || !(full || range)) {
        if (rl_orbis_local_control(name))
            return append_local_acquire(k, gcr, base, size, poll, true, name);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured engine, cache control, memory range or poll interval");
    }
    const uint64_t page = action == DB_ACTION_ENA ? 1 : base >> 8;
    const uint64_t blocks = action == DB_ACTION_ENA ? UINT64_C(0xfffffffffe) : size >> 8;
    const uint32_t packet[ACQUIRE_DWORDS] = { 0xc0065800u, ((uint32_t)engine << 31) | action,
        (uint32_t)blocks, (uint32_t)(blocks >> 32), (uint32_t)page, (uint32_t)(page >> 32), poll >> 4, gcr };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcAcbAcquireMemGetSize(rl_orbis_call *k)
{
    (void)k;
    return ACQUIRE_DWORDS * sizeof(uint32_t);
}

uint64_t h_sceAgcDcbAcquireMemGetSize(rl_orbis_call *k)
{
    (void)k;
    return ACQUIRE_DWORDS * sizeof(uint32_t);
}

static uint64_t append_local_release(rl_orbis_call *k, const uint64_t stack[6], const char *name)
{
    unsigned event = (uint8_t)k->a[1], gcr = (uint16_t)k->a[2], dst = (uint8_t)k->a[3], policy = (uint8_t)k->a[4];
    uint64_t addr = k->a[5], data = stack[1];
    unsigned sel = (uint8_t)stack[0], off = (uint16_t)stack[2], count = (uint16_t)stack[3];
    unsigned intr = (uint8_t)stack[4], ctx = (uint32_t)stack[5];
    if (event <= 1 && !(gcr | dst | policy | addr | sel | data | off | count | intr | ctx)) {
        static atomic_bool logged;
        const uint32_t packet[8] = { 0xc0064900u, 0x500u | event };
        agc_local_warn(&logged, name, "inferred padding on empty release arguments");
        return append_dcb(k, packet, sizeof packet, name);
    }
    unsigned index = rl_orbis_gfx10_release_index(event, gcr, sel);
    const char *error = rl_orbis_gcr_error(gcr, true, true);
    if (error)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, error);
    gcr |= (gcr & 0x100) << 1;
    if (!index || dst > 1 || policy > 3) {
        char why[144];
        snprintf(why, sizeof why, "unsupported release event, cache control or destination: event=%u gcr=%#x dst=%u policy=%u sel=%u",
                 event, gcr, dst, policy, sel);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, why);
    }
    if (sel > 3 || off || count > 1 || intr > 3 || ctx || (intr == 1 && sel) || (intr >= 2 && !sel))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported release payload or interrupt");
    if (addr >> 48 || (addr & (sel >= 2 ? 7 : 3)) || (sel && !addr))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "invalid release label address");
    uint32_t packet[] = { 0xc0064900, (index << 8) | event | (gcr << 12) | (policy << 25),
        (dst << 16) | (intr << 24) | (sel << 29), (uint32_t)addr, (uint32_t)(addr >> 32),
        (uint32_t)data, (uint32_t)(data >> 32), ctx };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief Emits the measured release event without a destination, payload or interrupt.
 * obSCEne de5efc40 report-20261013-172400.log:23924-24022 measures inputs through a11.
 * Direct call sites suggest 32-bit a2 through a4. The observed a5 and a7 span both
 * dwords; the other stack widths are unverified, so the baseline checks full slots.
 */
uint64_t h_sceAgcCbReleaseMem(rl_orbis_call *k)
{
    const char *name = "sceAgcCbReleaseMem";
    uint64_t extra[6];
    if (!rl_orbis_import_stack_read(k, extra, sizeof extra))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable stack arguments");
    if (extra[0] | extra[1] | extra[2] | extra[3] | extra[4] | extra[5]) {
        if (rl_orbis_local_control(name))
            return append_local_release(k, extra, name);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported release payload or interrupt");
    }
    uint32_t event = (uint32_t)k->a[1];
    if ((event != 0 && event != 1 && event != 0x2b) ||
        (uint32_t)k->a[2] || (uint32_t)k->a[3] || (uint32_t)k->a[4] || k->a[5]) {
        if (rl_orbis_local_control(name))
            return append_local_release(k, extra, name);
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported release event, cache control or destination");
    }
    uint32_t packet[8] = { 0xc0064900u, 0x500u | event };
    return append_dcb(k, packet, sizeof packet, name);
}

uint64_t h_sceAgcDcbWaitRegMem(rl_orbis_call *k)
{
    static atomic_bool logged;
    const char *name = "sceAgcDcbWaitRegMem";
    agc_local_require(k, name, "draw compare and mask");
    uint64_t stack[3];
    if (!rl_orbis_import_stack_read(k, stack, sizeof stack))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable wait stack");
    unsigned width = (uint8_t)k->a[1], cmp = (uint8_t)k->a[2], policy = (uint8_t)k->a[4];
    uint64_t addr = k->a[5], ref = stack[0], mask = stack[1];
    if (width > 1 || cmp > 6 || (uint8_t)k->a[3] || policy > 3 || !addr || (addr >> 48) || (addr & (width ? 7 : 3)))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported wait operation, address or width");
    uint32_t poll = (uint32_t)stack[2] >> 4;
    if (poll > UINT16_MAX)
        poll = UINT16_MAX;
    uint32_t packet[16] = { 0xc0027904, 0x342, (width ? 0xc8020000u : 0xc8010000u) | (uint32_t)(addr >> 32),
        (uint32_t)addr, width ? 0xc0079300u : 0xc0053c00u, 0x10u | cmp | (policy << 25),
        (uint32_t)addr, (uint32_t)(addr >> 32), (uint32_t)ref };
    unsigned tail = 9;
    if (width)
        packet[tail++] = (uint32_t)(ref >> 32);
    packet[tail++] = (uint32_t)mask;
    if (width)
        packet[tail++] = (uint32_t)(mask >> 32);
    packet[tail++] = poll;
    packet[tail++] = 0xc0017904;
    packet[tail++] = 0x342;
    packet[tail++] = 0xc8000000;
    uint64_t result = append_dcb(k, packet, tail * sizeof *packet, name);
    agc_local_warn(&logged, name, "assumed tagged wait; ordered comparisons time out after one second");
    return result;
}

uint64_t h_sceAgcAcbWaitRegMem(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbWaitRegMem";
    agc_local_require(k, name, "compute compare and mask");
    uint64_t stack[2];
    if (!rl_orbis_import_stack_read(k, stack, sizeof stack))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable wait stack");
    unsigned width = (uint8_t)k->a[1], cmp = (uint8_t)k->a[2], policy = (uint8_t)k->a[3];
    uint64_t addr = k->a[4], ref = k->a[5], mask = stack[0];
    if (width > 1 || cmp > 6 || policy > 3 || !addr || (addr >> 48) || (addr & (width ? 7 : 3)))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unsupported wait operation, address or width");
    uint32_t poll = (uint32_t)stack[1] >> 4;
    if (poll > UINT16_MAX)
        poll = UINT16_MAX;
    uint32_t packet[16] = { 0xc0027900, 0x342, (width ? 0xc8020000u : 0xc8010000u) | (uint32_t)(addr >> 32),
        (uint32_t)addr, width ? 0xc0079300u : 0xc0053c00u, 0x10u | cmp | (policy << 25),
        (uint32_t)addr, (uint32_t)(addr >> 32), (uint32_t)ref };
    unsigned tail = 9;
    if (width)
        packet[tail++] = (uint32_t)(ref >> 32);
    packet[tail++] = (uint32_t)mask;
    if (width)
        packet[tail++] = (uint32_t)(mask >> 32);
    packet[tail++] = poll;
    packet[tail++] = 0xc0017900;
    packet[tail++] = 0x342;
    packet[tail++] = 0xc8000000;
    return append_dcb(k, packet, tail * sizeof *packet, name);
}

uint64_t h_sceAgcInit_0090(rl_orbis_call *k)
{
    const char *name = "sceAgcInit_0090";
    static atomic_bool logged;
    uint8_t state[64];
    const uint8_t zero[sizeof state] = { 0 };
    const uint64_t addr = k->a[0];
    if (!rl_orbis_local_control(name) || !addr || k->a[1] != 13 ||
        !rl_orbis_guest_accessible(addr, sizeof state, RL_VM_R | RL_VM_W) ||
        !rl_orbis_read(addr, state, sizeof state) || memcmp(state, zero, sizeof state)) {
        rl_orbis_stop_graphics_query(name, k->a);
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "unverified initialization state");
    }
    if (!atomic_exchange(&logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; assumed version 13 acknowledgment, no initialization writes", name);
    return 0;
}

static uint64_t local_packet_size(rl_orbis_call *k, const char *name, unsigned words, bool valid, atomic_bool *logged)
{
    if (!rl_orbis_local_control(name) || !valid) {
        rl_orbis_stop_graphics_query(name, k->a);
        rl_orbis_stop_import_args(k->a, "orbis-import-abi", name, "unverified synchronization operands");
    }
    const unsigned bytes = words * sizeof(uint32_t);
    if (!atomic_exchange(logged, true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; %u bytes from PM4 packet length, not console measured", name, bytes);
    return bytes;
}

static bool agc_simple_event(uint64_t type)
{
    switch (type) {
    case 0x06: case 0x07: case 0x08: case 0x0a: case 0x0d: case 0x0e: case 0x0f:
    case 0x10: case 0x11: case 0x12: case 0x13: case 0x16: case 0x17: case 0x18:
    case 0x19: case 0x1a: case 0x1b: case 0x1c: case 0x1d: case 0x1f: case 0x21:
    case 0x24: case 0x2a: case 0x2c: case 0x2e: case 0x31: case 0x32: case 0x33:
    case 0x34: case 0x35: case 0x36: case 0x37: case 0x3a: case 0x3c: case 0x3d: case 0x3e:
        return true;
    default:
        return false;
    }
}

uint64_t h_sceAgcCbReleaseMemGetSize(rl_orbis_call *k)
{
    static atomic_bool logged;
    return local_packet_size(k, "sceAgcCbReleaseMemGetSize", 8, true, &logged);
}

uint64_t h_sceAgcAcbAtomicMemGetSize(rl_orbis_call *k)
{
    static atomic_bool logged;
    return local_packet_size(k, "sceAgcAcbAtomicMemGetSize", 9, true, &logged);
}

uint64_t h_sceAgcDcbAtomicMemGetSize(rl_orbis_call *k)
{
    static atomic_bool logged;
    return local_packet_size(k, "sceAgcDcbAtomicMemGetSize", 9, true, &logged);
}

uint64_t h_sceAgcAcbCondExecGetSize(rl_orbis_call *k)
{
    static atomic_bool logged;
    return local_packet_size(k, "sceAgcAcbCondExecGetSize", 5, true, &logged);
}

uint64_t h_sceAgcAcbRewindGetSize(rl_orbis_call *k)
{
    static atomic_bool logged;
    return local_packet_size(k, "sceAgcAcbRewindGetSize", 2, true, &logged);
}

uint64_t h_sceAgcDcbEventWriteGetSize(rl_orbis_call *k)
{
    static atomic_bool logged;
    const bool extended = k->a[0] == 0x38 || k->a[0] == 0x39;
    return local_packet_size(k, "sceAgcDcbEventWriteGetSize", extended ? 4 : 2,
                             extended || agc_simple_event(k->a[0]), &logged);
}

static unsigned agc_release_index(unsigned event, unsigned gcr, unsigned sel)
{
    switch (event) {
    case 4: case 0x14: case 0x28: case 0x29: case 0x2b: case 0x2d:
        return 5;
    case 0x2f: case 0x30:
        return !gcr && (sel == 1 || sel == 2) ? 6 : 0;
    default:
        return 0;
    }
}

static unsigned patch_release_words(const char *name, const uint64_t a[6], uint32_t *w, bool data)
{
    const unsigned sel = w[2] >> 29, intr = (w[2] >> 24) & 7, dst = (w[2] >> 16) & 3;
    const unsigned type = w[1] & 63, index = (w[1] >> 8) & 15;
    const unsigned expected = type <= 1 && !sel && !intr ? 5 : agc_release_index(type, (w[1] >> 12) & 0xfff, sel);
    if (dst > 1 || (w[1] & ~0x06fff73fu) || !expected || index != expected ||
        (w[2] & ~0xe7030000u) || intr > 3 || (intr == 1 && sel) || (intr >= 2 && !sel) || sel > 3 || w[7])
        rl_orbis_stop("orbis-agc", "%s: unsupported release type=%u index=%u dst=%u sel=%u intr=%u", name, type, index, dst, sel, intr);
    if (!data) {
        unsigned bytes = sel >= 2 ? 8 : 4;
        if (!a[1] || (a[1] & (bytes - 1)) || a[1] > (UINT64_C(1) << 48) - bytes ||
            prim_overlap(a[0], 32, a[1], bytes))
            rl_orbis_stop("orbis-agc", "%s: invalid label alignment, range or overlap", name);
        w[3] = (uint32_t)a[1];
        w[4] = (uint32_t)(a[1] >> 32);
        return 3;
    }
    if ((sel != 1 && sel != 2) || (sel == 1 && a[1] > UINT32_MAX))
        rl_orbis_stop("orbis-agc", "%s: immediate data does not fit sel=%u bits=%u", name, sel, a[1] > UINT32_MAX ? 64u : 32u);
    w[5] = (uint32_t)a[1];
    w[6] = (uint32_t)(a[1] >> 32);
    return 5;
}

static uint64_t local_packet_patch(rl_orbis_call *k, unsigned i)
{
    static const struct { const char *name; uint32_t header; } forms[] = {
        { "sceAgcQueueEndOfPipeActionPatchAddress", 0xc0064900 },
        { "sceAgcQueueEndOfPipeActionPatchData", 0xc0064900 },
        { "sceAgcAcquireMemSetEngine", 0xc0065800 },
        { "sceAgcCondExecPatchSetEnd", 0xc0032200 },
        { "sceAgcAsyncCondExecPatchSetEnd", 0xc0032200 },
        { "sceAgcRewindPatchSetRewindState", 0xc0005900 },
    };
    static atomic_bool logged[sizeof forms / sizeof *forms];
    const char *name = forms[i].name;
    const uint64_t *a = k->a;
    if (!rl_orbis_local_control(name) || RL_HOST_BE) {
        rl_orbis_stop_graphics_query(name, a);
        rl_orbis_stop_import_args(a, "orbis-import-abi", name, "unverified packet patch");
    }
    const uint64_t at = a[0], arg = a[1];
    uint32_t w[8];
    size_t bytes = (((forms[i].header >> 16) & 0x3fff) + 2) * sizeof *w;
    if (!at || (at & 3) || at > (UINT64_C(1) << 48) - bytes || !rl_orbis_guest_accessible(at, bytes, RL_VM_R) ||
        !rl_orbis_read(at, w, bytes))
        rl_orbis_stop("orbis-agc", "%s: unreadable packet header", name);
    if (w[0] != forms[i].header)
        rl_orbis_stop("orbis-agc", "%s: unsupported packet header opcode=%u length=%u", name, (w[0] >> 8) & 255, ((w[0] >> 16) & 0x3fff) + 2);
    unsigned first = 1, count = 1;
    if (i < 2) {
        first = patch_release_words(name, a, w, i == 1);
        count = 2;
    } else if (i == 3 || i == 4) {
        if ((arg & 3) || arg < at + 20 || arg - at - 20 > 0x3fff * 4 || w[3] ||
            !rl_orbis_guest_accessible(at, arg - at, RL_VM_R))
            rl_orbis_stop("orbis-agc", "%s: invalid conditional end or span", name);
        first = 4;
        w[4] = (w[4] & ~0x3fffu) | (uint32_t)((arg - at - 20) / 4);
    } else {
        if ((uint8_t)arg > 1 || (i == 5 && (w[1] & 0x7fffffffu)))
            rl_orbis_stop("orbis-agc", "%s: invalid engine or rewind state", name);
        w[1] = (w[1] & 0x7fffffffu) | ((uint32_t)arg << 31);
    }
    const uint64_t out = at + first * 4;
    if (i == 5) {
        rl_vm *vm = rl_orbis_vm();
        pthread_mutex_lock(&vm->lock);
        const rl_vm_block b = rl_vm_query(vm, out);
        const bool writable = b.tag && (b.perm & RL_VM_W) && rl_vm_host_writable(vm, out);
        if (writable)
            __atomic_store_n((uint32_t *)(vm->base + out), w[1], __ATOMIC_RELEASE);
        pthread_mutex_unlock(&vm->lock);
        if (!writable)
            rl_orbis_stop("orbis-agc", "%s: unwritable rewind state", name);
    } else if (!rl_orbis_guest_accessible(out, count * 4, RL_VM_W) || !rl_orbis_write(out, w + first, count * 4)) {
        rl_orbis_stop("orbis-agc", "%s: packet field write failed", name);
    }
    if (!atomic_exchange(&logged[i], true))
        rl_log(RL_LOG_WARN, "orbis-assume", "%s: LOCAL ONLY; assumed two-argument packet patch", name);
    return 0;
}

uint64_t h_sceAgcQueueEndOfPipeActionPatchAddress(rl_orbis_call *k)
{
    return local_packet_patch(k, 0);
}

uint64_t h_sceAgcQueueEndOfPipeActionPatchData(rl_orbis_call *k)
{
    return local_packet_patch(k, 1);
}

uint64_t h_sceAgcAcquireMemSetEngine(rl_orbis_call *k)
{
    return local_packet_patch(k, 2);
}

uint64_t h_sceAgcCondExecPatchSetEnd(rl_orbis_call *k)
{
    return local_packet_patch(k, 3);
}

uint64_t h_sceAgcAsyncCondExecPatchSetEnd(rl_orbis_call *k)
{
    return local_packet_patch(k, 4);
}

uint64_t h_sceAgcRewindPatchSetRewindState(rl_orbis_call *k)
{
    return local_packet_patch(k, 5);
}

static uint64_t append_event(rl_orbis_call *k, uint32_t event, const char *name)
{
    uint32_t packet[2] = { 0xc0004600u, event };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief Emits the measured legacy-pipeline event, not other DCB event forms.
 * obSCEne de5efc40 report-20261013-172400.log:23417-23420.
 */
uint64_t h_sceAgcDcbEventWrite(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbEventWrite";
    if ((uint32_t)k->a[1] != 0x3e || (uint32_t)k->a[2]) {
        if (!k->a[2] && rl_orbis_local_control(name)) {
            const uint64_t type = k->a[1];
            unsigned index = rl_orbis_gfx10_event_index(type);
            if (index == 4)
                return append_event(k, 0x400u | (uint32_t)type, name);
            if (!index && rl_orbis_gfx10_simple_event(type))
                return append_event(k, (uint32_t)type, name);
        }
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured event or event control");
    }
    return append_event(k, 0x3e, name);
}

/** @brief Emits only the zero event recorded in the ACB probe.
 * obSCEne de5efc40 agc.c:22425-22432, report-20261013-172400.log:24292-24303.
 */
uint64_t h_sceAgcAcbEventWrite(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbEventWrite";
    uint32_t selector = (uint32_t)k->a[1];
    if ((selector != 0 && selector != 0x1000) || (uint32_t)k->a[2]) {
        if (!k->a[2] && rl_orbis_local_control(name)) {
            const uint64_t type = k->a[1];
            if (type == 7)
                return append_event(k, 0x407, name);
            if (!rl_orbis_gfx10_event_index(type) && rl_orbis_gfx10_simple_event(type))
                return append_event(k, (uint32_t)type, name);
        }
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured event or event control");
    }
    return append_event(k, 0, name);
}

uint64_t h_sceAgcAcbEventWriteGetSize(rl_orbis_call *k)
{
    (void)k;
    return 2 * sizeof(uint32_t);
}

static uint64_t append_write_payload(rl_orbis_call *k, uint32_t control, unsigned count, const char *name)
{
    uint64_t addr = k->a[3];
    uint32_t packet[68] = { 0xc0023700u + (count << 16), control, (uint32_t)addr, (uint32_t)(addr >> 32) };
    size_t bytes = count * sizeof packet[0];
    if (!k->a[4] || !rl_orbis_guest_accessible(k->a[4], bytes, RL_VM_R) || !rl_orbis_read(k->a[4], packet + 4, bytes))
        rl_orbis_stop("orbis-agc", "%s: unreadable write payload", name);
    return append_dcb(k, packet, bytes + 4 * sizeof packet[0], name);
}

static uint32_t local_write_control(rl_orbis_call *k, unsigned first, unsigned second, unsigned count,
                                    const uint64_t flags[2], bool compute, const char *name)
{
    const unsigned dst = compute ? first : first >> 1;
    const unsigned increment = (uint8_t)flags[0], confirm = (uint8_t)flags[1];
    const uint64_t addr = k->a[3];
    if ((!compute && (first & 1)) || (dst != 1 && dst != 2 && dst != 5) || second > 3 || increment > 1 ||
        confirm > 1 || !addr || (addr & 3) || addr >> 48 || !count || count > 64)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured write control or count");
    return (dst << 8) | (increment << 16) | (confirm << 20) | (second << 25);
}

uint64_t h_sceAgcAcbWriteData(rl_orbis_call *k)
{
    static atomic_bool logged;
    const char *name = "sceAgcAcbWriteData";
    agc_local_require(k, name, "compute destination and payload");
    uint64_t flags[2], addr = k->a[3];
    if (!rl_orbis_import_stack_read(k, flags, sizeof flags))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable write stack");
    if ((uint8_t)k->a[1] != 2 || (uint8_t)k->a[2] || !addr || (addr & 3) || (addr >> 48) ||
        (uint32_t)k->a[5] != 1 || (uint8_t)flags[0] || (uint8_t)flags[1] != 1)
        return append_write_payload(k, local_write_control(k, (uint8_t)k->a[1], (uint8_t)k->a[2],
                                                            (uint32_t)k->a[5], flags, true, name), (uint32_t)k->a[5], name);
    uint64_t result = append_write_payload(k, 0x00100200, 1, name);
    agc_local_warn(&logged, name, "assumed ACB write arguments for the single confirmed label packet");
    return result;
}

/** @brief Emits the observed DCB write encodings without inferring other control combinations.
 * obSCEne de5efc40 report-20261013-172400.log:24882-24901.
 */
uint64_t h_sceAgcDcbWriteData(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbWriteData";
    uint64_t flags[2];
    if (!rl_orbis_import_stack_read(k, flags, sizeof flags))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unreadable stack arguments");
    unsigned first = (uint8_t)k->a[1], second = (uint8_t)k->a[2], count = (uint32_t)k->a[5];
    unsigned increment = (uint8_t)flags[0], confirm = (uint8_t)flags[1];
    uint64_t addr = k->a[3];
    uint32_t control;
    if (!increment && first == 4 && second == 0 && !addr && count == 1 && confirm <= 1)
        control = 0x00000200u | (confirm << 20);
    else if (!increment && first == 4 && second == 2 && count == 1 && confirm == 1)
        control = 0x04021000u;
    else if (!increment && first == 1 && second == 3 && count == 2 && !confirm)
        control = 0x46000000u;
    else if (rl_orbis_local_control(name))
        control = local_write_control(k, first, second, count, flags, false, name);
    else
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured write control or count");
    return append_write_payload(k, control, count, name);
}

uint64_t h_sceAgcDcbWriteDataGetSize(rl_orbis_call *k)
{
    return 16u + 4u * (uint32_t)k->a[0];
}

/** @brief Writes the three measured group dimensions to a baseline dispatch packet.
 * obSCEne de5efc40 report-20261013-172400.log:24374-24444 shows that independently varying R8
 * or R9 leaves the packet unchanged. The four-input shape is inferred from direct call sites.
 */
uint64_t h_sceAgcCbDispatch(rl_orbis_call *k)
{
    uint32_t packet[] = { 0xc0031500u, (uint32_t)k->a[1], (uint32_t)k->a[2], (uint32_t)k->a[3], 0x41 };
    uint64_t at = append_dcb(k, packet, sizeof packet, "sceAgcCbDispatch");
    if (at)
        rl_orbis_wave_replacement(at, RL_ORBIS_WAVE_DIRECT, k->a);
    return at;
}

/** @brief obSCEne de5efc40 agc.c:24173 and report-20261013-172400:24669-24707.
 * The 64-bit flip argument is the WRITE_DATA payload. Leave NOP data untouched. */
uint64_t h_sceAgcDcbSetFlip(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbSetFlip";
    if (k->a[2] > 4 || k->a[3] != 1 || (k->a[5] && (k->a[2] > 1 || !rl_orbis_local_control(name))))
        rl_orbis_stop("orbis-agc", "%s: expected buffer zero through four, mode one and no flags", name);
    uint32_t index = (uint32_t)k->a[2];
    uint32_t seq = rl_orbis_videoout_flip_sequence(k->a[1], index);
    if (!seq)
        rl_orbis_stop("orbis-agc", "%s: expected a registered primary buffer; only ten mode-one flips measured", name);
    uint64_t marker = k->a[4];
    const uint32_t words[] = {
        0xc0027904, 0x342, 0xc7010101 + 8 * index, 0,
        0xc0043704, 0x06010000, 0xc343, 0, (uint32_t)marker, (uint32_t)(marker >> 32),
        0xc0064900, 0x06200504, 0x42010000, 0x800040a0 + 8 * index, 0xc, 1, 0, 0x08000100 | seq,
        0xc02c1000,
    };
    return reserve_dcb(k, words, sizeof words, RL_ORBIS_AGC_FLIP_DWORDS * 4u, name);
}

/** @brief obSCEne de5efc40 agc.c:24680, report-20261013-172400:24822-24870.
 * The primary wait writes 64 bytes and reserves another 64 as NOP payload. */
uint64_t h_sceAgcDcbWaitUntilSafeForRendering(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbWaitUntilSafeForRendering";
    uint32_t words[16];
    if (((k->a[3] || k->a[4] || k->a[5]) && !rl_orbis_local_control(name)) || !rl_orbis_videoout_primary_open(k->a[1]) ||
        !rl_orbis_agc_wait_words(k->a[2], words))
        rl_orbis_stop("orbis-agc", "%s: expected a live primary port and measured buffer index", name);
    return reserve_dcb(k, words, sizeof words, 128, name);
}

/** @brief Serializes the two measured DRAW_INDIRECT packets, without submitting them.
 * obSCEne de5efc40 agc.c:22372-22445,23888-23897; report-20261013-172400.log:24526-24546.
 * The GFX10 decoder still refuses this opcode. */
uint64_t h_sceAgcDcbDrawIndirect(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDrawIndirect";
    uint64_t offset = k->a[1];
    if (!measured_control(k, 4096) && !local_draw(k, name, false, true))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured indirect draw arguments");
    const uint32_t packet[] = { 0xc0032400u, (uint32_t)offset, 0x280, 0x280, 2 };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief Emits the observed six-dword DRAW_INDEX_2 form, without reading the indices.
 * obSCEne de5efc40 agc.c:5024-5053, report-20261013-172400.log:23388-23415.
 * AMD PAL c5e80007 PFP packet layout: DWORD 3 holds INDEX_BASE_LO.
 * Only the measured count and flags, and a nonzero aligned low address, are supported. */
uint64_t h_sceAgcDcbDrawIndex(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDrawIndex";
    uint32_t count = (uint32_t)k->a[1], flags = (uint32_t)k->a[3];
    uint64_t source = k->a[2];
    const bool measured = count == 3 && flags <= 2 && source && source <= UINT32_MAX && !(source & 3);
    if (!measured && (!local_draw(k, name, true, false) || !count || !source || source >> 48 || (source & 1)))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured indexed draw arguments");
    const uint32_t packet[] = { 0xc0042700u, count, (uint32_t)source, (uint32_t)(source >> 32), count, 0 };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief Appends the measured automatic-index draw form.
 * obSCEne de5efc40 agc.c:4355-4383, report-20261013-172400.log:23247-23251.
 */
uint64_t h_sceAgcDcbDrawIndexAuto(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDrawIndexAuto";
    uint32_t initiator = (uint32_t)k->a[2];
    if (initiator != 2 && !local_draw(k, name, false, false))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured automatic-index draw initiator");
    uint32_t packet[] = { 0xc0012d00u, (uint32_t)k->a[1], 2 };
    return append_dcb(k, packet, sizeof packet, name);
}

/** @brief Appends the measured DCB indirect dispatch using the current SET_BASE.
 * obSCEne de5efc40 agc.c:22425-22432,23865-23874 and report-20261013-172400.log:24491-24502.
 * Direct call sites show a 32-bit offset and no setup of trailing arguments.
 */
uint64_t h_sceAgcDcbDispatchIndirect(rl_orbis_call *k)
{
    const char *name = "sceAgcDcbDispatchIndirect";
    uint32_t offset = (uint32_t)k->a[1];
    if (offset != 0 && offset != 0x1000 && ((offset & 3) || !rl_orbis_local_control(name)))
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unmeasured indirect dispatch offset");
    uint32_t packet[] = { 0xc0011600u, offset, 0x41 };
    uint64_t at = append_dcb(k, packet, sizeof packet, name);
    if (at)
        rl_orbis_wave_replacement(at, RL_ORBIS_WAVE_GFX_INDIRECT, k->a);
    return at;
}

/** @brief Emits the ACB dispatch form measured in obSCEne de5efc40 report-20261013-172400.log:24269-24284.
 * The record layout is AMD PAL c5e80007 PM4_MEC_DISPATCH_INDIRECT. Direct call sites substantiate
 * a full-width address in a1; the native probe measures the packet and zero-control initiator.
 */
uint64_t h_sceAgcAcbDispatchIndirect(rl_orbis_call *k)
{
    const char *name = "sceAgcAcbDispatchIndirect";
    uint64_t address = k->a[1];
    if (address & 3)
        rl_orbis_stop_import_args(k->a, "orbis-agc", name, "unaligned indirect dispatch address");
    uint32_t packet[] = { 0xc0021600u, (uint32_t)address, (uint32_t)(address >> 32), 0x41 };
    uint64_t at = append_dcb(k, packet, sizeof packet, name);
    if (at)
        rl_orbis_wave_replacement(at, RL_ORBIS_WAVE_MEC_INDIRECT, k->a);
    return at;
}
