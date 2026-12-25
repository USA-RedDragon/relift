/**
 * @file os_test.c
 * @brief The HLE OS (os.h) driven by hand-written blocks shaped as lifted
 * code (cycles charged, JSR pushing its return address and calling the
 * target through dispatch, RTS popping it): the image, cold start with a
 * synthetic cartridge (init, then run), the vertical blank (RTCLOK and the
 * shadow registers), a DLI through VDSLST, the keyboard IRQ filling CH, a
 * timer through SETVBV, SIOV and DSKINV on a synthetic disk, booting a
 * synthetic boot disk, CIO on E: and S:, and D: on a synthetic DOS 2 disk.
 */
#include "input.h"
#include "os.h"
#include "runner.h"

static rl_a8_machine m;
static rl_a8_cpu h;
static rl_a8_os os;
static uint8_t cart[0x2000];
static uint8_t disk[720 * 128];

typedef int (*body_fn)(rl_ctx *c, uint8_t *mem);

static struct {
    body_fn body;
    int init_ran, run_ran, dlis, timer, loader, dosini, dosrun;
    uint64_t init_at, run_at;
    uint8_t status;
} g;

static int sync_at(rl_ctx *c, uint8_t *mem, uint64_t next)
{
    if (c->time.budget <= 0)
        return rl_sync(c, mem, next);
    return RL_OK;
}

static int insn(rl_ctx *c, uint8_t *mem, uint32_t n, uint64_t next)
{
    c->time.budget -= n;
    return sync_at(c, mem, next);
}

/** @brief JSR target from the instruction at site: pushes site + 2, calls through dispatch, checks for a pending record. */
static int jsr(rl_ctx *c, uint8_t *mem, uint16_t target, uint16_t site)
{
    uint16_t ret = (uint16_t)(site + 2u);
    mem[0x100u | c->s] = (uint8_t)(ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)ret;
    c->s--;
    c->time.budget -= 6;
    uint64_t r = rl_indirect(c, target)(c, mem);
    return r == RL_OK ? RL_OK : RL_PENDING;
}

/** @brief RTS as a lifted block ends: pops the return address and returns to the host caller. */
static uint64_t rts(rl_ctx *c)
{
    c->s = (uint8_t)(c->s + 2u);
    c->time.budget -= 6;
    return RL_OK;
}

static uint64_t rti(rl_ctx *c, uint8_t *mem)
{
    c->s++;
    rl_mos6502_set_p(c, mem[0x100u | c->s]);
    c->s = (uint8_t)(c->s + 2u);
    c->time.budget -= 6;
    return RL_OK;
}

/** @brief An interrupt entry as the generated template: pushes ret and P (B clear), sets I, charges 7, jumps through the vector. */
static uint64_t entry(rl_ctx *c, uint8_t *mem, uint16_t vector)
{
    uint8_t p = (uint8_t)(rl_mos6502_p(c) & ~0x10u);
    mem[0x100u | c->s] = (uint8_t)(c->ret >> 8);
    c->s--;
    mem[0x100u | c->s] = (uint8_t)c->ret;
    c->s--;
    mem[0x100u | c->s] = p;
    c->s--;
    c->fi = 1;
    c->time.budget -= 7;
    uint16_t to = (uint16_t)(mem[vector] | mem[vector + 1u] << 8);
    return rl_indirect(c, to)(c, mem);
}

static uint64_t entry_irq(rl_ctx *c, uint8_t *mem) { return entry(c, mem, 0xFFFE); }
static uint64_t entry_nmi(rl_ctx *c, uint8_t *mem) { return entry(c, mem, 0xFFFA); }
static uint64_t entry_reset(rl_ctx *c, uint8_t *mem)
{
    c->s = (uint8_t)(c->s - 3u);
    c->fi = 1;
    c->time.budget -= 7;
    uint16_t to = (uint16_t)(mem[0xFFFC] | mem[0xFFFD] << 8);
    RL_MUSTTAIL return rl_indirect(c, to)(c, mem);
}

static uint64_t cart_init(rl_ctx *c, uint8_t *mem)
{
    g.init_ran = 1;
    g.init_at = (uint64_t)g.run_ran;
    mem[0x0600] = 0xA5;
    return rts(c);
}

