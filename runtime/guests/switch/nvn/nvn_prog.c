#include "nvn_memory.h"
/**
 * @file nvn_prog.c
 * @brief NVN programs: which compiled shader (GPU code address and control
 * section) each program holds, for the pipeline to find its translation by,
 * and the NVN1 program format.
 *
 * An NVN2 program is its 0x80-byte shader program header (graphics) and its
 * SM86 code. An NVN1 program starts with a 0x30-byte code header (the word
 * 0x12345678 and 44 zero bytes), then a 0x50-byte SPH of version 3
 * (graphics) and the Maxwell code in 32-byte bundles; its bytes for the key
 * are the SPH and the code through the last bundle control reaches, as the
 * build's scan of the game's data takes them (relift-switch-shaders).
 *
 * A GLSLC control section (magic 0x98761234) gives the bytes of constant
 * data the compiler placed in the code area (+0x3c) and their offset from
 * the code's start (+0x40); the driver binds them as the stage's constant
 * bank c[1]; code addresses are kept as guest addresses.
 */
#include "nvn_priv.h"
#include "nvn_async.h"
#include <relift/progconst.h>
#include <relift/datacheck.h>
#include "nvn_watch.h"
#include "hos.h"
#include "nvn_vm.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>


/** @brief NVNshaderData as the guest lays it out: the GPU address of the code and a pointer to the control section. */
typedef struct shader_data {
    uint64_t data;
    uint64_t control;
} shader_data;

#define CONTROL_MAGIC 0x98761234u

typedef struct nvn_program {
    nvn_obj o;
    shader_data stages[NVN_PROGRAM_STAGES];
    uint64_t code[NVN_PROGRAM_STAGES];
    nvn_consts consts[NVN_PROGRAM_STAGES];
    nvn_mesh_state mesh;
    /** @brief Guest address of each stage's GLSLC control section, 0 for none. */
    uint64_t control[NVN_PROGRAM_STAGES];
    nvn_tess_layout tess[NVN_PROGRAM_STAGES];
    uint32_t n;
    uint64_t sets;
    /** @brief The NVNsampleShadingMode nvnProgramSetSampleShading last set, and the one SetShaders took up. */
    uint32_t shading_mode, shading;
    _Atomic uint32_t device_compute_size, subtile;
    /** @brief A BindProgram of it was recorded since it was made: queued replay may read its stages. */
    _Atomic bool bound;
} nvn_program;

/** @brief nvnProgramInitialize(NVNprogram *, NVNdevice *): NVNboolean. */
uint64_t nvnh_nvnProgramInitialize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    /* Queued replay looks a program up by address (BindProgram): only a program still at this address (made again
     * over a live one, or its queued finalize not yet run) is something it could see change. */
    if (nvn_async_pending() && (!nvn_async_narrow_drains() || nvn_obj_get(c->x[0], NVN_PROGRAM))) {
        nvn_why_proc("nvnProgramInitialize");
        if (nvn_async_narrow_drains())
            nvn_why_set(NVN_WHY_REMADE, 0, 0, c->x[0], "program");
        nvn_async_drain();
    }
    c->x[0] = nvn_obj_publish(nvn_obj_new(c->x[0], NVN_PROGRAM, sizeof(nvn_program))) != NULL;
    return nvn_ret(c);
}

uint64_t nvnh_nvnProgramGetDeviceComputeMemorySize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_program *p = (nvn_program *)nvn_obj_acquire(c->x[0], NVN_PROGRAM);
    c->x[0] = p ? atomic_load_explicit(&p->device_compute_size, memory_order_relaxed) : 0;
    nvn_obj_release((nvn_obj *)p);
    return nvn_ret(c);
}

uint64_t nvnh_nvnProgramGetScratchBytesPerWarp(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    c->x[0] = 0;
    return nvn_ret(c);
}

uint64_t nvnh_nvnProgramGetSubtileSize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_program *p = (nvn_program *)nvn_obj_acquire(c->x[0], NVN_PROGRAM);
    c->x[0] = p ? atomic_load_explicit(&p->subtile, memory_order_relaxed) : 0;
    nvn_obj_release((nvn_obj *)p);
    return nvn_ret(c);
}

/** @brief nvnProgramFinalize(NVNprogram *). */
static void program_free(void *arg) { nvn_obj_free(nvn_obj_get((uint64_t)(uintptr_t)arg, NVN_PROGRAM)); }

uint64_t nvnh_nvnProgramFinalize(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    /* queued binds of it still find it: the free runs after them */
    if (!nvn_async_narrow_drains()) {
        nvn_why_proc("nvnProgramFinalize");
        nvn_async_drain();
    }
    nvn_async_defer("nvnProgramFinalize", program_free, (void *)(uintptr_t)c->x[0]);
    return nvn_ret(c);
}

static uint64_t set_stages(rl_ctx *c, const uint8_t *mem, nvn_program *p, uint64_t prog, int32_t n);

/** @brief Tells the program constant patches (relift/progconst.h) the stage hash of the program with key. */
static void learn_stage(const uint8_t *mem, uint64_t code, uint64_t ctl, const char *key)
{
    uint32_t len = rl_ld32(mem, ctl + 0x38), c1o = rl_ld32(mem, ctl + 0x40), end = rl_ld32(mem, ctl + 0x44);
    if (!len || end > 16u << 20 || c1o > end || len > end || rl_ld16(mem, ctl + 0x56) > 7)
        return;
    rl_prog_const_learn(key, rl_stage_hash(mem + ctl, mem + code, end));
}

