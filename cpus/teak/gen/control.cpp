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
                    unsigned(state.Lc()), state.Get<Teakra::mod0>() & 0x3ffu,
                    state.Get<Teakra::mod1>() & 0xf000u, unsigned(state.Get<Teakra::mod2>()),
                    state.Get<Teakra::mod3>() & 0xef7fu, state.Get<Teakra::stt2>() & 0xf00fu,
                    unsigned(state.fc1));
        for (auto v : {state.x[1], state.y[1], state.Get<Teakra::ar0>(), state.Get<Teakra::ar1>(),
                       state.Get<Teakra::arp0>(), state.Get<Teakra::arp1>(),
                       state.Get<Teakra::arp2>(), state.Get<Teakra::arp3>(), state.mixp, state.p0h_cbs})
            std::printf(" %u", unsigned(v));
    };
    unsigned word, form, imm, length;
    while (std::scanf("%u%u%u%u", &word, &form, &imm, &length) == 4) {
        const unsigned pc = word * 4;

        for (int trial = 0; trial < 8; ++trial) {
            state = {};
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
            if (form == 242) {
                auto& address = state.a[(word >> 8) & 1];
                address = rng() & 0x1ffff;
                memory.ProgramWrite(address, rng() & 3);
                memory.ProgramWrite(address + 1, rng());
            }
            memory.ProgramWrite(pc, word);
            memory.ProgramWrite(pc + 1, imm);
            fetches = length;
            if (form == 265 || form == 266) {
                for (auto& v : state.a) v &= 0x3ffff;
                for (auto& v : state.b) v &= 0x3ffff;
            }
            std::printf("%u", word);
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
