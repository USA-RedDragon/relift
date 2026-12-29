/** @file wifi.c
 * @brief Original DS wireless hardware with no receiving station or host transport.
 * Register layout, power, timers and IRQ edge: https://problemkaputt.de/gbatek-ds-wireless-communications.htm
 * coverage: nds/registers arm7:0x04800000 arm7:0x04804000 arm7:0x04808000
 */
#include "nds_int.h"

#include <string.h>

enum {
    W_MODE = 0x004, W_IF = 0x010, W_IE = 0x012, W_POWER_US = 0x036,
    W_POWER_STATE = 0x03C, W_POWER_FORCE = 0x040, W_RANDOM = 0x044,
    W_RX_BEGIN = 0x050, W_RX_END = 0x052, W_RX_ADDR = 0x058, W_RX_COUNT = 0x05C,
    W_RX_DATA = 0x060, W_RX_GAP = 0x062, W_RX_DISP = 0x064,
    W_TX_ADDR = 0x068, W_TX_COUNT = 0x06C, W_TX_DATA = 0x070,
    W_TX_GAP = 0x074, W_TX_DISP = 0x076, W_LISTEN = 0x088,
    W_BEACON_INT = 0x08C, W_LISTEN_INT = 0x08E,
    W_TX_CMD = 0x090, W_TX_RESET = 0x0AC, W_TX_SET = 0x0AE, W_TX_REQ = 0x0B0,
    W_TX_BUSY = 0x0B6, W_TX_STATUS = 0x0B8,
    W_COUNT_CTL = 0x0E8, W_COMPARE_CTL = 0x0EA, W_CMD_CTL = 0x0EE,
    W_COMPARE = 0x0F0, W_COUNT = 0x0F8, W_CONTENT_FREE = 0x10C,
    W_PRE_BEACON = 0x110, W_CMD_COUNT = 0x118, W_BEACON_COUNT = 0x11C,
    W_POST_BEACON = 0x134, W_BB_CTL = 0x158, W_BB_WRITE = 0x15A, W_BB_READ = 0x15C,
    W_RF_PINS = 0x19C, W_RF_STATUS = 0x214, W_IF_SET = 0x21C, W_RAM_DISABLE = 0x220,
    US_PER_S = 1000000,
};

typedef struct wifi_reg {
    uint16_t bits, reset;
    bool exists;
} wifi_reg;