void nvn_program_bound(uint64_t prog)
{
    nvn_program *p = (nvn_program *)nvn_obj_get(prog, NVN_PROGRAM);
    if (p && !atomic_load_explicit(&p->bound, memory_order_relaxed))
        atomic_store_explicit(&p->bound, true, memory_order_release);
}

/**
 * @brief Before a program's stages change: queued replay reads them only through a recorded BindProgram of it
 * (bind_program), so the wait is for the work queued now only once such a bind was recorded.
 */
static void stages_wait(nvn_program *p, const char *proc)
{
    if (!nvn_async_pending() || (nvn_async_narrow_drains() && !atomic_load_explicit(&p->bound, memory_order_acquire)))
        return;
    nvn_why_proc(proc);
    if (nvn_async_narrow_drains())
        nvn_why_set(NVN_WHY_REMADE, 0, 0, 0, "a bind of the program was recorded");
    nvn_async_drain();
}

/** @brief Gives program prog the n stages at guest address shaders (NVNshaderData each); sets x0 to true. */
static uint64_t set_shaders(rl_ctx *c, const uint8_t *mem, uint64_t prog, int32_t n, uint64_t shaders)
{
    nvn_program *p = (nvn_program *)nvn_obj_get(prog, NVN_PROGRAM);
    if (!p || n < 0 || (uint32_t)n > NVN_PROGRAM_STAGES)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnProgramSetShaders(0x%llx, %d): not a program or too many stages",
                                        (unsigned long long)prog, n);
    stages_wait(p, "nvnProgramSetShaders");
    memcpy(p->stages, mem + shaders, (size_t)n * sizeof(shader_data));
    return set_stages(c, mem, p, prog, n);
}

/**
 * @brief One program's SetShaders key, by code address; len 0 when dropped. stage is its NVNshaderStage
 * (nvn_shader_stage), read from the same bytes as the key, so a bind takes it without walking the code.
 */
typedef struct set_key_entry {
    uint64_t code, len;
    int stage;
    char key[65];
    nvn_watch w;
} set_key_entry;

/** @brief The SetShaders keys, open addressed by code address (entries are dropped, never removed). */
static struct {
    pthread_mutex_t mu;
    set_key_entry *e;
    uint32_t n, cap;
    /** @brief Guest memory, from the first SetShaders (the key is read again from it after a CPU write). */
    const uint8_t *mem;
} g_set = { PTHREAD_MUTEX_INITIALIZER, NULL, 0, 0, NULL };

/**
 * @brief Draws take the key SetShaders computed (no read of the code at a draw). Measured in a house scene on the RTX
 * 3090 (sk1, 125 pairs): frame -0.84 ms, 95% [-1.57, -0.20]; code reads per present 1388 -> 0.
 */
bool nvn_set_key_on(void) { return true; }

/** @brief Whether SetShaders keeps keys: always (draws take them). */
static bool set_key_kept(void) { return nvn_set_key_on(); }

static set_key_entry *set_find(uint64_t code)
{
    uint32_t m = g_set.cap - 1, i = (uint32_t)((code >> 4) * 0x9E3779B97F4A7C15ull >> 32) & m;
    while (g_set.e[i].code && g_set.e[i].code != code)
        i = (i + 1) & m;
    return &g_set.e[i];
}

static bool set_grow(void)
{
    uint32_t cap = g_set.cap ? g_set.cap * 2 : 1024;
    set_key_entry *old = g_set.e, *e = calloc(cap, sizeof *e);
    if (!e)
        return false;
    uint32_t ocap = g_set.cap;
    g_set.e = e;
    g_set.cap = cap;
    for (uint32_t i = 0; i < ocap; i++)
        if (old[i].code)
            *set_find(old[i].code) = old[i];
    free(old);
    return true;
}

void nvn_set_key_note(const uint8_t *mem, uint64_t code)
{
    char key[65];
    uint64_t len;
    if (!code || !nvn_shader_key(mem, code, key, &len) || !len)
        return;
    uint64_t hp = NVN_VM_HOST_PAGE ? NVN_VM_HOST_PAGE : 0x1000;
    uint64_t lo = code / hp * hp, hi = (code + len + hp - 1) / hp * hp;
    /* replay reads program code through the program, not an address a command names (pool span waits) */
    nvn_span_indirect(NVN_IND_CODE, lo, hi);
    uint64_t g = nvn_gpu_guest(code);
    if (g != code)
        nvn_span_indirect(NVN_IND_CODE, g, g + len);
    pthread_mutex_lock(&g_set.mu);
    if ((g_set.n + 1) * 2 > g_set.cap && !set_grow()) {
        pthread_mutex_unlock(&g_set.mu);
        return;
    }
    set_key_entry *e = set_find(code);
    if (!e->code) {
        e->code = code;
        g_set.n++;
    }
    e->len = 0;
    g_set.mem = mem;
    /* The watch starts before the bytes are trusted, so a write after the read is seen. Where the pages cannot be
     * watched (an imported pool's pages stay writable), the SetShaders key is kept as the console's driver keeps it:
     * it does not read the code again at a draw. */
    if (!nvn_watch_start_exact(&e->w, lo, hi - lo))
        memset(&e->w, 0, sizeof e->w);
    if (nvn_shader_key_stage(mem, code, key, &len, &e->stage) && len) {
        memcpy(e->key, key, 65);
        e->len = len;
    }
    pthread_mutex_unlock(&g_set.mu);
}

