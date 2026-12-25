#include <cstdint>
#include <cstdio>
#include <cstdarg>
#include <string>
#include <vector>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef int32_t s32;
typedef uint32_t offs_t;

struct Acc { u16 addr; u8 val; bool write; };

static std::vector<Acc> g_log;
static u8 g_prog[0x1000];
static std::vector<u16> g_prog_reads;
static u8 g_xram[0x100];
static u8 g_pins[7];

struct program_space {
    u8 read_byte(offs_t a) {
        a &= 0xfff;
        g_prog_reads.push_back(a);
        return g_prog[a];
    }
};

struct rom_view_t {
    bool exists() const { return false; }
    void disable() {}
    void select(int) {}
};

struct t0_clk_t {
    bool isnull() const { return false; }
    void operator()(u32) { g_log.push_back({0x1207, 1, true}); }
};

class mcs48_cpu_device {
public:
    typedef void (mcs48_cpu_device::*mcs48_ophandler)();
    enum expander_op {
        EXPANDER_OP_READ = 0,
        EXPANDER_OP_WRITE = 1,
        EXPANDER_OP_OR = 2,
        EXPANDER_OP_AND = 3
    };

    u16 m_prevpc = 0;
    u16 m_pc = 0;
    u8 m_a = 0;
    u8 *m_regptr = nullptr;
    u8 m_psw = 0;
    bool m_f1 = false;
    u16 m_a11 = 0;
    u8 m_p1 = 0xff;
    u8 m_p2 = 0xff;
    u8 m_ea = 0;
    u8 m_timer = 0;
    u8 m_prescaler = 0;
    u8 m_t1_history = 0;
    u8 m_sts = 0;
    u8 m_dbbi = 0;
    u8 m_dbbo = 0;
    bool m_irq_state = false;
    bool m_irq_polled = false;
    bool m_irq_in_progress = false;
    bool m_timer_overflow = false;
    bool m_timer_flag = false;
    bool m_tirq_enabled = false;
    bool m_xirq_enabled = false;
    u8 m_timecount_enabled = 0;
    bool m_flags_enabled = false;
    bool m_dma_enabled = false;
    s32 m_icount = 0;
    u8 m_dataptr[256] = {};
    u8 m_feature_mask = 0x03;
    int m_ram_size = 64;
    program_space m_program;
    rom_view_t m_rom_view;
    t0_clk_t m_t0_clk_func;

    static const mcs48_ophandler s_mcs48_opcodes[256];

    u32 clock() const { return 6000000; }
    void logerror(const char *, ...) {}
    void standard_irq_callback(int, u16) {}

    u8 program_r(offs_t a) { return m_program.read_byte(a); }
    u8 ram_r(offs_t a) { return m_dataptr[a & (m_ram_size - 1)]; }
    void ram_w(offs_t a, u8 v) { m_dataptr[a & (m_ram_size - 1)] = v; }
    u8 ext_r(offs_t a) {
        u8 v = g_xram[a & 0xff];
        g_log.push_back({u16(0x1100 | (a & 0xff)), v, false});
        return v;
    }
    void ext_w(offs_t a, u8 v) {
        g_xram[a & 0xff] = v;
        g_log.push_back({u16(0x1100 | (a & 0xff)), v, true});
    }
    u8 port_r(offs_t a) {
        u8 v = g_pins[a];
        g_log.push_back({u16(0x1200 + a), v, false});
        return v;
    }
    void port_w(offs_t a, u8 v) { g_log.push_back({u16(0x1200 + a), v, true}); }
    int test_r(offs_t a) {
        u8 v = g_pins[4 + a];
        g_log.push_back({u16(0x1204 + a), v, false});
        return v;
    }
    u8 bus_r() {
        u8 v = g_pins[0];
        g_log.push_back({0x1200, v, false});
        return v;
    }
    void bus_w(u8 v) { g_log.push_back({0x1200, v, true}); }
    void prog_w(int v) { g_log.push_back({0x1203, u8(v), true}); }

    u8 opcode_fetch();
    u8 argument_fetch();
    void update_regptr();
    void update_ea();
    void push_pc_psw();
    void pull_pc_psw();
    void pull_pc();
    void execute_add(u8 dat);
    void execute_addc(u8 dat);
    void execute_jmp(u16 address);
    void execute_call(u16 address);
    void execute_jcc(bool result);
    u8 p2_mask();
    void expander_operation(expander_op operation, u8 port);
    void check_irqs();
    void burn_cycles(int count);
#include "mcs48-handlers.inc"
};

#define OPHANDLER(_name) void mcs48_cpu_device::_name()
#define TIMER_ENABLED   0x01
#define COUNTER_ENABLED 0x02
#define C_FLAG          0x80
#define A_FLAG          0x40
#define F_FLAG          0x20
#define B_FLAG          0x10
#define STS_IBF         0x02
#define STS_OBF         0x01
#define P2_OBF          0x10
#define P2_NIBF         0x20
#define P2_DRQ          0x40
#define P2_NDACK        0x80
#define ENABLE_FLAGS    0x01
#define ENABLE_DMA      0x02
#define MB_FEATURE      0x01
#define EXT_BUS_FEATURE 0x02
#define UPI41_FEATURE   0x04
#define I802X_FEATURE   0x08
#define R0              m_regptr[0]
#define R1              m_regptr[1]
#define R2              m_regptr[2]
#define R3              m_regptr[3]
#define R4              m_regptr[4]
#define R5              m_regptr[5]
#define R6              m_regptr[6]
#define R7              m_regptr[7]
#define debugger_instruction_hook(x)

#include "mcs48-body.inc"

static uint64_t g_rng;

static u32 rnd() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return u32(g_rng >> 11);
}