static uint64_t cart_run(rl_ctx *c, uint8_t *mem)
{
    g.run_ran = 1;
    return g.body ? (uint64_t)g.body(c, mem) : RL_OK;
}

static uint64_t dli(rl_ctx *c, uint8_t *mem)
{
    g.dlis++;
    return rti(c, mem);
}

static uint64_t timer(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g.timer++;
    return rts(c);
}

static uint64_t boot_loader(rl_ctx *c, uint8_t *mem)
{
    g.loader++;
    mem[0x0A] = 0x30;
    mem[0x0B] = 0x07;
    c->fc = 0;
    return rts(c);
}

static uint64_t boot_init(rl_ctx *c, uint8_t *mem)
{
    (void)mem;
    g.dosini = g.loader;
    return rts(c);
}

static uint64_t boot_run(rl_ctx *c, uint8_t *mem)
{
    (void)c;
    (void)mem;
    g.dosrun = 1;
    return RL_OK;
}

static const rl_fn_entry fns[] = {
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_IRQ, 1, 0, entry_irq},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_NMI, 1, 0, entry_nmi},
    {RL_MOS6502_ENTRY + RL_MOS6502_ENTRY_RESET, 1, 0, entry_reset},
    {0x0706, 1, 0, boot_loader},
    {0x0720, 1, 0, boot_init},
    {0x0730, 1, 0, boot_run},
    {0x3000, 1, 0, dli},
    {0x3100, 1, 0, timer},
};

static rl_unit unit;

/** @brief Powers model on with the HLE OS, the cartridge when with_cart and the disk when with_disk, and binds the CPU. */
static void setup(rl_a8_model model, bool with_cart, bool with_disk)
{
    memset(&g, 0, sizeof g);
    rl_a8_os_init(&os, model, NULL);
    rl_a8_config cfg = {.model = model, .region = RL_ATARI_NTSC, .os = os.image, .os_size = os.image_size};
    CHECK(rl_a8_power_on(&m, &cfg));
    rl_a8_code code[2];
    size_t n = 0;
    if (with_cart) {
        memset(cart, 0xFF, sizeof cart);
        cart[0x1FFA] = 0x00;
        cart[0x1FFB] = 0xA0;
        cart[0x1FFC] = 0x00;
        cart[0x1FFD] = 0x04;
        cart[0x1FFE] = 0x10;
        cart[0x1FFF] = 0xA0;
        CHECK(rl_a8_insert_cart(&m, 1, cart, sizeof cart, 0));
        uint32_t off;
        uint8_t src = (uint8_t)rl_a8_code_source(&m, 0xA000, &off);
        code[n++] = (rl_a8_code){src, off, cart_run};
        src = (uint8_t)rl_a8_code_source(&m, 0xA010, &off);
        code[n++] = (rl_a8_code){src, off, cart_init};
    }
    if (with_disk)
        CHECK(rl_a8_sio_mount(&m.sio, 1, disk, sizeof disk, 128, false));
    memset(&unit, 0, sizeof unit);
    unit.abi_version = RL_ABI_VERSION;
    unit.ctx_size = sizeof(rl_ctx);
    unit.fn_count = (uint32_t)(sizeof fns / sizeof fns[0]);
    unit.fns = fns;
    unit.name = "a8-os-test";
    const rl_unit *list[] = {&unit};
    CHECK_EQ(rl_a8_cpu_init(&h, &m, list, 1, code, n), 0);
    rl_a8_os_attach(&os, &h);
}

static uint16_t rdw(const uint8_t *mem, uint16_t a) { return (uint16_t)(mem[a] | mem[a + 1u] << 8); }

/** @brief Spends n instructions of 2 cycles in the cartridge's code. */
static int spin(rl_ctx *c, uint8_t *mem, int n)
{
    for (int i = 0; i < n; i++) {
        int r = insn(c, mem, 2, 0xA020);
        if (r != RL_OK)
            return r;
    }
    return RL_OK;
}