/**
 * @brief The entry of the program at code with its key and stage as of the code's bytes: after a guest CPU write to
 * its pages they are read again from the bytes as they are, without waiting for the GPU (as at SetShaders), and the
 * watch starts again. NULL when SetShaders keyed no program there. Called with g_set.mu held.
 */
static set_key_entry *set_fresh(uint64_t code)
{
    if (!g_set.cap)
        return NULL;
    set_key_entry *e = set_find(code);
    /* A CPU write to the code's pages (often a neighbour's bytes on the same page) */
    if (e->code && e->len && e->w.on && nvn_watch_cpu_changed(&e->w)) {
        char k2[65];
        uint64_t l2;
        uint64_t a = e->w.addr, n = e->w.size;
        if (!nvn_watch_start_exact(&e->w, a, n))
            memset(&e->w, 0, sizeof e->w);
        if (g_set.mem && nvn_shader_key_stage(g_set.mem, code, k2, &l2, &e->stage) && l2) {
            memcpy(e->key, k2, 65);
            e->len = l2;
        } else {
            e->len = 0;
        }
    }
    return e->code && e->len ? e : NULL;
}

bool nvn_set_key_get(uint64_t code, char key[65], uint64_t *len)
{
    pthread_mutex_lock(&g_set.mu);
    set_key_entry *e = set_fresh(code);
    if (e) {
        memcpy(key, e->key, 65);
        *len = e->len;
    }
    pthread_mutex_unlock(&g_set.mu);
    return e != NULL;
}

int nvn_set_key_stage(uint64_t code)
{
    pthread_mutex_lock(&g_set.mu);
    set_key_entry *e = set_fresh(code);
    int stage = e ? e->stage : -1;
    pthread_mutex_unlock(&g_set.mu);
    return stage;
}

void nvn_set_key_reset(void)
{
    pthread_mutex_lock(&g_set.mu);
    free(g_set.e);
    g_set.e = NULL;
    g_set.n = g_set.cap = 0;
    pthread_mutex_unlock(&g_set.mu);
}

nvn_tess_layout nvn_tess_decode(bool v1, bool eval, const uint8_t *control, size_t size)
{
    nvn_tess_layout layout = { .present = true, .invalid = true };
    if (!control || size < 12 || rl_ld32(control, 0) != CONTROL_MAGIC)
        return layout;
    uint32_t minor = rl_ld32(control, 8);
    if (v1 && minor != 16 && !eval)
        return (nvn_tess_layout){ .present = true };
    size_t values = !v1 ? 0x58 : eval ? 0x738 : 0x848;
    size_t mask = !v1 ? 0x68 : minor != 16 ? 0 : eval ? 0x868 : 0x858;
    if (size < values + 16 || (mask && size < mask + 16))
        return layout;
    for (unsigned i = 0; i < 4; i++) {
        uint32_t present = mask ? rl_ld32(control, mask + 4 * i) : 1;
        if (present > 1)
            return layout;
        if (!present)
            continue;
        uint32_t value = rl_ld32(control, values + 4 * i);
        bool valid = i == 0 ? value == 4 || value == 7 || value == 0x8e7a
                   : i == 1 ? value == 0x202 || value == 0x8e7b || value == 0x8e7c
                   : i == 2 ? value <= 1 : value == 0x900 || value == 0x901;
        if (!valid)
            return layout;
        layout.values[i] = value;
        layout.declared |= 1u << i;
    }
    layout.invalid = false;
    return layout;
}

uint32_t nvn_tess_parameters(nvn_tess_layout control, nvn_tess_layout evaluation)
{
    if (control.invalid || evaluation.invalid)
        return UINT32_MAX;
    uint32_t values[4] = { 4, 0x202, 0, 0x901 };
    for (unsigned i = 0; i < 4; i++) {
        if (evaluation.declared & (1u << i))
            values[i] = evaluation.values[i];
        else if (control.declared & (1u << i))
            values[i] = control.values[i];
    }
    uint32_t domain = values[0] == 0x8e7a ? 0 : values[0] == 4 ? 1 : 2;
    uint32_t spacing = values[1] == 0x8e7b ? 1 : values[1] == 0x8e7c ? 2 : 0;
    uint32_t output = values[2] ? 0 : !domain ? 1 : values[3] == 0x901 ? 2 : 3;
    return domain | (spacing << 4) | (output << 8);
}

