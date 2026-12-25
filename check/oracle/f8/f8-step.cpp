#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

typedef uint8_t u8;
typedef int8_t s8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint32_t offs_t;

struct Acc { u32 addr; u8 val; bool write; };

static std::vector<Acc> g_log;
static std::vector<u16> g_prog_reads;
static u8 g_mem[0x10000];
static u8 g_ports[0x100];
static u8 g_scratch[64];
static u16 g_vector;
static u16 *g_pc0;

struct program_cache {
    u8 read_byte(offs_t a) {
        a &= 0xffff;
        u8 v = g_mem[a];
        if (a == *g_pc0)
            g_prog_reads.push_back(a);
        else
            g_log.push_back({a, v, false});
        return v;
    }
    void write_byte(offs_t a, u8 v) {
        a &= 0xffff;
        g_mem[a] = v;
        g_log.push_back({a, v, true});
    }
};

struct scratch_cache {
    u8 read_byte(offs_t a) { return g_scratch[a & 0x3f]; }
    void write_byte(offs_t a, u8 v) { g_scratch[a & 0x3f] = v; }
};

struct io_specific {
    u8 read_byte(offs_t a) {
        a &= 0xff;
        u8 v = g_ports[a];
        g_log.push_back({0x10100u + a, v, false});
        return v;
    }
    void write_byte(offs_t a, u8 v) {
        a &= 0xff;
        g_log.push_back({0x10100u + a, v, true});
    }
};

struct romc08_t {
    u8 operator()() { return 0; }
};

struct int_cycle_t {
    u16 operator()() {
        g_log.push_back({0x10200u, u8(g_vector & 0xff), false});
        g_log.push_back({0x10201u, u8(g_vector >> 8), false});
        return g_vector;
    }
};

#define F8_INPUT_LINE_INT_REQ 1
#define debugger_instruction_hook(x)

class f8_cpu_device {
public:
    u16 m_pc0 = 0;
    u16 m_pc1 = 0;
    u16 m_dc0 = 0;
    u16 m_dc1 = 0;
    u8 m_a = 0;
    u8 m_w = 0;
    u8 m_is = 0;
    u8 m_dbus = 0;
    u16 m_io = 0;
    u16 m_irq_vector = 0;
    program_cache m_program;
    scratch_cache m_r;
    io_specific m_ios;
    romc08_t m_romc08_callback;
    int_cycle_t m_int_cycle;
    int m_icount = 0;
    int m_irq_request = 0;
    u16 m_debug_pc = 0;

    void logerror(const char *, ...) {}
    void standard_irq_callback(int, u16) {}

    void CLR_OZCS();
    void SET_SZ(u8 n);
    u8 do_add(u8 n, u8 m, u8 c = 0);
    u8 do_add_decimal(u8 augend, u8 addend);
    void ROMC_00(int insttim);
    void ROMC_01();
    void ROMC_02();
    void ROMC_03(int insttim);
    void ROMC_04();
    void ROMC_05();
    void ROMC_06();
    void ROMC_07();
    void ROMC_08();
    void ROMC_09();
    void ROMC_0A();
    void ROMC_0B();
    void ROMC_0C();
    void ROMC_0D();
    void ROMC_0E();
    void ROMC_0F();
    void ROMC_10();
    void ROMC_11();
    void ROMC_12();
    void ROMC_13();
    void ROMC_14();
    void ROMC_15();
    void ROMC_16();
    void ROMC_17();
    void ROMC_18();
    void ROMC_19();
    void ROMC_1A();
    void ROMC_1B();
    void ROMC_1C(int insttim);
    void ROMC_1D();
    void ROMC_1E();
    void ROMC_1F();
    void illegal();
    void f8_lr_a_ku();
    void f8_lr_a_kl();
    void f8_lr_a_qu();
    void f8_lr_a_ql();
    void f8_lr_ku_a();
    void f8_lr_kl_a();
    void f8_lr_qu_a();
    void f8_lr_ql_a();
    void f8_lr_k_p();
    void f8_lr_p_k();
    void f8_lr_a_is();
    void f8_lr_is_a();
    void f8_pk();
    void f8_lr_p0_q();
    void f8_lr_q_dc();
    void f8_lr_dc_q();
    void f8_lr_dc_h();
    void f8_lr_h_dc();
    void f8_sr_1();
    void f8_sl_1();
    void f8_sr_4();
    void f8_sl_4();
    void f8_lm();
    void f8_st();
    void f8_com();
    void f8_lnk();
    void f8_di();
    void f8_ei();
    void f8_pop();
    void f8_lr_w_j();
    void f8_lr_j_w();
    void f8_inc();
    void f8_li();
    void f8_ni();
    void f8_oi();
    void f8_xi();
    void f8_ai();
    void f8_ci();
    void f8_in();
    void f8_out();
    void f8_pi();
    void f8_jmp();
    void f8_dci();
    void f8_nop();
    void f8_xdc();
    void f8_ds_r(int r);
    void f8_ds_isar();
    void f8_ds_isar_i();
    void f8_ds_isar_d();
    void f8_lr_a_r(int r);
    void f8_lr_a_isar();
    void f8_lr_a_isar_i();
    void f8_lr_a_isar_d();
    void f8_lr_r_a(int r);
    void f8_lr_isar_a();
    void f8_lr_isar_i_a();
    void f8_lr_isar_d_a();
    void f8_lisu(int e);
    void f8_lisl(int e);
    void f8_lis(int i);
    void f8_bt(int e);
    void f8_am();
    void f8_amd();
    void f8_nm();
    void f8_om();
    void f8_xm();
    void f8_cm();
    void f8_adc();
    void f8_br7();
    void f8_bf(int t);
    void f8_ins_0(int n);
    void f8_ins_1(int n);
    void f8_outs_0(int n);
    void f8_outs_1(int n);
    void f8_as(int r);
    void f8_as_isar();
    void f8_as_isar_i();
    void f8_as_isar_d();
    void f8_asd(int r);
    void f8_asd_isar();
    void f8_asd_isar_i();
    void f8_asd_isar_d();
    void f8_xs(int r);
    void f8_xs_isar();
    void f8_xs_isar_i();
    void f8_xs_isar_d();
    void f8_ns(int r);
    void f8_ns_isar();
    void f8_ns_isar_i();
    void f8_ns_isar_d();
    void execute_run();
};

