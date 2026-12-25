/**
 * @file pad.c
 * @brief cellPad of sys_io (PSL1GHT's io/pad.h names it ioPad): seven
 * DualShock 3 ports fed from relift's host input. Port 0 is always connected;
 * port n is connected while the host has gamepad n. Each read samples the
 * ports p1 to p7 (ports_gen.c, from relift-input's `ps3` set), so the input
 * script drives them, and first tells the script the vsync number: 59.94 Hz
 * counted from cellPadInit (inferred; the console's vsync clock starts at
 * boot, which a program cannot tell apart).
 *
 * Documented facts, from PSL1GHT's io/pad.h (MIT): the FNIDs and errors, the
 * padInfo, padInfo2, padPeriphInfo, padData and padCapabilityInfo layouts,
 * the button word bits, sticks and pressures 0 to 255, sensors 0 to 1023,
 * the port setting bits (press 1 << 1, sensor 1 << 2), the capability bits,
 * device types, and that GetData gives len 0 when nothing changed since the
 * last read. Also documented: the DualShock 3's USB ids 054C:0268.
 *
 * Inferred (marked so in the doc comments below): len 8 by default, 20 with
 * press mode and 24 with sensor mode; the second word 0x0070 | len / 2; stick
 * centre 0x80 with up and left 0 (full deflection 0 and 255); a read without change writes only len and
 * leaves the rest of the structure as the program left it; the sensor scale
 * (113 counts per g around 512, 123 counts per radian a second for G);
 * CELL_PAD_ERROR_NO_DEVICE 0x80121107 for a disconnected port and
 * CELL_PAD_ERROR_TOO_MANY_DEVICES 0x80121108 when no port is free for a
 * custom controller; ClearBuf making the present state the last one read.
 */
#include "pad.h"
#include "ps3.h"
#include "ppc.h"

#include <relift/input.h>
#include <relift/pad_audio.h>
#include <relift/ports.h>

#include <math.h>
#include <pthread.h>
#include <string.h>

/** @brief Ports of the console. */
#define PORTS 7u
/** @brief Button words of padData. */
#define WORDS 64u
#define PAD_OK 0u
#define PAD_EINVAL 0x80121102u
#define PAD_EALREADY 0x80121103u
#define PAD_ENOTINIT 0x80121104u
#define PAD_ENODEV 0x80121107u
#define PAD_ETOOMANY 0x80121108u
#define SETTING_PRESS 2u
#define SETTING_SENSOR 4u
/** @brief device_capability: PS3 spec, pressure, sensors, vibration. */
#define CAPABILITY 0x17u
#define TYPE_STANDARD 0u
#define TYPE_LDD 5u
#define VSYNC_NS 16683333u

extern const rl_port_decl rl_ps3_ports[];
extern const uint32_t rl_ps3_ports_count;

enum {
    C_CROSS,
    C_CIRCLE,
    C_SQUARE,
    C_TRIANGLE,
    C_L1,
    C_R1,
    C_L2,
    C_R2,
    C_L3,
    C_R3,
    C_START,
    C_SELECT,
    C_UP,
    C_DOWN,
    C_LEFT,
    C_RIGHT,
    C_LX,
    C_LY,
    C_RX,
    C_RY,
    CONTROLS
};

static const char *const g_names[CONTROLS] = {
    "cross", "circle", "square", "triangle", "l1",     "r1",   "l2",   "r2",       "l3",       "r3",
    "start", "select", "up",     "down",     "left",   "right", "lstick_x", "lstick_y", "rstick_x", "rstick_y",
};

static struct {
    pthread_mutex_t lock;
    bool init;
    uint32_t max;
    uint64_t boot;
    uint64_t frame;
    uint32_t setting[PORTS];
    bool ldd[PORTS];
    uint16_t ldd_words[PORTS][WORDS];
    int32_t ldd_len[PORTS];
    uint16_t last[PORTS][WORDS];
    int32_t last_len[PORTS];
    bool read[PORTS];
    rl_control_ref refs[PORTS][CONTROLS];
    bool declared;
} g = {.lock = PTHREAD_MUTEX_INITIALIZER};

