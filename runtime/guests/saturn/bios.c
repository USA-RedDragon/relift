/**
 * @file bios.c
 * @brief The high-level BIOS: the state the boot ROM leaves when it hands
 * over to a disc (vector tables, the function table at 0x06000200, the
 * SH7604 interrupt setup, VBR, SR and stacks), IP.BIN and the 1st read file
 * in memory, the slave's start after SSHON, and the BIOS functions as host
 * stubs that the function table points to. Lifted code reaches a stub with
 * its JSR through the table (a call, returning RL_OK as RTS would); an
 * interrupt reaches the vector table's stubs through the entry block's jump
 * (the stub pops PC and SR as RTE does). No BIOS image is read or shipped.
 *
 * Sources: System Library User's Guide ST-162-R1 (the vector tables at the
 * start of work RAM, master VBR 0x06000000 and slave VBR 0x06000400, the
 * on-chip vector assignments, the function specifications) and the public
 * layout of the boot ROM's function table (the addresses of SYS_SETUINT
 * 0x06000300, SYS_SETSINT 0x06000310, SYS_CHGSYSCK 0x06000320, SYS_TASSEM
 * 0x06000330, SYS_SETSCUIM 0x06000340, SYS_CHGSCUIM 0x06000344, the
 * mask save word SYS_GETSCUIM at 0x06000348 and the clock word SYS_GETSYSCK
 * at 0x06000324, the slave entry vector at 0x06000250 that SYS_SETSINT
 * vector 0x94 writes).
 *
 * Implemented: SYS_SETUINT, SYS_GETUINT, SYS_SETSINT, SYS_GETSINT,
 * SYS_SETSCUIM, SYS_CHGSCUIM, SYS_TASSEM, SYS_CLRSEM, SYS_CHGSYSCK (SYS_GETSCUIM and SYS_GETSYSCK are the words
 * the BIOS keeps at 0x06000348 and 0x06000324; SYS_SETSINT takes numbers up to 0xFF, as the slave entry 0x94), and the
 * default handlers. SCU routines registered with SYS_SETUINT are called from
 * the SCU vector stub with the caller-saved registers kept (the BIOS's own
 * nesting of SCU priorities by IMS is not modelled). Stopping with a report:
 * SYS_CHGUIPR, SYS_EXECDMP (CD player), SYS_PCLRMEM and the CD and
 * peripheral services. The default handlers return (RTE) where the boot ROM's
 * dummy routines loop forever. The security code is not run: the master
 * starts at the area code group (IP + 0xE00), whose entries branch over their
 * text into the application initial program (AIP).
 */
#include "saturn_int.h"

#include <string.h>

enum {
    STUB_SETUINT,
    STUB_GETUINT,
    STUB_SETSINT,
    STUB_GETSINT,
    STUB_SETSCUIM,
    STUB_CHGSCUIM,
    STUB_CHGSYSCK,
    STUB_TASSEM,
    STUB_CLRSEM,
    STUB_CHGUIPR,
    STUB_EXECDMP,
    STUB_PCLRMEM,
    STUB_DUMMY,
    STUB_SCU = 32,
    STUB_COUNT = 64,
};

#define STUB(i) (RL_SATURN_BIOS_STUBS + 4u * (uint32_t)(i))

#define FT_EXECDMP 0x0600026Cu
#define FT_CHGUIPR 0x06000280u
#define FT_SETUINT 0x06000300u
#define FT_GETUINT 0x06000304u
#define FT_SETSINT 0x06000310u
#define FT_GETSINT 0x06000314u
#define FT_CHGSYSCK 0x06000320u
#define FT_GETSYSCK 0x06000324u
#define FT_TASSEM 0x06000330u
#define FT_CLRSEM 0x06000334u
#define FT_SETSCUIM 0x06000340u
#define FT_CHGSCUIM 0x06000344u
#define FT_GETSCUIM 0x06000348u
#define FT_PCLRMEM 0x06000350u
#define SLAVE_ENTRY 0x06000250u

