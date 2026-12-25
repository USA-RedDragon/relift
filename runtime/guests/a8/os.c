/**
 * @file os.c
 * @brief The HLE OS (os.h): the image, dispatch of the OS addresses, the
 * vector table routines, the NMI and IRQ dispatchers, the vertical blank,
 * the keyboard interrupt, cold and warm start with the cartridge and boot
 * sequence, and SIOV over the drive model's fast path. The order of the
 * steps and the variables they set follow the OS manual and, where the
 * manual is silent, the structure of AltirraOS (guests/a8/tools/altirraos,
 * permissive; see the README there).
 */
#include "os_int.h"

#include <stdlib.h>

#define VECTORS_800 16u
#define VECTORS_XL 22u
#define KEYTABLE 0xE600u
#define SLICE 114u
#define REPEAT_800 0x30u

/** @brief Keyboard scan code to ATASCII, unshifted, SHIFT and CONTROL (the table KEYDEF points at; $80-$85 are the manual's special codes). */
static const uint8_t keytable[192] = {
    0x6C, 0x6A, 0x3B, 0x80, 0x80, 0x6B, 0x2B, 0x2A, 0x6F, 0x80, 0x70, 0x75, 0x9B, 0x69, 0x2D, 0x3D,
    0x76, 0x80, 0x63, 0x80, 0x80, 0x62, 0x78, 0x7A, 0x34, 0x80, 0x33, 0x36, 0x1B, 0x35, 0x32, 0x31,
    0x2C, 0x20, 0x2E, 0x6E, 0x80, 0x6D, 0x2F, 0x81, 0x72, 0x80, 0x65, 0x79, 0x7F, 0x74, 0x77, 0x71,
    0x39, 0x80, 0x30, 0x37, 0x7E, 0x38, 0x3C, 0x3E, 0x66, 0x68, 0x64, 0x80, 0x82, 0x67, 0x73, 0x61,
    0x4C, 0x4A, 0x3A, 0x80, 0x80, 0x4B, 0x5C, 0x5E, 0x4F, 0x80, 0x50, 0x55, 0x9B, 0x49, 0x5F, 0x7C,
    0x56, 0x80, 0x43, 0x80, 0x80, 0x42, 0x58, 0x5A, 0x24, 0x80, 0x23, 0x26, 0x1B, 0x25, 0x22, 0x21,
    0x5B, 0x20, 0x5D, 0x4E, 0x80, 0x4D, 0x3F, 0x80, 0x52, 0x80, 0x45, 0x59, 0x9F, 0x54, 0x57, 0x51,
    0x28, 0x80, 0x29, 0x27, 0x9C, 0x40, 0x7D, 0x9D, 0x46, 0x48, 0x44, 0x80, 0x83, 0x47, 0x53, 0x41,
    0x0C, 0x0A, 0x7B, 0x80, 0x80, 0x0B, 0x1E, 0x1F, 0x0F, 0x80, 0x10, 0x15, 0x9B, 0x09, 0x1C, 0x1D,
    0x16, 0x80, 0x03, 0x80, 0x80, 0x02, 0x18, 0x1A, 0x80, 0x80, 0x85, 0x80, 0x1B, 0x80, 0xFD, 0x80,
    0x00, 0x20, 0x60, 0x0E, 0x80, 0x0D, 0x80, 0x80, 0x12, 0x80, 0x05, 0x19, 0x9E, 0x14, 0x17, 0x11,
    0x80, 0x80, 0x80, 0x80, 0xFE, 0x80, 0x7D, 0xFF, 0x06, 0x08, 0x04, 0x80, 0x84, 0x07, 0x13, 0x01,
};

static const uint8_t handler_names[RL_A8_DEV_COUNT] = {'E', 'S', 'K', 'P', 'C', 'D'};
static const uint16_t handler_tables[RL_A8_DEV_COUNT] = {RL_A8_EDITRV, RL_A8_SCRENV, RL_A8_KEYBDV,
                                                         RL_A8_PRINTV, RL_A8_CASETV, RL_A8_DISKV};

static uint16_t image_base(rl_a8_model model) { return rl_a8_model_is_xl(model) ? 0xC000u : 0xD800u; }

size_t rl_a8_os_image(rl_a8_model model, const uint8_t *font, uint8_t *out)
{
    bool xl = rl_a8_model_is_xl(model);
    size_t size = xl ? RL_A8_OS_XL_SIZE : RL_A8_OS_800_SIZE;
    uint16_t base = image_base(model);
    memset(out, 0, size);
#define AT(a) out[(uint16_t)(a) - base]
    if (font)
        memcpy(&AT(0xE000), font, 0x400);
    for (unsigned d = 0; d < RL_A8_DEV_COUNT; d++) {
        uint16_t t = handler_tables[d];
        for (unsigned f = 0; f < 6; f++) {
            uint16_t e = (uint16_t)(RL_A8_HLE_HANDLERS + 8u * d + f - 1u);
            AT(t + 2u * f) = (uint8_t)e;
            AT(t + 2u * f + 1u) = (uint8_t)(e >> 8);
        }
        uint16_t init = (uint16_t)(RL_A8_HLE_HANDLERS + 8u * d + 6u);
        AT(t + 12u) = 0x4C;
        AT(t + 13u) = (uint8_t)init;
        AT(t + 14u) = (uint8_t)(init >> 8);
    }
    unsigned n = xl ? VECTORS_XL : VECTORS_800;
    for (unsigned i = 0; i < n; i++) {
        uint16_t a = (uint16_t)(RL_A8_DISKIV + 3u * i);
        AT(a) = 0x4C;
        AT(a + 1u) = (uint8_t)a;
        AT(a + 2u) = (uint8_t)(a >> 8);
    }
    for (uint16_t a = RL_A8_HLE_NMI; a < RL_A8_HLE_HANDLERS + 8u * RL_A8_DEV_COUNT; a++)
        AT(a) = 0x60;
    for (uint16_t a = 0xD800; a < 0xE000; a++)
        AT(a) = 0x60;
    memcpy(&AT(KEYTABLE), keytable, sizeof keytable);
    AT(RL_A8_HLE_EDNAME) = 'E';
    AT(RL_A8_HLE_EDNAME + 1u) = ':';
    AT(RL_A8_HLE_EDNAME + 2u) = 0x9B;
    AT(0xFFFA) = (uint8_t)RL_A8_HLE_NMI;
    AT(0xFFFB) = (uint8_t)(RL_A8_HLE_NMI >> 8);
    AT(0xFFFC) = (uint8_t)RL_A8_HLE_RESET;
    AT(0xFFFD) = (uint8_t)(RL_A8_HLE_RESET >> 8);
    AT(0xFFFE) = (uint8_t)RL_A8_HLE_IRQ;
    AT(0xFFFF) = (uint8_t)(RL_A8_HLE_IRQ >> 8);
#undef AT
    return size;
}

