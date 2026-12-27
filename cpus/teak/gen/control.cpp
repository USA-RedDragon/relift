#include <cstdio>
#include <random>
#include "interpreter.h"
#include "shared_memory.h"

int main() {
    Teakra::CoreTiming timer;
    Teakra::SharedMemory ram;
    Teakra::MemoryInterfaceUnit miu;
    Teakra::MemoryInterface memory(ram, miu);
    Teakra::RegisterState state;
    Teakra::Interpreter cpu(timer, state, memory);
    std::mt19937 rng(0x71ea);
    auto dump = [&] {
        for (auto v : {state.ps[0], state.ps[1], state.stepi, state.stepj, state.page,
                       state.modi, state.modj, state.pcmhi, state.ie, state.ext[0], state.ext[1],
                       state.ext[2], state.ext[3], state.sv, state.prpage, state.vtr0, state.vtr1})
            std::printf(" %u", unsigned(v));
        std::printf(" %u %u %u %u", state.p[0], state.p[1], unsigned(state.pe[0]), unsigned(state.pe[1]));
        std::printf(" %u %u %u %u", unsigned(state.r[6]), unsigned(state.repc), unsigned(state.stepi0), unsigned(state.stepj0));
    };
    for (auto [base, size] : {std::pair{0, 1}, {0x4d80, 4}, {0xdb80, 128}, {0xdf80, 128},
                              {0x0400, 256}, {0x0200, 512}, {0x0a00, 512}, {0xd7d8, 8},
                              {0x0010, 16}, {0x43c0, 1}, {0x4380, 1}, {0x2900, 256}, {0x2d00, 256},
                              {0x3900, 256}, {0x3d00, 256}, {0x0500, 256}, {0x5dd0, 16},
                              {0x5f45, 3}, {0x5dfd, 3}, {0x0023, 1}, {0x0001, 1}, {0x8971, 1}, {0x8979, 1}}) {
        for (int word = base; word < base + size; ++word) {
            memory.ProgramWrite(0, word);
            memory.ProgramWrite(1, (unsigned(word) * 0x91afu) ^ 0xaaaau);
            for (int trial = 0; trial < 8; ++trial) {
                state.pc = 0;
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
                std::printf("%d", word);
                dump();
                cpu.Run(1);
                dump();
                std::printf(" %u\n", state.pc);
            }
        }
    }
}
