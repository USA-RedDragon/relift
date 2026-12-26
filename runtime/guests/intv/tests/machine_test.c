/**
 * @file machine_test.c
 * @brief The Intellivision bus on synthetic data (a made-up EXEC, GROM and
 * cartridge): the decode of every window, narrow RAM, cartridge reads
 * through the initial map, Mattel page flips and their reset, Intellicart
 * bankswitching, WOM, the PSG register remap into the AY-3-8910 model, and
 * the hand controller encodings.
 */
#include "intv.h"
#include "runner.h"

#include <string.h>

static intv m;
static uint8_t mem[RL_CP1610_WINDOW];
static uint16_t cart_mem[INTV_CART_WORDS];
static uint16_t exec_rom[INTV_EXEC_WORDS];
static uint8_t grom[INTV_GROM_SIZE];
static uint16_t img_mmap[256];
static uint8_t img_perm[256];
static uint16_t img_flip[256];
static uint16_t rom5[0x1000], page0[0x1000], page1[0x1000], page4[0x1000], bank[0x10000], narrow[0x100];
static intv_cart_hunk hunks[6];
static intv_cart_image img;

typedef struct fake_stic {
    unsigned reads, writes, acks;
    uint16_t last_reg, last_value;
    bool last_alias, open;
    uint8_t intrm;
} fake_stic;

static fake_stic st;

static uint16_t f_reg_read(void *o, uint16_t reg, bool alias, uint64_t now)
{
    fake_stic *f = o;
    (void)now;
    f->reads++;
    f->last_reg = reg;
    f->last_alias = alias;
    return (uint16_t)(0x3800u | reg);
}

static void f_reg_write(void *o, uint16_t reg, uint16_t value, bool alias, uint64_t now)
{
    fake_stic *f = o;
    (void)now;
    f->writes++;
    f->last_reg = reg;
    f->last_value = value;
    f->last_alias = alias;
}

static bool f_open(void *o, uint64_t now)
{
    (void)now;
    return ((fake_stic *)o)->open;
}

static uint8_t f_intrm(void *o) { return ((fake_stic *)o)->intrm; }

static void f_ack(void *o)
{
    fake_stic *f = o;
    f->acks++;
    f->intrm = 0;
}

static uint64_t f_busrq(void *o, uint64_t now)
{
    (void)o;
    return now / 2u;
}

static void boot(void)
{
    for (unsigned i = 0; i < INTV_EXEC_WORDS; i++)
        exec_rom[i] = (uint16_t)(0x0200u | (i & 0x1FFu));
    for (unsigned i = 0; i < INTV_GROM_SIZE; i++)
        grom[i] = (uint8_t)(i * 7u);
    for (unsigned i = 0; i < 256u; i++)
        img_mmap[i] = (uint16_t)i;
    memset(img_perm, 0, sizeof img_perm);
    memset(img_flip, 0, sizeof img_flip);
    for (unsigned i = 0; i < 0x1000u; i++) {
        rom5[i] = (uint16_t)(0x5000u + i);
        page0[i] = (uint16_t)(0xA000u + i);
        page1[i] = (uint16_t)(0xB000u + i);
        page4[i] = (uint16_t)(0xC000u + i);
    }
    for (unsigned i = 0; i < 0x10000u; i++)
        bank[i] = (uint16_t)i;
    for (unsigned i = 0; i < 0x100u; i++)
        narrow[i] = 0xAB00u;
    for (unsigned p = 0x05; p <= 0x06; p++)
        img_perm[p] = INTV_CART_READ;
    for (unsigned p = 0x50; p <= 0x5F; p++)
        img_perm[p] = INTV_CART_READ;
    img_perm[0x04] = INTV_CART_READ;
    img_perm[0x10] = INTV_CART_READ;
    img_perm[0x30] = INTV_CART_READ;
    for (unsigned p = 0x40; p <= 0x47; p++)
        img_perm[p] = INTV_CART_READ;
    for (unsigned p = 0x90; p <= 0x9F; p++) {
        img_perm[p] = INTV_CART_READ;
        img_mmap[p] = (uint16_t)(0x0100u + (p - 0x90u));
    }
    img_flip[0x90] = 0x0100u | INTV_CART_PFE | INTV_CART_READ;
    img_flip[0x91] = 0x0110u | INTV_CART_PFE | INTV_CART_READ;
    img_flip[0x41] = 0x0120u | INTV_CART_PFE | INTV_CART_READ;
    img_flip[0x01] = 0x0110u | INTV_CART_PFE | INTV_CART_READ;
    for (unsigned p = 0xC0; p <= 0xCF; p++)
        img_perm[p] = INTV_CART_READ | INTV_CART_BANKSW;
    img_perm[0xD0] = INTV_CART_READ | INTV_CART_WRITE;
    img_perm[0xD1] = INTV_CART_READ | INTV_CART_WRITE | INTV_CART_NARROW;
    img_perm[0xE0] = INTV_CART_WRITE;
    img_perm[0x38] = INTV_CART_WRITE;
    img_mmap[0xE0] = 0x0200u;
    img_mmap[0x38] = 0x0201u;
    hunks[0] = (intv_cart_hunk){0x00000u, 0x10000u, bank};
    hunks[1] = (intv_cart_hunk){0x10000u, 0x1000u, page0};
    hunks[2] = (intv_cart_hunk){0x11000u, 0x1000u, page1};
    hunks[3] = (intv_cart_hunk){0x12000u, 0x1000u, page4};
    hunks[4] = (intv_cart_hunk){0x5000u, 0x1000u, rom5};
    hunks[5] = (intv_cart_hunk){0xD100u, 0x100u, narrow};
    img = (intv_cart_image){img_mmap, img_perm, img_flip, hunks, 6};
    CHECK_EQ(intv_init(&m, mem, exec_rom, INTV_EXEC_WORDS, grom, sizeof grom, &img, cart_mem, INTV_NTSC), 0);
}