static void snapshot_program_launch(nvn_program *p, const uint8_t *mem)
{
    uint32_t compute = 0, subtile = 0;
    nvn_guest_view view = nvn_guest(mem);
    if (nvn_generation() == 2) {
        for (uint32_t i = 0; i < p->n; ++i) {
            uint64_t ctl = p->control[i];
            if (!ctl || !nvn_guest_access(view, ctl, 0x57, RL_VM_R) || rl_ld32(mem, ctl + 4) != 201)
                continue;
            uint8_t stage = mem[ctl + 0x56];
            if (stage == 5 && nvn_guest_access(view, ctl, 0xbc, RL_VM_R) && mem[ctl + 0xa8] == 1)
                compute = (rl_ld16(mem, ctl + 0xba) + 0x130u + 255u) & ~255u;
            if (stage == 1 && nvn_guest_access(view, ctl, 0x61, RL_VM_R))
                subtile = mem[ctl + 0x5f] ? 24 : mem[ctl + 0x60] ? 6 : 32;
        }
    }
    atomic_store_explicit(&p->device_compute_size, compute, memory_order_relaxed);
    atomic_store_explicit(&p->subtile, subtile, memory_order_relaxed);
}

void nvn_mesh_key(const nvn_mesh_state *state, char key[65])
{
    uint8_t bytes[16 + 128 + 128] = { 'm', 's', 'h', '1' };
    memcpy(bytes + 4, state->task, sizeof state->task);
    memcpy(bytes + 6, state->mesh, sizeof state->mesh);
    rl_data_sha256(bytes, bytes[15] ? sizeof bytes : 144, key);
}

nvn_mesh_state nvn_mesh_signature(char key[65], const uint8_t *task, const uint8_t *mesh, const uint8_t *sph,
                                  const uint8_t *primitive)
{
    nvn_mesh_state state = { .task = { 32, 0 } };
    if (task)
        memcpy(state.task, task + 0x58, 2);
    if (!mesh) {
        key[0] = 0;
        return state;
    }
    memcpy(state.mesh, mesh + 0x58, 4);
    state.mesh[4] = mesh[0x5f];
    memcpy(state.mesh + 5, mesh + 0x60, 4);
    state.mesh[9] = primitive != NULL;
    memcpy(state.mesh + 10, sph, 128);
    if (primitive)
        memcpy(state.mesh + 138, primitive, 128);
    nvn_mesh_key(&state, key);
    return state;
}

const nvn_mesh_state *nvn_program_mesh(uint64_t prog)
{
    nvn_program *p = (nvn_program *)nvn_obj_get(prog, NVN_PROGRAM);
    return p ? &p->mesh : NULL;
}

static bool mesh_state(const uint8_t *mem, nvn_program *p, char signature[65])
{
    const uint8_t *task = NULL, *mesh = NULL, *primitive = NULL;
    uint64_t code = 0;
    for (uint32_t i = 0; i < p->n; ++i) {
        uint64_t ctl = p->stages[i].control;
        if (!ctl || !nvn_guest_access(nvn_guest(mem), ctl, 0x57, RL_VM_R) || rl_ld32(mem, ctl) != CONTROL_MAGIC)
            continue;
        switch (mem[ctl + NVN_GLSLC_STAGE_BYTE]) {
        case 6:
            if (!nvn_guest_access(nvn_guest(mem), ctl, 0x5a, RL_VM_R))
                return false;
            task = mem + ctl;
            break;
        case 7:
            code = nvn_gpu_guest(p->stages[i].data);
            if (!nvn_guest_access(nvn_guest(mem), ctl, 0x6c, RL_VM_R) || !nvn_guest_access(nvn_guest(mem), code, 128, RL_VM_R))
                return false;
            mesh = mem + ctl;
            break;
        }
    }
    if (mesh && rl_ld32(mesh, 0x68) == 128) {
        uint32_t off = rl_ld32(mesh, 0x64);
        if (code > UINT64_MAX - off || !nvn_guest_access(nvn_guest(mem), code + off, 128, RL_VM_R))
            return false;
        primitive = mem + code + off;
    }
    p->mesh = nvn_mesh_signature(signature, task, mesh, mem + code, primitive);
    return true;
}