#define W(bits_, reset_) {(bits_), (reset_), true}
static const wifi_reg regs[0x2F8 / 2] = {
    [0x000 / 2] = W(0, 0x1440), [W_MODE / 2] = W(0x1FFF, 0),
    [0x006 / 2] = W(0x007F, 0), [0x008 / 2] = W(0xFFFF, 0), [0x00A / 2] = W(0xFFFF, 0),
    [W_IF / 2] = W(0, 0), [W_IE / 2] = W(0xFFFF, 0),
    [0x018 / 2] = W(0xFFFF, 0), [0x01A / 2] = W(0xFFFF, 0), [0x01C / 2] = W(0xFFFF, 0),
    [0x020 / 2] = W(0xFFFF, 0), [0x022 / 2] = W(0xFFFF, 0), [0x024 / 2] = W(0xFFFF, 0),
    [0x028 / 2] = W(0x000F, 0), [0x02A / 2] = W(0x07FF, 0), [0x02C / 2] = W(0xFFFF, 0x0707),
    [0x02E / 2] = W(1, 0), [0x030 / 2] = W(0xFF0E, 0), [0x032 / 2] = W(0xFFFF, 0), [0x034 / 2] = W(0, 0),
    [W_POWER_US / 2] = W(3, 1), [0x038 / 2] = W(7, 3),
    [W_POWER_STATE / 2] = W(0, 0x0200), [W_POWER_FORCE / 2] = W(0x8001, 0),
    [0x048 / 2] = W(3, 0), [W_RX_BEGIN / 2] = W(0xFFFF, 0x4000), [W_RX_END / 2] = W(0xFFFF, 0x4800),
    [0x054 / 2] = W(0, 0), [0x056 / 2] = W(0x0FFF, 0), [W_RX_ADDR / 2] = W(0x1FFE, 0),
    [0x05A / 2] = W(0x0FFF, 0), [W_RX_COUNT / 2] = W(0x0FFF, 0), [W_RX_DATA / 2] = W(0, 0),
    [W_RX_GAP / 2] = W(0x1FFE, 0), [W_RX_DISP / 2] = W(0x0FFF, 0),
    [W_TX_ADDR / 2] = W(0x1FFE, 0), [W_TX_COUNT / 2] = W(0x0FFF, 0),
    [W_TX_GAP / 2] = W(0x1FFE, 0), [W_TX_DISP / 2] = W(0x0FFF, 0),
    [0x080 / 2] = W(0xFFFF, 0), [0x084 / 2] = W(0x00FF, 0), [W_LISTEN / 2] = W(0x00FF, 0),
    [W_BEACON_INT / 2] = W(0x03FF, 0x0064), [W_LISTEN_INT / 2] = W(0x00FF, 0),
    [W_TX_CMD / 2] = W(0xFFFF, 0), [0x094 / 2] = W(0xFFFF, 0), [0x098 / 2] = W(0, 0),
    [0x09C / 2] = W(0xFFFF, 0x0050), [0x0A0 / 2] = W(0xFFFF, 0), [0x0A4 / 2] = W(0xFFFF, 0),
    [0x0A8 / 2] = W(0xFFFF, 0), [W_TX_REQ / 2] = W(0, 0x10), [W_TX_BUSY / 2] = W(0, 0),
    [W_TX_STATUS / 2] = W(0, 0), [0x0BC / 2] = W(3, 1),
    [0x0C0 / 2] = W(0xFFFF, 0), [0x0C4 / 2] = W(0xFFFF, 0), [0x0D0 / 2] = W(0x1FFF, 0x0401),
    [0x0D4 / 2] = W(3, 1), [0x0D8 / 2] = W(0x0FFF, 4), [0x0DA / 2] = W(0xFFFF, 0x0602),
    [0x0E0 / 2] = W(0x000F, 8), [W_COUNT_CTL / 2] = W(1, 0), [W_COMPARE_CTL / 2] = W(1, 0),
    [0x0EC / 2] = W(0x3F1F, 0x3F03), [W_CMD_CTL / 2] = W(1, 1),
    [W_CONTENT_FREE / 2] = W(0xFFFF, 0), [W_PRE_BEACON / 2] = W(0xFFFF, 0),
    [W_CMD_COUNT / 2] = W(0xFFFF, 0), [W_BEACON_COUNT / 2] = W(0xFFFF, 0),
    [0x120 / 2] = W(0x81FF, 0x0048), [0x122 / 2] = W(0xFFFF, 0x4840), [0x124 / 2] = W(0xFFFF, 0),
    [0x128 / 2] = W(0xFFFF, 0), [0x130 / 2] = W(0x0FFF, 0x0142), [0x132 / 2] = W(0x8FFF, 0x8064),
    [W_POST_BEACON / 2] = W(0xFFFF, 0xFFFF), [0x140 / 2] = W(0xFFFF, 0), [0x142 / 2] = W(0xFFFF, 0x2443),
    [0x144 / 2] = W(0x00FF, 0x0042), [0x146 / 2] = W(0x00FF, 0x0016), [0x148 / 2] = W(0x00FF, 0x0016),
    [0x14A / 2] = W(0x00FF, 0x0016), [0x14C / 2] = W(0xFFFF, 0x162C), [0x150 / 2] = W(0xFF3F, 0x0204),
    [0x154 / 2] = W(0x7A7F, 0x0058), [W_BB_WRITE / 2] = W(0x00FF, 0), [W_BB_READ / 2] = W(0, 0xB5),
    [0x15E / 2] = W(0, 0), [0x160 / 2] = W(0x4100, 0x0100), [0x168 / 2] = W(0x800F, 0x800D),
    [0x17C / 2] = W(0xFFFF, 0x0800), [0x17E / 2] = W(0xFFFF, 0xC008), [0x180 / 2] = W(0, 0),
    [0x184 / 2] = W(0x413F, 0x0018), [W_RF_PINS / 2] = W(0, 4), [0x1A0 / 2] = W(0x0933, 0),
    [0x1A2 / 2] = W(3, 1), [0x1A4 / 2] = W(0xFFFF, 0), [0x1A8 / 2] = W(0, 0),
    [0x1AA / 2] = W(0xFFFF, 0), [0x1AC / 2] = W(0, 0), [0x1AE / 2] = W(0xFFFF, 0),
    [0x1C0 / 2] = W(0x00FF, 0), [0x1C4 / 2] = W(0, 0), [0x210 / 2] = W(0, 0),
    [W_RF_STATUS / 2] = W(0, 9), [W_RAM_DISABLE / 2] = W(0xFFFF, 0), [0x224 / 2] = W(3, 3),
    [0x254 / 2] = W(0, 0xFFFF),
};
#undef W