static void attach(void)
{
    memset(&st, 0, sizeof st);
    st.open = true;
    intv_video v = {&st, f_reg_read, f_reg_write, f_open, f_intrm, f_ack, f_busrq};
    intv_attach_video(&m, &v);
}

static uint16_t win(uint16_t a) { return (uint16_t)(mem[2u * a] | mem[2u * a + 1u] << 8); }

TEST(init_refuses_bad_inputs)
{
    boot();
    CHECK_EQ(intv_init(&m, mem, exec_rom, INTV_EXEC_WORDS + 1u, grom, sizeof grom, &img, cart_mem, INTV_NTSC), -1);
    CHECK_EQ(intv_init(&m, mem, exec_rom, INTV_EXEC_WORDS, grom, 0x7FF, &img, cart_mem, INTV_NTSC), -1);
    CHECK_EQ(intv_init(&m, mem, exec_rom, INTV_EXEC_WORDS, NULL, sizeof grom, &img, cart_mem, INTV_NTSC), -1);
    intv_cart_hunk bad = {INTV_CART_WORDS - 1u, 2u, rom5};
    intv_cart_image b = img;
    b.hunks = &bad;
    b.hunk_count = 1;
    CHECK_EQ(intv_init(&m, mem, exec_rom, INTV_EXEC_WORDS, grom, sizeof grom, &b, cart_mem, INTV_NTSC), -1);
}