TEST(a8_os_image_has_the_vector_table_and_hardware_vectors)
{
    static uint8_t img[RL_A8_OS_XL_SIZE];
    CHECK_EQ(rl_a8_os_image(RL_A8_800XL, NULL, img), RL_A8_OS_XL_SIZE);
    CHECK_EQ(img[RL_A8_CIOV - 0xC000], 0x4C);
    CHECK_EQ(img[RL_A8_CIOV + 1 - 0xC000], 0x56);
    CHECK_EQ(img[RL_A8_CIOV + 2 - 0xC000], 0xE4);
    CHECK_EQ(img[0xFFFC - 0xC000] | img[0xFFFD - 0xC000] << 8, RL_A8_HLE_RESET);
    CHECK_EQ(img[0xFFFA - 0xC000] | img[0xFFFB - 0xC000] << 8, RL_A8_HLE_NMI);
    CHECK_EQ(img[RL_A8_EDITRV + 6 - 0xC000] | img[RL_A8_EDITRV + 7 - 0xC000] << 8,
             RL_A8_HLE_HANDLERS + 8 * RL_A8_DEV_E + 3 - 1);
    static uint8_t img8[RL_A8_OS_XL_SIZE];
    CHECK_EQ(rl_a8_os_image(RL_A8_800, NULL, img8), RL_A8_OS_800_SIZE);
    CHECK_EQ(img8[RL_A8_SIOV - 0xD800], 0x4C);
    CHECK_EQ(img8[RL_A8_PUPDIV - 0xD800], 0x00);
}

static int body_vbi(rl_ctx *c, uint8_t *mem)
{
    mem[0x02C6] = 0x84;
    return spin(c, mem, 20000);
}

TEST(a8_os_cold_start_runs_the_cartridge_and_the_vbi_keeps_the_shadows)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_vbi;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    uint8_t *mem = h.win;
    CHECK(g.init_ran && g.run_ran);
    CHECK_EQ(g.init_at, 0);
    CHECK_EQ(mem[0x0600], 0xA5);
    CHECK_EQ(os.st.cold, 1);
    CHECK_EQ(mem[0x08], 0);
    CHECK_EQ(mem[0x06], 1);
    CHECK_EQ(mem[0x0244], 0);
    CHECK_EQ(mem[0x6A], 0xA0);
    CHECK_EQ(rdw(mem, 0x02E5) < 0xA000, 1);
    CHECK_EQ(rdw(mem, 0x02E7), 0x0700);
    CHECK(os.st.vbis >= 2);
    CHECK_EQ(mem[0x14], (uint8_t)os.st.vbis);
    CHECK_EQ(m.antic.s.dmactl, 0x22);
    CHECK_EQ(m.gtia.s.colpf[2], 0x84);
    CHECK_EQ(m.antic.s.chbase, 0xE0);
    CHECK_EQ(mem[0x0278], 0x0F);
    CHECK_EQ(mem[0x0284], 1);
    printf("    %llu VBIs, %llu OS calls\n", (unsigned long long)os.st.vbis, (unsigned long long)os.st.calls);
    rl_a8_cpu_free(&h);
}

TEST(a8_os_800_cold_start_runs_the_cartridge)
{
    setup(RL_A8_800, true, false);
    g.body = body_vbi;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK(g.init_ran && g.run_ran);
    CHECK(os.st.vbis >= 2);
    CHECK_EQ(h.win[0x6A], 0xA0);
    CHECK_EQ(m.gtia.s.colpf[2], 0x84);
    rl_a8_cpu_free(&h);
}

static int body_dli(rl_ctx *c, uint8_t *mem)
{
    mem[0x0200] = 0x00;
    mem[0x0201] = 0x30;
    uint16_t dl = rdw(mem, 0x0230);
    mem[dl + 8u] |= 0x80u;
    rl_io_write(c, mem, 0xD40E, 1, 0xC0);
    return spin(c, mem, 20000);
}

TEST(a8_os_nmi_dispatches_a_dli_through_vdslst)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_dli;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK(g.dlis >= 2);
    CHECK(os.st.vbis >= 2);
    CHECK_EQ(os.st.dlis, (uint64_t)g.dlis);
    rl_a8_cpu_free(&h);
}

