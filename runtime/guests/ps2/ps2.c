/**
 * @file ps2.c
 * @brief The EE machine (ps2.h): memory, the ELF loader, the bus of lifted
 * code for the EE registers, the COP0 and VU0 intrinsics, and the run.
 */
#include "ps2_int.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static rl_ee *g_ee;

rl_ee *rl_ee_current(void)
{
    rl_ee *binding = __atomic_load_n(&g_ee, __ATOMIC_ACQUIRE);
    rl_startup_read_barrier();
    return binding;
}

static void host_sink(void *user, int fd, const uint8_t *bytes, size_t n)
{
    (void)user;
    FILE *f = fd == 2 ? stderr : stdout;
    fwrite(bytes, 1, n, f);
    fflush(f);
}

rl_ee *rl_ee_create(void)
{
    rl_ee *m = calloc(1, sizeof *m);
    if (!m)
        return NULL;
    m->mem = calloc(1, RL_EE_MEM_SIZE);
    m->iop = calloc(1, RL_EE_IOP_RAM);
    if (!m->mem || !m->iop) {
        rl_ee_destroy(m);
        return NULL;
    }
    m->sink = host_sink;
    m->cop0[15] = 0x2E20; /* PRId */
    return m;
}

void rl_ee_destroy(rl_ee *m)
{
    if (!m)
        return;
    if (g_ee == m) {
        __atomic_store_n(&g_ee, NULL, __ATOMIC_RELEASE);
        rl_set_mem_base(NULL);
    }
    if (m->t && rl_thread_current() == m->t)
        rl_thread_bind(NULL);
    rl_thread_free(m->t);
    free(m->mem);
    free(m->iop);
    free(m);
}

uint8_t *rl_ee_mem(rl_ee *m) { return m->mem; }

void rl_ee_set_sink(rl_ee *m, rl_ee_sink *sink, void *user)
{
    m->sink = sink ? sink : host_sink;
    m->sink_user = user;
}

uint32_t rl_ee_phys(uint32_t va)
{
    uint32_t top = va >> 29;
    if (top == 4 || top == 5)
        return va & 0x1FFFFFFFu;
    if (top == 1)
        return va & 0x01FFFFFFu;
    if ((va >> 14) == (0x70000000u >> 14))
        return RL_EE_RAM_SIZE + (va & (RL_EE_SPR_SIZE - 1u));
    return va;
}

static bool plain(uint32_t pa, uint32_t n) { return pa < RL_EE_RAM_SIZE + RL_EE_SPR_SIZE && n <= RL_EE_RAM_SIZE + RL_EE_SPR_SIZE - pa; }

bool rl_ee_read_mem(rl_ee *m, uint32_t va, void *dst, uint32_t n)
{
    uint32_t pa = rl_ee_phys(va);
    if (!plain(pa, n))
        return false;
    memcpy(dst, m->mem + pa, n);
    return true;
}

bool rl_ee_write_mem(rl_ee *m, uint32_t va, const void *src, uint32_t n)
{
    uint32_t pa = rl_ee_phys(va);
    if (!plain(pa, n))
        return false;
    memcpy(m->mem + pa, src, n);
    return true;
}

static uint32_t le16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | le16(p + 2) << 16; }

bool rl_ee_load_elf(rl_ee *m, const uint8_t *b, size_t len, uint32_t *entry)
{
    if (len < 52 || memcmp(b, "\x7f" "ELF\x01\x01", 6) != 0 || le16(b + 18) != 8)
        return false;
    uint32_t phoff = le32(b + 28), phsz = le16(b + 42), phn = le16(b + 44);
    for (uint32_t i = 0; i < phn; i++) {
        size_t p = (size_t)phoff + (size_t)i * phsz;
        if (p + 32 > len)
            return false;
        if (le32(b + p) != 1)
            continue;
        uint32_t off = le32(b + p + 4), va = le32(b + p + 8), fsz = le32(b + p + 16), msz = le32(b + p + 20);
        uint32_t pa = rl_ee_phys(va);
        if ((size_t)off + fsz > len || fsz > msz || pa >= RL_EE_RAM_SIZE || msz > RL_EE_RAM_SIZE - pa)
            return false;
        memset(m->mem + pa, 0, msz);
        memcpy(m->mem + pa, b + off, fsz);
    }
    *entry = le32(b + 24);
    return true;
}

/* ---- the bus */

static uint64_t rd(const uint8_t *p, uint32_t n)
{
    uint64_t v = 0;
    memcpy(&v, p, n);
    return v;
}

static void wr(uint8_t *p, uint32_t n, uint64_t v) { memcpy(p, &v, n); }

static int g_warned;

static void unknown(const char *what, uint32_t addr, uint32_t n)
{
    if (g_warned++ < 32)
        fprintf(stderr, "ee: %s of %u bytes at 0x%08x is not modeled\n", what, n, addr);
}

uint64_t rl_ee_io_read(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size)
{
    (void)mem;
    rl_ee *m = c->machine;
    uint32_t a = (uint32_t)addr;
    if (a >= 0x11000000u && a + size <= 0x11010000u)
        return rd(m->vu + (a - 0x11000000u), size);
    if (a >= 0x10000000u && a < 0x10002000u && size >= 4) {
        uint32_t t = (a >> 11) & 3u, r = (a >> 4) & 3u;
        if (r == 0) /* COUNT: a free-running count the program sees advance */
            return (m->timer[t][0] += 0x100u) & 0xFFFFu;
        return m->timer[t][r];
    }
    switch (a) {
    case 0x1000C000u: /* D5_CHCR (SIF0): the IOP keeps its chain running */
        return 0x100u;
    case 0x1000E010u: /* D_STAT */
    case 0x1000F000u: /* INTC_STAT */
    case 0x1000F010u: /* INTC_MASK */
    case 0x1000E000u: /* D_CTRL */
        return 0;
    default:
        unknown("a load", a, size);
        return 0;
    }
}

