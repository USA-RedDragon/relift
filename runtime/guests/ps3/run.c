/**
 * @file run.c
 * @brief Starting a PPU program: the core over the PowerPC layer, the
 * 4 GiB guest window, the ELF's loadable segments, the imports, the stack,
 * the SPU local store mirrors, the lifted units, and the call of the entry
 * descriptor's code with its TOC in r2 until the process exits.
 */
#include "pad.h"
#include "ps3.h"
#include "ppc.h"
#include "rsx.h"

#include <stdio.h>
#include <string.h>

/** @brief The time base frequency (sys_time_get_timebase_frequency, ps3-guest.md section 9). */
#define TIMEBASE_HZ 79800000u
#define STACK_BASE 0xD0000000u
#define STACK_SIZE 0x00100000u
/** @brief The main thread's TLS block, above its stack. */
#define TLS_SIZE 0x00100000u

static const rl_guest_desc g_guest = {.name = "ps3", .page_size = 0x1000, .address_bits = 32, .tick_hz = TIMEBASE_HZ};

static rl_vm g_vm;

/** @brief The PT_LOAD ranges of the loaded program, [lo, hi) each. */
static struct {
    uint64_t lo, hi;
} g_loaded[16];
static unsigned g_nloaded;
/** @brief The PT_TLS segment of the loaded program: its image's address, bytes in the file and in memory. */
static uint32_t g_tls_va, g_tls_file, g_tls_mem;

void rl_ps3_tls(uint32_t *va, uint32_t *file, uint32_t *mem)
{
    *va = g_tls_va;
    *file = g_tls_file;
    *mem = g_tls_mem;
}

bool rl_ps3_mem_init(void) { return g_vm.base || rl_vm_init_size(&g_vm, 1ull << 32, 0) == 0; }

uint8_t *rl_ps3_mem(void) { return g_vm.base; }