static int body_timer(rl_ctx *c, uint8_t *mem)
{
    c->a = 1;
    c->x = 0;
    c->y = 3;
    mem[0x0226] = 0x00;
    mem[0x0227] = 0x31;
    int r = jsr(c, mem, RL_A8_SETVBV, 0xA030);
    if (r != RL_OK)
        return r;
    c->a = 3;
    c->x = 0;
    c->y = 2;
    r = jsr(c, mem, RL_A8_SETVBV, 0xA033);
    if (r != RL_OK)
        return r;
    mem[0x022A] = 0xFF;
    return spin(c, mem, 100000);
}

TEST(a8_os_setvbv_timers_call_cdtma1_and_clear_cdtmf3)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_timer;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.timer, 1);
    CHECK_EQ(h.win[0x022A], 0);
    CHECK_EQ(rdw(h.win, 0x0218), 0);
    rl_a8_cpu_free(&h);
}

static int body_key(rl_ctx *c, uint8_t *mem)
{
    rl_a8_key(&m, rl_a8_cpu_now(&h), 0x3F, true);
    rl_a8_cpu_changed(&h);
    int r = spin(c, mem, 20000);
    rl_a8_key(&m, rl_a8_cpu_now(&h), 0x3F, false);
    rl_a8_cpu_changed(&h);
    if (r != RL_OK)
        return r;
    g.status = mem[0x02FC];
    return RL_OK;
}

TEST(a8_os_keyboard_irq_puts_the_key_code_in_ch)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_key;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.status, 0x3F);
    CHECK(os.st.irqs >= 1);
    CHECK_EQ(h.win[0x4D], 0);
    rl_a8_cpu_free(&h);
}

static int body_siov(rl_ctx *c, uint8_t *mem)
{
    mem[0x0300] = 0x31;
    mem[0x0301] = 1;
    mem[0x0302] = 0x52;
    mem[0x0303] = 0x40;
    mem[0x0304] = 0x00;
    mem[0x0305] = 0x06;
    mem[0x0306] = 7;
    mem[0x0308] = 128;
    mem[0x0309] = 0;
    mem[0x030A] = 1;
    mem[0x030B] = 0;
    uint64_t t0 = rl_a8_cpu_now(&h);
    int r = jsr(c, mem, RL_A8_SIOV, 0xA040);
    if (r != RL_OK)
        return r;
    g.status = c->y;
    g.timer = (int)((rl_a8_cpu_now(&h) - t0) / 114u);
    if (c->fn)
        g.status = 0xEE;
    mem[0x0301] = 1;
    mem[0x0302] = 0x52;
    mem[0x0304] = 0x00;
    mem[0x0305] = 0x07;
    mem[0x030A] = 2;
    r = jsr(c, mem, RL_A8_DSKINV, 0xA043);
    if (r != RL_OK)
        return r;
    g.dosini = c->y;
    mem[0x030A] = 0xD0;
    mem[0x030B] = 0x07;
    r = jsr(c, mem, RL_A8_DSKINV, 0xA046);
    if (r != RL_OK)
        return r;
    g.dosrun = c->y | (c->fn << 8);
    return RL_OK;
}

TEST(a8_os_siov_and_dskinv_read_sectors_of_a_synthetic_disk)
{
    memset(disk, 0, sizeof disk);
    for (unsigned i = 0; i < 128; i++) {
        disk[i] = (uint8_t)(i ^ 0x5A);
        disk[128 + i] = (uint8_t)(255 - i);
    }
    setup(RL_A8_800XL, true, true);
    g.body = body_siov;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.status, 1);
    CHECK_EQ(h.win[0x0303], 0x8B);
    for (unsigned i = 0; i < 128; i++) {
        CHECK_EQ(h.win[0x0600 + i], (uint8_t)(i ^ 0x5A));
        CHECK_EQ(h.win[0x0700 + i], (uint8_t)(255 - i));
    }
    CHECK(g.timer > 800 && g.timer < 1600);
    CHECK_EQ(g.dosini, 1);
    CHECK_EQ(g.dosrun, 0x18B);
    printf("    one sector read took %d scan lines\n", g.timer);
    rl_a8_cpu_free(&h);
}

