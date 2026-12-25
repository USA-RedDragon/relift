//! minx-step: random single-instruction cases for MAME's minx core (the
//! unmodified src/devices/cpu/minx files, BSD-3-Clause, Wilbert Pol, built
//! over shim/emu.h). For every opcode of the base, 0xCE and 0xCF pages it
//! runs N seeded random states through one `execute_one` and prints one
//! JSON case per line: the registers before and after, every memory byte
//! the instruction touched (its value before, and after), the bus accesses
//! in order and the clock count. Part of relift, MIT.
//!
//!     minx-step N SEED [base|ce|cf]

#define private public
#define protected public
#include "minx.h"
#include "minxd.h"
#undef private
#undef protected

#include <cstdlib>
#include <cstring>
#include <map>

static uint64_t mix(uint64_t x) {
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

/// The memory of one case: bytes are random until the core first touches
/// them, then remembered.
struct Memory {
    uint64_t seed;
    std::map<uint32_t, uint8_t> initial;
    std::map<uint32_t, uint8_t> current;

    uint8_t fresh(uint32_t a) {
        auto it = current.find(a);
        if (it != current.end()) return it->second;
        uint8_t v = (uint8_t)mix(seed ^ ((uint64_t)a << 20));
        initial[a] = v;
        current[a] = v;
        return v;
    }
    void put(uint32_t a, uint8_t v) {
        if (!initial.count(a)) initial[a] = v;
        current[a] = v;
    }
};

static uint8_t rd(void *c, uint32_t a) { return ((Memory *)c)->fresh(a); }
static void wr(void *c, uint32_t a, uint8_t v) {
    Memory *m = (Memory *)c;
    m->fresh(a);
    m->current[a] = v;
}

/// Logical PC and CB to the physical address, as the core forms it.
static uint32_t phys(uint16_t pc, uint8_t cb) {
    return (pc & 0x8000) ? ((uint32_t)cb << 15) | (pc & 0x7FFF) : pc;
}

static void regs(minx_cpu_device &c, const char *key) {
    std::printf("\"%s\":{\"ba\":%u,\"hl\":%u,\"ix\":%u,\"iy\":%u,\"sp\":%u,\"pc\":%u,"
                "\"br\":%u,\"ep\":%u,\"xp\":%u,\"yp\":%u,\"nb\":%u,\"cb\":%u,\"sc\":%u,\"cc\":%u}",
                key, c.m_BA, c.m_HL, c.m_X, c.m_Y, c.m_SP, c.m_PC, c.m_N, c.m_I, c.m_XI, c.m_YI,
                c.m_U, c.m_V, c.m_F, c.m_E >> 4);
}

static void ram(const std::map<uint32_t, uint8_t> &m, const char *key) {
    std::printf("\"%s\":[", key);
    bool first = true;
    for (auto &kv : m) {
        std::printf("%s[%u,%u]", first ? "" : ",", kv.first, kv.second);
        first = false;
    }
    std::printf("]");
}

int main(int argc, char **argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usage: minx-step N SEED [base|ce|cf]\n");
        return 2;
    }
    int n = std::atoi(argv[1]);
    uint64_t seed = std::strtoull(argv[2], nullptr, 0);
    const char *only = argc > 3 ? argv[3] : nullptr;
    machine_config mc;
    minx_cpu_device cpu(mc, "minx", nullptr, 4000000);
    cpu.device_start();
    static const char *names[3] = {"base", "ce", "cf"};
    for (int page = 0; page < 3; page++) {
        if (only && std::strcmp(only, names[page]) != 0) continue;
        for (int op = 0; op < 256; op++) {
            if (page == 0 && (op == 0xCE || op == 0xCF)) continue;
            for (int k = 0; k < n; k++) {
                uint64_t s = mix(seed ^ mix(((uint64_t)page << 40) | ((uint64_t)op << 32) | (uint64_t)k));
                uint64_t r = s;
                auto next = [&]() { r = mix(r); return r; };
                Memory mem;
                mem.seed = next();
                cpu.shim_space.read_cb = rd;
                cpu.shim_space.write_cb = wr;
                cpu.shim_space.ctx = &mem;
                cpu.m_BA = (uint16_t)next();
                cpu.m_HL = (uint16_t)next();
                cpu.m_X = (uint16_t)next();
                cpu.m_Y = (uint16_t)next();
                cpu.m_SP = (uint16_t)next();
                cpu.m_N = (uint8_t)next();
                cpu.m_I = (uint8_t)next();
                cpu.m_XI = (uint8_t)next();
                cpu.m_YI = (uint8_t)next();
                uint8_t sc = (uint8_t)next();
                if (next() % 4 != 0) sc &= ~0x30;
                cpu.m_F = sc;
                cpu.m_E = (uint8_t)(next() & 0xF0);
                uint16_t pc;
                if (next() & 1) {
                    pc = (uint16_t)(0x8000 + next() % 0x7FF0);
                } else {
                    pc = (uint16_t)(0x0100 + next() % 0x7EF0);
                }
                cpu.m_V = (uint8_t)next();
                cpu.m_U = (next() % 4 != 0) ? cpu.m_V : (uint8_t)next();
                cpu.m_PC = pc;
                cpu.m_halted = 0;
                cpu.m_interrupt_pending = 0;
                uint32_t at = phys(pc, cpu.m_V);
                uint8_t bytes[4];
                int i = 0;
                if (page == 1) bytes[i++] = 0xCE;
                if (page == 2) bytes[i++] = 0xCF;
                bytes[i++] = (uint8_t)op;
                while (i < 4) bytes[i++] = (uint8_t)next();
                for (int j = 0; j < 4; j++) mem.put(at + j, bytes[j]);
                std::printf("{\"page\":\"%s\",\"op\":%d,\"case\":%d,", names[page], op, k);
                regs(cpu, "initial");
                std::printf(",");
                cpu.shim_space.log.clear();
                cpu.m_icount = 10000;
                cpu.execute_one();
                int cycles = 10000 - cpu.m_icount;
                ram(mem.initial, "ram");
                std::printf(",");
                regs(cpu, "final");
                std::printf(",");
                ram(mem.current, "ram_final");
                std::printf(",\"cycles\":%d,\"accesses\":[", cycles);
                bool first = true;
                for (auto &a : cpu.shim_space.log) {
                    std::printf("%s[%d,%u,%u]", first ? "" : ",", a.write ? 1 : 0, a.addr, a.value);
                    first = false;
                }
                std::printf("]}\n");
            }
        }
    }
    return 0;
}

u32 minx_disassembler::opcode_alignment() const { return 1; }

offs_t minx_disassembler::disassemble(std::ostream &, offs_t, const data_buffer &, const data_buffer &) {
    return 1;
}
