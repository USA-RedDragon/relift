#include <ares/ares.hpp>
#include <component/processor/tlcs900h/tlcs900h.hpp>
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

struct Access { uint32_t addr, size, value; bool write, code; uint64_t t; };

struct Sim : TLCS900H {
  std::map<uint32_t, uint8_t> mem;
  std::vector<Access> log;
  uint64_t cycles = 0;
  uint32_t fill = 0;
  bool seeded = false;
  uint64_t seed = 0;
  uint32_t busWidth = 16;
  uint32_t wait = 1;
  uint64_t hidden = 0;
  bool queued = false;
  bool ngpBus = false;
  uint8_t codeSpeed = 0, dataSpeed = 0;
  uint32_t codePage = 0;

  auto entry(uint32_t a) const -> uint32_t {
    uint32_t p = (a & 0xffffff) >> 8;
    return p == codePage || p == ((codePage + 1) & 0xffff) ? codeSpeed : dataSpeed;
  }
  auto busCycles(uint32_t e, uint32_t a, uint32_t size) const -> uint32_t {
    if(!(e & 0x80)) return size;
    if(size == 1) return 1;
    return (size == 2 ? 1 : 2) + (a & 1);
  }

  auto step(u32 clocks) -> void override { cycles += clocks; }
  auto width(n24 a) -> u32 override {
    if(ngpBus) return entry(a) & 0x80 ? Word : Byte;
    return busWidth == 8 ? Byte : Word;
  }
  auto speed(u32 size, n24 a) -> n32 override {
    if(ngpBus) {
      uint32_t e = entry(a), k = e & 0x7f;
      if(!(e & 0x80)) return k * (size == Byte ? 1 : size == Word ? 2 : 4);
      return k * busCycles(e, a, size == Byte ? 1 : size == Word ? 2 : 4);
    }
    queued = wait <= PIC;
    return wait;
  }

  uint64_t now() const { return ngpBus ? cycles : cycles + (uint64_t)PIC + hidden; }

  uint8_t peek(uint32_t a) const {
    a &= 0xffffff;
    auto it = mem.find(a);
    if(it != mem.end()) return it->second;
    if(seeded) return (uint8_t)mix(seed ^ ((uint64_t)a << 8));
    return (uint8_t)fill;
  }

  auto read(u32 size, n24 address) -> n32 override {
    uint32_t a = (uint32_t)address & 0xffffff;
    uint32_t v = 0;
    if(queued) hidden += wait, queued = false;
    uint32_t e = entry(a), extra = 0;
    if(ngpBus) cycles += e & 0x7f, extra = (busCycles(e, a, size) - 1) * (e & 0x7f);
    for(uint32_t i = 0; i < size; i++) v |= (uint32_t)peek(a + i) << (8 * i);
    bool code = size <= 2 && a == ((r.pc.l.l0 + PIQ.size()) & 0xffffff);
    log.push_back({a, size, v, false, code, now()});
    cycles += extra;
    return v;
  }

  auto write(u32 size, n24 address, n32 data) -> void override {
    uint32_t a = (uint32_t)address & 0xffffff;
    uint32_t e = entry(a), extra = 0;
    if(ngpBus) cycles += e & 0x7f, extra = (busCycles(e, a, size) - 1) * (e & 0x7f);
    for(uint32_t i = 0; i < size; i++) mem[(a + i) & 0xffffff] = (uint8_t)(data >> (8 * i));
    log.push_back({a, size, (uint32_t)data, true, false, now()});
    cycles += extra;
  }
};

static uint64_t U(const JV& o, const char* k) { auto p = o.get(k); return p ? p->asU64() : 0; }

static const char* kBank[4] = {"XWA", "XBC", "XDE", "XHL"};

static void setState(Sim& z, const JV& s) {
  z.power();
  for(int b = 0; b < 4; b++) {
    for(int r = 0; r < 4; r++) {
      TLCS900H::DataRegister* arr = r == 0 ? z.r.xwa : r == 1 ? z.r.xbc : r == 2 ? z.r.xde : z.r.xhl;
      arr[b].l.l0 = (uint32_t)U(s, (Str(kBank[r]) + std::to_string(b)).c_str());
    }
  }
  z.r.xix.l.l0 = (uint32_t)U(s, "XIX");
  z.r.xiy.l.l0 = (uint32_t)U(s, "XIY");
  z.r.xiz.l.l0 = (uint32_t)U(s, "XIZ");
  z.r.xsp.l.l0 = (uint32_t)U(s, "XSP");
  z.r.pc.l.l0 = (uint32_t)U(s, "PC");
  for(int n = 0; n < 4; n++) {
    Str d = std::to_string(n);
    z.r.dmas[n].l.l0 = (uint32_t)U(s, ("DMAS" + d).c_str());
    z.r.dmad[n].l.l0 = (uint32_t)U(s, ("DMAD" + d).c_str());
    z.r.dmam[n].w.w0 = (uint16_t)U(s, ("DMAC" + d).c_str());
    z.r.dmam[n].w.w1 = (uint16_t)U(s, ("DMAM" + d).c_str());
  }
  z.r.intnest.l.l0 = (uint16_t)U(s, "INTNEST");
  z.store(TLCS900H::SR, (uint16_t)U(s, "SR"));
  z.store(TLCS900H::FP, (uint8_t)U(s, "FP"));
  z.HALT = U(s, "HALT") != 0;
  z.PIC = 0;
  z.PIQ.flush();
}