TEST(a8_os_cold_start_boots_a_synthetic_boot_disk)
{
    memset(disk, 0, sizeof disk);
    disk[0] = 0x00;
    disk[1] = 2;
    disk[2] = 0x00;
    disk[3] = 0x07;
    disk[4] = 0x20;
    disk[5] = 0x07;
    disk[128 + 5] = 0x77;
    os.deadline = 0;
    setup(RL_A8_800XL, false, true);
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.loader, 1);
    CHECK_EQ(g.dosini, 1);
    CHECK_EQ(g.dosrun, 1);
    CHECK_EQ(h.win[0x0700 + 133], 0x77);
    CHECK_EQ(h.win[0x09], 1);
    CHECK_EQ(rdw(h.win, 0x0C), 0x0720);
    CHECK_EQ(h.win[0x0241], 0);
    rl_a8_cpu_free(&h);
}

TEST(a8_os_with_nothing_to_run_reaches_the_memo_pad)
{
    setup(RL_A8_800XL, false, false);
    os.deadline = 300000;
    CHECK_EQ(rl_a8_os_boot(&os), RL_PENDING);
    CHECK(os.idle);
    CHECK(os.waited_out);
    CHECK_EQ(h.win[0x0340], 6);
    rl_a8_cpu_free(&h);
}

static void put_name(uint8_t *mem, uint16_t at, const char *s)
{
    while (*s)
        mem[at++] = (uint8_t)*s++;
    mem[at] = 0x9B;
}

static int cio(rl_ctx *c, uint8_t *mem, uint8_t iocb, uint8_t cmd, uint16_t buf, uint16_t len, uint8_t aux1,
               uint8_t aux2)
{
    uint16_t b = (uint16_t)(0x0340u + 16u * iocb);
    mem[b + 2u] = cmd;
    mem[b + 4u] = (uint8_t)buf;
    mem[b + 5u] = (uint8_t)(buf >> 8);
    mem[b + 8u] = (uint8_t)len;
    mem[b + 9u] = (uint8_t)(len >> 8);
    if (cmd == 3 || cmd >= 14) {
        mem[b + 10u] = aux1;
        mem[b + 11u] = aux2;
    }
    c->x = (uint8_t)(16u * iocb);
    int r = jsr(c, mem, RL_A8_CIOV, 0xA050);
    if (r != RL_OK)
        return -1;
    return c->y | (c->fn ? 0x100 : 0);
}

static int body_editor(rl_ctx *c, uint8_t *mem)
{
    put_name(mem, 0x0600, "HELLO");
    int y = cio(c, mem, 0, 9, 0x0600, 6, 0, 0);
    g.status = (uint8_t)y;
    put_name(mem, 0x0610, "S:");
    g.timer = cio(c, mem, 6, 3, 0x0610, 0, 0x1C, 7);
    uint16_t scr = rdw(mem, 0x58);
    mem[0x02FB] = 3;
    mem[0x54] = 10;
    mem[0x55] = 5;
    mem[0x56] = 0;
    mem[0x5A] = 10;
    mem[0x5B] = 0;
    mem[0x5C] = 0;
    g.dosini = cio(c, mem, 6, 17, 0x0610, 0, 0x0C, 0);
    g.dosrun = mem[scr + 10u * 40u + 0u] | mem[scr + 10u * 40u + 1u] << 8;
    g.loader = cio(c, mem, 6, 12, 0, 0, 0, 0);
    return RL_OK;
}

TEST(a8_os_cio_put_record_on_e_and_drawto_on_s)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_editor;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.status, 1);
    CHECK_EQ(h.win[0x02BF], 4);
    CHECK_EQ(g.timer, 1);
    CHECK_EQ(h.win[0x57], 7);
    CHECK_EQ(g.dosini, 1);
    CHECK_EQ(g.dosrun, 0xF0FF);
    CHECK_EQ(g.loader, 1);
    rl_a8_cpu_free(&h);
}

static int body_e_only(rl_ctx *c, uint8_t *mem)
{
    put_name(mem, 0x0600, "HELLO");
    g.status = (uint8_t)cio(c, mem, 0, 9, 0x0600, 6, 0, 0);
    return RL_OK;
}

