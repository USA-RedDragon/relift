#include <ares/ares.hpp>
#include <component/processor/v30mz/v30mz.hpp>
#include <algorithm>
#include <csetjmp>
#include <csignal>
#include <map>
#include <iostream>
#include <unistd.h>
#include "json.hpp"

using namespace ares;

static uint64_t mix(uint64_t x) {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

struct Access { uint32_t addr, value; char kind; uint64_t t; };

struct Sim : V30MZ {
  std::map<uint32_t, uint8_t> mem;
  std::map<uint32_t, uint8_t> ports;
  std::vector<Access> log;
  uint64_t cycles = 0;
  bool seeded = false;
  uint64_t seed = 0;
  uint32_t memWidth = 2, memSpeed = 1, ioWidthV = 2, ioSpeedV = 1;

  auto irq(u8 vector) -> void { interrupt(vector, InterruptSource::INT); }
  auto fetchAddr() const -> uint32_t { return (PS * 16 + (u16)(PFP - 1)) & 0xfffff; }

  auto step(u32 clocks) -> void override { cycles += clocks; }
  auto width(n20) -> u32 override { return memWidth == 1 ? Byte : Word; }
  auto speed(n20) -> n32 override { return memSpeed; }
  auto ioWidth(n16) -> u32 override { return ioWidthV == 1 ? Byte : Word; }
  auto ioSpeed(n16) -> n32 override { return ioSpeedV; }

  uint8_t peek(uint32_t a) const {
    a &= 0xfffff;
    auto it = mem.find(a);
    if(it != mem.end()) return it->second;
    if(seeded) return (uint8_t)mix(seed ^ ((uint64_t)a << 8));
    return 0;
  }
  uint8_t peekPort(uint32_t p) const {
    p &= 0xffff;
    auto it = ports.find(p);
    if(it != ports.end()) return it->second;
    return (uint8_t)mix(seed ^ 0x5a5a0000ull ^ p);
  }

  auto read(n20 address) -> n8 override {
    uint32_t a = (uint32_t)address & 0xfffff;
    uint8_t v = peek(a);
    log.push_back({a, v, a == fetchAddr() ? 'f' : 'r', cycles});
    return v;
  }
  auto write(n20 address, n8 data) -> void override {
    uint32_t a = (uint32_t)address & 0xfffff;
    mem[a] = (uint8_t)data;
    log.push_back({a, (uint32_t)(uint8_t)data, 'w', cycles});
  }
  auto in(n16 port) -> n8 override {
    uint8_t v = peekPort((uint16_t)port);
    log.push_back({(uint32_t)(uint16_t)port, v, 'i', cycles});
    return v;
  }
  auto out(n16 port, n8 data) -> void override {
    ports[(uint16_t)port] = (uint8_t)data;
    log.push_back({(uint32_t)(uint16_t)port, (uint32_t)(uint8_t)data, 'o', cycles});
  }
};

static uint64_t U(const JV& o, const char* k) { auto p = o.get(k); return p ? p->asU64() : 0; }

static const char* kRegs[] = {"AX", "CX", "DX", "BX", "SP", "BP", "SI", "DI", "ES", "CS", "SS", "DS", "IP", "PSW"};

static u16* slot(Sim& z, int i) {
  switch(i) {
  case 0: return &z.AW; case 1: return &z.CW; case 2: return &z.DW; case 3: return &z.BW;
  case 4: return &z.SP; case 5: return &z.BP; case 6: return &z.IX; case 7: return &z.IY;
  case 8: return &z.DS1; case 9: return &z.PS; case 10: return &z.SS; case 11: return &z.DS0;
  default: return &z.PC;
  }
}

static void setState(Sim& z, const JV& s) {
  z.power();
  for(int i = 0; i < 13; i++) *slot(z, i) = (u16)U(s, kRegs[i]);
  z.PSW = (u16)U(s, "PSW");
  z.state.halt = U(s, "HALT") != 0;
}

static Str getState(Sim& z) {
  Str o = "{";
  for(int i = 0; i < 13; i++) {
    if(i) o += ",";
    o += "\"" + Str(kRegs[i]) + "\":" + std::to_string(*slot(z, i));
  }
  o += ",\"PSW\":" + std::to_string((u16)z.PSW);
  o += ",\"HALT\":" + std::to_string(z.state.halt ? 1 : 0);
  o += "}";
  return o;
}

static void fillQueue(Sim& z) {
  z.PF.flush();
  for(uint32_t i = 0; i < 16; i++) z.PF.write(z.peek(z.PS * 16 + (u16)(z.PC + i)));
  z.PFP = z.PC + 16;
  z.PFW = 0;
}

static bool isString(uint8_t op) {
  return (op >= 0x6c && op <= 0x6f) || (op >= 0xa4 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf);
}

static sigjmp_buf trapped;

static void onTrap(int) { siglongjmp(trapped, 1); }

static void runCase(Sim& z, const JV& t, FILE* out) {
  z.mem.clear();
  z.ports.clear();
  z.log.clear();
  z.cycles = 0;
  z.seeded = t.get("fill_seed") != nullptr;
  z.seed = U(t, "fill_seed");
  z.memWidth = t.get("mem_width") ? (uint32_t)U(t, "mem_width") : 2;
  z.memSpeed = t.get("mem_speed") ? (uint32_t)U(t, "mem_speed") : 1;
  z.ioWidthV = t.get("io_width") ? (uint32_t)U(t, "io_width") : 2;
  z.ioSpeedV = t.get("io_speed") ? (uint32_t)U(t, "io_speed") : 1;
  if(auto m = t.get("mem")) for(auto& e : m->a) z.mem[(uint32_t)e.a[0].asU64() & 0xfffff] = (uint8_t)e.a[1].asU64();
  static const JV empty;
  const JV* regs = t.get("regs");
  setState(z, regs ? *regs : empty);
  uint32_t cs0 = z.PS, ip0 = z.PC;
  uint32_t steps = 0;
  if(sigsetjmp(trapped, 1)) {
    Str o = "{";
    if(auto n = t.get("name")) o += "\"name\":\"" + n->s + "\",";
    o += "\"error\":\"host trap\"}\n";
    fputs(o.c_str(), out);
    return;
  }
  bool repeat = false;
  if(t.get("irq")) {
    fillQueue(z);
    z.irq((u8)U(t, "irq"));
  } else {
    fillQueue(z);
    z.instruction();
    steps = 1;
    while(z.state.prefix && steps < 20) {
      if(isString(z.opcode)) { repeat = true; break; }
      fillQueue(z);
      z.instruction();
      steps++;
    }
    if(repeat) z.PC -= z.prefix.count;
  }

  std::vector<uint32_t> written;
  for(auto& a : z.log)
    if(a.kind == 'w') written.push_back(a.addr);
  std::sort(written.begin(), written.end());
  written.erase(std::unique(written.begin(), written.end()), written.end());

  Str o = "{";
  if(auto n = t.get("name")) o += "\"name\":\"" + n->s + "\",";
  o += "\"cs0\":" + std::to_string(cs0) + ",\"ip0\":" + std::to_string(ip0);
  o += ",\"final\":" + getState(z) + ",\"cycles\":" + std::to_string(z.cycles);
  o += ",\"steps\":" + std::to_string(steps);
  o += ",\"repeat\":" + std::to_string(repeat ? 1 : 0);
  o += ",\"bus\":[";
  bool first = true;
  for(auto& a : z.log) {
    if(a.kind == 'f') continue;
    if(!first) o += ",";
    first = false;
    o += "[" + std::to_string(a.addr) + ",1," + std::to_string(a.value) + ",\"" + a.kind + "\"," + std::to_string(a.t) + "]";
  }
  o += "],\"mem\":[";
  for(size_t i = 0; i < written.size(); i++) {
    if(i) o += ",";
    o += "[" + std::to_string(written[i]) + "," + std::to_string(z.mem[written[i]]) + "]";
  }
  o += "]}\n";
  fputs(o.c_str(), out);
}

int main(int argc, char** argv) {
  (void)argc; (void)argv;
  FILE* out = fdopen(dup(1), "w");
  dup2(2, 1);
  static Sim z;
  signal(SIGFPE, onTrap);

  std::string line;
  while(std::getline(std::cin, line)) {
    if(line.find_first_not_of(" \t\r\n") == std::string::npos) continue;
    JP p{line.data(), line.data() + line.size()};
    JV v;
    if(!p.parse(v) || v.t != JV::Obj) { fputs("{\"error\":\"bad json\"}\n", out); continue; }
    runCase(z, v, out);
  }
  fflush(out);
  return 0;
}