void rl_a8_os_init(rl_a8_os *os, rl_a8_model model, const uint8_t *font)
{
    memset(os, 0, sizeof *os);
    os->model = model;
    os->xl = rl_a8_model_is_xl(model);
    os->dos = true;
    os->image_size = rl_a8_os_image(model, font, os->image);
}

static uint64_t os_entry(rl_ctx *c, uint8_t *mem);

/** @brief Whether pc is an address the HLE answers (the OS image showing there is checked by the caller). */
static bool hle_address(const rl_a8_os *os, uint16_t pc)
{
    unsigned n = os->xl ? VECTORS_XL : VECTORS_800;
    if (pc >= RL_A8_DISKIV && pc < RL_A8_DISKIV + 3u * n)
        return (pc - RL_A8_DISKIV) % 3u == 0;
    if (pc >= RL_A8_HLE_NMI && pc <= RL_A8_HLE_NOTOPEN)
        return true;
    if (pc >= RL_A8_HLE_HANDLERS && pc < RL_A8_HLE_HANDLERS + 8u * RL_A8_DEV_COUNT)
        return (pc & 7u) < 7u;
    static const uint16_t fp[] = {RL_A8_AFP,    RL_A8_FASC,   RL_A8_IFP,       RL_A8_FPI,    RL_A8_ZFR0,  RL_A8_ZF1,
                                  RL_A8_ZFL,    RL_A8_INTLBF, RL_A8_FSUB,      RL_A8_FADD,   RL_A8_FMUL,  RL_A8_FDIV,
                                  RL_A8_SKPSPC, RL_A8_ISDIGT, RL_A8_NORMALIZE, RL_A8_PLYEVL, RL_A8_FLD0R, RL_A8_FLD0P,
                                  RL_A8_FLD1R,  RL_A8_FLD1P,  RL_A8_FST0R,     RL_A8_FST0P,  RL_A8_FMOVE, RL_A8_EXP,
                                  RL_A8_EXP10,  RL_A8_LOG,    RL_A8_LOG10};
    for (size_t i = 0; i < sizeof fp / sizeof fp[0]; i++)
        if (fp[i] == pc)
            return true;
    return false;
}

rl_fn rl_a8_os_find(void *user, uint64_t pc)
{
    rl_a8_os *os = user;
    if (pc > 0xFFFFu || !os->h)
        return NULL;
    uint32_t off;
    if (rl_a8_code_source(os->h->m, (uint16_t)pc, &off) != RL_A8_SRC_OS)
        return NULL;
    return hle_address(os, (uint16_t)pc) ? os_entry : NULL;
}

void rl_a8_os_attach(rl_a8_os *os, rl_a8_cpu *h)
{
    os->h = h;
    rl_a8_cpu_set_hle(h, rl_a8_os_find, os);
}

int os_spend(os_run *r, uint64_t n)
{
    while (n) {
        uint64_t step = n < SLICE ? n : SLICE;
        charge(r, (int64_t)step);
        n -= step;
        if (r->c->time.budget <= 0) {
            int k = rl_sync(r->c, r->mem, r->pc);
            if (k != RL_OK)
                return k;
        }
    }
    return RL_OK;
}

int os_wait_until(os_run *r, uint64_t until)
{
    for (;;) {
        uint64_t now = rl_a8_cpu_now(r->os->h);
        if (now >= until)
            return RL_OK;
        uint64_t n = until - now;
        int k = os_spend(r, n < SLICE ? n : SLICE);
        if (k != RL_OK)
            return k;
    }
}

int os_jsr(os_run *r, uint16_t target)
{
    uint16_t ret = (uint16_t)(RL_A8_HLE_RETURN - 1u);
    push(r, (uint8_t)(ret >> 8));
    push(r, (uint8_t)ret);
    charge(r, 6);
    r->os->st.guest_calls++;
    rl_ctx *c = r->c;
    uint64_t k = rl_indirect(c, target)(c, r->mem);
    return k == RL_OK ? RL_OK : RL_PENDING;
}

uint8_t os_sio_xfer(os_run *r, uint8_t dev, uint8_t cmd, uint16_t aux, uint8_t *buf, uint16_t len, bool write, int *pend)
{
    rl_a8_os *os = r->os;
    os->st.sio++;
    uint64_t cycles = 0;
    uint8_t st = rl_a8_sio_direct(&os->h->m->sio, dev, cmd, aux, buf, len, write, &cycles);
    if (st == 0x8A)
        cycles += (uint64_t)rd(r, V_DTIMLO) * 64u * 114u;
    uint8_t critic = rd(r, Z_CRITIC);
    wr(r, Z_CRITIC, 1);
    *pend = os_wait_until(r, rl_a8_cpu_now(os->h) + cycles);
    wr(r, Z_CRITIC, critic);
    return st;
}