void rl_ps3_pad_encode(const rl_ps3_pad_state *s, uint32_t setting, uint16_t words[64], int32_t *len)
{
    memset(words, 0, 64 * sizeof words[0]);
    int32_t n = setting & SETTING_SENSOR ? 24 : setting & SETTING_PRESS ? 20 : 8;
    *len = n;
    words[1] = (uint16_t)(0x0070u | (uint32_t)n / 2u);
    words[2] = s->digital1;
    words[3] = s->digital2;
    words[4] = s->rx;
    words[5] = s->ry;
    words[6] = s->lx;
    words[7] = s->ly;
    if (setting & SETTING_PRESS)
        for (unsigned i = 0; i < 12; i++)
            words[8 + i] = s->press[i];
    for (unsigned i = 0; i < 4; i++)
        words[20 + i] = setting & SETTING_SENSOR ? s->sensor[i] : 0;
}

static uint8_t stick(float v, bool flip)
{
    if (v > 1.0f)
        v = 1.0f;
    if (v < -1.0f)
        v = -1.0f;
    if (flip)
        v = -v;
    long x = lroundf(128.0f + v * (v < 0.0f ? 128.0f : 127.0f));
    return (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x);
}

static uint16_t sensor(float v, float scale)
{
    long x = lroundf(512.0f + v * scale);
    return (uint16_t)(x < 0 ? 0 : x > 1023 ? 1023 : x);
}

static void declare(void)
{
    if (rl_ports_find("p1", "cross") == RL_PORT_NONE)
        rl_ports_declare(rl_ps3_ports, rl_ps3_ports_count);
    for (unsigned p = 0; p < PORTS; p++) {
        char port[4] = {'p', (char)('1' + p), 0};
        for (unsigned i = 0; i < CONTROLS; i++)
            g.refs[p][i] = rl_ports_find(port, g_names[i]);
    }
    g.declared = true;
}

static bool connected(unsigned port, const rl_input_snapshot *s)
{
    return port == 0 || g.ldd[port] || (port < RL_INPUT_PADS && s->pads[port].connected);
}

/**
 * @brief Port port's DualShock 3 from a snapshot: buttons pressed past half way, pressures the control's value
 * times 255 (a digital source gives 0 or 255), sticks from -1 to 1 onto 0 to 255, the sensors from the host pad's
 * motion when it has some, else at rest (512 each, inferred).
 */
static rl_ps3_pad_state sample(unsigned port, const rl_input_snapshot *s)
{
    static const struct {
        uint8_t control, word, bit, press;
    } map[] = {
        {C_LEFT, 2, 0x80, 1},    {C_DOWN, 2, 0x40, 3},   {C_RIGHT, 2, 0x20, 0},  {C_UP, 2, 0x10, 2},
        {C_START, 2, 0x08, 255}, {C_R3, 2, 0x04, 255},   {C_L3, 2, 0x02, 255},   {C_SELECT, 2, 0x01, 255},
        {C_SQUARE, 3, 0x80, 7},  {C_CROSS, 3, 0x40, 6},  {C_CIRCLE, 3, 0x20, 5}, {C_TRIANGLE, 3, 0x10, 4},
        {C_R1, 3, 0x08, 9},      {C_L1, 3, 0x04, 8},     {C_R2, 3, 0x02, 11},    {C_L2, 3, 0x01, 10},
    };
    rl_ps3_pad_state st = {0};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        float v = rl_ports_eval(g.refs[port][map[i].control], s);
        if (v > 1.0f)
            v = 1.0f;
        if (v < 0.0f)
            v = 0.0f;
        if (v > 0.5f) {
            if (map[i].word == 2)
                st.digital1 |= map[i].bit;
            else
                st.digital2 |= map[i].bit;
        }
        if (map[i].press != 255)
            st.press[map[i].press] = (uint16_t)lroundf(v * 255.0f);
    }
    st.lx = stick(rl_ports_eval(g.refs[port][C_LX], s), false);
    st.ly = stick(rl_ports_eval(g.refs[port][C_LY], s), true);
    st.rx = stick(rl_ports_eval(g.refs[port][C_RX], s), false);
    st.ry = stick(rl_ports_eval(g.refs[port][C_RY], s), true);
    const rl_input_pad *hp = port < RL_INPUT_PADS ? &s->pads[port] : NULL;
    for (unsigned i = 0; i < 4; i++)
        st.sensor[i] = 512;
    if (hp && hp->accel_valid)
        for (unsigned i = 0; i < 3; i++)
            st.sensor[i] = sensor(hp->accel[i] / 9.80665f, 113.0f);
    if (hp && hp->gyro_valid)
        st.sensor[3] = sensor(hp->gyro[1], 123.0f);
    return st;
}