#define REG(w, offset) ((w)->ports[(offset) / 2])

bool nds_wifi_address(uint32_t addr) { return addr >= 0x04800000u && addr < 0x04810000u; }

static bool clock_on(const rl_nds *m) { return (m->powcnt2 & 2) && !(REG(&m->wifi, W_POWER_US) & 1); }

static void flags(rl_nds *m, uint16_t set, uint16_t clear, uint16_t enable, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    bool before = (REG(w, W_IF) & REG(w, W_IE)) != 0;
    REG(w, W_IF) = (uint16_t)((REG(w, W_IF) | (set & 0xFBFFu)) & ~clear);
    REG(w, W_IE) = enable;
    if (!before && (REG(w, W_IF) & enable))
        nds_irq_set(m, RL_NDS_ARM7, RL_NDS_IRQ_WIFI, now);
}

static void wifi_raise(rl_nds *m, unsigned bit, uint64_t now)
{
    flags(m, (uint16_t)(1u << bit), 0, REG(&m->wifi, W_IE), now);
}

static void radio_power(rl_nds *m, bool awake, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    if (awake && REG(w, W_POWER_STATE))
        wifi_raise(m, 11, now);
    REG(w, W_POWER_STATE) = awake ? 0 : 0x0200;
    REG(w, 0x034) = awake ? 0 : 2;
    REG(w, W_RF_PINS) = awake ? 0x0084 : 0x0046;
    REG(w, W_RF_STATUS) = awake ? 1 : 9;
}

static const uint16_t tx_port[5] = {0x0A0, W_TX_CMD, 0x0A4, 0x0A8, 0x080};

static void tx_kick(rl_nds *m, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    if (!clock_on(m) || REG(w, W_POWER_STATE) || !(REG(w, W_MODE) & 1) || w->tx_left)
        return;
    unsigned busy = REG(w, W_TX_BUSY);
    for (int i = 4; i >= 0; i--) {
        if (i == 1 || !(busy & (1u << i)))
            continue;
        uint16_t at = (uint16_t)(REG(w, tx_port[i]) & 0xFFFu);
        uint16_t rate = w->ram[(at + 4u) & 0xFFFu];
        uint16_t len = w->ram[(at + 5u) & 0xFFFu] & 0x3FFFu;
        w->tx_slot = (uint16_t)i;
        w->tx_addr = at;
        w->tx_failed = len < 14 || !(w->ram[(at + 8u) & 0xFFFu] & 1);
        w->tx_left = ((REG(w, 0x0BC) & 1) ? 96u : 192u) + ((rate & 255u) == 20u ? 4u : 8u) * len;
        REG(w, W_RF_STATUS) = 3;
        wifi_raise(m, 7, now);
        return;
    }
}

static void tx_request(rl_nds *m, unsigned slot, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    unsigned bit = 1u << slot;
    if (slot != 1 && (REG(w, W_TX_REQ) & bit) && (REG(w, tx_port[slot]) & 0x8000)) {
        REG(w, W_TX_BUSY) |= (uint16_t)bit;
        tx_kick(m, now);
    }
}