uint8_t os_sio(os_run *r, int *pend)
{
/// coverage: a8/os sio.dcb
    static uint8_t buf[1024];
    uint8_t dev = (uint8_t)(rd(r, V_DDEVIC) + rd(r, V_DUNIT) - 1u);
    uint8_t cmd = rd(r, V_DCOMND);
    uint8_t dir = rd(r, V_DSTATS) & 0xC0u;
    uint16_t addr = rdw(r, V_DBUFLO);
    uint16_t len = rdw(r, V_DBYTLO);
    uint16_t aux = rdw(r, V_DAUX1);
    if (len > sizeof buf)
        len = sizeof buf;
    if (!dir)
        len = 0;
    bool write = dir == 0x80u;
    for (uint16_t i = 0; write && i < len; i++)
        buf[i] = rd(r, (uint16_t)(addr + i));
    charge(r, 120);
    uint8_t st = os_sio_xfer(r, dev, cmd, aux, buf, len, write, pend);
    if (*pend != RL_OK)
        return st;
    if (dir == 0x40u && (st == ST_OK || st == 0x8F))
        for (uint16_t i = 0; i < len; i++)
            wr(r, (uint16_t)(addr + i), buf[i]);
    wr(r, V_DSTATS, st);
    wr(r, Z_STATUS, st);
    set_y(r, st);
    return st;
}

static uint8_t dskinv(os_run *r, int *pend)
{
    wr(r, V_DDEVIC, 0x31);
    wr(r, V_DTIMLO, rd(r, V_DSKTIM));
    uint8_t cmd = rd(r, V_DCOMND);
    if (cmd == 0x53) {
        wrw(r, V_DBUFLO, V_DVSTAT);
        wrw(r, V_DBYTLO, 4);
        wr(r, V_DSTATS, 0x40);
    } else {
        uint16_t sec = rdw(r, V_DAUX1);
        uint16_t n = rdw(r, V_DSCTLN);
        wrw(r, V_DBYTLO, sec < 4 ? 128u : (n ? n : 128u));
        wr(r, V_DSTATS, (cmd == 0x50 || cmd == 0x57) ? 0x80 : 0x40);
    }
    uint8_t st = os_sio(r, pend);
    if (*pend == RL_OK && cmd == 0x53 && st == ST_OK)
        wr(r, V_DSKTIM, rd(r, (uint16_t)(V_DVSTAT + 2u)));
    return st;
}

static bool editor_special(uint8_t v)
{
    return v == 0x1B || (v >= 0x1C && v <= 0x1F) || (v >= 0x7D && v <= 0x7F) || (v >= 0x9B && v <= 0x9F) ||
           v >= 0xFD;
}

int os_key(os_run *r, uint8_t *out, uint8_t *status)
{
/// coverage: a8/os handler.K.get
    rl_a8_os *os = r->os;
    for (;;) {
        if (rd(r, Z_BRKKEY) == 0) {
            wr(r, Z_BRKKEY, 0xFF);
            *status = ST_BREAK;
            return RL_OK;
        }
        uint8_t ch = rd(r, V_CH);
        if (ch == 0xFF) {
            if (os->deadline && rl_a8_cpu_now(os->h) >= os->deadline) {
                os->waited_out = true;
                return rl_pend_exit_process(r->c, 0);
            }
            int k = os_spend(r, SLICE);
            if (k != RL_OK)
                return k;
            continue;
        }
        wr(r, V_CH, 0xFF);
        charge(r, 40);
        if (ch >= 0xC0)
            continue;
        uint8_t v = os->xl ? rd(r, (uint16_t)(rdw(r, Z_KEYDEF) + ch)) : keytable[ch];
        if (v >= 0x80 && v <= 0x85) {
            if (v == 0x80)
                continue;
            if (v == 0x81) {
                wr(r, V_INVFLG, rd(r, V_INVFLG) ^ 0x80u);
                continue;
            }
            if (v == 0x82) {
                uint8_t lock = os->xl ? (rd(r, V_SHFLOK) ? 0u : 0x40u) : (uint8_t)(ch & 0xC0u);
                wr(r, V_SHFLOK, lock);
                continue;
            }
            if (v == 0x83 || v == 0x84) {
                wr(r, V_SHFLOK, ch & 0xC0u);
                continue;
            }
            *status = ST_EOF;
            return RL_OK;
        }
        if (v >= 'a' && v <= 'z') {
            uint8_t lock = rd(r, V_SHFLOK);
            if (lock & 0x40u)
                v &= 0xDFu;
            else if (lock & 0x80u)
                v &= 0x1Fu;
        }
        if (!editor_special(v))
            v ^= rd(r, V_INVFLG);
        wr(r, V_ATACHR, v);
        *out = v;
        *status = ST_OK;
        os->st.keys++;
        return RL_OK;
    }
}

static int nmi(os_run *r)
{
/// coverage: a8/os vector:0xFFFA
    uint8_t st = io_rd(r, H_NMIST);
    if (st & 0x80u) {
        r->os->st.dlis++;
        r->jump = rdw(r, V_VDSLST);
        return OS_JMP;
    }
    rl_ctx *c = r->c;
    push(r, c->a);
    push(r, c->x);
    push(r, c->y);
    io_wr(r, H_NMIST, 0);
    charge(r, 9);
    if ((st & 0x20u) && !r->os->xl) {
        r->jump = RL_A8_WARMSV;
        return OS_JMP;
    }
    r->jump = rdw(r, V_VVBLKI);
    return OS_JMP;
}

/** @brief Counts timer n (1-5) down: 0 not running, 1 expired now, 2 still running. */
static int dec_timer(os_run *r, unsigned n)
{
    uint16_t a = (uint16_t)(V_CDTMV1 + 2u * (n - 1u));
    uint16_t v = rdw(r, a);
    charge(r, 12);
    if (!v)
        return 0;
    v--;
    wrw(r, a, v);
    return v ? 2 : 1;
}