static rl_saturn *machine(rl_ctx *c) { return ((sat_cpu *)c->ints->opaque)->m; }
static unsigned cpu_of(rl_ctx *c) { return ((sat_cpu *)c->ints->opaque)->id; }

static uint64_t rte(rl_ctx *c, rl_saturn *m)
{
    uint32_t pc = rl_saturn_load(m, c->r15, 4), sr = rl_saturn_load(m, c->r15 + 4u, 4);
    (void)pc;
    c->r15 += 8u;
    rl_sh_set_sr(c, sr);
    return RL_OK;
}

static uint64_t s_dummy(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    return rte(c, machine(c));
}

static bool scu_vector(uint32_t num) { return (num >= 0x40u && num <= 0x4Du) || (num >= 0x50u && num <= 0x5Fu); }

static uint64_t s_setsint(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_saturn *m = machine(c);
    uint32_t num = c->r4 & 0xFFu, hdr = c->r5;
    if (!hdr)
        hdr = scu_vector(num) ? STUB(STUB_SCU + (num & 0x1Fu)) : STUB(STUB_DUMMY);
    rl_saturn_store(m, c->vbr + num * 4u, 4, hdr);
    return RL_OK;
}

static uint64_t s_getsint(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r0 = rl_saturn_load(machine(c), c->vbr + (c->r4 & 0xFFu) * 4u, 4);
    return RL_OK;
}

static uint64_t s_setuint(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_saturn *m = machine(c);
    uint32_t num = c->r4;
    if (!scu_vector(num))
        return RL_OK;
    m->uint_fn[num & 0x1Fu] = c->r5;
    rl_saturn_store(m, RL_SATURN_VBR_MASTER + num * 4u, 4, STUB(STUB_SCU + (num & 0x1Fu)));
    return RL_OK;
}

static uint64_t s_getuint(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    c->r0 = scu_vector(c->r4) ? machine(c)->uint_fn[c->r4 & 0x1Fu] : 0;
    return RL_OK;
}

static void set_mask(rl_ctx *c, uint32_t mask)
{
    rl_saturn *m = machine(c);
    unsigned cpu = cpu_of(c);
    rl_saturn_store(m, FT_GETSCUIM, 4, mask);
    rl_saturn_write(m, cpu, 0x25FE00A0u, 4, mask);
    uint32_t ist = mask | (mask & 0x8000u ? 0xFFFF0000u : 0);
    if (!(mask & 0x8000u)) {
        ist &= 0x0000FFFFu;
        rl_saturn_write(m, cpu, 0x25FE00A8u, 4, 0);
    }
    rl_saturn_write(m, cpu, 0x25FE00A4u, 4, ist);
}

static uint64_t s_setscuim(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    set_mask(c, c->r4);
    return RL_OK;
}

static uint64_t s_chgscuim(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    uint32_t old = rl_saturn_load(machine(c), FT_GETSCUIM, 4);
    set_mask(c, (old & c->r4) | c->r5);
    return RL_OK;
}

static uint64_t s_tassem(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_saturn *m = machine(c);
    uint8_t *s = &m->sem[c->r4 & 0xFFu];
    c->r0 = *s ? 0 : 1;
    *s = 1;
    return RL_OK;
}

static uint64_t s_clrsem(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    machine(c)->sem[c->r4 & 0xFFu] = 0;
    return RL_OK;
}

static uint64_t s_chgsysck(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    rl_saturn *m = machine(c);
    unsigned cpu = cpu_of(c);
    if (cpu != RL_SATURN_MASTER)
        return (uint64_t)rl_guest_fatal(c, "saturn", "SYS_CHGSYSCK called from the slave SH-2");
    bool to352 = c->r4 & 1u;
    sat_clock_change(m, to352, sat_now(m, cpu), false);
    rl_saturn_store(m, FT_GETSYSCK, 4, to352 ? 1u : 0u);
    if (m->cpu[cpu])
        rl_sched_stall(m->cpu[cpu], sat_us(m, 100000));
    set_mask(c, rl_saturn_load(m, FT_GETSCUIM, 4));
    return RL_OK;
}

