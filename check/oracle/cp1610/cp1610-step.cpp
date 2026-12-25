#include "emu.h"

#define private public
#define protected public
#include "cp1610.cpp"
#undef private
#undef protected

#include <cinttypes>
#include <random>

u32 cp1610_disassembler::opcode_alignment() const {
    return 1;
}

offs_t cp1610_disassembler::disassemble(std::ostream &, offs_t, const data_buffer &, const data_buffer &) {
    return 1;
}

namespace {

std::mt19937 rng(1610);

uint16_t word() {
    return uint16_t(rng() & 0xFFFF);
}

struct snap {
    uint16_t r[8];
    uint8_t flags;
    bool intr;
};

snap take(cp1610_cpu_device &c) {
    snap s;
    for (int i = 0; i < 8; i++)
        s.r[i] = c.m_r[i];
    s.flags = c.m_flags & 0xF0;
    s.intr = c.m_intr_enabled;
    return s;
}

void put(FILE *f, const char *key, const snap &s, const std::map<uint16_t, uint16_t> &ram) {
    std::fprintf(f, "\"%s\":{\"r\":[", key);
    for (int i = 0; i < 8; i++)
        std::fprintf(f, "%s%u", i ? "," : "", unsigned(s.r[i]));
    std::fprintf(f, "],\"sw\":%u,\"i\":%d,\"ram\":[", unsigned(s.flags), s.intr ? 1 : 0);
    bool first = true;
    for (auto &kv : ram) {
        std::fprintf(f, "%s[%u,%u]", first ? "" : ",", unsigned(kv.first), unsigned(kv.second));
        first = false;
    }
    std::fprintf(f, "]}");
}

void one(FILE *f, const char *cls, unsigned n, const std::vector<uint16_t> &code, bool irq) {
    machine_config mc;
    cp1610_cpu_device c(mc, "cpu", nullptr, 894886);
    c.device_start();
    uint16_t bext = word();
    c.m_read_bext.fn = [bext](int e) { return uint8_t((bext >> (e & 15)) & 1); };
    c.m_read_iab.fn = []() { return uint16_t(0x1004); };
    c.bus.fresh = word;
    for (int i = 0; i < 8; i++)
        c.m_r[i] = word();
    c.m_flags = uint8_t(word() & 0xF0);
    c.m_intr_enabled = (word() & 1) != 0;
    c.m_reset_pending = false;
    c.m_intr_pending = false;
    c.m_intrm_pending = irq;
    uint16_t pc = c.m_r[7];
    for (size_t i = 0; i < code.size(); i++) {
        c.bus.mem[uint16_t(pc + i)] = code[i];
        c.bus.initial[uint16_t(pc + i)] = code[i];
    }
    snap ini = take(c);
    c.m_icount = 1;
    c.execute_run();
    snap fin = take(c);
    std::map<uint16_t, uint16_t> touched;
    for (auto &kv : c.bus.initial)
        touched[kv.first] = c.bus.mem[kv.first];
    for (auto &e : c.bus.log)
        touched[e.addr] = c.bus.mem[e.addr];
    std::fprintf(f, "{\"name\":\"%s %u\",", cls, n);
    put(f, "initial", ini, c.bus.initial);
    std::fprintf(f, ",");
    put(f, "final", fin, touched);
    std::fprintf(f, ",\"cycles\":%d,\"irq\":%d,\"bext\":%u,\"taken\":%d,\"bus\":[", 1 - c.m_icount, irq ? 1 : 0,
                 unsigned(bext), (irq && !c.m_intrm_pending) ? 1 : 0);
    for (size_t i = 0; i < c.bus.log.size(); i++) {
        auto &e = c.bus.log[i];
        std::fprintf(f, "%s[%u,%u,\"%s\"]", i ? "," : "", unsigned(e.addr), unsigned(e.value), e.write ? "w" : "r");
    }
    std::fprintf(f, "]}\n");
}

}

int main(int argc, char **argv) {
    unsigned per = argc > 1 ? unsigned(std::strtoul(argv[1], nullptr, 10)) : 40;
    FILE *f = stdout;
    char cls[32];
    for (unsigned op = 0; op < 0x400; op++) {
        std::snprintf(cls, sizeof cls, "%03x", op);
        unsigned count = op == 0x004 ? per * 16 : per;
        for (unsigned n = 0; n < count; n++) {
            if (op == 0x004) {
                uint16_t a1 = uint16_t((word() & 0xFC) | ((n & 0xC) << 6) | (n & 3));
                one(f, cls, n, {uint16_t(op), a1, word()}, false);
            } else {
                one(f, cls, n, {uint16_t(op), word(), word()}, false);
            }
        }
    }
    for (unsigned op = 0x280; op < 0x400; op++) {
        std::snprintf(cls, sizeof cls, "sdbd %03x", op);
        for (unsigned n = 0; n < per; n++)
            one(f, cls, n, {0x001, uint16_t(op), word(), word()}, false);
    }
    for (unsigned n = 0; n < per * 64; n++) {
        uint16_t op = uint16_t(word() & 0x3FF);
        if (op == 0x001)
            op = 0x034;
        one(f, "irq", n, {op, word(), word()}, true);
    }
    return 0;
}