TEST(a8_os_cio_put_record_writes_screen_memory)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_e_only;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.status, 1);
    uint16_t scr = rdw(h.win, 0x58);
    static const uint8_t want[5] = {0x28, 0x25, 0x2C, 0x2C, 0x2F};
    for (unsigned i = 0; i < 5; i++)
        CHECK_EQ(h.win[scr + 2 + i], want[i]);
    CHECK_EQ(h.win[0x54], 1);
    CHECK_EQ(h.win[0x55], 2);
    uint16_t dl = rdw(h.win, 0x0230);
    CHECK_EQ(h.win[dl + 3], 0x42);
    CHECK_EQ(rdw(h.win, dl + 4), scr);
    rl_a8_cpu_free(&h);
}

/** @brief A DOS 2 disk: VTOC, one directory entry HELLO.TXT in sector 4 holding "HI THERE" and EOL. */
static void dos2_disk(void)
{
    memset(disk, 0, sizeof disk);
    uint8_t *v = disk + 359 * 128;
    v[0] = 2;
    v[1] = 707 & 0xFF;
    v[2] = 707 >> 8;
    unsigned free_count = 0;
    for (unsigned s = 0; s < 720; s++) {
        bool used = s < 5 || (s >= 359 && s <= 368);
        if (!used) {
            v[10 + s / 8] |= (uint8_t)(0x80u >> (s % 8));
            free_count++;
        }
    }
    v[3] = (uint8_t)free_count;
    v[4] = (uint8_t)(free_count >> 8);
    uint8_t *e = disk + 360 * 128;
    e[0] = 0x42;
    e[1] = 1;
    e[3] = 4;
    memcpy(e + 5, "HELLO   TXT", 11);
    uint8_t *d = disk + 3 * 128;
    memcpy(d, "HI THERE\x9b", 9);
    d[125] = 0;
    d[126] = 0;
    d[127] = 9;
}

static char lines[4][24];

static int body_dos(rl_ctx *c, uint8_t *mem)
{
    put_name(mem, 0x0600, "D:HELLO.TXT");
    int y = cio(c, mem, 1, 3, 0x0600, 0, 4, 0);
    if (y != 1)
        return (g.status = (uint8_t)y, RL_OK);
    y = cio(c, mem, 1, 5, 0x0680, 64, 0, 0);
    memcpy(lines[0], mem + 0x0680, 9);
    g.timer = y;
    y = cio(c, mem, 1, 5, 0x0680, 64, 0, 0);
    g.dosini = y;
    cio(c, mem, 1, 12, 0, 0, 0, 0);
    put_name(mem, 0x0600, "D:NEW.DAT");
    y = cio(c, mem, 2, 3, 0x0600, 0, 8, 0);
    memcpy(mem + 0x0700, "ABC", 3);
    y |= cio(c, mem, 2, 11, 0x0700, 3, 0, 0) << 9;
    y |= cio(c, mem, 2, 12, 0, 0, 0, 0) << 18;
    g.dosrun = y;
    y = cio(c, mem, 2, 3, 0x0600, 0, 4, 0);
    y = cio(c, mem, 2, 7, 0x0710, 8, 0, 0);
    memcpy(lines[1], mem + 0x0710, 3);
    g.loader = y | (mem[0x0340 + 32 + 8] << 16);
    cio(c, mem, 2, 12, 0, 0, 0, 0);
    put_name(mem, 0x0600, "D:*.*");
    cio(c, mem, 3, 3, 0x0600, 0, 6, 0);
    cio(c, mem, 3, 5, 0x0780, 40, 0, 0);
    memcpy(lines[2], mem + 0x0780, 18);
    cio(c, mem, 3, 5, 0x0780, 40, 0, 0);
    memcpy(lines[3], mem + 0x0780, 18);
    g.status = 1;
    return RL_OK;
}

TEST(a8_os_d_handler_reads_writes_and_lists_a_dos2_disk)
{
    dos2_disk();
    setup(RL_A8_800XL, true, true);
    g.body = body_dos;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(g.status, 1);
    CHECK_EQ(g.timer, 1);
    CHECK_EQ(memcmp(lines[0], "HI THERE\x9b", 9), 0);
    CHECK_EQ(g.dosini, 0x188);
    CHECK_EQ(g.dosrun, 1 | 1 << 9 | 1 << 18);
    CHECK_EQ(memcmp(lines[1], "ABC", 3), 0);
    CHECK_EQ(g.loader, 0x188 | 3 << 16);
    CHECK_EQ(memcmp(lines[2], "  HELLO   TXT 001\x9b", 18), 0);
    CHECK_EQ(memcmp(lines[3], "  NEW     DAT 001\x9b", 18), 0);
    CHECK_EQ(memcmp(disk + 360 * 128 + 16 + 5, "NEW     DAT", 11), 0);
    rl_a8_cpu_free(&h);
}