static uint64_t unsupported(rl_ctx *c, const char *name)
{
    return (uint64_t)rl_guest_stop_at(c, "HLE BIOS call", c->pr, "HLE BIOS call %s is not implemented (called from 0x%08x)",
                                      name, c->pr);
}

static uint64_t s_chguipr(rl_ctx *c, uint8_t *mem) { return (void)mem, unsupported(c, "SYS_CHGUIPR"); }
static uint64_t s_execdmp(rl_ctx *c, uint8_t *mem) { return (void)mem, unsupported(c, "SYS_EXECDMP"); }
static uint64_t s_pclrmem(rl_ctx *c, uint8_t *mem) { return (void)mem, unsupported(c, "SYS_PCLRMEM"); }

/** @brief The SCU vector stub of source i: calls the routine SYS_SETUINT registered, then returns from the interrupt. */
static uint64_t scu_stub(rl_ctx *c, uint8_t *mem, unsigned i)
{
    rl_saturn *m = machine(c);
    uint32_t fn = m->uint_fn[i];
    if (fn) {
        uint32_t keep[12] = {c->r0, c->r1, c->r2, c->r3, c->r4, c->r5, c->r6, c->r7, c->pr, c->gbr, c->mach, c->macl};
        rl_fn f = rl_dispatch_find_ctx(c, fn);
        c->pr = STUB(STUB_DUMMY);
        int r = f ? (int)f(c, mem) : (int)rl_core_miss(c, mem, fn, 0);
        if (r != RL_OK)
            return (uint64_t)r;
        c->r0 = keep[0], c->r1 = keep[1], c->r2 = keep[2], c->r3 = keep[3];
        c->r4 = keep[4], c->r5 = keep[5], c->r6 = keep[6], c->r7 = keep[7];
        c->pr = keep[8], c->gbr = keep[9], c->mach = keep[10], c->macl = keep[11];
    }
    return rte(c, m);
}

#define SCU_STUB(n)                                                                                                    \
    static uint64_t s_scu##n(rl_ctx *c, uint8_t *mem) { return scu_stub(c, mem, n); }
SCU_STUB(0)
SCU_STUB(1)
SCU_STUB(2)
SCU_STUB(3)
SCU_STUB(4)
SCU_STUB(5)
SCU_STUB(6)
SCU_STUB(7)
SCU_STUB(8)
SCU_STUB(9)
SCU_STUB(10)
SCU_STUB(11)
SCU_STUB(12)
SCU_STUB(13)
SCU_STUB(14)
SCU_STUB(15)
SCU_STUB(16)
SCU_STUB(17)
SCU_STUB(18)
SCU_STUB(19)
SCU_STUB(20)
SCU_STUB(21)
SCU_STUB(22)
SCU_STUB(23)
SCU_STUB(24)
SCU_STUB(25)
SCU_STUB(26)
SCU_STUB(27)
SCU_STUB(28)
SCU_STUB(29)
SCU_STUB(30)
SCU_STUB(31)