static int vbi(os_run *r)
{
/// coverage: a8/os vector:0xE45F
    rl_a8_os *os = r->os;
    rl_ctx *c = r->c;
    os->st.vbis++;
    uint8_t clk = (uint8_t)(rd(r, Z_RTCLOK + 2) + 1u);
    wr(r, Z_RTCLOK + 2, clk);
    if (!clk) {
        wr(r, Z_ATRACT, (uint8_t)(rd(r, Z_ATRACT) + 1u));
        uint8_t mid = (uint8_t)(rd(r, Z_RTCLOK + 1) + 1u);
        wr(r, Z_RTCLOK + 1, mid);
        if (!mid)
            wr(r, Z_RTCLOK, (uint8_t)(rd(r, Z_RTCLOK) + 1u));
    }
    uint8_t mask = 0xFE, shift = 0;
    if (rd(r, Z_ATRACT) & 0x80u) {
        wr(r, Z_ATRACT, 0xFE);
        mask = 0xF6;
        shift = rd(r, Z_RTCLOK + 1);
    }
    wr(r, Z_DRKMSK, mask);
    wr(r, Z_COLRSH, shift);
    io_wr(r, H_COLPF1, (uint8_t)((rd(r, V_COLOR0 + 1) ^ shift) & mask));
    charge(r, 30);
    if (dec_timer(r, 1) == 1) {
        int k = os_jsr(r, rdw(r, V_CDTMA1));
        if (k != RL_OK)
            return k;
    }
    if (rd(r, Z_CRITIC) || (r->mem[0x100u | (uint8_t)(c->s + 4u)] & 0x04u)) {
        r->jump = RL_A8_XITVBV;
        return OS_JMP;
    }
    c->fi = 0;
    io_wr(r, H_DLISTH, rd(r, V_SDLSTL + 1));
    io_wr(r, H_DLISTL, rd(r, V_SDLSTL));
    io_wr(r, H_DMACTL, rd(r, V_SDMCTL));
    io_wr(r, H_CHBASE, rd(r, V_CHBAS));
    io_wr(r, H_CHACTL, rd(r, V_CHACT));
    io_wr(r, H_PRIOR, rd(r, V_GPRIOR));
    io_wr(r, H_CONSOL, 8);
    for (int x = 8; x >= 0; x--)
        io_wr(r, (uint16_t)(H_COLPM0 + x), (uint8_t)((rd(r, (uint16_t)(V_PCOLR0 + x)) ^ shift) & mask));
    if (dec_timer(r, 2) == 1) {
        int k = os_jsr(r, rdw(r, V_CDTMA2));
        if (k != RL_OK)
            return k;
    }
    static const uint16_t flags[3] = {V_CDTMF3, V_CDTMF4, V_CDTMF5};
    for (unsigned n = 5; n >= 3; n--) {
        int t = dec_timer(r, n);
        if (t)
            wr(r, flags[n - 3], t == 1 ? 0 : 0xFF);
    }
    if (!(io_rd(r, H_SKSTAT) & 0x04u)) {
        uint8_t t = (uint8_t)(rd(r, V_SRTIMR) - 1u);
        wr(r, V_SRTIMR, t);
        if (!t) {
            wr(r, V_CH, io_rd(r, H_KBCODE));
            wr(r, V_SRTIMR, os->xl ? rd(r, V_KEYREP) : 6u);
        }
    } else {
        uint8_t d = rd(r, V_KEYDEL);
        if (d)
            wr(r, V_KEYDEL, (uint8_t)(d - 1u));
        wr(r, V_SRTIMR, 0);
    }
    if (os->xl) {
        uint8_t pa = io_rd(r, H_PORTA);
        wr(r, V_STICK0, pa & 0x0Fu);
        wr(r, V_STICK0 + 2, pa & 0x0Fu);
        wr(r, V_STICK0 + 1, pa >> 4);
        wr(r, V_STICK0 + 3, pa >> 4);
        uint8_t pt[4] = {(uint8_t)(pa >> 2 & 1u), (uint8_t)(pa >> 3 & 1u), (uint8_t)(pa >> 6 & 1u), (uint8_t)(pa >> 7)};
        for (unsigned x = 0; x < 4; x++) {
            uint8_t pot = io_rd(r, (uint16_t)(H_POT0 + x));
            wr(r, (uint16_t)(V_PADDL0 + x), pot);
            wr(r, (uint16_t)(V_PADDL0 + 4 + x), pot);
            wr(r, (uint16_t)(V_PTRIG0 + x), pt[x]);
            wr(r, (uint16_t)(V_PTRIG0 + 4 + x), pt[x]);
        }
        for (unsigned x = 0; x < 2; x++) {
            uint8_t t = io_rd(r, (uint16_t)(H_TRIG0 + x)) & 1u;
            wr(r, (uint16_t)(V_STRIG0 + x), t);
            wr(r, (uint16_t)(V_STRIG0 + 2 + x), t);
        }
    } else {
        for (unsigned x = 0; x < 8; x++)
            wr(r, (uint16_t)(V_PADDL0 + x), io_rd(r, (uint16_t)(H_POT0 + x)));
        for (unsigned x = 0; x < 4; x++)
            wr(r, (uint16_t)(V_STRIG0 + x), io_rd(r, (uint16_t)(H_TRIG0 + x)) & 1u);
        for (unsigned p = 0; p < 2; p++) {
            uint8_t v = io_rd(r, (uint16_t)(H_PORTA + p));
            wr(r, (uint16_t)(V_STICK0 + 2 * p), v & 0x0Fu);
            wr(r, (uint16_t)(V_STICK0 + 2 * p + 1), v >> 4);
            wr(r, (uint16_t)(V_PTRIG0 + 4 * p), v >> 2 & 1u);
            wr(r, (uint16_t)(V_PTRIG0 + 4 * p + 1), v >> 3 & 1u);
            wr(r, (uint16_t)(V_PTRIG0 + 4 * p + 2), v >> 6 & 1u);
            wr(r, (uint16_t)(V_PTRIG0 + 4 * p + 3), v >> 7);
        }
    }
    io_wr(r, H_POTGO, 0);
    wr(r, V_LPENH, io_rd(r, H_PENH));
    wr(r, V_LPENV, io_rd(r, H_PENV));
    charge(r, 120);
    r->jump = rdw(r, V_VVBLKD);
    return OS_JMP;
}

static int xitvbv(os_run *r)
{
/// coverage: a8/os vector:0xE462
    rl_ctx *c = r->c;
    c->y = pull(r);
    c->x = pull(r);
    c->a = pull(r);
    charge(r, 16);
    return OS_RTI;
}

static int irq_ack(os_run *r, uint8_t mask, uint16_t vec)
{
    io_wr(r, H_IRQEN, mask);
    io_wr(r, H_IRQEN, rd(r, Z_POKMSK));
    r->jump = rdw(r, vec);
    return OS_JMP;
}