static uint64_t set_stages(rl_ctx *c, const uint8_t *mem, nvn_program *p, uint64_t prog, int32_t n)
{
    c->x[0] = prog;
    p->n = (uint32_t)n;
    p->shading = p->shading_mode;
    char mesh[65] = { 0 };
    if (nvn_generation() != 1 && !mesh_state(mem, p, mesh))
        return (uint64_t)rl_guest_fatal(c, "nvn", "mesh registration metadata outside guest memory");
    for (uint32_t i = 0; i < p->n; i++) {
        char key[65];
        uint64_t code = nvn_gpu_guest(p->stages[i].data);
        p->code[i] = code;
        p->consts[i] = (nvn_consts){ 0 };
        uint64_t ctl = p->stages[i].control;
        p->tess[i] = (nvn_tess_layout){ 0 };
        int stage = ctl ? nvn_shader_stage(mem, code) : -1;
        if (stage == 3 || stage == 4) {
            bool v1 = nvn_generation() == 1;
            bool eval = stage == 4;
            size_t span = 0;
            if (hos_cache_range(ctl, 12) == RL_OK) {
                uint32_t minor = rl_ld32(mem, ctl + 8);
                size_t requested = !v1 ? 0x78 : minor == 16 ? (eval ? 0x878 : 0x868) : eval ? 0x748 : 12;
                if (hos_cache_range(ctl, requested) == RL_OK)
                    span = requested;
            }
            p->tess[i] = nvn_tess_decode(v1, eval, span ? mem + ctl : NULL, span);
            size_t constants_size = v1 ? 0x708 : 0x44;
            if (p->tess[i].invalid || (span < constants_size && hos_cache_range(ctl, constants_size) != RL_OK))
                ctl = 0;
        }
        size_t minimum = nvn_generation() == 1 ? 0x708 : 0x57;
        p->control[i] = ctl && nvn_guest_access(nvn_guest(mem), ctl, minimum, RL_VM_R) && rl_ld32(mem, ctl) == CONTROL_MAGIC
                            ? ctl : 0;
        if (p->control[i] && nvn_generation() == 1)
            p->consts[i] = nvn_v1_consts(mem, code, p->control[i]);
        else if (p->control[i] && rl_ld32(mem, ctl + 0x3c))
            p->consts[i] = (nvn_consts){ .addr = code + rl_ld32(mem, ctl + 0x40), .size = rl_ld32(mem, ctl + 0x3c) };
        if (nvn_generation() == 1 && p->consts[i].addr)
            nvn_shader_bank_note(code, p->consts[i].addr, p->consts[i].size);
        if (p->control[i] && nvn_generation() != 1) {
            uint8_t s = mem[ctl + NVN_GLSLC_STAGE_BYTE];
            if (s == 6 || s == 7)
                p->consts[i].mesh_stage = s;
        }
        if (mesh[0]) {
            stage = nvn_program_stage(mem, code, p->control[i]);
            if (stage == 1 || stage == 6 || stage == 7)
                memcpy(p->consts[i].signature, mesh, sizeof mesh);
        }
        if (p->consts[i].xfb_buffers && !p->consts[i].signature[0])
            return (uint64_t)rl_guest_fatal(c, "nvn", "invalid NVN1 transform feedback control");
        if (!nvn_shader_register(mem, code, key, p->control[i], p->consts[i].signature))
            return (uint64_t)rl_guest_fatal(c, "nvn", "nvnProgramSetShaders(0x%llx): stage %u at 0x%llx has no end",
                                            (unsigned long long)c->x[0], i, (unsigned long long)p->stages[i].data);
        if (p->control[i] && rl_prog_const_count())
            learn_stage(mem, code, p->control[i], key);
        nvn_warm_program(mem, code, p->control[i], key);
        if (set_key_kept())
            nvn_set_key_note(mem, code);
        if (rl_cfg()->trace_os)
            rl_log(RL_LOG_INFO, "nvn", "program 0x%llx stage %u: %s", (unsigned long long)c->x[0], i, key);
    }
    snapshot_program_launch(p, mem);
    if (p->sets++ == 0 && rl_cfg()->trace_os)
        rl_log(RL_LOG_INFO, "nvn", "nvnProgramSetShaders(0x%llx): %d stages, first code 0x%llx control 0x%llx",
               (unsigned long long)c->x[0], n, (unsigned long long)p->stages[0].data,
               (unsigned long long)p->stages[0].control);
    c->x[0] = 1;
    return nvn_ret(c);
}

/** @brief nvnProgramSetShaders(NVNprogram *, int count, const NVNshaderData *): NVNboolean. */
uint64_t nvnh_nvnProgramSetShaders(rl_ctx *c, const uint8_t *mem)
{
    return set_shaders(c, mem, c->x[0], (int32_t)c->x[1], c->x[2]);
}

/**
 * @brief nvnProgramSetShadersExt(NVNprogram *, int count, const NVNshaderDataExt *):
 * NVNboolean. Each entry is NVNshaderData plus a pointer to 24 more bytes
 * the driver copies into its per-stage state; entries without them are
 * plain stages, and stages with them are not implemented and stop.
 */
uint64_t nvnh_nvnProgramSetShadersExt(rl_ctx *c, const uint8_t *mem)
{
    uint64_t prog = c->x[0], ext = c->x[2];
    int32_t n = (int32_t)c->x[1];
    if (n < 0 || (uint32_t)n > NVN_PROGRAM_STAGES)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnProgramSetShadersExt(0x%llx, %d): too many stages",
                                        (unsigned long long)prog, n);
    nvn_program *p = (nvn_program *)nvn_obj_get(prog, NVN_PROGRAM);
    if (!p)
        return (uint64_t)rl_guest_fatal(c, "nvn", "nvnProgramSetShadersExt(0x%llx): not a program",
                                        (unsigned long long)prog);
    nvn_stats_note(NVN_NOTE_SET_EXT_STAGES, (uint32_t)n);
    shader_data plain[NVN_PROGRAM_STAGES];
    for (int32_t i = 0; i < n; i++) {
        uint64_t e = ext + 24 * (uint64_t)i, more = rl_ld64(mem, e + 16);
        if (more) {
            nvn_stats_note(NVN_NOTE_SET_EXT_EXTRAS, 1);
            return (uint64_t)rl_guest_fatal(c, "nvn",
                                            "nvnProgramSetShadersExt(0x%llx): stage %d has extended data "
                                            "%016llx %016llx %016llx (not implemented)",
                                            (unsigned long long)prog, i, (unsigned long long)rl_ld64(mem, more),
                                            (unsigned long long)rl_ld64(mem, more + 8),
                                            (unsigned long long)rl_ld64(mem, more + 16));
        }
        plain[i] = (shader_data){ rl_ld64(mem, e), rl_ld64(mem, e + 8) };
    }
    stages_wait(p, "nvnProgramSetShadersExt");
    memcpy(p->stages, plain, (size_t)n * sizeof *plain);
    return set_stages(c, mem, p, prog, n);
}