uint32_t rl_ps3_ld32(uint32_t a)
{
    const uint8_t *p = g_vm.base + a;
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

uint64_t rl_ps3_ld64(uint32_t a) { return (uint64_t)rl_ps3_ld32(a) << 32 | rl_ps3_ld32(a + 4); }

void rl_ps3_st32(uint32_t a, uint32_t v)
{
    uint8_t *p = g_vm.base + a;
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

void rl_ps3_st64(uint32_t a, uint64_t v)
{
    rl_ps3_st32(a, (uint32_t)(v >> 32));
    rl_ps3_st32(a + 4, (uint32_t)v);
}

bool rl_ps3_reserved(uint64_t addr, uint64_t size)
{
    return (addr < (uint64_t)RL_PS3_IMPORT_BASE + RL_PS3_IMPORT_SIZE && addr + size > RL_PS3_IMPORT_BASE) ||
           (addr < (uint64_t)RL_PS3_RSX_BASE + RL_PS3_RSX_SIZE && addr + size > RL_PS3_RSX_BASE);
}

bool rl_ps3_loaded(uint64_t addr, uint64_t size)
{
    for (unsigned i = 0; i < g_nloaded; i++)
        if (addr < g_loaded[i].hi && addr + size > g_loaded[i].lo)
            return true;
    return false;
}

bool rl_ps3_map(uint64_t addr, uint64_t size)
{
    uint64_t lo = addr & ~0xFFFull, hi = (addr + size + 0xFFFu) & ~0xFFFull;
    return rl_vm_set(&g_vm, lo, hi - lo, RL_VM_RW, 1, RL_VM_KEEP) == 0;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

bool rl_ps3_load(const uint8_t *b, size_t len, uint64_t *lo, uint64_t *hi, uint32_t *desc)
{
    g_nloaded = 0;
    g_tls_va = g_tls_file = g_tls_mem = 0;
    if (len < 64 || memcmp(b, "\x7f" "ELF\x02\x02", 6) != 0 || (b[18] << 8 | b[19]) != 21)
        return false;
    uint64_t phoff = be64(b + 32);
    uint32_t phsz = (uint32_t)b[54] << 8 | b[55], phn = (uint32_t)b[56] << 8 | b[57];
    *desc = (uint32_t)be64(b + 24);
    *lo = UINT64_MAX;
    *hi = 0;
    for (uint32_t i = 0; i < phn; i++) {
        uint64_t p = phoff + (uint64_t)i * phsz;
        if (p + 56 > len)
            return false;
        if (be32(b + p) == 7 && be64(b + p + 32) <= be64(b + p + 40) && be64(b + p + 40) < 0x100000u) {
            g_tls_va = (uint32_t)be64(b + p + 16);
            g_tls_file = (uint32_t)be64(b + p + 32);
            g_tls_mem = (uint32_t)be64(b + p + 40);
        }
        if (be32(b + p) != 1)
            continue;
        uint32_t flags = be32(b + p + 4);
        uint64_t off = be64(b + p + 8), va = be64(b + p + 16), fsz = be64(b + p + 32), msz = be64(b + p + 40);
        if (off + fsz > len || fsz > msz || va + msz > RL_PS3_USER_BASE || g_nloaded == sizeof g_loaded / sizeof g_loaded[0])
            return false;
        if (msz) {
            g_loaded[g_nloaded].lo = va;
            g_loaded[g_nloaded].hi = va + msz;
            g_nloaded++;
        }
        if (msz && !rl_ps3_map(va, msz))
            return false;
        memcpy(g_vm.base + va, b + off, fsz);
        if ((flags & 1u) && msz) {
            *lo = va < *lo ? va : *lo;
            *hi = va + msz > *hi ? va + msz : *hi;
        }
    }
    return *hi > *lo;
}

static int start(const rl_unit *ppu, const rl_unit *const *spu, const uint8_t *elf, size_t len)
{
    if (rl_core_init(&g_guest, rl_ppc_cpu()) != 0)
        return 64 + 1;
    rl_ppc_set_timebase_hz(TIMEBASE_HZ);
    if (!rl_ps3_mem_init())
        return 64 + 2;
    uint64_t lo = 0, hi = 0;
    uint32_t desc = 0;
    rl_ps3_memory_reset();
    rl_ps3_rsx_reset();
    rl_ps3_pad_reset();
    rl_ps3_sysutil_reset();
    if (!rl_ps3_load(elf, len, &lo, &hi, &desc) || !rl_ps3_map(STACK_BASE, STACK_SIZE + TLS_SIZE) ||
        !rl_ps3_map(RL_PS3_SPU_LS_BASE, (uint64_t)RL_PS3_SPU_MAX * RL_PS3_SPU_LS_STRIDE))
        return 64 + 3;
    if (!rl_ps3_bind_imports(elf, len))
        return 64 + 4;
    for (; spu && *spu; spu++)
        if (!rl_ps3_spu_add_unit(*spu))
            return 64 + 5;
    uint8_t *mem = g_vm.base;
    rl_set_mem_base(mem);
    rl_fault_install(&g_vm);
    rl_startup *tx = rl_startup_begin();
    if (rl_startup_flat(tx, lo, hi, &ppu, 1, NULL) != 0) {
        rl_startup_abort(tx);
        return 64 + 6;
    }
    struct rl_thread *t = rl_thread_alloc();
    if (!t) {
        rl_startup_abort(tx);
        return 64 + 7;
    }
    if (rl_startup_commit(tx) != 0)
        return 64 + 8;
    rl_thread_bind(t);
    rl_ps3_threads_reset(t, STACK_BASE, STACK_SIZE);
    rl_ppc_set_trap_hook(rl_ps3_trap);
    rl_ppc_set_miss_hook(rl_ps3_miss);
    rl_ctx *c = t->ctx;
    c->r[1] = STACK_BASE + STACK_SIZE - 0x100u;
    c->r[13] = rl_ps3_tls_init(STACK_BASE + STACK_SIZE, TLS_SIZE);
    c->r[2] = rl_ps3_ld32(desc + 4);
    c->lr = 0;
    int rc = rl_call_guest(c, mem, rl_ps3_ld32(desc));
    fflush(stdout);
    fflush(stderr);
    int status = 0;
    if (rl_ps3_exited(&status))
        return status;
    fprintf(stderr, "ps3: the program %s without sys_process_exit\n", rc == RL_OK ? "returned" : "stopped");
    return 1;
}

int rl_ps3_run(const rl_unit *ppu, const rl_unit *const *spu, const uint8_t *elf, size_t len, const char *root)
{
    if (!rl_ps3_fs_init(root))
        return 64;
    int r = start(ppu, spu, elf, len);
    rl_ps3_rsx_reset();
    if (!rl_ps3_fs_shutdown() && r == 0)
        r = 1;
    return r;
}