TEST(stic_window_without_and_with_video)
{
    boot();
    CHECK_EQ(intv_read(&m, 0x0021, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x003F, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_busrq(&m, 100), 0u);
    CHECK_EQ(intv_ints(&m)->request(intv_ints(&m)->opaque), 0u);
    attach();
    CHECK_EQ(intv_read(&m, 0x0021, 5), 0x3821u);
    CHECK(!st.last_alias);
    intv_write(&m, 0x0020, 0x1234, 5);
    CHECK_EQ(st.writes, 1u);
    CHECK_EQ(st.last_reg, 0x20u);
    CHECK_EQ(st.last_value, 0x1234u);
    CHECK_EQ(intv_read(&m, 0x4021, 5), 0x4021u);
    CHECK(st.last_alias);
    CHECK_EQ(st.last_reg, 0x21u);
    CHECK_EQ(intv_read(&m, 0x8001, 5), INTV_OPEN_BUS);
    CHECK_EQ(st.last_reg, 0x01u);
    intv_write(&m, 0xC005, 0x0077, 5);
    CHECK_EQ(st.last_reg, 0x05u);
    CHECK(st.last_alias);
    unsigned w = st.writes;
    intv_write(&m, 0x4040, 1, 5);
    CHECK_EQ(st.writes, w);
    CHECK_EQ(intv_busrq(&m, 100), 50u);
    st.intrm = 1;
    CHECK_EQ(intv_ints(&m)->request(intv_ints(&m)->opaque), 1u);
    intv_ints(&m)->ack(intv_ints(&m)->opaque);
    CHECK_EQ(st.acks, 1u);
    CHECK_EQ(intv_ints(&m)->request(intv_ints(&m)->opaque), 0u);
}

TEST(unmapped_and_write_only_windows_read_open_bus)
{
    boot();
    CHECK_EQ(intv_read(&m, 0x0040, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x005F, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x0080, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x00FF, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x0360, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x0400, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x0500, 0), 0x0500u);
    CHECK_EQ(intv_read(&m, 0x2000, 0), INTV_OPEN_BUS);
    CHECK_EQ(win(0x2000), INTV_OPEN_BUS);
    CHECK_EQ(intv_peek(&m, 0x0400), INTV_OPEN_BUS);
}

TEST(eight_bit_scratch_ram_keeps_the_low_byte)
{
    boot();
    intv_write(&m, 0x0100, 0x1234, 0);
    CHECK_EQ(intv_read(&m, 0x0100, 0), 0x0034u);
    intv_write(&m, 0x01EF, 0xFFFF, 0);
    CHECK_EQ(intv_read(&m, 0x01EF, 0), 0x00FFu);
    CHECK_EQ(win(0x01EF), 0x00FFu);
    CHECK_EQ(rl_cp1610_bus_read(intv_bus(&m), 0x0100, 1, 0), 0x34u);
    rl_cp1610_bus_write(intv_bus(&m), 0x0101, 1, 0xCD, 0);
    CHECK_EQ(intv_read(&m, 0x0101, 0), 0x00CDu);
}

TEST(sixteen_bit_system_ram)
{
    boot();
    intv_write(&m, 0x0200, 0xBEEF, 0);
    intv_write(&m, 0x035F, 0x1234, 0);
    CHECK_EQ(intv_read(&m, 0x0200, 0), 0xBEEFu);
    CHECK_EQ(intv_read(&m, 0x035F, 0), 0x1234u);
    CHECK_EQ(win(0x0200), 0xBEEFu);
    mem[2u * 0x0300u] = 0x55;
    mem[2u * 0x0300u + 1u] = 0xAA;
    CHECK_EQ(intv_read(&m, 0x0300, 0), 0xAA55u);
    intv_reset(&m, 0);
    CHECK_EQ(intv_read(&m, 0x0200, 0), 0xBEEFu);
}

TEST(exec_and_grom_are_the_callers_images)
{
    boot();
    CHECK_EQ(intv_read(&m, 0x1000, 0), 0x0200u);
    CHECK_EQ(intv_read(&m, 0x1FFF, 0), (uint16_t)(0x0200u | 0x1FFu));
    CHECK_EQ(win(0x1004), 0x0204u);
    intv_write(&m, 0x1000, 0, 0);
    CHECK_EQ(intv_read(&m, 0x1000, 0), 0x0200u);
    CHECK_EQ(intv_read(&m, 0x3000, 0), grom[0]);
    CHECK_EQ(intv_read(&m, 0x37FF, 0), grom[0x7FF]);
    CHECK_EQ(intv_read(&m, 0x3123, 0), grom[0x123]);
    CHECK_EQ(intv_init(&m, mem, exec_rom, 0x800, grom, sizeof grom, &img, cart_mem, INTV_NTSC), 0);
    CHECK_EQ(intv_read(&m, 0x17FF, 0), (uint16_t)(0x0200u | 0x1FFu));
    CHECK_EQ(intv_read(&m, 0x1800, 0), INTV_OPEN_BUS);
}

TEST(gram_is_eight_bit_and_mirrored)
{
    boot();
    intv_write(&m, 0x3800, 0x01AB, 0);
    CHECK_EQ(intv_read(&m, 0x3800, 0), 0x00ABu);
    CHECK_EQ(intv_read(&m, 0x3A00, 0), 0x00ABu);
    CHECK_EQ(intv_read(&m, 0x3E00, 0), 0x00ABu);
    CHECK_EQ(win(0x3C00), 0x00ABu);
    intv_write(&m, 0x3FFF, 0x0042, 0);
    CHECK_EQ(intv_read(&m, 0x39FF, 0), 0x0042u);
    intv_write(&m, 0x7801, 0x0055, 0);
    intv_write(&m, 0xB802, 0x0066, 0);
    intv_write(&m, 0xF9FF, 0x0077, 0);
    CHECK_EQ(intv_read(&m, 0x3801, 0), 0x0055u);
    CHECK_EQ(intv_read(&m, 0x3802, 0), 0x0066u);
    CHECK_EQ(intv_read(&m, 0x39FF, 0), 0x0077u);
    CHECK_EQ(intv_read(&m, 0x7801, 0), INTV_OPEN_BUS);
    attach();
    st.open = false;
    CHECK_EQ(intv_read(&m, 0x3801, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x3000, 0), INTV_OPEN_BUS);
    intv_write(&m, 0x3801, 0x0011, 0);
    st.open = true;
    CHECK_EQ(intv_read(&m, 0x3801, 0), 0x0055u);
}

TEST(cartridge_reads_through_the_initial_map)
{
    boot();
    CHECK_EQ(intv_read(&m, 0x5000, 0), 0x5000u);
    CHECK_EQ(intv_read(&m, 0x5FFF, 0), 0x5FFFu);
    CHECK_EQ(win(0x5ABC), 0x5ABCu);
    CHECK_EQ(intv_read(&m, 0x9000, 0), 0xA000u);
    CHECK_EQ(intv_read(&m, 0x9FFE, 0), 0xAFFEu);
    CHECK_EQ(intv_read(&m, 0x6000, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x4000, 0), 0x4000u);
    CHECK_EQ(intv_read(&m, 0x4800, 0), INTV_OPEN_BUS);
    CHECK_EQ(intv_read(&m, 0x1000, 0), 0x0200u);
    CHECK_EQ(intv_read(&m, 0x3000, 0), grom[0]);
    intv_write(&m, 0x5000, 0x1111, 0);
    CHECK_EQ(intv_read(&m, 0x5000, 0), 0x5000u);
}

TEST(mattel_page_flip_and_reset)
{
    boot();
    intv_write(&m, 0x9FFF, 0x9A51, 0);
    CHECK_EQ(intv_read(&m, 0x9000, 0), 0xB000u);
    CHECK_EQ(intv_read(&m, 0x9FFE, 0), 0xBFFEu);
    CHECK_EQ(win(0x9123), 0xB123u);
    intv_write(&m, 0x9FFF, 0x9A52, 0);
    CHECK_EQ(intv_read(&m, 0x9000, 0), 0xB000u);
    intv_write(&m, 0x9FFE, 0x9A50, 0);
    intv_write(&m, 0x9FFF, 0x8A50, 0);
    intv_write(&m, 0x9FFF, 0x9B50, 0);
    CHECK_EQ(intv_read(&m, 0x9000, 0), 0xB000u);
    intv_write(&m, 0x9FFF, 0x9A50, 0);
    CHECK_EQ(intv_read(&m, 0x9000, 0), 0xA000u);
    intv_write(&m, 0x9FFF, 0x9A51, 0);
    intv_reset(&m, 0);
    CHECK_EQ(intv_read(&m, 0x9000, 0), 0xA000u);
    CHECK_EQ(win(0x9000), 0xA000u);
}

TEST(page_flip_special_chapters)
{
    boot();
    intv_write(&m, 0x0FFF, 0x0A51, 0);
    CHECK_EQ(m.cart.mmap[0x01], 0x01u);
    CHECK_EQ(m.cart.perm[0x01], 0u);
    intv_write(&m, 0x4FFF, 0x4A51, 0);
    CHECK_EQ(intv_read(&m, 0x4000, 0), 0x4000u);
    CHECK_EQ(intv_read(&m, 0x47FF, 0), 0x47FFu);
    CHECK_EQ(intv_read(&m, 0x4800, 0), 0xC800u);
    CHECK_EQ(intv_read(&m, 0x4FFE, 0), 0xCFFEu);
    intv_reset(&m, 0);
    CHECK_EQ(intv_read(&m, 0x4800, 0), INTV_OPEN_BUS);
}

TEST(intellicart_bank_write)
{
    boot();
    CHECK_EQ(intv_read(&m, 0xC123, 0), 0xC123u);
    intv_write(&m, 0x004C, 0x0038, 0);
    CHECK_EQ(m.cart.mmap[0xC1], 0x39u);
    CHECK_EQ(intv_read(&m, 0xC123, 0), 0x3923u);
    cart_mem[0x3923] = 0x7777;
    intv_sync(&m);
    CHECK_EQ(intv_read(&m, 0xC123, 0), 0x7777u);
    CHECK_EQ(intv_read(&m, 0xC800, 0), 0xC800u);
    intv_write(&m, 0x005C, 0x0010, 0);
    CHECK_EQ(intv_read(&m, 0xC800, 0), 0x1000u);
    intv_write(&m, 0x0045, 0x0010, 0);
    CHECK_EQ(intv_read(&m, 0x5000, 0), 0x5000u);
    intv_write(&m, 0x004C, 0x01FF, 0);
    CHECK_EQ(m.cart.mmap[0xC0], 0xFFu);
    CHECK_EQ(m.cart.mmap[0xC1], 0x00u);
    intv_reset(&m, 0);
    CHECK_EQ(intv_read(&m, 0xC123, 0), 0xC123u);
}

TEST(cartridge_ram_wom_and_narrow)
{
    boot();
    CHECK_EQ(intv_read(&m, 0xD000, 0), 0xD000u);
    intv_write(&m, 0xD000, 0x1234, 0);
    CHECK_EQ(intv_read(&m, 0xD000, 0), 0x1234u);
    CHECK_EQ(cart_mem[0xD000], 0x1234u);
    mem[2u * 0xD001u] = 0x99;
    intv_sync(&m);
    CHECK_EQ(cart_mem[0xD001], 0xD099u);
    CHECK_EQ(intv_read(&m, 0xD100, 0), 0xAB00u);
    intv_write(&m, 0xD100, 0x1234, 0);
    CHECK_EQ(intv_read(&m, 0xD100, 0), 0xAB34u);
    intv_write(&m, 0xE010, 0x5678, 0);
    CHECK_EQ(intv_read(&m, 0xE010, 0), INTV_OPEN_BUS);
    CHECK_EQ(cart_mem[0x20010], 0x5678u);
    intv_write(&m, 0x3805, 0x0123, 0);
    CHECK_EQ(cart_mem[0x20105], 0x0123u);
    CHECK_EQ(intv_read(&m, 0x3805, 0), 0x0023u);
    intv_reset(&m, 0);
    CHECK_EQ(intv_read(&m, 0xD000, 0), 0x1234u);
}

TEST(psg_register_remap_round_trip)
{
    static const uint8_t want_mask[16] = {0xFF, 0xFF, 0xFF, 0xFF, 0x0F, 0x0F, 0x0F, 0xFF,
                                          0xFF, 0x1F, 0x0F, 0x3F, 0x3F, 0x3F};
    boot();
    for (unsigned n = 0; n < 14u; n++) {
        uint8_t v = (uint8_t)(0xC5u ^ n);
        if (n == 8u)
            v = 0x3Fu;
        intv_write(&m, (uint16_t)(0x01F0u + n), v, 0);
        CHECK_EQ(intv_read(&m, (uint16_t)(0x01F0u + n), 0), (uint16_t)(v & want_mask[n]));
        if (n < 11u)
            CHECK_EQ(m.psg.ay.s.regs[intv_psg_reg8910[n]], v);
    }
    intv_write(&m, 0x01F0, 0x0134, 0);
    intv_write(&m, 0x01F4, 0x0002, 0);
    CHECK_EQ(m.psg.ay.s.psg.freq[0], 0x234u);
    intv_write(&m, 0x01F1, 0x00CD, 0);
    intv_write(&m, 0x01F5, 0x000A, 0);
    CHECK_EQ(m.psg.ay.s.psg.freq[1], 0xACDu);
    intv_write(&m, 0x01F3, 0x0078, 0);
    intv_write(&m, 0x01F7, 0x0056, 0);
    CHECK_EQ(m.psg.ay.s.regs[11], 0x78u);
    CHECK_EQ(m.psg.ay.s.regs[12], 0x56u);
    CHECK_EQ(m.psg.ay.s.cfg.clock_num, INTV_SYS_HZ_NTSC);
    CHECK_EQ(m.psg.ay.s.cfg.clock_den, 2u);
    CHECK_EQ(intv_psg_ns(&m.psg, INTV_SYS_HZ_NTSC), 4000000000u);
}

TEST(psg_volume_envelope_select)
{
    boot();
    intv_write(&m, 0x01FB, 0x0F, 0);
    CHECK_EQ(m.psg.ay.s.regs[8], 0x0Fu);
    intv_write(&m, 0x01FC, 0x37, 0);
    CHECK_EQ(m.psg.ay.s.regs[9], 0x17u);
    CHECK_EQ(intv_read(&m, 0x01FC, 0), 0x37u);
    CHECK_EQ(m.psg.soft_env, 0u);
    intv_write(&m, 0x01FD, 0x1F, 0);
    intv_write(&m, 0x01FD, 0x2F, 0);
    CHECK_EQ(m.psg.soft_env, 2u);
    CHECK_EQ(intv_read(&m, 0x01FD, 0), 0x2Fu);
    intv_reset(&m, 0);
    CHECK_EQ(intv_read(&m, 0x01FD, 0), 0u);
    CHECK_EQ(intv_read(&m, 0x01F0, 0), 0u);
}

TEST(psg_tone_period_reaches_the_chip)
{
    boot();
    intv_write(&m, 0x01F8, 0x3E, 0);
    intv_write(&m, 0x01FB, 0x0F, 0);
    intv_write(&m, 0x01F0, 0x01, 0);
    intv_write(&m, 0x01F4, 0x00, 0);
    static rl_ay_sample s[RL_AY_BUF];
    size_t got = intv_audio_take(&m, 4000, s, RL_AY_BUF);
    CHECK(got > 100u);
    unsigned edges = 0;
    for (size_t i = 1; i < got; i++)
        if ((s[i].ch[0] != 0) != (s[i - 1].ch[0] != 0))
            edges++;
    CHECK(edges > got / 4u);
    intv_write(&m, 0x01F0, 0x40, 4000);
    got = intv_audio_take(&m, 8000, s, RL_AY_BUF);
    edges = 0;
    for (size_t i = 1; i < got; i++)
        if ((s[i].ch[0] != 0) != (s[i - 1].ch[0] != 0))
            edges++;
    CHECK(edges > 0u);
    CHECK(edges < got / 16u);
}

TEST(pal_clock)
{
    boot();
    CHECK_EQ(intv_init(&m, mem, exec_rom, INTV_EXEC_WORDS, grom, sizeof grom, &img, cart_mem, INTV_PAL), 0);
    CHECK_EQ(m.sys_hz, INTV_SYS_HZ_PAL);
    CHECK_EQ(m.psg.ay.s.cfg.clock_num, INTV_SYS_HZ_PAL);
    CHECK_EQ(intv_psg_ns(&m.psg, 1000000u), 1000000000u);
}

TEST(controller_disc_directions)
{
    static const uint8_t want[16] = {0xFB, 0xEB, 0xE9, 0xF9, 0xFD, 0xED, 0xEC, 0xFC,
                                     0xFE, 0xEE, 0xE6, 0xF6, 0xF7, 0xE7, 0xE3, 0xF3};
    intv_hand h = {INTV_DISC_NONE, 0, 0};
    CHECK_EQ(intv_hand_pins(&h), 0xFFu);
    for (int d = 0; d < 16; d++) {
        h.disc = (int8_t)d;
        CHECK_EQ(intv_hand_pins(&h), want[d]);
    }
}

TEST(controller_keypad_and_side_buttons)
{
    static const uint8_t want[12] = {0x7E, 0xBE, 0xDE, 0x7D, 0xBD, 0xDD, 0x7B, 0xBB, 0xDB, 0x77, 0xB7, 0xD7};
    intv_hand h = {INTV_DISC_NONE, 0, 0};
    for (unsigned k = 0; k < 12u; k++) {
        h.keys = (uint16_t)(1u << k);
        CHECK_EQ(intv_hand_pins(&h), want[k]);
    }
    h.keys = 0;
    h.buttons = INTV_BTN_TOP;
    CHECK_EQ(intv_hand_pins(&h), 0x5Fu);
    h.buttons = INTV_BTN_LOWER_LEFT;
    CHECK_EQ(intv_hand_pins(&h), 0x9Fu);
    h.buttons = INTV_BTN_LOWER_RIGHT;
    CHECK_EQ(intv_hand_pins(&h), 0x3Fu);
    h.buttons = INTV_BTN_TOP;
    h.disc = 4;
    CHECK_EQ(intv_hand_pins(&h), 0x5Du);
}

TEST(controllers_on_the_psg_ports)
{
    boot();
    CHECK_EQ(intv_read(&m, 0x01FE, 0), 0xFFu);
    CHECK_EQ(intv_read(&m, 0x01FF, 0), 0xFFu);
    intv_hand h[2] = {{8, (uint16_t)(1u << INTV_KEY_5), 0}, {INTV_DISC_NONE, (uint16_t)(1u << INTV_KEY_ENTER), 0}};
    intv_set_input(&m, h);
    CHECK_EQ(intv_read(&m, 0x01FF, 0), 0xBCu);
    CHECK_EQ(intv_read(&m, 0x01FE, 0), 0xD7u);
    h[1].keys = (uint16_t)(1u << INTV_KEY_1 | 1u << INTV_KEY_9);
    intv_set_input(&m, h);
    CHECK_EQ(intv_read(&m, 0x01FE, 0), (uint16_t)(0x7Eu & 0xDBu));
}