/**
 * @brief nvnProgramInitializeFromBuilder(NVNprogram *, const NVNprogramBuilder *):
 * NVNboolean. As the driver: an initialized program given the builder's
 * shaders and sample shading mode. Ray tracing modules (asked of drivers that have their count
 * getter; older ones have none) and subroutine linkage are not implemented
 * and stop.
 */
uint64_t nvnh_nvnProgramInitializeFromBuilder(rl_ctx *c, const uint8_t *mem)
{
    uint64_t prog = c->x[0], builder = c->x[1], count = 0, shaders = 0, modules = 0, links = 0, shading = 0;
    int rc = nvn_driver_call(c, mem, "nvnProgramBuilderGetShaderCount", &builder, 1, &count);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnProgramBuilderGetSampleShading", &builder, 1, &shading);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnProgramBuilderGetShaders", &builder, 1, &shaders);
    if (rc == RL_OK)
        rc = nvn_driver_call(c, mem, "nvnProgramBuilderGetSubroutineLinkageCount", &builder, 1, &links);
    uint64_t get_modules = 0;
    if (rc == RL_OK)
        rc = nvn_driver_lookup(c, mem, "nvnProgramBuilderGetRayTracingModuleCount", &get_modules);
    if (rc == RL_OK && get_modules)
        rc = nvn_guest_call(c, mem, get_modules, &builder, 1, &modules);
    if (rc != RL_OK)
        return (uint64_t)rc;
    nvn_stats_note(NVN_NOTE_BUILDER_PROGRAMS, 1);
    nvn_stats_note(NVN_NOTE_BUILDER_LINKAGE, (int32_t)links != 0);
    nvn_stats_note(NVN_NOTE_BUILDER_MODULES, (int32_t)modules != 0);
    if ((int32_t)modules || (int32_t)links)
        return (uint64_t)rl_guest_fatal(c, "nvn",
                                        "nvnProgramInitializeFromBuilder(0x%llx): %d ray tracing modules and %d "
                                        "subroutine linkages are not implemented",
                                        (unsigned long long)prog, (int32_t)modules, (int32_t)links);
    nvn_program *p = (nvn_program *)nvn_obj_publish(nvn_obj_new(prog, NVN_PROGRAM, sizeof(nvn_program)));
    if (!p) {
        c->x[0] = 0;
        return nvn_ret(c);
    }
    /* the driver copies the builder's mode into the program before it takes the shaders (sdk 0x661f64) */
    p->shading_mode = (uint32_t)shading & 0xfu;
    return set_shaders(c, mem, prog, (int32_t)count, shaders);
}

bool nvn_program_test_make(uint64_t prog, uint64_t code)
{
    nvn_program *p = (nvn_program *)nvn_obj_new(prog, NVN_PROGRAM, sizeof *p);
    if (!p)
        return false;
    p->n = 1;
    p->code[0] = code;
    return nvn_obj_publish((nvn_obj *)p) != NULL;
}

const uint64_t *nvn_program_code(uint64_t prog, uint32_t *n, const nvn_consts **consts, const uint64_t **control,
                                 const nvn_tess_layout **tess)
{
    nvn_program *p = (nvn_program *)nvn_obj_get(prog, NVN_PROGRAM);
    *n = p ? p->n : 0;
    if (consts)
        *consts = p ? p->consts : NULL;
    if (control)
        *control = p ? p->control : NULL;
    if (tess)
        *tess = p ? p->tess : NULL;
    return p ? p->code : NULL;
}

/** @brief The first word of an NVN1 program's code header (its other 44 bytes are zero). */
#define V1_CODE_MAGIC 0x12345678u
#define V1_CODE_HEADER 0x30u
/**
 * @brief The code header of an NVN1 compute program, and where its instructions start: 0x12345679, zeros, then the
 * code at +0x100 (no SPH). The program start word of the control section (+0x708) says 0x100 for these and 0 for
 * compute code with no header; facts as read in Super Mario Bros. Wonder (all 71 compute programs), Bayonetta 3 and
 * Animal Crossing (SDK 16; SDK 20 has no header) by those games' recomps, and in Pokémon Scarlet's own programs.
 */
#define V1_COMPUTE_MAGIC 0x12345679u
#define V1_COMPUTE_START 0x100u
#define V1_SPH 0x50u
/** @brief Bytes of a Maxwell bundle: a scheduling word and three instructions. */
#define V1_BUNDLE 32u
/** @brief Most instructions the reachability walk visits (as the build's walk). */
#define V1_MAX_VISITS (1u << 20)
/** @brief Most bytes of Maxwell code the walk reads past the header. */
#define V1_MAX_CODE (4u << 20)