static std::string state(const mcs48_cpu_device &c, bool initial) {
    char buf[512];
    snprintf(buf, sizeof buf,
             "{\"a\":%u,\"psw\":%u,\"f1\":%u,\"mb\":%u,\"iip\":%u,\"xie\":%u,\"tie\":%u,\"tf\":%u,"
             "\"tovf\":%u,\"ten\":%u,\"cen\":%u,\"pre\":%u,\"t\":%u,\"t1h\":%u,\"p1\":%u,\"p2\":%u,\"pc\":%u",
             c.m_a, c.m_psw, c.m_f1, c.m_a11 >> 11, c.m_irq_in_progress, c.m_xirq_enabled,
             c.m_tirq_enabled, c.m_timer_flag, c.m_timer_overflow,
             (c.m_timecount_enabled & TIMER_ENABLED) ? 1 : 0, (c.m_timecount_enabled & COUNTER_ENABLED) ? 1 : 0,
             c.m_prescaler, c.m_timer, c.m_t1_history & 1, c.m_p1, c.m_p2, c.m_pc);
    std::string s = buf;
    s += ",\"ram\":[";
    for (int i = 0; i < c.m_ram_size; i++) {
        s += std::to_string(c.m_dataptr[i]);
        if (i + 1 < c.m_ram_size) s += ",";
    }
    s += "]";
    if (initial) {
        s += ",\"pins\":[";
        for (int i = 0; i < 7; i++) {
            s += std::to_string(g_pins[i]);
            if (i < 6) s += ",";
        }
        s += "],\"xram\":[";
        for (int i = 0; i < 256; i++) {
            s += std::to_string(g_xram[i]);
            if (i < 255) s += ",";
        }
        s += "]";
    }
    return s + "}";
}

static void randomize(mcs48_cpu_device &c, int ram) {
    c.m_ram_size = ram;
    c.m_a = rnd();
    c.m_psw = (rnd() & 0xf7);
    c.m_f1 = rnd() & 1;
    c.m_a11 = (rnd() & 1) << 11;
    c.m_irq_in_progress = rnd() & 1;
    c.m_xirq_enabled = rnd() & 1;
    c.m_tirq_enabled = rnd() & 1;
    c.m_timer_flag = rnd() & 1;
    c.m_timer_overflow = c.m_tirq_enabled ? (rnd() & 1) : 0;
    c.m_timecount_enabled = (rnd() & 1) ? TIMER_ENABLED : 0;
    c.m_prescaler = rnd() & 0x1f;
    c.m_timer = (rnd() & 3) == 0 ? 0xff : rnd();
    c.m_t1_history = rnd() & 1;
    c.m_p1 = rnd();
    c.m_p2 = rnd();
    c.m_pc = rnd() & 0xfff;
    for (int i = 0; i < ram; i++) c.m_dataptr[i] = rnd();
    for (int i = 0; i < 0x1000; i++) g_prog[i] = rnd();
    for (int i = 0; i < 0x100; i++) g_xram[i] = rnd();
    for (int i = 0; i < 4; i++) g_pins[i] = rnd();
    for (int i = 4; i < 7; i++) g_pins[i] = rnd() & 1;
    c.update_regptr();
}

static void emit(int op, int entry, const std::string &ini, mcs48_cpu_device &c, int cycles) {
    printf("{\"op\":%d,\"entry\":%d,\"initial\":%s,\"final\":%s,\"cycles\":%d,\"prog\":[", op, entry,
           ini.c_str(), state(c, false).c_str(), cycles);
    for (size_t i = 0; i < g_prog_reads.size(); i++)
        printf("%s[%u,%u]", i ? "," : "", g_prog_reads[i], g_prog[g_prog_reads[i]]);
    printf("],\"bus\":[");
    for (size_t i = 0; i < g_log.size(); i++)
        printf("%s[%u,%u,%d]", i ? "," : "", g_log[i].addr, g_log[i].val, g_log[i].write ? 1 : 0);
    printf("]}\n");
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: mcs48-step N SEED [RAM]\n");
        return 2;
    }
    int n = atoi(argv[1]);
    g_rng = strtoull(argv[2], nullptr, 0) * 2654435761u + 1;
    int ram = argc > 3 ? atoi(argv[3]) : 64;
    static mcs48_cpu_device cpu;
    for (int op = 0; op < 256; op++) {
        for (int i = 0; i < n; i++) {
            mcs48_cpu_device &c = cpu;
            randomize(c, ram);
            g_prog[c.m_pc] = op;
            std::string ini = state(c, true);
            g_log.clear();
            g_prog_reads.clear();
            c.m_icount = 0;
            c.m_prevpc = c.m_pc;
            if (op == 0x86) g_log.push_back({0x1206, u8(g_pins[6]), false});
            c.m_irq_state = g_pins[6] != 0;
            unsigned opcode = c.opcode_fetch();
            (c.*mcs48_cpu_device::s_mcs48_opcodes[opcode])();
            emit(op, -1, ini, c, -c.m_icount);
        }
    }
    for (int e = 0; e < 2; e++) {
        for (int i = 0; i < n; i++) {
            mcs48_cpu_device &c = cpu;
            randomize(c, ram);
            c.m_irq_in_progress = false;
            if (e == 0) {
                c.m_xirq_enabled = true;
                g_pins[6] = 1;
            } else {
                c.m_xirq_enabled = false;
                g_pins[6] = 0;
                c.m_tirq_enabled = true;
                c.m_timer_overflow = true;
            }
            std::string ini = state(c, true);
            g_log.clear();
            g_prog_reads.clear();
            c.m_icount = 0;
            c.m_irq_state = g_pins[6] != 0;
            c.check_irqs();
            emit(-1, e, ini, c, -c.m_icount);
        }
    }
    return 0;
}