static int irq_dispatch(os_run *r)
{
/// coverage: a8/os vector:0xFFFE irq.dispatch
    rl_ctx *c = r->c;
    r->os->st.irqs++;
    push(r, c->a);
    uint8_t st = io_rd(r, 0xD20E);
    charge(r, 10);
    if (!(st & 0x20u))
        return irq_ack(r, 0xDF, V_VSERIN);
    if (!(st & 0x10u))
        return irq_ack(r, 0xEF, V_VSEROR);
    if ((rd(r, Z_POKMSK) & 0x08u) && !(st & 0x08u)) {
        r->jump = rdw(r, V_VSEROC);
        return OS_JMP;
    }
    if (!(st & 0x01u))
        return irq_ack(r, 0xFE, V_VTIMR1);
    if (!(st & 0x02u))
        return irq_ack(r, 0xFD, V_VTIMR2);
    if (!(st & 0x04u))
        return irq_ack(r, 0xFB, V_VTIMR4);
    if (!(st & 0x40u))
        return irq_ack(r, 0xBF, V_VKEYBD);
    if (!(st & 0x80u))
        return irq_ack(r, 0x7F, V_BRKKY);
    if (io_rd(r, H_PACTL) & 0x80u) {
        c->a = io_rd(r, H_PORTA);
        r->jump = rdw(r, V_VPRCED);
        return OS_JMP;
    }
    if (io_rd(r, H_PBCTL) & 0x80u) {
        c->a = io_rd(r, H_PORTB);
        r->jump = rdw(r, V_VINTER);
        return OS_JMP;
    }
    uint8_t a = pull(r);
    uint8_t p = r->mem[0x100u | (uint8_t)(c->s + 1u)];
    c->a = a;
    if (p & 0x10u) {
        push(r, a);
        r->jump = rdw(r, V_VBREAK);
        return OS_JMP;
    }
    return OS_RTI;
}

static int keyboard_irq(os_run *r)
{
/// coverage: a8/os irq.keyboard
    rl_a8_os *os = r->os;
    wr(r, V_SRTIMR, os->xl ? rd(r, V_KRPDEL) : REPEAT_800);
    uint8_t code = io_rd(r, H_KBCODE);
    charge(r, 30);
    if (os->xl && (code & 0x3Fu) == 0x11u) {
        wr(r, V_HELPFG, code);
        wr(r, V_KEYDEL, 3);
        return OS_PLARTI;
    }
    if (code == rd(r, V_CH1) && rd(r, V_KEYDEL))
        return OS_PLARTI;
    if (code == 0x9F) {
        wr(r, V_SSFLAG, rd(r, V_SSFLAG) ^ 0xFFu);
        wr(r, V_KEYDEL, 3);
        return OS_PLARTI;
    }
    wr(r, V_CH, code);
    wr(r, V_CH1, code);
    wr(r, Z_ATRACT, 0);
    wr(r, V_KEYDEL, 3);
    return OS_PLARTI;
}

static int break_irq(os_run *r)
{
/// coverage: a8/os irq.break
    wr(r, Z_BRKKEY, 0);
    wr(r, V_SSFLAG, 0);
    wr(r, V_CRSINH, 0);
    charge(r, 14);
    return OS_PLARTI;
}

static bool is_ram(os_run *r, uint16_t a)
{
    uint8_t src = r->os->h->m->page[a >> RL_A8_PAGE_SHIFT].src;
    return src == RL_A8_SRC_RAM || src == RL_A8_SRC_XRAM;
}

static void hardware_reset(os_run *r)
{
    for (uint16_t a = 0; a < 0x20u; a++)
        io_wr(r, (uint16_t)(0xD000u + a), 0);
    for (uint16_t a = 0; a < 0x10u; a++)
        io_wr(r, (uint16_t)(0xD200u + a), 0);
    for (uint16_t a = 0; a < 0x10u; a++)
        if (a != 0x0Au)
            io_wr(r, (uint16_t)(0xD400u + a), 0);
    if (r->os->xl) {
        io_wr(r, H_PACTL, 0x38);
        io_wr(r, H_PORTA, 0);
        io_wr(r, H_PACTL, 0x3C);
        io_wr(r, H_PORTA, 0);
        io_wr(r, H_PBCTL, 0x3C);
        io_wr(r, H_PORTB, 0xFF);
        io_wr(r, H_PBCTL, 0x38);
        io_wr(r, H_PORTB, 0xFF);
        io_wr(r, H_PBCTL, 0x3C);
    } else {
        io_wr(r, H_PACTL, 0x38);
        io_wr(r, H_PBCTL, 0x38);
        io_wr(r, H_PORTA, 0);
        io_wr(r, H_PORTB, 0);
        io_wr(r, H_PACTL, 0x3C);
        io_wr(r, H_PBCTL, 0x3C);
        io_wr(r, H_PORTA, 0);
        io_wr(r, H_PORTB, 0);
    }
}

static uint8_t ram_top(os_run *r)
{
    unsigned top = r->os->xl ? 0xC0u : 0xD0u;
    unsigned p = 2;
    while (p < top && is_ram(r, (uint16_t)(p << 8)))
        p++;
    charge(r, (int64_t)p * 30);
    return (uint8_t)p;
}

static void handler_table(os_run *r)
{
    static const uint8_t order[5] = {RL_A8_DEV_P, RL_A8_DEV_C, RL_A8_DEV_E, RL_A8_DEV_S, RL_A8_DEV_K};
    for (unsigned i = 0; i < 5; i++) {
        wr(r, (uint16_t)(V_HATABS + 3 * i), handler_names[order[i]]);
        wrw(r, (uint16_t)(V_HATABS + 3 * i + 1), handler_tables[order[i]]);
    }
    if (r->os->dos && r->os->h->m->sio.disk[0].mounted) {
        wr(r, V_HATABS + 15, 'D');
        wrw(r, V_HATABS + 16, RL_A8_DISKV);
    }
}

static int boot_error(os_run *r) { return os_print(r, "BOOT ERROR\x9b"); }

static void copy_block(os_run *r, uint16_t from)
{
    uint16_t to = rdw(r, Z_BUFADR);
    for (unsigned i = 0; i < 128; i++)
        wr(r, (uint16_t)(to + i), rd(r, (uint16_t)(from + i)));
    wrw(r, Z_BUFADR, (uint16_t)(to + 128u));
    charge(r, 128 * 14);
}