static void tx_complete(rl_nds *m, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    unsigned i = w->tx_slot;
    REG(w, W_TX_BUSY) &= (uint16_t)~(1u << i);
    if (i != 4)
        REG(w, tx_port[i]) &= 0x7FFFu;
    w->ram[w->tx_addr] = w->tx_failed ? 3 : 1;
    REG(w, W_RF_STATUS) = 1;
    if (w->tx_failed && i != 4) {
        REG(w, 0x1C0) = (REG(w, 0x1C0) + 1u) & 0xFFu;
        wifi_raise(m, 3, now);
    }
    if (i != 4 || (REG(w, 0x008) & 0x8000)) {
        REG(w, W_TX_STATUS) = i == 4 ? 0x301 : (uint16_t)(1u | (w->tx_failed ? 2u : 0u) | (i ? i - 1u : 0u) << 12);
        wifi_raise(m, 1, now);
    }
    tx_kick(m, now);
}

static uint64_t counter_us(const nds_wifi *w, uint64_t elapsed)
{
    return elapsed / RL_NDS_TICK_HZ * US_PER_S + (elapsed % RL_NDS_TICK_HZ * US_PER_S + w->phase) / RL_NDS_TICK_HZ;
}

static bool count_on(const nds_wifi *w) { return REG(w, W_COUNT_CTL) != 0; }

static void beacon(rl_nds *m, bool forced, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    if (!forced)
        REG(w, W_BEACON_COUNT) = REG(w, W_BEACON_INT);
    if (REG(w, W_COMPARE_CTL)) {
        wifi_raise(m, 14, now);
        REG(w, W_POST_BEACON) = UINT16_MAX;
        REG(w, W_TX_REQ) &= 0xFFF2u;
        tx_request(m, 4, now);
        uint16_t listen = REG(w, W_LISTEN) ? REG(w, W_LISTEN) : REG(w, W_LISTEN_INT);
        REG(w, W_LISTEN) = (uint8_t)(listen - 1);
    }
}

static uint64_t next_us(const nds_wifi *w)
{
    uint64_t next = w->tx_left ? w->tx_left : UINT64_MAX;
    if (count_on(w)) {
        uint64_t match = w->compare - w->count;
        if (REG(w, W_COMPARE_CTL) && match && match < next)
            next = match;
        uint64_t boundary = 1024u - (w->count & 1023u);
        if ((REG(w, W_BEACON_COUNT) || REG(w, W_POST_BEACON)) && boundary < next)
            next = boundary;
        if (REG(w, W_COMPARE_CTL) && REG(w, W_BEACON_COUNT)) {
            uint64_t beacon_us = boundary + 1024u * (REG(w, W_BEACON_COUNT) - 1u);
            uint16_t pre = REG(w, W_PRE_BEACON);
            if (beacon_us > pre && beacon_us - pre < next)
                next = beacon_us - pre;
        }
    }
    if (REG(w, W_CMD_CTL) && REG(w, W_CMD_COUNT)) {
        uint64_t cmd_us = (uint64_t)REG(w, W_CMD_COUNT) * 10u - w->cmd_phase;
        if (cmd_us < next)
            next = cmd_us;
    }
    return next;
}

static uint64_t until_tick(const nds_wifi *w, uint64_t us)
{
    return (us * RL_NDS_TICK_HZ - w->phase + US_PER_S - 1u) / US_PER_S;
}