#define E(i, f) {STUB(i), 4, 0, f}
static const rl_fn_entry stubs[] = {
    E(STUB_SETUINT, s_setuint),   E(STUB_GETUINT, s_getuint),   E(STUB_SETSINT, s_setsint),
    E(STUB_GETSINT, s_getsint),   E(STUB_SETSCUIM, s_setscuim), E(STUB_CHGSCUIM, s_chgscuim),
    E(STUB_CHGSYSCK, s_chgsysck), E(STUB_TASSEM, s_tassem),     E(STUB_CLRSEM, s_clrsem),
    E(STUB_CHGUIPR, s_chguipr),   E(STUB_EXECDMP, s_execdmp),   E(STUB_PCLRMEM, s_pclrmem),
    E(STUB_DUMMY, s_dummy),       E(STUB_SCU + 0, s_scu0),      E(STUB_SCU + 1, s_scu1),
    E(STUB_SCU + 2, s_scu2),      E(STUB_SCU + 3, s_scu3),      E(STUB_SCU + 4, s_scu4),
    E(STUB_SCU + 5, s_scu5),      E(STUB_SCU + 6, s_scu6),      E(STUB_SCU + 7, s_scu7),
    E(STUB_SCU + 8, s_scu8),      E(STUB_SCU + 9, s_scu9),      E(STUB_SCU + 10, s_scu10),
    E(STUB_SCU + 11, s_scu11),    E(STUB_SCU + 12, s_scu12),    E(STUB_SCU + 13, s_scu13),
    E(STUB_SCU + 14, s_scu14),    E(STUB_SCU + 15, s_scu15),    E(STUB_SCU + 16, s_scu16),
    E(STUB_SCU + 17, s_scu17),    E(STUB_SCU + 18, s_scu18),    E(STUB_SCU + 19, s_scu19),
    E(STUB_SCU + 20, s_scu20),    E(STUB_SCU + 21, s_scu21),    E(STUB_SCU + 22, s_scu22),
    E(STUB_SCU + 23, s_scu23),    E(STUB_SCU + 24, s_scu24),    E(STUB_SCU + 25, s_scu25),
    E(STUB_SCU + 26, s_scu26),    E(STUB_SCU + 27, s_scu27),    E(STUB_SCU + 28, s_scu28),
    E(STUB_SCU + 29, s_scu29),    E(STUB_SCU + 30, s_scu30),    E(STUB_SCU + 31, s_scu31),
};
#undef E

_Static_assert(STUB(STUB_COUNT) <= RL_SATURN_BIOS_STUBS_END, "stubs fit their window");