static void boot_headers(os_run *r, uint16_t from, uint16_t init)
{
    for (unsigned i = 0; i < 4; i++)
        wr(r, (uint16_t)(V_DFLAGS + i), rd(r, (uint16_t)(from + i)));
    wrw(r, Z_BUFADR, rdw(r, V_BOOTAD));
    wrw(r, init, rdw(r, (uint16_t)(from + 4u)));
}

/** @brief Runs the boot loader at BOOTAD + 6 (JSR); *fail when it returned with C set. */
static int run_loader(os_run *r, bool *fail)
{
    uint16_t at = (uint16_t)(rdw(r, V_BOOTAD) + 6u);
    wrw(r, Z_RAMLO, at);
    int k = os_jsr(r, at);
    *fail = r->c->fc != 0;
    return k;
}

static int read_sector(os_run *r, uint16_t sector, uint8_t *st)
{
    wr(r, V_DUNIT, 1);
    wr(r, V_DCOMND, 0x52);
    wrw(r, V_DBUFLO, 0x0400);
    wrw(r, V_DAUX1, sector);
    int pend = RL_OK;
    *st = dskinv(r, &pend);
    return pend;
}

static int boot_disk(os_run *r)
{
/// coverage: a8/os start.boot.disk
    int pend = RL_OK;
    wr(r, V_DUNIT, 1);
    wr(r, V_DCOMND, 0x53);
    uint8_t st = dskinv(r, &pend);
    if (pend != RL_OK || st & 0x80u)
        return pend;
    uint16_t sector = 1;
    int k = read_sector(r, sector, &st);
    if (k != RL_OK)
        return k;
    if (st & 0x80u)
        return boot_error(r);
    boot_headers(r, 0x0400, Z_DOSINI);
    for (;;) {
        copy_block(r, 0x0400);
        uint8_t left = (uint8_t)(rd(r, V_DBSECT) - 1u);
        wr(r, V_DBSECT, left);
        if (!left)
            break;
        k = read_sector(r, ++sector, &st);
        if (k != RL_OK)
            return k;
        if (st & 0x80u)
            return boot_error(r);
    }
    bool fail;
    k = run_loader(r, &fail);
    if (k != RL_OK)
        return k;
    if (fail)
        return boot_error(r);
    k = os_jsr(r, rdw(r, Z_DOSINI));
    if (k != RL_OK)
        return k;
    wr(r, Z_BOOTQ, 1);
    return RL_OK;
}

static int read_record(os_run *r, uint8_t *st)
{
    wr(r, V_DDEVIC, 0x60);
    wr(r, V_DUNIT, 1);
    wr(r, V_DCOMND, 0x52);
    wr(r, V_DSTATS, 0x40);
    wrw(r, V_DBUFLO, V_CASBUF);
    wrw(r, V_DBYTLO, 131);
    wrw(r, V_DAUX1, 0);
    int pend = RL_OK;
    *st = os_sio(r, &pend);
    return pend;
}

static int boot_cassette(os_run *r, bool *ran)
{
/// coverage: a8/os start.boot.cassette
    uint8_t st;
    *ran = false;
    int k = read_record(r, &st);
    if (k != RL_OK)
        return k;
    if (st & 0x80u)
        return boot_error(r);
    boot_headers(r, 0x0400, Z_CASINI);
    for (;;) {
        copy_block(r, 0x0400);
        uint8_t left = (uint8_t)(rd(r, V_DBSECT) - 1u);
        wr(r, V_DBSECT, left);
        if (!left)
            break;
        k = read_record(r, &st);
        if (k != RL_OK)
            return k;
        if (st & 0x80u)
            return boot_error(r);
    }
    bool fail;
    k = run_loader(r, &fail);
    if (k != RL_OK)
        return k;
    if (fail)
        return boot_error(r);
    k = os_jsr(r, rdw(r, Z_CASINI));
    if (k != RL_OK)
        return k;
    wr(r, Z_CKEY, 0);
    wr(r, Z_BOOTQ, (uint8_t)(rd(r, Z_BOOTQ) | 2u));
    *ran = true;
    return RL_OK;
}

static bool cart_at(os_run *r, uint16_t flag)
{
    return rd(r, flag) == 0 && !is_ram(r, (uint16_t)(flag - 1u));
}