static void advance(rl_nds *m, uint64_t now, uint64_t us)
{
    nds_wifi *w = &m->wifi;
    if (w->tx_left) {
        w->tx_left = us >= w->tx_left ? 0 : (uint32_t)(w->tx_left - us);
        if (!w->tx_left)
            tx_complete(m, now);
    }
    uint16_t free_us = REG(w, W_CONTENT_FREE);
    REG(w, W_CONTENT_FREE) = us >= free_us ? 0 : (uint16_t)(free_us - us);
    if (REG(w, W_CMD_CTL) && REG(w, W_CMD_COUNT)) {
        uint64_t dt = us + w->cmd_phase;
        w->cmd_phase = (uint8_t)(dt % 10);
        uint16_t count = REG(w, W_CMD_COUNT);
        REG(w, W_CMD_COUNT) = dt / 10 >= count ? 0 : (uint16_t)(count - dt / 10);
        if (!REG(w, W_CMD_COUNT) && (REG(w, W_TX_CMD) & 0x8000)) {
            REG(w, W_TX_CMD) &= 0x7FFFu;
            wifi_raise(m, 12, now);
        }
    }
    if (!count_on(w))
        return;
    bool millisecond = us >= 1024u - (w->count & 1023u);
    w->count += us;
    uint16_t count = REG(w, W_BEACON_COUNT), post = REG(w, W_POST_BEACON);
    uint64_t before_beacon = count ? (uint64_t)count * 1024u - (w->count & 1023u) : UINT64_MAX;
    if (millisecond && count)
        before_beacon -= 1024u;
    if (REG(w, W_COMPARE_CTL) && before_beacon == REG(w, W_PRE_BEACON)) {
        wifi_raise(m, 15, now);
        if (REG(w, 0x038) & 1)
            radio_power(m, true, now);
    }
    if (millisecond && post && !--REG(w, W_POST_BEACON)) {
        wifi_raise(m, 13, now);
        if (!(REG(w, 0x038) & 2))
            radio_power(m, false, now);
    }
    bool expire = millisecond && count && !--REG(w, W_BEACON_COUNT);
    if (expire || (REG(w, W_COMPARE_CTL) && w->count == w->compare))
        beacon(m, false, now);
}

void nds_wifi_run(rl_nds *m, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    if (now <= w->last)
        return;
    if (clock_on(m)) {
        while (w->last < now) {
            uint64_t elapsed = now - w->last;
            uint64_t us = counter_us(w, elapsed);
            uint64_t next = next_us(w);
            if (next <= us && next <= UINT32_MAX) {
                elapsed = until_tick(w, next);
                us = next;
            }
            w->last += elapsed;
            w->phase = (uint32_t)((elapsed % RL_NDS_TICK_HZ * US_PER_S + w->phase) % RL_NDS_TICK_HZ);
            if (us)
                advance(m, w->last, us);
        }
    } else {
        w->last = now;
    }
}

static void schedule(rl_nds *m)
{
    nds_wifi *w = &m->wifi;
    if (!m->sched)
        return;
    uint64_t next = clock_on(m) ? next_us(w) : UINT64_MAX;
    if (next == UINT64_MAX) {
        rl_sched_cancel(m->sched, &w->ev);
        return;
    }
    if (next > UINT32_MAX)
        next = UINT32_MAX;
    uint64_t tick = w->last + until_tick(w, next);
    if (!rl_event_queued(&w->ev) || w->ev.when != tick)
        rl_sched_post(m->sched, &w->ev, tick);
}

static void fire(rl_sched *s, rl_event *e, uint64_t now)
{
    (void)s;
    rl_nds *m = e->opaque;
    nds_wifi_run(m, now);
    schedule(m);
}

void nds_wifi_power(rl_nds *m, uint64_t now)
{
    if (now > m->wifi.last)
        m->wifi.last = now;
    schedule(m);
}

void nds_wifi_reset(rl_nds *m)
{
    nds_wifi *w = &m->wifi;
    if (m->sched && rl_event_queued(&w->ev))
        rl_sched_cancel(m->sched, &w->ev);
    memset(w, 0, sizeof(*w));
    for (unsigned i = 0; i < sizeof(regs) / sizeof(*regs); i++)
        w->ports[i] = regs[i].reset;
    w->compare = UINT64_MAX & ~UINT64_C(1023);
    w->random = 0x7FF;
    w->ev = (rl_event){.fire = fire, .opaque = m};
}

static unsigned ring_addr(const nds_wifi *w, unsigned a)
{
    if (a == REG(w, W_RX_GAP))
        a += 2u * REG(w, W_RX_DISP);
    if (a >= (REG(w, W_RX_END) & 0x3FFE))
        a = REG(w, W_RX_BEGIN);
    return a & 0x1FFE;
}