const rl_fn_entry *rl_saturn_bios_fns(size_t *count)
{
    *count = sizeof stubs / sizeof stubs[0];
    return stubs;
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static bool in_wram(uint32_t a, size_t n)
{
    uint32_t p = a & 0x07FFFFFFu;
    uint64_t end = (uint64_t)p + n;
    return (p >= 0x00200000u && end <= 0x00300000u) || (p >= 0x06000000u && end <= 0x06100000u);
}

static void onchip(rl_saturn *m, unsigned cpu, uint32_t addr, uint32_t size, uint32_t v)
{
    if (m->sched)
        rl_sh7604_write(&m->sh[cpu], addr, size, v, sat_now(m, cpu));
}

/** @brief The on-chip interrupt setup ST-162 gives for both CPUs: FRT input capture at priority 15, vectors 0x60-0x6E. */
static void onchip_setup(rl_saturn *m, unsigned cpu)
{
    onchip(m, cpu, 0xFFFFFE60u, 2, 0x0F00u);
    onchip(m, cpu, 0xFFFFFE62u, 2, 0x6061u);
    onchip(m, cpu, 0xFFFFFE64u, 2, 0x6263u);
    onchip(m, cpu, 0xFFFFFE66u, 2, 0x6465u);
    onchip(m, cpu, 0xFFFFFE68u, 2, 0x6600u);
    onchip(m, cpu, 0xFFFFFEE2u, 2, 0x0000u);
    onchip(m, cpu, 0xFFFFFEE4u, 2, 0x6869u);
    onchip(m, cpu, 0xFFFFFF0Cu, 4, 0x6Eu);
    onchip(m, cpu, 0xFFFFFFA0u, 4, 0x6Du);
    onchip(m, cpu, 0xFFFFFFA8u, 4, 0x6Cu);
    onchip(m, cpu, 0xFFFFFEE0u, 2, cpu == RL_SATURN_MASTER ? 0x0001u : 0x0000u);
}

static void vectors(rl_saturn *m, uint32_t vbr, bool master)
{
    for (uint32_t v = 0; v < 0x80u; v++) {
        uint32_t t = master && scu_vector(v) ? STUB(STUB_SCU + (v & 0x1Fu)) : STUB(STUB_DUMMY);
        rl_saturn_store(m, vbr + v * 4u, 4, t);
    }
}

uint32_t rl_saturn_boot(rl_saturn *m, const rl_saturn_image *img)
{
    static const char hw[16] = {'S', 'E', 'G', 'A', ' ', 'S', 'E', 'G', 'A', 'S', 'A', 'T', 'U', 'R', 'N', ' '};
    if (!img || !img->ip || img->ip_size < 0x100u || memcmp(img->ip, hw, sizeof hw) != 0)
        return 0;
    size_t ip_size = be32(img->ip + 0xE0u);
    if (ip_size > img->ip_size)
        ip_size = img->ip_size;
    if (ip_size > 0x8000u)
        ip_size = 0x8000u;
    uint32_t fr = be32(img->ip + 0xF0u);
    if (img->first_read_size && !in_wram(fr, img->first_read_size))
        return 0;
    uint32_t sm = be32(img->ip + 0xE8u), ss = be32(img->ip + 0xECu);
    if (!sm)
        sm = RL_SATURN_STACK_MASTER;
    if (!ss)
        ss = RL_SATURN_STACK_SLAVE;
    m->stack_slave = ss;

    vectors(m, RL_SATURN_VBR_MASTER, true);
    vectors(m, RL_SATURN_VBR_SLAVE, false);
    static const uint32_t table[][2] = {
        {FT_SETUINT, STUB_SETUINT},   {FT_GETUINT, STUB_GETUINT}, {FT_SETSINT, STUB_SETSINT},
        {FT_GETSINT, STUB_GETSINT},   {FT_SETSCUIM, STUB_SETSCUIM}, {FT_CHGSCUIM, STUB_CHGSCUIM},
        {FT_CHGSYSCK, STUB_CHGSYSCK}, {FT_TASSEM, STUB_TASSEM},   {FT_CLRSEM, STUB_CLRSEM},
        {FT_CHGUIPR, STUB_CHGUIPR},   {FT_EXECDMP, STUB_EXECDMP}, {FT_PCLRMEM, STUB_PCLRMEM},
    };
    for (size_t i = 0; i < sizeof table / sizeof table[0]; i++)
        rl_saturn_store(m, table[i][0], 4, STUB(table[i][1]));
    rl_saturn_store(m, FT_GETSYSCK, 4, m->smpc.dotsel352 ? 1u : 0u);
    rl_saturn_store(m, FT_GETSCUIM, 4, m->scu.ims);
    rl_saturn_store(m, SLAVE_ENTRY, 4, 0);

    for (size_t i = 0; i < ip_size; i++)
        rl_saturn_store(m, RL_SATURN_IP_ADDRESS + (uint32_t)i, 1, img->ip[i]);
    for (size_t i = 0; i < img->first_read_size; i++)
        rl_saturn_store(m, fr + (uint32_t)i, 1, img->first_read[i]);

    onchip_setup(m, RL_SATURN_MASTER);
    onchip_setup(m, RL_SATURN_SLAVE);
    struct rl_thread *t = m->sc[RL_SATURN_MASTER].t;
    if (t) {
        rl_ctx *c = t->ctx;
        c->vbr = RL_SATURN_VBR_MASTER;
        rl_sh_set_sr(c, 0xF0u);
        c->r15 = sm;
        c->pr = 0;
        c->gbr = 0;
    }
    return RL_SATURN_IP_ADDRESS + RL_SATURN_AIP_OFFSET;
}

uint32_t rl_saturn_slave_entry(rl_saturn *m, rl_ctx *c)
{
    c->vbr = RL_SATURN_VBR_SLAVE;
    rl_sh_set_sr(c, 0xF0u);
    c->r15 = m->stack_slave;
    c->pr = 0;
    c->nmi_edge = 0;
    return rl_saturn_load(m, SLAVE_ENTRY, 4);
}