/** @brief Cold (warm false) or warm start, through the cartridge and the boot to the program; ends in a jump. */
static int start(os_run *r, bool warm)
{
    rl_a8_os *os = r->os;
    rl_ctx *c = r->c;
    c->fi = 1;
    c->fd = 0;
    c->s = 0xFF;
    if (warm && rd(r, V_COLDST))
        warm = false;
    if (warm) {
/// coverage: a8/os vector:0xE474
        os->st.warm++;
        wr(r, Z_WARMST, 0xFF);
    } else {
/// coverage: a8/os vector:0xE477 start.cold
        os->st.cold++;
        wr(r, Z_WARMST, 0);
        if (rd(r, 0xBFFC) == 0 && rd(r, 0xBFFF) != 0xFF && !is_ram(r, 0xBFFC) && (rd(r, 0xBFFD) & 0x80u)) {
            r->jump = rdw(r, 0xBFFE);
            return OS_JMP;
        }
    }
    hardware_reset(r);
    if (os->xl) {
        if (!warm) {
            if (io_rd(r, H_CONSOL) & 0x04u)
                io_wr(r, H_PORTB, 0xFD);
        } else if (!rd(r, V_BASICF)) {
            io_wr(r, H_PORTB, 0xFD);
        }
    }
    uint8_t top = ram_top(r);
    if (!warm) {
        for (uint32_t a = 8; a < (uint32_t)top << 8; a++)
            r->mem[a] = 0;
        charge(r, (int64_t)top * 256 * 6);
        wr(r, Z_TRAMSZ, top);
        wrw(r, Z_DOSVEC, RL_A8_HLE_MEMOPAD);
        wr(r, V_COLDST, 0xFF);
        if (os->xl)
            wr(r, V_BASICF, io_rd(r, H_PORTB) & 0x02u);
    } else {
        for (uint16_t a = 0x10; a < 0x80; a++)
            r->mem[a] = 0;
        for (uint16_t a = 0x0200; a < 0x03ED; a++)
            r->mem[a] = 0;
        charge(r, 0x260 * 6);
    }
    wr(r, V_RAMSIZ, top);
    wr(r, Z_RAMTOP, top);
    if (os->xl) {
        wr(r, V_PUPBT1, 0x5C);
        wr(r, V_PUPBT1 + 1, 0x93);
        wr(r, V_PUPBT1 + 2, 0x25);
        bool pal = (io_rd(r, H_PAL) & 0x0Eu) == 0;
        wr(r, Z_PALNTS, pal ? 1 : 0);
        wr(r, V_KEYREP, pal ? 5 : 6);
        wr(r, V_KRPDEL, pal ? 40 : 48);
    }
    wr(r, Z_LMARGN, 2);
    wr(r, Z_RMARGN, 39);
    static const uint16_t vec1[12] = {RL_A8_HLE_RTI,    RL_A8_HLE_PLARTI, RL_A8_HLE_PLARTI, RL_A8_HLE_PLARTI,
                                      RL_A8_HLE_KEYBD,  RL_A8_HLE_PLARTI, RL_A8_HLE_PLARTI, RL_A8_HLE_PLARTI,
                                      RL_A8_HLE_PLARTI, RL_A8_HLE_PLARTI, RL_A8_HLE_PLARTI, RL_A8_HLE_IRQDISP};
    for (unsigned i = 0; i < 12; i++)
        wrw(r, (uint16_t)(V_VDSLST + 2 * i), vec1[i]);
    wrw(r, V_VVBLKI, RL_A8_SYSVBV);
    wrw(r, V_VVBLKD, RL_A8_XITVBV);
    wrw(r, V_CDTMA1, 0);
    wrw(r, V_BRKKY, RL_A8_HLE_BREAK);
    wr(r, Z_BRKKEY, 0xFF);
    wrw(r, V_MEMTOP, (uint16_t)(top << 8));
    wrw(r, V_MEMLO, 0x0700);
    wr(r, V_DSKTIM, 0xA0);
    wrw(r, V_DSCTLN, 128);
    wr(r, V_CH, 0xFF);
    wr(r, V_CH1, 0xFF);
    wr(r, V_KEYDEL, 0);
    wr(r, V_INVFLG, 0);
    wr(r, V_SHFLOK, 0x40);
    if (os->xl)
        wrw(r, Z_KEYDEF, KEYTABLE);
    handler_table(r);
    os_cio_init(r);
    wr(r, V_SSKCTL, 3);
    io_wr(r, H_SKCTL, 3);
    wr(r, Z_POKMSK, 0xC0);
    io_wr(r, H_IRQEN, 0xC0);
    io_wr(r, H_NMIEN, 0x40);
    wr(r, Z_CKEY, !warm && !(io_rd(r, H_CONSOL) & 0x01u));
    charge(r, 600);
    c->fi = 0;
    bool cart_b = !os->xl && cart_at(r, 0x9FFC);
    bool cart_a = cart_at(r, 0xBFFC);
    wr(r, Z_TSTDAT, 0);
    wr(r, Z_TRAMSZ, 0);
    int k;
    if (cart_b) {
/// coverage: a8/os start.cart.b
        k = os_jsr(r, rdw(r, 0x9FFE));
        if (k != RL_OK)
            return k;
        wr(r, Z_TSTDAT, 1);
    }
    if (cart_a) {
/// coverage: a8/os start.cart.init
        k = os_jsr(r, rdw(r, 0xBFFE));
        if (k != RL_OK)
            return k;
        wr(r, Z_TRAMSZ, 1);
    }
    k = os_open_editor(r);
    if (k != RL_OK)
        return k;
    uint8_t clk = rd(r, Z_RTCLOK + 2);
    for (unsigned i = 0; i < 1000 && rd(r, Z_RTCLOK + 2) == clk; i++) {
        k = os_spend(r, SLICE);
        if (k != RL_OK)
            return k;
    }
    if (!warm) {
        if (rd(r, Z_CKEY)) {
            bool ran;
            k = boot_cassette(r, &ran);
            if (k != RL_OK)
                return k;
            if (ran) {
                r->jump = rdw(r, Z_DOSVEC);
                return OS_JMP;
            }
        }
    } else if (rd(r, Z_BOOTQ) & 2u) {
        k = os_jsr(r, rdw(r, Z_CASINI));
        if (k != RL_OK)
            return k;
    }
    bool boot = rd(r, Z_TRAMSZ) == 0 && rd(r, Z_TSTDAT) == 0;
    if (!boot) {
        uint8_t f = (uint8_t)((rd(r, Z_TSTDAT) ? rd(r, 0x9FFD) : 0u) | (rd(r, Z_TRAMSZ) ? rd(r, 0xBFFD) : 0u));
        boot = (f & 1u) != 0;
    }
    if (!warm && boot) {
        k = boot_disk(r);
        if (k != RL_OK)
            return k;
    } else if (warm && (rd(r, Z_BOOTQ) & 1u)) {
        k = os_jsr(r, rdw(r, Z_DOSINI));
        if (k != RL_OK)
            return k;
    }
    wr(r, V_COLDST, 0);
    if (rd(r, Z_TRAMSZ) && (rd(r, 0xBFFD) & 0x04u)) {
/// coverage: a8/os start.cart.run
        r->jump = rdw(r, 0xBFFA);
        return OS_JMP;
    }
    if (rd(r, Z_TSTDAT) && (rd(r, 0x9FFD) & 0x04u)) {
        r->jump = rdw(r, 0x9FFA);
        return OS_JMP;
    }
    r->jump = rdw(r, Z_DOSVEC);
    return OS_JMP;
}

static int reset(os_run *r)
{
/// coverage: a8/os vector:0xFFFC
    bool warm = r->os->xl && rd(r, V_PUPBT1) == 0x5C && rd(r, V_PUPBT1 + 1) == 0x93 && rd(r, V_PUPBT1 + 2) == 0x25;
    return start(r, warm);
}