static uint16_t read16(rl_nds *m, unsigned off, uint64_t now, bool peek)
{
    nds_wifi *w = &m->wifi;
    unsigned bank = off & 0x7000;
    if (bank == 0x4000 || bank == 0x5000)
        return REG(w, W_RAM_DISABLE) & 3 ? UINT16_MAX : w->ram[(off & 0x1FFE) / 2];
    if (bank == 0x2000 || bank == 0x3000)
        return UINT16_MAX;
    unsigned r = off & 0xFFE;
    if (r >= W_COMPARE && r < W_COUNT)
        return (uint16_t)(w->compare >> (8 * (r - W_COMPARE)));
    if (r >= W_COUNT && r <= W_COUNT + 6)
        return (uint16_t)(w->count >> (8 * (r - W_COUNT)));
    switch (r) {
    case W_RANDOM:
        if (!peek)
            w->random = (uint16_t)(((w->random << 1) | ((w->random >> 10 ^ w->random >> 8) & 1)) & 0x7FF);
        return w->random;
    case W_RX_DATA:
        if (!bank && !peek && !(REG(w, W_RAM_DISABLE) & 3)) {
            unsigned a = REG(w, W_RX_ADDR);
            REG(w, W_RX_DATA) = w->ram[a / 2];
            REG(w, W_RX_ADDR) = (uint16_t)ring_addr(w, a + 2u);
            if (REG(w, W_RX_COUNT) && !--REG(w, W_RX_COUNT))
                wifi_raise(m, 9, now);
        }
        return REG(w, W_RX_DATA);
    case W_TX_DATA: return REG(w, W_RX_DATA);
    case 0x078: return REG(w, W_TX_ADDR);
    case W_TX_SET: case W_TX_RESET: case 0x20C: return REG(w, 0x09C);
    case 0x0B4: return REG(w, W_TX_BUSY);
    case W_BB_CTL: return REG(w, W_BB_READ);
    case 0x178: return REG(w, 0x17C);
    case W_IF_SET: return REG(w, W_IF);
    default: return r / 2 < sizeof(regs) / sizeof(*regs) && regs[r / 2].exists ? REG(w, r) : UINT16_MAX;
    }
}

static uint64_t put_counter_word(uint64_t counter, unsigned shift, uint16_t value)
{
    return (counter & ~(UINT64_C(0xFFFF) << shift)) | (uint64_t)value << shift;
}