static char fp_text[8][24];
static uint8_t fp_c[8];

static int fp_call(rl_ctx *c, uint8_t *mem, uint16_t at) { return jsr(c, mem, at, 0xA060); }

/** @brief Parses s into FR0 with AFP. */
static int fp_parse(rl_ctx *c, uint8_t *mem, const char *s)
{
    put_name(mem, 0x0600, s);
    mem[0xF3] = 0x00;
    mem[0xF4] = 0x06;
    mem[0xF2] = 0;
    return fp_call(c, mem, RL_A8_AFP);
}

/** @brief FR0 as FASC text into fp_text[i]. */
static int fp_text_of(rl_ctx *c, uint8_t *mem, int i)
{
    int r = fp_call(c, mem, RL_A8_FASC);
    if (r != RL_OK)
        return r;
    uint16_t a = rdw(mem, 0xF3);
    for (unsigned n = 0; n < 23; n++) {
        fp_text[i][n] = (char)(mem[a + n] & 0x7F);
        if (mem[a + n] & 0x80) {
            fp_text[i][n + 1] = 0;
            break;
        }
    }
    return RL_OK;
}

static int fp_binary(rl_ctx *c, uint8_t *mem, const char *a, const char *b, uint16_t op, int i)
{
    int r = fp_parse(c, mem, b);
    r = r ? r : fp_call(c, mem, RL_A8_FMOVE);
    r = r ? r : fp_parse(c, mem, a);
    r = r ? r : fp_call(c, mem, op);
    fp_c[i] = c->fc;
    return r ? r : fp_text_of(c, mem, i);
}

static int body_fp(rl_ctx *c, uint8_t *mem)
{
    int r = fp_parse(c, mem, "123.456");
    r = r ? r : fp_text_of(c, mem, 0);
    r = r ? r : fp_binary(c, mem, "1", "3", RL_A8_FDIV, 1);
    r = r ? r : fp_binary(c, mem, "1.5", "2.25", RL_A8_FADD, 2);
    r = r ? r : fp_binary(c, mem, "12345", "-0.001", RL_A8_FMUL, 3);
    r = r ? r : fp_binary(c, mem, "1E97", "1E10", RL_A8_FMUL, 4);
    r = r ? r : fp_binary(c, mem, "10", "10.5", RL_A8_FSUB, 5);
    if (r)
        return r;
    mem[0xD4] = 0x39;
    mem[0xD5] = 0x30;
    r = fp_call(c, mem, RL_A8_IFP);
    r = r ? r : fp_text_of(c, mem, 6);
    r = r ? r : fp_parse(c, mem, "1E-5");
    r = r ? r : fp_text_of(c, mem, 7);
    return r;
}

TEST(a8_os_fp_package_afp_fasc_and_arithmetic)
{
    setup(RL_A8_800XL, true, false);
    g.body = body_fp;
    CHECK_EQ(rl_a8_os_boot(&os), RL_OK);
    CHECK_EQ(strcmp(fp_text[0], "123.456"), 0);
    CHECK_EQ(strcmp(fp_text[1], ".3333333333") == 0 || strcmp(fp_text[1], "0.3333333333") == 0, 1);
    CHECK_EQ(strcmp(fp_text[2], "3.75"), 0);
    CHECK_EQ(strcmp(fp_text[3], "-12.345"), 0);
    CHECK_EQ(fp_c[4], 1);
    CHECK_EQ(strcmp(fp_text[5], "-0.5") == 0 || strcmp(fp_text[5], "-.5") == 0, 1);
    CHECK_EQ(strcmp(fp_text[6], "12345"), 0);
    CHECK_EQ(strcmp(fp_text[7], "1E-05"), 0);
    for (int i = 0; i < 8; i++)
        printf("    fp %d: %s\n", i, fp_text[i]);
    rl_a8_cpu_free(&h);
}