void rl_ee_io_write(rl_ctx *c, uint8_t *mem, uint64_t addr, uint32_t size, uint64_t value)
{
    (void)mem;
    rl_ee *m = c->machine;
    uint32_t a = (uint32_t)addr;
    if (a >= 0x11000000u && a + size <= 0x11010000u) {
        wr(m->vu + (a - 0x11000000u), size, value);
        return;
    }
    if (a >= 0x10000000u && a < 0x10002000u && size >= 4) {
        m->timer[(a >> 11) & 3u][(a >> 4) & 3u] = (uint32_t)value;
        return;
    }
    switch (a) {
    case 0x1000E010u:
    case 0x1000F000u:
    case 0x1000F010u:
    case 0x1000E000u:
        return;
    default:
        unknown("a store", a, size);
    }
}

/* ---- the intrinsics */

void rl_ee_cp0_sync(rl_ctx *c, uint32_t runs)
{
    (void)c;
    (void)runs;
}

void rl_ee_tlb(rl_ctx *c, uint32_t op, uint32_t runs)
{
    (void)c;
    (void)op;
    (void)runs;
}

void rl_ee_cache(rl_ctx *c, uint32_t op, uint32_t va, uint32_t runs)
{
    (void)c;
    (void)op;
    (void)va;
    (void)runs;
}

uint32_t rl_ee_cop0_read(rl_ctx *c, uint32_t rd_, uint32_t low)
{
    (void)low;
    rl_ee *m = c->machine;
    if (rd_ == 9) /* Count */
        return m->cop0[9] += 0x1000u;
    return m->cop0[rd_ & 31u];
}

void rl_ee_cop0_write(rl_ctx *c, uint32_t rd_, uint32_t low, uint32_t v, uint32_t runs)
{
    (void)low;
    if (runs)
        ((rl_ee *)c->machine)->cop0[rd_ & 31u] = v;
}

uint32_t rl_ee_cpcond0(rl_ctx *c)
{
    (void)c;
    return 1;
}

uint32_t rl_ee_vu_ctrl(rl_ctx *c, uint32_t n)
{
    rl_ee *m = c->machine;
    if (n == 29) /* VPU-STAT: VU0 and VU1 idle */
        return 0;
    return m->vu_ctrl[n & 31u];
}

void rl_ee_vu_set_ctrl(rl_ctx *c, uint32_t n, uint32_t v, uint32_t runs)
{
    if (runs)
        ((rl_ee *)c->machine)->vu_ctrl[n & 31u] = v;
}

void rl_ee_vu_callms(rl_ctx *c, uint32_t at, uint32_t runs)
{
    if (runs)
        rl_guest_fatal(c, "ps2", "VCALLMS %u: VU0 micro mode is not run yet", at);
}

/* ---- exceptions and the run */

int rl_ee_exception(rl_ctx *c, uint8_t *mem, uint32_t code, uint64_t pc, uint32_t insn)
{
    (void)mem;
    return rl_ee_kernel_exception(c->machine, c, code, pc, insn);
}

uint64_t rl_ee_elsewhere(rl_ctx *c, uint64_t to, uint64_t pc)
{
    (void)pc;
    return (uint64_t)rl_r5900_redirect(c, to);
}

int rl_ee_trap(rl_ctx *c, uint8_t *mem, uint32_t code)
{
    (void)mem;
    return rl_guest_fatal(c, "ps2", "trap %u: none is emitted", code);
}

static const rl_guest_desc guest = {.name = "ps2", .page_size = 0x1000, .address_bits = 32, .tick_hz = 294912000};

int rl_ee_run(rl_ee *m, uint32_t entry)
{
    return rl_ee_run_unit(m, entry, NULL);
}

static void publish_ee(void *data)
{
    __atomic_store_n(&g_ee, data, __ATOMIC_RELEASE);
    rl_set_mem_base(g_ee->mem);
}

int rl_ee_run_unit(rl_ee *m, uint32_t entry, const rl_unit *unit)
{
    if (!rl_core_cpu() && rl_core_init(&guest, rl_r5900_cpu()) != 0)
        return RL_PENDING;
    rl_startup *tx = unit ? rl_startup_replace() : rl_startup_begin();
    if ((unit && rl_startup_units(tx, &unit, 1) != 0) || rl_startup_defer(tx, publish_ee, NULL, m) != 0) {
        rl_startup_abort(tx);
        return RL_PENDING;
    }
    m->t = rl_thread_alloc();
    if (!m->t) {
        rl_startup_abort(tx);
        return RL_PENDING;
    }
    if (rl_startup_commit(tx) != 0)
        return RL_PENDING;
    rl_thread_bind(m->t);
    rl_ctx *c = m->t->ctx;
    c->machine = m;
    c->time.budget = INT64_MAX / 2;
    /* a kernel thread: COP0, the FPU and VU0 usable, EIE and EDI, IM2 and
       IM3, IE, user mode */
    c->cp0_status = 0x70030C11u;
    return rl_r5900_run(c, m->mem, entry);
}