bool nvn_v1_sph(const uint8_t *b, int *stage)
{
    uint32_t w;
    memcpy(&w, b, 4);
    uint32_t kind = w & 0x1f, version = (w >> 5) & 0x1f, s = (w >> 10) & 0xf;
    if ((kind != 1 && kind != 2) || version != 3 || s < 1 || s > 5)
        return false;
    static const int map[] = { -1, 0, 3, 4, 2, 1 };
    if (stage)
        *stage = map[s];
    return true;
}

/** @brief Maxwell control-flow instructions, by their opcode bits (the instruction's top 12 bits; SYNC's top 13). */
enum v1_flow { V1_NONE, V1_BRANCH, V1_PUSH, V1_END, V1_INDIRECT, V1_INDIRECT_CALL };

static enum v1_flow v1_flow(uint64_t w, bool *bra_or_exit)
{
    *bra_or_exit = false;
    if (w >> 51 == 0x1e1f || w >> 51 == 0xa7f || w >> 51 == 0xa7b)
        return V1_END;
    switch (w >> 52) {
    case 0xe24:
        *bra_or_exit = true;
        return V1_BRANCH;
    case 0xe26:
    case 0xe27:
    case 0xe28:
    case 0xe29:
    case 0xe2a:
    case 0xe2b:
        return V1_PUSH;
    case 0xe30:
    case 0xe31:
    case 0xe32:
        *bra_or_exit = true;
        return V1_END;
    case 0xe33:
    case 0xe34:
    case 0xe35:
        return V1_END;
    case 0xe20:
    case 0xe21:
    case 0xe25:
        return V1_INDIRECT;
    case 0xe22:
        return V1_INDIRECT_CALL;
    default:
        return V1_NONE;
    }
}

/** @brief Whether w runs on every thread: predicate PT, and condition code T for BRA, EXIT, LONGJMP and RET. */
static bool v1_always(uint64_t w, bool bra_or_exit) { return ((w >> 16) & 0xf) == 7 && (!bra_or_exit || (w & 0x1f) == 0xf); }

/**
 * @brief Bytes of the Maxwell code at c (its first bundle at c, n bytes
 * readable): through the last bundle control reaches from the first
 * instruction, following branches, pushes (SSY, PBK, PCNT, CAL) and
 * fall-through, stopping after an unconditional BRA, EXIT, BRK, CONT, SYNC,
 * RET, KIL or indirect jump. 0 when control leaves the bytes or a branch
 * target is not an instruction.
 */
static uint64_t v1_walks;

uint64_t nvn_v1_walks(void) { return __atomic_load_n(&v1_walks, __ATOMIC_RELAXED); }

static uint64_t v1_code_extent(const uint8_t *c, uint64_t n)
{
    nvn_stat_add(&v1_walks, 1);
    uint64_t words = n / V1_BUNDLE * 3, end = 0;
    uint8_t local[1024] = { 0 };
    uint8_t *seen = local;
    uint64_t *todo = malloc(sizeof *todo * 1024);
    uint32_t ntodo = 0, cap = 1024, visits = 0;
    if (!todo)
        return 0;
    todo[ntodo++] = 8;
    bool ok = true;
    while (ok && ntodo) {
        uint64_t at = todo[--ntodo];
        for (;;) {
            uint64_t k = at / V1_BUNDLE * 3 + (at % V1_BUNDLE) / 8 - 1;
            if (k >= words) {
                ok = false;
                break;
            }
            uint64_t byte = at / 64;
            if (byte >= sizeof local && seen == local) {
                seen = calloc((size_t)((n + 63) / 64), 1);
                if (!seen) {
                    ok = false;
                    break;
                }
                memcpy(seen, local, sizeof local);
            }
            uint8_t bit = (uint8_t)(1u << ((at / 8) & 7));
            if (seen[byte] & bit)
                break;
            seen[byte] |= bit;
            if (++visits > V1_MAX_VISITS) {
                ok = false;
                break;
            }
            uint64_t w;
            memcpy(&w, c + at, 8);
            if (at + 8 > end)
                end = at + 8;
            if (w >> 52 == 0xe36 || w >> 52 == 0xe39 || w >> 51 == 0x1dd4 ||
                (w >> 52 == 0xe3a && ((w >> 6) & 7) != 5))
                break;
            uint64_t next = (at + 8) % V1_BUNDLE ? at + 8 : at + 16;
            bool bra_or_exit;
            enum v1_flow f = v1_flow(w, &bra_or_exit);
            bool always = v1_always(w, bra_or_exit);
            if (f == V1_BRANCH && ((w >> 16) & 15) == 15) {
                at = next;
                continue;
            }
            if (f == V1_BRANCH || f == V1_PUSH) {
                int64_t imm = (int64_t)(((w >> 20) & 0xffffff) << 40) >> 40;
                int64_t t = (int64_t)at + 8 + imm;
                if (t < 0 || (t & 7)) {
                    ok = false;
                    break;
                }
                uint64_t tt = (uint64_t)t % V1_BUNDLE ? (uint64_t)t : (uint64_t)t + 8;
                if (ntodo == cap) {
                    uint64_t *more = realloc(todo, sizeof *todo * cap * 2);
                    if (!more) {
                        ok = false;
                        break;
                    }
                    todo = more;
                    cap *= 2;
                }
                todo[ntodo++] = tt;
                if (f == V1_BRANCH && always)
                    break;
            } else if ((f == V1_END || f == V1_INDIRECT) && always) {
                break;
            }
            at = next;
        }
    }
    if (seen != local)
        free(seen);
    free(todo);
    return ok ? (end + V1_BUNDLE - 1) / V1_BUNDLE * V1_BUNDLE : 0;
}