static void write16(rl_nds *m, unsigned off, uint16_t value, uint64_t now)
{
    nds_wifi *w = &m->wifi;
    unsigned bank = off & 0x7000;
    if (bank == 0x4000 || bank == 0x5000) {
        if (!(REG(w, W_RAM_DISABLE) & 3))
            w->ram[(off & 0x1FFE) / 2] = value;
        return;
    }
    if (bank == 0x2000 || bank == 0x3000)
        return;
    unsigned r = off & 0xFFE;
    if (r >= W_COMPARE && r < W_COUNT) {
        w->compare = put_counter_word(w->compare, 8 * (r - W_COMPARE), r == W_COMPARE ? value & 0xFC00u : value);
        return;
    }
    if (r >= W_COUNT && r <= W_COUNT + 6) {
        w->count = put_counter_word(w->count, 8 * (r - W_COUNT), value);
        return;
    }
    switch (r) {
    case W_IF: flags(m, 0, value, REG(w, W_IE), now); return;
    case W_IE: flags(m, 0, 0, value, now); return;
    case W_IF_SET: flags(m, value, 0, REG(w, W_IE), now); return;
    case W_MODE:
        if (value & 0x8000) {
            REG(w, W_RX_ADDR) = REG(w, W_TX_ADDR) = 0;
            REG(w, W_RX_COUNT) = REG(w, W_TX_COUNT) = 0;
        }
        break;
    case W_POWER_STATE:
        if ((value & 2) && clock_on(m) && (REG(w, W_MODE) & 1))
            radio_power(m, true, now);
        return;
    case W_POWER_FORCE:
        if (value & 0x8000)
            radio_power(m, !(value & 1), now);
        break;
    case W_COMPARE_CTL:
        REG(w, W_COMPARE_CTL) = value & 1;
        if (value & 2)
            beacon(m, true, now);
        return;
    case W_CMD_COUNT: w->cmd_phase = 0; break;
    case W_TX_DATA: {
        unsigned a = REG(w, W_TX_ADDR);
        if (!(REG(w, W_RAM_DISABLE) & 3))
            w->ram[a / 2] = value;
        a = (a + 2u) & 0x1FFE;
        if (a == REG(w, W_TX_GAP))
            a = (a + 2u * REG(w, W_TX_DISP)) & 0x1FFE;
        REG(w, W_TX_ADDR) = (uint16_t)a;
        if (REG(w, W_TX_COUNT) && !--REG(w, W_TX_COUNT))
            wifi_raise(m, 8, now);
        return;
    }
    case W_TX_SET:
        REG(w, W_TX_REQ) |= value & 0xFu;
        for (int i = 3; i >= 0; i--)
            if (value & (1u << i))
                tx_request(m, (unsigned)i, now);
        return;
    case W_TX_RESET: REG(w, W_TX_REQ) &= (uint16_t)~(value & 0xFu); return;
    case 0x0B4:
        for (unsigned i = 0; i < 5; i++)
            if (value & (1u << i))
                REG(w, tx_port[i]) &= 0x7FFFu;
        REG(w, W_TX_BUSY) &= (uint16_t)~value;
        if (w->tx_left && (value & (1u << w->tx_slot)))
            w->tx_left = 0;
        tx_kick(m, now);
        return;
    case W_BB_CTL:
        if (clock_on(m) && (value & 0xFF) < sizeof(w->bb)) {
            uint8_t a = (uint8_t)value;
            if ((value & 0xF000) == 0x5000 && a)
                w->bb[a] = (uint8_t)REG(w, W_BB_WRITE);
            if ((value & 0xF000) == 0x6000)
                REG(w, W_BB_READ) = a ? w->bb[a] : 0x6D;
        }
        return;
    default: break;
    }
    if (r / 2 < sizeof(regs) / sizeof(*regs) && regs[r / 2].bits)
        REG(w, r) = value & regs[r / 2].bits;
    for (unsigned i = 0; i < 4; i++)
        if (r == tx_port[i])
            tx_request(m, i, now);
    tx_kick(m, now);
}

uint32_t nds_wifi_read(rl_nds *m, uint32_t addr, unsigned size, uint64_t now, bool peek)
{
    if (!(m->powcnt2 & 2))
        return 0;
    if (!peek) {
        nds_wifi_run(m, now);
        schedule(m);
    }
    unsigned off = addr & 0x7FFF;
    uint32_t v = read16(m, off & ~1u, now, peek);
    if (size == 4)
        return v | (uint32_t)read16(m, off + 2, now, peek) << 16;
    return size == 1 ? v >> ((off & 1) * 8) & 0xFFu : v;
}

void nds_wifi_write(rl_nds *m, uint32_t addr, unsigned size, uint32_t value, uint64_t now)
{
    if (!(m->powcnt2 & 2) || size == 1)
        return;
    nds_wifi_run(m, now);
    unsigned off = addr & 0x7FFF;
    write16(m, off, (uint16_t)value, now);
    if (size == 4)
        write16(m, off + 2, (uint16_t)(value >> 16), now);
    schedule(m);
}

unsigned nds_wifi_wait_ticks(const rl_nds *m, uint32_t addr, unsigned size, bool seq)
{
    static const unsigned first[4] = {10, 8, 6, 18};
    bool ws1 = (addr & 0x8000) != 0;
    unsigned wait = (m->wifiwait >> (ws1 ? 3u : 0u)) & 7u;
    unsigned follow = wait & 4u ? 4u : ws1 ? 10u : 6u;
    return 2u * ((seq ? follow : first[wait & 3u]) + (size == 4 ? follow : 0u));
}