static constexpr u8 S = 0x01;
static constexpr u8 C = 0x02;
static constexpr u8 Z = 0x04;
static constexpr u8 O = 0x08;
static constexpr u8 I = 0x10;
static constexpr int cS = 4;
static constexpr int cL = 6;

#include "f8-body.inc"

static uint64_t g_rng;

static u32 rnd() {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return u32(g_rng >> 11);
}

static std::string state(const f8_cpu_device &c, u16 pc) {
    char buf[256];
    snprintf(buf, sizeof buf, "{\"a\":%u,\"w\":%u,\"is\":%u,\"pc\":%u,\"pc1\":%u,\"dc0\":%u,\"dc1\":%u,\"r\":[", c.m_a,
             c.m_w, c.m_is, pc, c.m_pc1, c.m_dc0, c.m_dc1);
    std::string s = buf;
    for (int i = 0; i < 64; i++) {
        s += std::to_string(g_scratch[i]);
        if (i < 63) s += ",";
    }
    return s + "]}";
}

static void randomize(f8_cpu_device &c) {
    c.m_a = rnd();
    c.m_w = rnd() & 0x1f;
    c.m_is = rnd() & 0x3f;
    c.m_pc0 = rnd();
    c.m_pc1 = rnd();
    do {
        c.m_dc0 = rnd();
    } while (u16(c.m_dc0 - c.m_pc0) < 8);
    c.m_dc1 = rnd();
    g_vector = rnd();
    for (int i = 0; i < 64; i++) g_scratch[i] = rnd();
    for (int i = 0; i < 0x10000; i++) g_mem[i] = rnd();
    for (int i = 0; i < 0x100; i++) g_ports[i] = rnd();
}

static void emit(int op, int entry, const std::string &ini, const std::string &fin, int cycles, bool prog) {
    printf("{\"op\":%d,\"entry\":%d,\"initial\":%s,\"final\":%s,\"cycles\":%d,\"prog\":[", op, entry, ini.c_str(),
           fin.c_str(), cycles);
    size_t n = prog && !g_prog_reads.empty() ? g_prog_reads.size() - 1 : 0;
    for (size_t i = 0; i < n; i++) printf("%s[%u,%u]", i ? "," : "", g_prog_reads[i], g_mem[g_prog_reads[i]]);
    printf("],\"bus\":[");
    for (size_t i = 0; i < g_log.size(); i++)
        printf("%s[%u,%u,%d]", i ? "," : "", g_log[i].addr, g_log[i].val, g_log[i].write ? 1 : 0);
    printf("]}\n");
}

static void step(f8_cpu_device &c, int op, bool irq) {
    u16 pc = c.m_pc0;
    g_mem[pc] = op;
    g_log.clear();
    g_prog_reads.clear();
    g_prog_reads.push_back(pc);
    c.m_dbus = op;
    c.m_pc0 = pc + 1;
    c.m_icount = 1;
    c.m_irq_request = irq ? 1 : 0;
    c.execute_run();
}

int main(int argc, char **argv) {
    if (argc < 3) {
        fprintf(stderr, "usage: f8-step N SEED\n");
        return 2;
    }
    int n = atoi(argv[1]);
    g_rng = strtoull(argv[2], nullptr, 0) * 2654435761u + 1;
    static f8_cpu_device cpu;
    g_pc0 = &cpu.m_pc0;
    for (int op = 0; op < 256; op++) {
        for (int i = 0; i < n; i++) {
            f8_cpu_device &c = cpu;
            randomize(c);
            std::string ini = state(c, c.m_pc0);
            step(c, op, false);
            emit(op, -1, ini, state(c, u16(c.m_pc0 - 1)), 1 - c.m_icount, true);
        }
    }
    for (int i = 0; i < n; i++) {
        f8_cpu_device &c = cpu;
        randomize(c);
        c.m_w |= I;
        std::string ini = state(c, u16(c.m_pc0 + 1));
        step(c, 0x2b, true);
        emit(-1, 0, ini, state(c, u16(c.m_pc0 - 1)), 1 - c.m_icount, false);
    }
    return 0;
}