/** @brief Where in an NVN1 control section its program's constant bank sits: the offset from the code and the offset of its end. */
/** @brief Buffer count inferred from recorded controls, as in gpus/nv/src/translate/io/xfb.rs. */
#define V1_CTL_XFB_BUFFERS 0x6ecu
#define V1_CTL_CONSTS 0x700u
#define V1_CTL_CONSTS_END 0x704u
/** @brief The most bytes of constants a program may have (the bank is 64 KiB). */
#define V1_MAX_CONSTS 0x10000u

nvn_consts nvn_v1_consts(const uint8_t *mem, uint64_t code, uint64_t control)
{
    uint32_t off, end;
    memcpy(&off, mem + control + V1_CTL_CONSTS, 4);
    memcpy(&end, mem + control + V1_CTL_CONSTS_END, 4);
    nvn_consts k = { .xfb_buffers = mem[control + V1_CTL_XFB_BUFFERS] };
    if (k.xfb_buffers && k.xfb_buffers <= 4) {
        uint8_t state[5 + 4 * (4 + 32 * 3)] = { 'x', 'f', 'b', '1', k.xfb_buffers };
        size_t n = 5;
        const uint8_t *ctl = mem + control;
        for (unsigned i = 0; i < k.xfb_buffers; ++i) {
            unsigned count = ctl[0x6e8 + i];
            if (count > 32)
                return k;
            state[n++] = ctl[0x6dc + i * 2];
            state[n++] = ctl[0x6dd + i * 2];
            state[n++] = ctl[0x6e4 + i];
            state[n++] = (uint8_t)count;
            for (unsigned e = 0; e < count; ++e) {
                size_t at = i * 0x80 + e * 4;
                int32_t attr = (int32_t)rl_ld32(ctl, 0xdc + at);
                uint32_t first = rl_ld32(ctl, 0x2dc + at), components = rl_ld32(ctl, 0x4dc + at);
                if (attr < INT8_MIN || attr > INT8_MAX || first > UINT8_MAX || components > UINT8_MAX)
                    return k;
                state[n++] = (uint8_t)attr;
                state[n++] = (uint8_t)first;
                state[n++] = (uint8_t)components;
            }
        }
        rl_data_sha256(state, n, k.signature);
    }
    if (off && end > off && end - off <= V1_MAX_CONSTS) {
        k.addr = code + off;
        k.size = end - off;
    }
    return k;
}

bool nvn_v1_program(const uint8_t *mem, uint64_t code, uint64_t *start, uint64_t *len)
{
    uint32_t magic;
    memcpy(&magic, mem + code, 4);
    if (magic == V1_COMPUTE_MAGIC) {
        uint64_t n = v1_code_extent(mem + code + V1_COMPUTE_START, V1_MAX_CODE);
        if (!n)
            return false;
        *start = code + V1_COMPUTE_START;
        *len = n;
        return true;
    }
    if (magic != V1_CODE_MAGIC) {
        /* A program the game builds or unpacks itself (a compute program) has no code header and no SPH: its
         * code starts at the address it names, and what the walk reaches is the program. */
        uint64_t n = v1_code_extent(mem + code, V1_MAX_CODE);
        if (!n)
            return false;
        *start = code;
        *len = n;
        return true;
    }
    uint64_t at = code + V1_CODE_HEADER;
    uint64_t sph = nvn_v1_sph(mem + at, NULL) ? V1_SPH : 0;
    uint64_t n = v1_code_extent(mem + at + sph, V1_MAX_CODE);
    if (!n)
        return false;
    *start = at;
    *len = sph + n;
    return true;
}


/**
 * @brief nvnProgramSetSampleShading(NVNprogram *, NVNsampleShadingMode): keeps the mode, which the program's next
 * nvnProgramSetShaders takes up, as the driver's does (SDK 22.2.8: the setter stores it in bits 28 to 31 of the
 * program's word 0x80 at sdk 0x661d30; SetShaders reads it for the fragment stage at 0x661094 and sets the program's
 * per-sample flag for mode 1 and clears it for mode 2, keeping the program's own for any other).
 */
uint64_t nvnh_nvnProgramSetSampleShading(rl_ctx *c, const uint8_t *mem)
{
    (void)mem;
    nvn_program *p = (nvn_program *)nvn_obj_get(c->x[0], NVN_PROGRAM);
    if (p)
        p->shading_mode = (uint32_t)c->x[1] & 0xfu;
    return nvn_ret(c);
}

uint32_t nvn_program_sample_shading(uint64_t prog)
{
    nvn_program *p = (nvn_program *)nvn_obj_get(prog, NVN_PROGRAM);
    return p && (p->shading == 1 || p->shading == 2) ? p->shading : 0;
}

#ifdef NVN_SPEC_CHECK
uint64_t nvn_spec_programs(void)
{
    uint64_t h = 0;
    SNAP(v1_walks);
    return h;
}
#endif