static void put(Str& o, const Str& k, uint64_t v, bool& first) {
  if(!first) o += ",";
  first = false;
  o += "\"" + k + "\":" + std::to_string(v);
}

static Str getState(Sim& z) {
  Str o = "{";
  bool f = true;
  for(int b = 0; b < 4; b++) {
    put(o, "XWA" + std::to_string(b), z.r.xwa[b].l.l0, f);
    put(o, "XBC" + std::to_string(b), z.r.xbc[b].l.l0, f);
    put(o, "XDE" + std::to_string(b), z.r.xde[b].l.l0, f);
    put(o, "XHL" + std::to_string(b), z.r.xhl[b].l.l0, f);
  }
  put(o, "XIX", z.r.xix.l.l0, f);
  put(o, "XIY", z.r.xiy.l.l0, f);
  put(o, "XIZ", z.r.xiz.l.l0, f);
  put(o, "XSP", z.r.xsp.l.l0, f);
  put(o, "PC", z.r.pc.l.l0, f);
  put(o, "SR", z.load(TLCS900H::SR), f);
  put(o, "FP", z.load(TLCS900H::FP), f);
  for(int n = 0; n < 4; n++) put(o, "DMAS" + std::to_string(n), z.r.dmas[n].l.l0, f);
  for(int n = 0; n < 4; n++) put(o, "DMAD" + std::to_string(n), z.r.dmad[n].l.l0, f);
  for(int n = 0; n < 4; n++) put(o, "DMAC" + std::to_string(n), z.r.dmam[n].w.w0, f);
  for(int n = 0; n < 4; n++) put(o, "DMAM" + std::to_string(n), z.r.dmam[n].w.w1, f);
  put(o, "INTNEST", z.r.intnest.w.w0, f);
  put(o, "HALT", z.HALT ? 1 : 0, f);
  o += "}";
  return o;
}

static sigjmp_buf trapped;

static void onTrap(int) { siglongjmp(trapped, 1); }

static void runCase(Sim& z, const JV& t, FILE* out) {
  z.mem.clear();
  z.log.clear();
  z.cycles = 0;
  z.hidden = 0;
  z.queued = false;
  z.fill = (uint32_t)U(t, "fill");
  z.seeded = t.get("fill_seed") != nullptr;
  z.seed = U(t, "fill_seed");
  z.busWidth = t.get("bus_width") ? (uint32_t)U(t, "bus_width") : 16;
  z.wait = t.get("wait") ? (uint32_t)U(t, "wait") : 1;
  z.ngpBus = t.get("speed_data") != nullptr;
  z.codeSpeed = (uint8_t)U(t, "speed_code");
  z.dataSpeed = (uint8_t)U(t, "speed_data");
  if(auto m = t.get("mem")) for(auto& e : m->a) z.mem[(uint32_t)e.a[0].asU64() & 0xffffff] = (uint8_t)e.a[1].asU64();
  static const JV empty;
  const JV* regs = t.get("regs");
  setState(z, regs ? *regs : empty);
  uint32_t pc0 = z.r.pc.l.l0;
  z.codePage = (pc0 & 0xffffff) >> 8;
  if(z.ngpBus) {
    z.PIC = (uint8_t)U(t, "pic");
    for(uint32_t i = 0, q = (uint32_t)U(t, "piq"); i < q && i < 4; i++) z.PIQ.write(z.peek(pc0 + i));
  }
  if(sigsetjmp(trapped, 1)) {
    Str o = "{";
    if(auto n = t.get("name")) o += "\"name\":\"" + n->s + "\",";
    o += "\"error\":\"host trap\"}\n";
    fputs(o.c_str(), out);
    return;
  }
  if(t.get("irq")) z.interrupt((uint8_t)(U(t, "irq") << 2));
  else z.instruction();

  std::vector<uint32_t> written;
  for(auto& a : z.log)
    if(a.write) for(uint32_t i = 0; i < a.size; i++) written.push_back((a.addr + i) & 0xffffff);
  std::sort(written.begin(), written.end());
  written.erase(std::unique(written.begin(), written.end()), written.end());

  Str o = "{";
  if(auto n = t.get("name")) o += "\"name\":\"" + n->s + "\",";
  o += "\"pc0\":" + std::to_string(pc0) + ",\"final\":" + getState(z) + ",\"cycles\":" + std::to_string(z.cycles);
  o += ",\"clocks\":" + std::to_string(z.now());
  o += ",\"pic\":" + std::to_string((unsigned)z.PIC);
  o += ",\"piq\":" + std::to_string((unsigned)z.PIQ.size());
  o += ",\"bus\":[";
  for(size_t i = 0; i < z.log.size(); i++) {
    auto& a = z.log[i];
    if(i) o += ",";
    o += "[" + std::to_string(a.addr) + "," + std::to_string(a.size) + "," + std::to_string(a.value) + ",\"" + (a.write ? "w" : a.code ? "f" : "r") + "\"," + std::to_string(a.t) + "]";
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