static int memo_pad(os_run *r)
{
/// coverage: a8/os vector:0xE471
    r->os->idle = true;
    for (;;) {
        uint8_t ch = 0, st = ST_OK;
        int k = os_key(r, &ch, &st);
        if (k != RL_OK)
            return k;
        if (st != ST_OK)
            continue;
        char s[2] = {(char)ch, 0};
        k = os_print(r, s);
        if (k != RL_OK)
            return k;
    }
}

static int routine(os_run *r)
{
    rl_a8_os *os = r->os;
    rl_ctx *c = r->c;
    int pend = RL_OK;
    uint16_t pc = r->pc;
    if (pc >= RL_A8_HLE_HANDLERS && pc < RL_A8_HLE_HANDLERS + 8u * RL_A8_DEV_COUNT) {
        int k = os_handler(r, (pc - RL_A8_HLE_HANDLERS) >> 3, pc & 7u);
        return k == RL_OK ? OS_RTS : k;
    }
    if (pc < 0xE000u)
        return os_fp(r, pc) ? OS_RTS : rl_guest_stop_at(c, "OS routine", pc, "no floating point routine at 0x%04x", pc);
    switch (pc) {
    case RL_A8_HLE_NMI:
        return nmi(r);
    case RL_A8_HLE_IRQ:
        c->fd = 0;
        r->jump = rdw(r, V_VIMIRQ);
        return OS_JMP;
    case RL_A8_HLE_RESET:
        return reset(r);
    case RL_A8_HLE_PLARTI:
        return OS_PLARTI;
    case RL_A8_HLE_RTI:
        return OS_RTI;
    case RL_A8_HLE_KEYBD:
        return keyboard_irq(r);
    case RL_A8_HLE_BREAK:
        return break_irq(r);
    case RL_A8_HLE_IRQDISP:
        return irq_dispatch(r);
    case RL_A8_HLE_RTS:
        return OS_RTS;
    case RL_A8_HLE_MEMOPAD:
        return memo_pad(r);
    case RL_A8_HLE_NOTOPEN:
        set_y(r, ST_NOTOPEN);
        return OS_RTS;
    default:
        break;
    }
/// coverage:region a8/os kind=cases prefix=vector:
    switch (pc) {
    case RL_A8_DISKIV:
        wr(r, V_DSKTIM, 0xA0);
        wrw(r, V_DSCTLN, 128);
        charge(r, 20);
        return OS_RTS;
    case RL_A8_DSKINV:
        (void)dskinv(r, &pend);
        return pend == RL_OK ? OS_RTS : pend;
    case RL_A8_CIOV: {
        int k = os_ciov(r);
        return k == RL_OK ? OS_RTS : k;
    }
    case RL_A8_SIOV:
        (void)os_sio(r, &pend);
        return pend == RL_OK ? OS_RTS : pend;
    case RL_A8_SETVBV:
        if (c->a >= 1 && c->a <= 7) {
            uint16_t a = (uint16_t)(V_CDTMV1 + 2u * (c->a - 1u));
            wr(r, a, c->y);
            wr(r, (uint16_t)(a + 1u), c->x);
        }
        charge(r, 30);
        return OS_RTS;
    case RL_A8_SYSVBV:
        return vbi(r);
    case RL_A8_XITVBV:
        return xitvbv(r);
    case RL_A8_SIOINV:
        wr(r, V_SSKCTL, 3);
        io_wr(r, H_SKCTL, 3);
        return OS_RTS;
    case RL_A8_SENDEV:
        charge(r, 20);
        return OS_RTS;
    case RL_A8_INTINV:
        io_wr(r, H_NMIEN, 0x40);
        wr(r, Z_POKMSK, 0xC0);
        io_wr(r, H_IRQEN, 0xC0);
        return OS_RTS;
    case RL_A8_CIOINV:
        os_cio_init(r);
        return OS_RTS;
    case RL_A8_BLKBDV:
    case RL_A8_PUPDIV:
    case RL_A8_SLFTSV:
        r->jump = RL_A8_HLE_MEMOPAD;
        return OS_JMP;
    case RL_A8_WARMSV:
        return start(r, true);
    case RL_A8_COLDSV:
        return start(r, false);
    case RL_A8_RBLOKV: {
        uint8_t st;
        int k = read_record(r, &st);
        return k == RL_OK ? OS_RTS : k;
    }
    case RL_A8_CSOPIV:
        set_y(r, ST_OK);
        return OS_RTS;
    default:
        break;
    }
/// coverage:end
    (void)os;
    return rl_guest_stop_at(c, "OS routine", pc, "no high level OS routine at 0x%04x", pc);
}

static uint64_t os_entry(rl_ctx *c, uint8_t *mem)
{
    rl_a8_cpu *h = rl_a8_cpu_of(c);
    rl_a8_os *os = h->hle_user;
    os_run r = {os, c, mem, (uint16_t)c->pc, 0};
    os->st.calls++;
    int k = routine(&r);
    uint16_t next;
    switch (k) {
    case OS_JMP:
        charge(&r, 5);
        c->pc = r.jump;
        RL_MUSTTAIL return rl_indirect(c, r.jump)(c, mem);
    case OS_RTS: {
        uint8_t lo = pull(&r);
        uint8_t hi = pull(&r);
        next = (uint16_t)((lo | hi << 8) + 1u);
        charge(&r, 6);
        break;
    }
    case OS_PLARTI:
    case OS_RTI: {
        if (k == OS_PLARTI) {
            c->a = pull(&r);
            charge(&r, 4);
        }
        rl_mos6502_set_p(c, pull(&r));
        uint8_t lo = pull(&r);
        uint8_t hi = pull(&r);
        next = (uint16_t)(lo | hi << 8);
        charge(&r, 6);
        break;
    }
    default:
        return (uint64_t)k;
    }
    if (c->time.budget <= 0)
        return (uint64_t)rl_sync(c, mem, next);
    return RL_OK;
}

int rl_a8_os_boot(rl_a8_os *os)
{
    os->h->ctx->s = 0xFF;
    return rl_a8_cpu_run(os->h, RL_A8_HLE_RESET);
}
