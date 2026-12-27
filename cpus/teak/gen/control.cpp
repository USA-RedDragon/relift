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
    };
    for (auto [base, size] : {std::pair{0, 1}, {0x4d80, 4}, {0xdb80, 128}, {0xdf80, 128},
                              {0x0400, 256}, {0x0200, 512}, {0x0a00, 512}, {0xd7d8, 8},
                              {0x0010, 16}, {0x43c0, 1}, {0x4380, 1}, {0x2900, 256}, {0x2d00, 256},
                              {0x3900, 256}, {0x3d00, 256}, {0x0500, 256}, {0x5dd0, 16},
                              {0x5f45, 3}, {0x5dfd, 3}, {0x0023, 1}, {0x0001, 1}, {0x8971, 1}, {0x8979, 1},
                              {0x4180, 64}, {0x5020, 16}, {0x53e0, 16}, {0x5400, 16}, {0x57e0, 16},
                              {0x6d00, 256}, {0x7d00, 256}, {0xd3c8, 8}, {0xd2dc, 4}, {0xd6dc, 4},
                              {0xd29c, 4}, {0xd69c, 4}}) {
        for (int word = base; word < base + size; ++word) {
            const unsigned pc = word * 4;
            memory.ProgramWrite(pc, word);
            const unsigned imm = (((unsigned(word) * 0x91afu) ^ 0xaaaau) | 1) & 65535;
            memory.ProgramWrite(pc + 1, imm);
            for (int trial = 0; trial < 8; ++trial) {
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
                unsigned addr = rng() & 0x7fff;
                state.sp = rng();
                state.r[7] = rng();
                unsigned kind = 0;
                switch (base) {
                case 0x6d00: case 0x7d00:
                    state.page &= 127;
                    addr = (state.page << 8) | (word & 255);
                    kind = base == 0x6d00 ? 1 : 2;
                    break;
                case 0xd3c8: case 0xd2dc: case 0xd6dc:
                    state.r[7] = addr - imm;
                    kind = base == 0xd3c8 ? 2 : 1;
                    break;
                case 0xd29c: case 0xd69c:
                    state.sp = addr;
                    kind = 1;
                    break;
                }
                const unsigned before = rng() & 65535;
                if (kind) memory.DataWrite(addr, before);
                std::printf("%d", word);
                dump();
                cpu.Run(1);
                dump();
                std::printf(" %u %u %u %u %u\n", state.pc, kind, addr, before,
                            kind ? unsigned(memory.DataRead(addr)) : before);
            }
        }
    }
}