static void snapshot(rl_input_snapshot *s)
{
    if (!g.declared || rl_ports_find("p1", "cross") != g.refs[0][C_CROSS])
        declare();
    uint64_t frame = (rl_guest_clock_ns() - g.boot) / VSYNC_NS + 1u;
    if (frame > g.frame) {
        g.frame = frame;
        rl_ports_script_frame(frame);
    }
    rl_input_sample(s);
}

static void current(unsigned port, const rl_input_snapshot *s, uint16_t words[WORDS], int32_t *len)
{
    if (g.ldd[port]) {
        memcpy(words, g.ldd_words[port], sizeof g.ldd_words[port]);
        *len = g.ldd_len[port];
        return;
    }
    rl_ps3_pad_state st = sample(port, s);
    rl_ps3_pad_encode(&st, g.setting[port], words, len);
}

static uint32_t arg(rl_ctx *c, unsigned i) { return (uint32_t)c->r[3 + i]; }

static void st16(uint32_t a, uint16_t v)
{
    uint8_t *m = rl_ps3_mem() + a;
    m[0] = (uint8_t)(v >> 8);
    m[1] = (uint8_t)v;
}

static void put_words(uint32_t a, const uint16_t *w, unsigned n)
{
    for (unsigned i = 0; i < n; i++)
        st16(a + 2 * i, w[i]);
}

