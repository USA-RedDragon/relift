#include <cstdio>
#include <random>
#include "interpreter.h"
#include "shared_memory.h"

#include <vector>
struct Event { unsigned write, address, data; };
static std::vector<Event> events;
static unsigned fetches;
static uint16_t data_ram[65536];
namespace Teakra {
MemoryInterface::MemoryInterface(SharedMemory& ram, MemoryInterfaceUnit& unit)
    : shared_memory(ram), memory_interface_unit(unit) {}
u16 MemoryInterface::ProgramRead(u32 pc) const {
    u16 v = shared_memory.ReadWord(pc);
    if (fetches) --fetches;
    else events.push_back({2, pc, v});
    return v;
}
void MemoryInterface::ProgramWrite(u32 pc, u16 word) {
    events.push_back({3, pc, word});
    shared_memory.WriteWord(pc, word);
}
u16 MemoryInterface::DataRead(u16 address, bool) {
    events.push_back({0, address, data_ram[address]});
    return data_ram[address];
}
void MemoryInterface::DataWrite(u16 address, u16 value, bool) {
    events.push_back({1, address, value});
    data_ram[address] = value;
}
}

int main() {
    Teakra::CoreTiming timer;
    Teakra::SharedMemory ram;
    Teakra::MemoryInterfaceUnit miu;
    Teakra::MemoryInterface memory(ram, miu);
    Teakra::RegisterState state;
    Teakra::Interpreter cpu(timer, state, memory);
    std::mt19937 rng(0x71ea);
    for (auto& v : data_ram) v = rng();
    auto dump = [&] {
        for (auto v : {state.ps[0], state.ps[1], state.stepi, state.stepj, state.page,
                       state.modi, state.modj, state.pcmhi, state.ie, state.ext[0], state.ext[1],
                       state.ext[2], state.ext[3], state.sv, state.prpage, state.vtr0, state.vtr1})
            std::printf(" %u", unsigned(v));
        std::printf(" %u %u %u %u", state.p[0], state.p[1], unsigned(state.pe[0]), unsigned(state.pe[1]));
        std::printf(" %u %u %u %u", unsigned(state.r[6]), unsigned(state.repc), unsigned(state.stepi0), unsigned(state.stepj0));
        std::printf(" %u", (unsigned(state.fz) << 0) |
                            (unsigned(state.fm) << 1) |
                            (unsigned(state.fn) << 2) |
                            (unsigned(state.fc0) << 3) |
                            (unsigned(state.fv) << 4) |
                            (unsigned(state.fe) << 5) |
                            (unsigned(state.flm) << 6) |
                            (unsigned(state.fvl) << 7) |
                            (unsigned(state.fr) << 8) |
                            (unsigned(state.iu[0]) << 9) |
                            (unsigned(state.iu[1]) << 10));
        std::printf(" %u %u", unsigned(state.r[7]), unsigned(state.sp));
        for (auto v : {state.a[0], state.a[1], state.b[0], state.b[1]})
            std::printf(" %llu", static_cast<unsigned long long>(v));
        for (unsigned i = 0; i < 6; ++i) std::printf(" %u", unsigned(state.r[i]));
        std::printf(" %u %u %u %u %u %u %u %u %u", unsigned(state.y[0]), unsigned(state.x[0]),
                    unsigned(state.bkrep_stack[0].lc), state.Get<Teakra::mod0>() & 0x3ffu,
                    state.Get<Teakra::mod1>() & 0xf000u, unsigned(state.Get<Teakra::mod2>()),
                    state.Get<Teakra::mod3>() & 0xef7fu, state.Get<Teakra::stt2>() & 0xf00fu,
                    unsigned(state.fc1));
        for (auto v : {state.x[1], state.y[1], state.Get<Teakra::ar0>(), state.Get<Teakra::ar1>(),
                       state.Get<Teakra::arp0>(), state.Get<Teakra::arp1>(),
                       state.Get<Teakra::arp2>(), state.Get<Teakra::arp3>(), state.mixp, state.p0h_cbs})
            std::printf(" %u", unsigned(v));
        for (auto v : {state.r0b, state.r1b, state.r4b, state.r7b, state.stepib, state.stepjb,
                       state.modib, state.modjb, state.stepi0b, state.stepj0b, state.repcs})
            std::printf(" %u", unsigned(v));
        std::printf(" %llu %llu", static_cast<unsigned long long>(state.a1s), static_cast<unsigned long long>(state.b1s));
        auto alt = state;
        alt.ShadowRestore();
        alt.ShadowSwap();
        std::printf(" %u", unsigned(alt.fz | alt.fm<<1 | alt.fn<<2 | alt.fc0<<3 | alt.fv<<4 |
                                    alt.fe<<5 | alt.flm<<6 | alt.fvl<<7 | alt.fr<<8));
        for (auto v : {alt.fc1,alt.pcmhi,alt.ps[0],alt.ps[1],alt.page,
                       uint16_t(alt.Get<Teakra::mod0>() & 0xe3),uint16_t(alt.Get<Teakra::mod1>() & 0xf000),
                       alt.Get<Teakra::mod2>(),uint16_t(alt.Get<Teakra::mod3>() & 0xf00),
                       alt.Get<Teakra::ar0>(),alt.Get<Teakra::ar1>(),alt.Get<Teakra::arp0>(),
                       alt.Get<Teakra::arp1>(),alt.Get<Teakra::arp2>(),alt.Get<Teakra::arp3>()})
            std::printf(" %u", unsigned(v));
        std::printf(" %u", unsigned(state.rep));
        for (unsigned i = 0; i < 4; ++i) {
            auto& f = state.bkrep_stack[i];
            std::printf(" %u %u %u", f.start & 65535, f.end & 65535, (f.start >> 16) | ((f.end >> 16) << 8));
            if (i) std::printf(" %u", unsigned(f.lc));
        }
    };
    unsigned key, word, form, imm, length, pc;
    while (std::scanf("%u%u%u%u%u%u", &key, &word, &form, &imm, &length, &pc) == 6) {

        constexpr int shifts[] = {0, 16, -16, 32, -32, 39, -39, 40, -40, 41, -41, -32768, 32767};
        int directed = word == 0x4980 || word == 0x4984 || word == 0x9060 || word == 0xd7e7 || word == 0x94d4;
        constexpr uint16_t reverse_inputs[] = {1, 0, 0x8000, 0xffff};
        bool bitrev = word == 0x5ebf || word == 0xd7ef || word == 0xd7e7;
        if (bitrev) directed = std::size(reverse_inputs);
        if (word == 0xd280) directed = std::size(shifts) * 8 + 1;
        bool direct = word == 0x4990 || word == 0x4998 || word == 0x5da0 || word == 0x5da8;
        bool pair = word == 0xd294 || word == 0x0d80 || word == 0x8464 || word == 0x0d81;
        bool wrap = word == 0x9028 || word == 0x9030 || word == 0x0688 || word == 0x5e4d || word == 0x5e6d || word == 0x5e60;
        bool alias = (form == 217 || form == 223) && (word & 31) == (8 | (word >> 5 & 31)) &&
                     (word >> 5 & 31) >= 1 && (word >> 5 & 31) <= 5;
        bool mac = word == 0x8061 || word == 0xca00 || word == 0xca01 || (word & 0xfff1) == 0x5ea0;
        if (direct || pair || wrap || alias) directed = 1;
        if (direct && word != 0x4990) directed = 2;
        if (mac) directed = word == 0x5eaa ? 33 : 32;
        if (word == 0x906c || word == 0x0039 || word == 0x5b1a || word == 0x8c60) directed = 1;
        bool inclusive = word == 0x8468 || word == 0x8668 || word == 0x8868 || word == 0x8a68;
        if (inclusive || word == 0x6f80 || word == 0xd590 || word == 0x45a0) directed = 1;
        if (word == 0x8961) directed = 3;
        bool irq = word == 0 || word == 0x4380 || word == 0x43c0 || word == 0x0c01 || word == 0x45d0;
        if (irq) directed = 256;
        std::mt19937 saved;
        for (int trial = 0; trial < 8 + directed; ++trial) {
            if (trial == 8) saved = rng;
            state = {};
            state.Set<Teakra::mod0>(rng());
            state.Set<Teakra::mod1>(rng());
            state.Set<Teakra::mod2>(rng());
            state.Set<Teakra::mod3>(rng());
            state.Set<Teakra::ar0>(rng());
            state.Set<Teakra::ar1>(rng());
            state.Set<Teakra::arp0>(rng());
            state.Set<Teakra::arp1>(rng());
            state.Set<Teakra::arp2>(rng());
            state.Set<Teakra::arp3>(rng());
            state.Set<Teakra::stt0>(rng());
            state.fr = rng() & 1;
            state.pcmhi = rng() & 3;
            state.ShadowStore();
            state.ShadowSwap();
            state.r0b = rng(); state.r1b = rng(); state.r4b = rng(); state.r7b = rng();
            state.stepib = rng() & 127; state.stepjb = rng() & 127;
            state.modib = rng() & 511; state.modjb = rng() & 511;
            state.stepi0b = rng(); state.stepj0b = rng(); state.repcs = rng();
            state.Set<Teakra::mod0>(rng());
            state.Set<Teakra::mod1>(rng());
            state.Set<Teakra::mod2>(rng());
            state.Set<Teakra::mod3>(rng());
            state.Lc() = rng();
            state.fc1 = rng() & 1;
            state.x[0] = rng();
            state.y[0] = rng();
            for (auto& v : state.r) v = rng();
            auto random_acc = [&]() -> uint64_t {
                uint64_t raw = ((uint64_t(rng() & 255) << 32) | rng());
                if (trial == 0) raw = 0;
                if (trial == 1) raw = 0x7fffffffff;
                if (trial == 2) raw = 0x8000000000;
                return raw & (1ull << 39) ? raw | 0xffffff0000000000ull : raw;
            };
            for (auto& v : state.a) v = random_acc();
            for (auto& v : state.b) v = random_acc();
            state.a1s = random_acc(); state.b1s = random_acc();
            state.pc = pc;
            state.fz = rng() & 1;
            state.fm = rng() & 1;
            state.fn = rng() & 1;
            state.fc0 = rng() & 1;
            state.fv = rng() & 1;
            state.fe = rng() & 1;
            state.flm = rng() & 1;
            state.fvl = rng() & 1;
            state.fr = rng() & 1;
            state.iu[0] = rng() & 1;
            state.iu[1] = rng() & 1;

            state.r[6] = rng();
            state.repc = rng();
            state.stepi0 = rng();
            state.stepj0 = rng();
            state.prpage = 0;
            for (auto& v : state.ext) v = rng();
            state.sv = rng();
            state.vtr0 = rng();
            state.vtr1 = rng();
            for (auto& v : state.p) v = rng();
            for (auto& v : state.pe) v = rng() & 1;
            state.ps[0] = rng() & 3;
            state.ps[1] = rng() & 3;
            state.stepi = rng() & 127;
            state.stepj = rng() & 127;
            state.page = rng() & 255;
            state.modi = rng() & 511;
            state.modj = rng() & 511;
            state.pcmhi = rng() & 3;
            state.ie = rng() & 1;
            state.sp = rng();
            state.mixp = rng();
            state.p0h_cbs = rng();
            state.x[1] = rng();
            state.y[1] = rng();
            state.Set<Teakra::ar0>(rng());
            state.Set<Teakra::ar1>(rng());
            state.Set<Teakra::arp0>(rng());
            state.Set<Teakra::arp1>(rng());
            state.Set<Teakra::arp2>(rng());
            state.Set<Teakra::arp3>(rng());
            if (trial == 7) state.Set<Teakra::mod2>(0);
            else for (auto offsets : {&state.aroffset, &state.arpoffseti, &state.arpoffsetj})
                for (auto& off : *offsets) if (off == 2) off = trial & 1 ? 3 : 1;
            if ((form >= 89 && form <= 95) || form == 106 || (form >= 153 && form <= 155)) {
                state.bcn = trial % 4 + (form == 106 || form == 94 || form == 95);
                state.lp = state.bcn != 0;
                for (auto& f : state.bkrep_stack) {
                    f.start = rng() & 0x3ffff;
                    f.end = rng() & 0x3ffff;
                    if (f.end + 1 == pc + length) f.end ^= 1;
                    f.lc = rng();
                }
                if (form == 92 || form == 93) {
                    uint16_t p = form == 92 ? state.r[state.arrn[word & 3]] : state.sp;
                    data_ram[p++] = (rng() & 0x7fff) | ((state.lp || trial) ? 0x8000 : 0);
                    for (unsigned i = 0; i < 3; ++i) data_ram[p++] = rng();
                }
            }
            if (form == 113 || form == 115 || form == 116 || form == 119) {
                data_ram[uint16_t(state.sp + state.cpc)] = rng() & 3;
                data_ram[uint16_t(state.sp + !state.cpc)] = rng();
            }
            if (form == 242) {
                auto& address = state.a[(word >> 8) & 1];
                address = rng() & 0x1ffff;
                memory.ProgramWrite(address, rng() & 3);
                memory.ProgramWrite(address + 1, rng());
            }
            if (form == 0 || form == 89 || form == 104 || form == 105 || (form >= 107 && form <= 113) || (form == 225 && (word & 31) == 12)) {
                state.rep = trial < 3;
                state.repc = trial;
                state.bcn = trial < 2 ? 0 : (trial % 3) + 1;
                state.lp = state.bcn != 0;
                if (state.lp) {
                    auto& f = state.bkrep_stack[state.bcn-1];
                    f.end = pc + length - 1 - (trial == 2);
                    f.start = (pc + 0x1ff42) & 0x3ffff;
                    f.lc = (trial & 1) ? 0 : 123;
                }
            }
            memory.ProgramWrite(pc, word);
            memory.ProgramWrite(pc + 1, imm);
            fetches = length;
            if (form == 265 || form == 266) {
                for (auto& v : state.a) v &= 0x3ffff;
                for (auto& v : state.b) v &= 0x3ffff;
            }
            if (form == 164 && imm >= 16) state.flm = 1;
            if (trial >= 8) {
                rng = saved;
                state.Set<Teakra::mod0>(0);
                state.Set<Teakra::mod2>(0xff);
                state.flm = 0;
                state.a[0] = word == 0x4980 ? 0x80000000u : 0;
                state.a[1] = word == 0x4984 ? 0x80000000u : 0;
                state.b[0] = word == 0x9060 ? ~uint64_t(0) : 0;
                state.b[1] = 0;
                if (direct || pair || wrap || alias || mac) {
                    state.Set<Teakra::mod1>(0);
                    state.Set<Teakra::mod2>(0);
                    state.pcmhi = 0;
                }
                if (direct) {
                    state.Set<Teakra::mod2>(1);
                    state.modi = 5;
                    state.r[0] = word == 0x4990 || word == 0x4998 ? 4 : 0;
                    if (trial == 9) state.r[0] = word == 0x4998 ? 0xfffe : 2;
                    state.fr = 0;
                }
                if (pair) {
                    state.Set<Teakra::arp0>(0x0021);
                    state.Set<Teakra::mod2>(0x0011);
                    state.modi = state.modj = state.r[0] = state.r[4] = 5;
                    state.fr = 1;
                }
                if (wrap) {
                    state.r[0] = word == 0x9030 ? 0 : 0xffff;
                    state.sp = word == 0x5e4d ? 0 : 0xffff;
                    if (word == 0x5e6d || word == 0x5e60) data_ram[0xffff] = 0xa55a;
                }
                if (alias) state.r[word & 7] = 0xffff;
                if (mac) {
                    unsigned n = trial - 8;
                    state.Set<Teakra::mod0>((n & 16) ? 2 : 0);
                    state.Set<Teakra::arp0>(0x0129);
                    state.r[0] = 0xffff;
                    state.r[4] = 0x200;
                    data_ram[0xffff] = 0x8001;
                    data_ram[0] = 0xfffe;
                    data_ram[0x200] = 0x8123;
                    data_ram[0x201] = 0xff09;
                    state.ps[0] = n & 3;
                    state.ps[1] = (n >> 2) & 3;
                    state.p[0] = 0x7fffffff;
                    state.p[1] = 0x80000001;
                    state.pe[0] = 0;
                    state.pe[1] = 1;
                    state.x[0] = state.r[6] = 0x8001;
                    state.x[1] = 0xff02;
                    state.y[0] = 0xfffe;
                    state.y[1] = 0x8003;
                    state.a[0] = state.b[0] = 0x7fffffffffull;
                    state.fvl = state.flm = 0;
                }
                if (word == 0x5eaa && trial == 40) state.r[6] = state.y[0] = 0xffff;
                if (word == 0x0039 || word == 0x5b1a || word == 0x8c60) {
                    state.fz = state.fm = state.fn = state.fc0 = state.fv = state.fe = 0;
                    state.flm = state.fvl = state.fr = state.iu[0] = state.iu[1] = 0;
                    state.pe[0] = state.pe[1] = 0;
                    state.Set<Teakra::mod2>(0);
                    state.Set<Teakra::arp0>(0);
                    state.r[0] = state.r[4] = 0x20;
                    state.a[0] = word == 0x5b1a ? 0x80000000u : 0x12345678;
                    data_ram[0x20] = 0xabcd;
                }
                if (word == 0x906c) {
                    state.Set<Teakra::mod0>(2);
                    state.b[0] = 0x7fffffffffull;
                    state.p[0] = state.p[1] = 1;
                    state.ps[0] = state.ps[1] = state.pe[0] = state.pe[1] = 0;
                    state.fz = state.fm = state.fn = state.fc0 = state.fv = state.fe = 0;
                    state.flm = state.fvl = state.fr = state.iu[0] = state.iu[1] = 0;
                }
                if (inclusive || word == 0x6f80 || word == 0xd590 || word == 0x45a0) {
                    state.Set<Teakra::mod1>(0);
                    state.Set<Teakra::mod2>(0);
                    state.Set<Teakra::arp0>(word == 0x6f80 ? 0x0108 : 0);
                    state.r[0] = state.r[4] = 0x42;
                    state.a[0] = 0x10002;
                    state.a[1] = 0x80001234;
                    state.b[0] = 0x3ffff;
                    state.vtr0 = 0x8001;
                    state.vtr1 = 3;
                    if (inclusive) {
                        state.a[0] = state.a[1] = 6;
                        state.mixp = 0x7777;
                    }
                    if (word == 0x6f80) {
                        state.r[0] = 0x10;
                        state.r[4] = 0x20;
                        data_ram[0x20] = 0x7fff;
                        data_ram[0x10] = 1;
                        data_ram[0x21] = 0xffff;
                        data_ram[0x11] = 1;
                    }
                }
                if (word == 0x8961) state.r[6] = 0x7fff + trial - 8;
                if (bitrev) {
                    state.r[7] = reverse_inputs[trial - 8];
                    if (word == 0xd7ef) state.Set<Teakra::mod2>(0x80ff);
                }
                if (word == 0x94d4) {
                    state.Set<Teakra::mod2>(0);
                    state.r[4] = 1;
                    state.fn = state.fr = 0;
                }
                if (word == 0xd280) {
                    bool clamp = trial == 8 + directed - 1;
                    int i = clamp ? 0 : trial - 8;
                    state.sv = uint16_t(shifts[i / 8]);
                    state.b[0] = clamp ? 0x80000000u : (i & 1) ? ~uint64_t(0) : 1;
                    state.Set<Teakra::mod0>((i & 2) | ((i & 4) << 5));
                    state.fz = state.fm = state.fn = state.fc0 = state.fv = state.fe = 0;
                    state.fvl = state.fr = state.iu[0] = state.iu[1] = 0;
                }
            }
            unsigned lines = 0, vector = 0;
            if (irq && trial >= 8) {
                unsigned i = trial - 8;
                lines = i & 15;
                vector = (0x23123 + i) | ((i & 4) ? 0x80000000u : 0);
                state.ie = word != 0x4380;
                for (unsigned k = 0; k < 3; ++k) {
                    state.im[k] = (i >> (4 + k)) & 1;
                    state.ic[k] = (i >> ((k + 1) % 4)) & 1;
                    if (lines & (1 << k)) cpu.SignalInterrupt(k);
                }
                state.imv = (i >> 7) & 1;
                if (lines & 8) cpu.SignalVectoredInterrupt(vector & 0x3ffff, vector >> 31);
                state.cpc = (i >> 1) & 1;
                if (word != 0x45d0) state.sp = (i & 1) ? 1 : 0xffff;
                else {
                    data_ram[uint16_t(state.sp + state.cpc)] = i & 3;
                    data_ram[uint16_t(state.sp + !state.cpc)] = 0x6060 + i;
                }
            }
            std::printf("%u %u %u", key, lines, vector);
            dump();
            events.clear();
            cpu.Run(1);
            dump();
            std::printf(" %u %zu", state.pc, events.size());
            for (auto e : events) std::printf(" %u %u %u", e.write, e.address, e.data);
            std::printf("\n");
        }
    }
}