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
                       state.modi, state.modj, state.pcmhi, state.ie})
            std::printf(" %u", unsigned(v));
    };
    for (auto [base, size] : {std::pair{0, 1}, {0x4d80, 4}, {0xdb80, 128}, {0xdf80, 128},
                              {0x0400, 256}, {0x0200, 512}, {0x0a00, 512}, {0xd7d8, 8},
                              {0x0010, 16}, {0x43c0, 1}, {0x4380, 1}}) {
        for (int word = base; word < base + size; ++word) {
            memory.ProgramWrite(0, word);
            for (int trial = 0; trial < 8; ++trial) {
                state.pc = 0;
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