/** @brief cellPadInit(max): max ports 1 to 7 (more is CELL_PAD_ERROR_INVALID_PARAMETER, inferred). */
static uint64_t pad_init(rl_ctx *c)
{
    uint32_t max = arg(c, 0);
    pthread_mutex_lock(&g.lock);
    uint32_t r = PAD_OK;
    if (g.init)
        r = PAD_EALREADY;
    else if (!max || max > PORTS)
        r = PAD_EINVAL;
    else {
        g.init = true;
        g.max = max;
        g.boot = rl_guest_clock_ns();
        g.frame = 0;
        memset(g.setting, 0, sizeof g.setting);
        memset(g.ldd, 0, sizeof g.ldd);
        memset(g.read, 0, sizeof g.read);
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

static uint64_t pad_end(rl_ctx *c)
{
    (void)c;
    pthread_mutex_lock(&g.lock);
    uint32_t r = g.init ? PAD_OK : PAD_ENOTINIT;
    g.init = false;
    pthread_mutex_unlock(&g.lock);
    for (unsigned p = 0; p < PORTS; p++)
        rl_pad_haptics(p, 0, &(rl_haptic){0});
    return r;
}

static uint32_t check_port(uint32_t port)
{
    if (!g.init)
        return PAD_ENOTINIT;
    if (port >= g.max)
        return PAD_EINVAL;
    return PAD_OK;
}

/** @brief cellPadGetInfo(padInfo*): max, connected, info 0, per pad the DualShock 3's USB ids and status. */
static uint64_t get_info(rl_ctx *c)
{
    uint32_t a = arg(c, 0);
    pthread_mutex_lock(&g.lock);
    uint32_t r = !g.init ? PAD_ENOTINIT : !a ? PAD_EINVAL : PAD_OK;
    if (!r) {
        rl_input_snapshot s;
        snapshot(&s);
        memset(rl_ps3_mem() + a, 0, 12 + 4 * 127);
        uint32_t n = 0;
        for (unsigned p = 0; p < g.max; p++) {
            if (!connected(p, &s))
                continue;
            n++;
            st16(a + 12 + 2 * p, 0x054Cu);
            st16(a + 12 + 254 + 2 * p, 0x0268u);
            rl_ps3_mem()[a + 12 + 508 + p] = 1;
        }
        rl_ps3_st32(a, g.max);
        rl_ps3_st32(a + 4, n);
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief padInfo2 and padPeriphInfo: per port status, setting, capability and type, and for periph the class. */
static uint32_t info2(uint32_t a, bool periph)
{
    pthread_mutex_lock(&g.lock);
    uint32_t r = !g.init ? PAD_ENOTINIT : !a ? PAD_EINVAL : PAD_OK;
    if (!r) {
        rl_input_snapshot s;
        snapshot(&s);
        memset(rl_ps3_mem() + a, 0, periph ? 180 : 124);
        uint32_t n = 0;
        for (unsigned p = 0; p < g.max; p++) {
            if (!connected(p, &s))
                continue;
            n++;
            rl_ps3_st32(a + 12 + 4 * p, 1);
            rl_ps3_st32(a + 40 + 4 * p, g.setting[p]);
            rl_ps3_st32(a + 68 + 4 * p, g.ldd[p] ? 0 : CAPABILITY);
            rl_ps3_st32(a + 96 + 4 * p, g.ldd[p] ? TYPE_LDD : TYPE_STANDARD);
        }
        rl_ps3_st32(a, g.max);
        rl_ps3_st32(a + 4, n);
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

static uint64_t get_info2(rl_ctx *c) { return info2(arg(c, 0), false); }
static uint64_t periph_get_info(rl_ctx *c) { return info2(arg(c, 0), true); }

/**
 * @brief The data of a port into words and len: len 0 when the port's state is the one last read (documented);
 * a disconnected port is CELL_PAD_ERROR_NO_DEVICE (inferred).
 */
static uint32_t read_port(uint32_t port, uint16_t words[WORDS], int32_t *len)
{
    uint32_t r = check_port(port);
    if (r)
        return r;
    rl_input_snapshot s;
    snapshot(&s);
    if (!connected(port, &s)) {
        g.read[port] = false;
        return PAD_ENODEV;
    }
    current(port, &s, words, len);
    if (g.read[port] && g.last_len[port] == *len && !memcmp(g.last[port], words, sizeof g.last[port])) {
        *len = 0;
        return PAD_OK;
    }
    memcpy(g.last[port], words, sizeof g.last[port]);
    g.last_len[port] = *len;
    g.read[port] = true;
    return PAD_OK;
}

/** @brief Writes padData at a: len, then on a change the button words (all 64, the rest of them 0). */
static void put_data(uint32_t a, const uint16_t *words, int32_t len)
{
    rl_ps3_st32(a, (uint32_t)len);
    if (len)
        put_words(a + 4, words, WORDS);
}

/** @brief cellPadGetData(port, padData*). */
static uint64_t get_data(rl_ctx *c)
{
    uint32_t port = arg(c, 0), a = arg(c, 1);
    uint16_t w[WORDS];
    int32_t len = 0;
    pthread_mutex_lock(&g.lock);
    uint32_t r = a ? read_port(port, w, &len) : g.init ? PAD_EINVAL : PAD_ENOTINIT;
    if (!r)
        put_data(a, w, len);
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief cellPadGetDataExtra(port, type*, padData*): GetData and the device type. */
static uint64_t get_data_extra(rl_ctx *c)
{
    uint32_t port = arg(c, 0), t = arg(c, 1), a = arg(c, 2);
    uint16_t w[WORDS];
    int32_t len = 0;
    pthread_mutex_lock(&g.lock);
    uint32_t r = a && t ? read_port(port, w, &len) : g.init ? PAD_EINVAL : PAD_ENOTINIT;
    if (!r) {
        rl_ps3_st32(t, g.ldd[port] ? TYPE_LDD : TYPE_STANDARD);
        put_data(a, w, len);
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief cellPadPeriphGetData(port, padPeriphData*): class 0 (standard) and the data after it. */
static uint64_t periph_get_data(rl_ctx *c)
{
    uint32_t port = arg(c, 0), a = arg(c, 1);
    uint16_t w[WORDS];
    int32_t len = 0;
    pthread_mutex_lock(&g.lock);
    uint32_t r = a ? read_port(port, w, &len) : g.init ? PAD_EINVAL : PAD_ENOTINIT;
    if (!r) {
        rl_ps3_st32(a, 0);
        rl_ps3_st32(a + 4, 0);
        put_data(a + 8, w, len);
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief cellPadClearBuf(port): the present state counts as read (inferred), so the next read reports later changes. */
static uint64_t clear_buf(rl_ctx *c)
{
    uint32_t port = arg(c, 0);
    uint16_t w[WORDS];
    int32_t len = 0;
    pthread_mutex_lock(&g.lock);
    uint32_t r = read_port(port, w, &len);
    pthread_mutex_unlock(&g.lock);
    return r == PAD_ENODEV ? PAD_OK : r;
}

/** @brief cellPadGetCapabilityInfo(port, padCapabilityInfo*): info[0] the capability bits, the rest 0. */
static uint64_t get_capability(rl_ctx *c)
{
    uint32_t port = arg(c, 0), a = arg(c, 1);
    pthread_mutex_lock(&g.lock);
    uint32_t r = check_port(port);
    if (!r && !a)
        r = PAD_EINVAL;
    if (!r) {
        rl_input_snapshot s;
        snapshot(&s);
        if (!connected(port, &s))
            r = PAD_ENODEV;
        else {
            memset(rl_ps3_mem() + a, 0, 128);
            rl_ps3_st32(a, g.ldd[port] ? 0 : CAPABILITY);
        }
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

static uint64_t set_mode(uint32_t port, uint32_t mode, uint32_t bit)
{
    pthread_mutex_lock(&g.lock);
    uint32_t r = check_port(port);
    if (!r && mode > 1)
        r = PAD_EINVAL;
    if (!r)
        g.setting[port] = mode ? g.setting[port] | bit : g.setting[port] & ~bit;
    pthread_mutex_unlock(&g.lock);
    return r;
}

static uint64_t info_mode(uint32_t port, uint32_t bit)
{
    pthread_mutex_lock(&g.lock);
    uint32_t r = check_port(port);
    uint64_t v = r ? r : (g.setting[port] & bit) != 0;
    pthread_mutex_unlock(&g.lock);
    return v;
}

static uint64_t set_press_mode(rl_ctx *c) { return set_mode(arg(c, 0), arg(c, 1), SETTING_PRESS); }
static uint64_t info_press_mode(rl_ctx *c) { return info_mode(arg(c, 0), SETTING_PRESS); }
static uint64_t set_sensor_mode(rl_ctx *c) { return set_mode(arg(c, 0), arg(c, 1), SETTING_SENSOR); }
static uint64_t info_sensor_mode(rl_ctx *c) { return info_mode(arg(c, 0), SETTING_SENSOR); }

/** @brief cellPadSetPortSetting(port, setting): the press and sensor bits. */
static uint64_t set_port_setting(rl_ctx *c)
{
    uint32_t port = arg(c, 0), setting = arg(c, 1);
    pthread_mutex_lock(&g.lock);
    uint32_t r = check_port(port);
    if (!r)
        g.setting[port] = setting & (SETTING_PRESS | SETTING_SENSOR);
    pthread_mutex_unlock(&g.lock);
    return r;
}

/**
 * @brief cellPadSetActDirect(port, padActParam*): the large motor (0 to 255) as the low band and the small one (on or
 * off) as the high band of the host pad's vibration.
 */
static uint64_t set_act_direct(rl_ctx *c)
{
    uint32_t port = arg(c, 0), a = arg(c, 1);
    pthread_mutex_lock(&g.lock);
    uint32_t r = check_port(port);
    if (!r && !a)
        r = PAD_EINVAL;
    pthread_mutex_unlock(&g.lock);
    if (r)
        return r;
    uint8_t small = rl_ps3_mem()[a], large = rl_ps3_mem()[a + 1];
    rl_haptic h = {(float)large / 255.0f, 160.0f, small ? 1.0f : 0.0f, 320.0f};
    rl_pad_haptics(port, 0, &h);
    return PAD_OK;
}

/** @brief cellPadLddRegisterController(): a custom controller takes the first free port; its handle is the port. */
static uint64_t ldd_register(rl_ctx *c)
{
    (void)c;
    pthread_mutex_lock(&g.lock);
    uint64_t r = PAD_ENOTINIT;
    if (g.init) {
        rl_input_snapshot s;
        snapshot(&s);
        r = PAD_ETOOMANY;
        for (unsigned p = 0; p < g.max; p++)
            if (!connected(p, &s)) {
                g.ldd[p] = true;
                g.ldd_len[p] = 0;
                memset(g.ldd_words[p], 0, sizeof g.ldd_words[p]);
                g.read[p] = false;
                r = p;
                break;
            }
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

static bool ldd_handle(uint32_t h) { return g.init && h < g.max && g.ldd[h]; }

/** @brief cellPadLddGetPortNo(handle): the port, CELL_PAD_ERROR_NO_DEVICE for a handle not registered. */
static uint64_t ldd_get_port(rl_ctx *c)
{
    uint32_t h = arg(c, 0);
    pthread_mutex_lock(&g.lock);
    uint64_t r = !g.init ? PAD_ENOTINIT : ldd_handle(h) ? h : PAD_ENODEV;
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief cellPadLddDataInsert(handle, padData*): the custom controller's next data, as the program gives it. */
static uint64_t ldd_insert(rl_ctx *c)
{
    uint32_t h = arg(c, 0), a = arg(c, 1);
    pthread_mutex_lock(&g.lock);
    uint64_t r = !g.init ? PAD_ENOTINIT : !ldd_handle(h) ? PAD_ENODEV : !a ? PAD_EINVAL : PAD_OK;
    if (!r) {
        int32_t len = (int32_t)rl_ps3_ld32(a);
        g.ldd_len[h] = len < 0 ? 0 : len > (int32_t)WORDS ? (int32_t)WORDS : len;
        for (unsigned i = 0; i < WORDS; i++) {
            const uint8_t *m = rl_ps3_mem() + a + 4 + 2 * i;
            g.ldd_words[h][i] = (uint16_t)(m[0] << 8 | m[1]);
        }
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief cellPadLddUnregisterController(handle). */
static uint64_t ldd_unregister(rl_ctx *c)
{
    uint32_t h = arg(c, 0);
    pthread_mutex_lock(&g.lock);
    uint64_t r = !g.init ? PAD_ENOTINIT : !ldd_handle(h) ? PAD_ENODEV : PAD_OK;
    if (!r) {
        g.ldd[h] = false;
        g.read[h] = false;
    }
    pthread_mutex_unlock(&g.lock);
    return r;
}

/** @brief The sys_io pad functions by FNID (PSL1GHT's sprx/libio/exports.h; cellPad names through relift-ps3-formats' fnid). */
static const struct {
    uint32_t nid;
    const char *name;
    uint64_t (*fn)(rl_ctx *c);
} g_table[] = {
    {0x1cf98800u, "cellPadInit", pad_init},
    {0x4d9b75d5u, "cellPadEnd", pad_end},
    {0x0d5f2c14u, "cellPadClearBuf", clear_buf},
    {0x3aaad464u, "cellPadGetInfo", get_info},
    {0xa703a51du, "cellPadGetInfo2", get_info2},
    {0x8b72cda1u, "cellPadGetData", get_data},
    {0x6bc09c61u, "cellPadGetDataExtra", get_data_extra},
    {0xdbf4c59cu, "cellPadGetCapabilityInfo", get_capability},
    {0xf83f8182u, "cellPadSetPressMode", set_press_mode},
    {0x0e2dfaadu, "cellPadInfoPressMode", info_press_mode},
    {0xbe5be3bau, "cellPadSetSensorMode", set_sensor_mode},
    {0x78200559u, "cellPadInfoSensorMode", info_sensor_mode},
    {0x578e3c98u, "cellPadSetPortSetting", set_port_setting},
    {0xf65544eeu, "cellPadSetActDirect", set_act_direct},
    {0x4cc9b68du, "cellPadPeriphGetInfo", periph_get_info},
    {0x8a00f264u, "cellPadPeriphGetData", periph_get_data},
    {0x20a97ba2u, "cellPadLddRegisterController", ldd_register},
    {0x8b8231e5u, "cellPadLddGetPortNo", ldd_get_port},
    {0xbafd6409u, "cellPadLddDataInsert", ldd_insert},
    {0xe442faa8u, "cellPadLddUnregisterController", ldd_unregister},
};

uint64_t (*rl_ps3_pad_import(const char *library, uint32_t nid, const char **name))(rl_ctx *c)
{
    if (strcmp(library, "sys_io"))
        return NULL;
    for (size_t i = 0; i < sizeof g_table / sizeof g_table[0]; i++)
        if (g_table[i].nid == nid) {
            if (name)
                *name = g_table[i].name;
            return g_table[i].fn;
        }
    return NULL;
}

void rl_ps3_pad_reset(void)
{
    pthread_mutex_lock(&g.lock);
    g.init = false;
    g.declared = false;
    memset(g.ldd, 0, sizeof g.ldd);
    memset(g.read, 0, sizeof g.read);
    pthread_mutex_unlock(&g.lock);
}
