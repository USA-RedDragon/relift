#include <ngp/ngp.hpp>
#include <zlib.h>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <utility>
#include <vector>
#include <unistd.h>

extern "C" {
#include "sysfont.h"
}

namespace N = ares::NeoGeoPocket;
using ares::TLCS900H;

namespace {

struct Opt {
  std::string rom, out, script;
  uint64_t frames = 300, dumpFrom = UINT64_MAX, dumpTo = 0;
  int model = -1;
  unsigned language = 1;
  bool noBusWait = false;
  unsigned speed = 0;
} opt;

uint64_t g_frame = 0;
std::vector<uint8_t> g_rom;
std::vector<uint8_t> g_bios(0x10000, 0xff);
bool g_color = true, g_stop = false;
std::string g_stopWhy;

struct Step { uint64_t from, len; std::string control; };
std::vector<Step> g_steps;

std::string lower(std::string s) { for(auto& c : s) c = (char)tolower((unsigned char)c); return s; }

bool parseScript(const std::string& text) {
  size_t i = 0;
  while(i < text.size()) {
    size_t j = text.find_first_of(",\n", i);
    if(j == std::string::npos) j = text.size();
    std::string s = text.substr(i, j - i);
    i = j + 1;
    while(!s.empty() && isspace((unsigned char)s.back())) s.pop_back();
    while(!s.empty() && isspace((unsigned char)s.front())) s.erase(0, 1);
    if(s.empty()) continue;
    size_t colon = s.find(':');
    if(colon == std::string::npos) return false;
    std::string when = s.substr(0, colon), what = s.substr(colon + 1);
    uint64_t from = 0, len = 6;
    size_t plus = when.find('+');
    from = strtoull(when.substr(0, plus).c_str(), nullptr, 10);
    if(plus != std::string::npos) len = strtoull(when.substr(plus + 1).c_str(), nullptr, 10);
    if(what.rfind("p1.", 0) != 0) return false;
    std::string c = lower(what.substr(3));
    size_t eq = c.find('=');
    if(eq != std::string::npos) {
      if(strtod(c.substr(eq + 1).c_str(), nullptr) < 0.5) continue;
      c = c.substr(0, eq);
    }
    g_steps.push_back({from, len, c});
  }
  return true;
}

uint64_t g_inputLag = 1;

bool held(const std::string& control) {
  if(g_frame < g_inputLag) return false;
  uint64_t f = g_frame - g_inputLag;
  for(auto& s : g_steps)
    if(s.control == control && f >= s.from && f < s.from + s.len) return true;
  return false;
}

uint64_t fnvStart() { return 1469598103934665603ull; }
void fnv(uint64_t& h, uint64_t v) { h ^= v; h *= 1099511628211ull; }

struct Platform : ares::Platform {
  std::shared_ptr<vfs::directory> sysPak, cartPak;
  auto pak(ares::Node::Object node) -> std::shared_ptr<vfs::directory> override {
    if(std::dynamic_pointer_cast<ares::Core::System>(node)) return sysPak;
    return cartPak;
  }
  auto audio(ares::Node::Audio::Stream stream) -> void override {
    f64 s[2];
    while(stream->pending()) stream->read(s);
  }
  auto input(ares::Node::Input::Input node) -> void override {
    auto b = std::dynamic_pointer_cast<ares::Core::Input::Button>(node);
    if(!b) return;
    std::string n = lower((const char*)node->name());
    b->setValue(n == "debugger" ? false : held(n));
  }
} g_plat;

ares::Node::System g_root;

struct Shadow : ares::T6W28 {
  auto writePitch(u32) -> void override {}
  bool enable = false;
  uint8_t dacLeft = 0, dacRight = 0;
} g_shadow;
double g_volume[16];
std::vector<uint32_t> g_screen(160 * 152);
void onPixel(unsigned x, unsigned y, unsigned color) {
  if(x < 160 && y < 152) g_screen[y * 160 + x] = color;
}

struct Audio {
  FILE* f = nullptr;
  uint64_t hash = fnvStart(), n = 0, total = 0;
  void put(double l, double r) {
    int16_t pcm[2] = {(int16_t)(l * 32767.0), (int16_t)(r * 32767.0)};
    fnv(hash, (uint16_t)pcm[0]);
    fnv(hash, (uint16_t)pcm[1]);
    if(f) fwrite(pcm, sizeof pcm, 1, f);
    n++;
    total++;
  }
} g_mix, g_cpu;

uint64_t g_z80Writes = 0, g_cpuPsgWrites = 0;

bool g_dropSamples = false;
std::function<void()> g_snap;

void onBoundary() {
  if(!g_snap) return;
  auto snap = std::move(g_snap);
  g_snap = nullptr;
  snap();
  if(g_dropSamples) N::scheduler.exit(ares::Event::Step);
}

void onSample(double l, double r) {
  if(g_dropSamples) return;
  g_mix.put(l, r);
  double sl = 0, sr = 0;
  if(g_shadow.enable) {
    auto ch = g_shadow.clock();
    for(int i = 0; i < 4; i++) sl += g_volume[ch[i]];
    for(int i = 4; i < 8; i++) sr += g_volume[ch[i]];
    sl /= 4.0;
    sr /= 4.0;
  } else {
    sl = g_shadow.dacLeft / 255.0;
    sr = g_shadow.dacRight / 255.0;
  }
  g_cpu.put(sl, sr);
}

void onIoWrite(unsigned a, unsigned d) {
  switch(a & 0xff) {
  case 0xa0: g_shadow.writeRight(d); g_cpuPsgWrites++; break;
  case 0xa1: g_shadow.writeLeft(d); g_cpuPsgWrites++; break;
  case 0xa2: g_shadow.dacRight = d; g_cpuPsgWrites++; break;
  case 0xa3: g_shadow.dacLeft = d; g_cpuPsgWrites++; break;
  case 0xb8:
    if(d == 0x55) g_shadow.enable = true;
    if(d == 0xaa) g_shadow.enable = false;
    break;
  }
}

void onZ80Psg(unsigned, unsigned) { g_z80Writes++; }

constexpr uint32_t SYSCALL(unsigned n) { return 0xff1000u + 0x10u * n; }
constexpr uint32_t VECTOR(unsigned k) { return 0xff2000u + 0x10u * k; }
constexpr unsigned SYSCALLS = 0x1b, CALL_CLOCKS = 64;
uint64_t g_calls[SYSCALLS], g_forwarded = 0, g_unset = 0;

uint8_t peek(uint32_t a) {
  a &= 0xffffff;
  if(a >= 0x4000 && a < 0x7000) return N::cpu.ram[a - 0x4000];
  if(a >= 0x7000 && a < 0x8000) return N::apu.ram[a - 0x7000];
  if(a >= 0x200000 && a < 0x400000) return N::cartridge.flash[0] ? (uint8_t)N::cartridge.flash[0].rom.read(a - 0x200000) : 0;
  if(a >= 0x800000 && a < 0xa00000) return N::cartridge.flash[1] ? (uint8_t)N::cartridge.flash[1].rom.read(a - 0x800000) : 0;
  if(a >= 0xff0000) return g_bios[a & 0xffff];
  return 0;
}

void poke(uint32_t a, uint8_t v) {
  a &= 0xffffff;
  if(a >= 0x4000 && a < 0x7000) { N::cpu.ram[a - 0x4000] = v; return; }
  if(a >= 0x7000 && a < 0x8000) { N::apu.ram[a - 0x7000] = v; return; }
  if(a >= 0x8000 && a < 0xc000) { N::kge.write(a, v); return; }
  if(a < 0x100) { N::cpu.writeIO(a, v); return; }
}

uint32_t ld32(uint32_t a) { return peek(a) | peek(a + 1) << 8 | peek(a + 2) << 16 | (uint32_t)peek(a + 3) << 24; }
void st32(uint32_t a, uint32_t v) { for(unsigned i = 0; i < 4; i++) poke(a + i, (uint8_t)(v >> (8 * i))); }

uint8_t reg8(unsigned i, unsigned byte) {
  TLCS900H::DataRegister* banks[4] = {N::cpu.r.xwa, N::cpu.r.xbc, N::cpu.r.xde, N::cpu.r.xhl};
  return (uint8_t)(banks[i][3].l.l0 >> (8 * byte));
}
uint32_t reg32(unsigned i) {
  TLCS900H::DataRegister* banks[4] = {N::cpu.r.xwa, N::cpu.r.xbc, N::cpu.r.xde, N::cpu.r.xhl};
  return banks[i][3].l.l0;
}
void setRA3(uint8_t v) { N::cpu.r.xwa[3].b.b0 = v; }
void setRWA3(uint16_t v) { N::cpu.r.xwa[3].w.w0 = v; }
enum { R_XWA, R_XBC, R_XDE, R_XHL };

void stop(const std::string& why) {
  if(!g_stop) g_stopWhy = why;
  g_stop = true;
}

N::CPU::Interrupt* intOf(unsigned i, bool high) {
  auto& c = N::cpu;
  N::CPU::Interrupt* lo[11] = {&c.int0, &c.int4, &c.int6, &c.intt0, &c.intt2, &c.inttr4, &c.inttr6, &c.intrx0, &c.intrx1, &c.inttc0, &c.inttc2};
  N::CPU::Interrupt* hi[11] = {&c.intad, &c.int5, &c.int7, &c.intt1, &c.intt3, &c.inttr5, &c.inttr7, &c.inttx0, &c.inttx1, &c.inttc1, &c.inttc3};
  return high ? hi[i] : lo[i];
}

void setLevel(unsigned which, uint8_t level) {
  static const struct { unsigned reg; bool high; } src[7] = {{0, false}, {1, false}, {1, true}, {3, false}, {3, true}, {4, false}, {4, true}};
  auto s = src[which];
  auto* me = intOf(s.reg, s.high);
  auto* other = intOf(s.reg, !s.high);
  uint8_t keep = (uint8_t)((other->priority & 7u) | (other->pending ? 8u : 0));
  uint8_t mine = (uint8_t)((level & 7u) | (me->pending ? 8u : 0));
  N::cpu.writeIO(0x70 + s.reg, s.high ? (uint8_t)(keep | mine << 4) : (uint8_t)(mine | keep << 4));
}

bool flashChip(unsigned chip, N::Flash** f) {
  if(chip > 1 || !N::cartridge.flash[chip]) return false;
  *f = &N::cartridge.flash[chip];
  return true;
}

void syscall(unsigned n) {
  if(n < SYSCALLS) g_calls[n]++;
  N::cpu.step(CALL_CLOCKS);
  N::Flash* f = nullptr;
  switch(n) {
  case 0x00: stop("VECT_SHUTDOWN"); break;
  case 0x01: N::cpu.writeIO(0x80, reg8(R_XBC, 1) > 4 ? 4 : reg8(R_XBC, 1)); break;
  case 0x02: {
    auto& r = N::cpu.rtc;
    uint8_t v[7] = {(uint8_t)r.year, (uint8_t)r.month, (uint8_t)r.day, (uint8_t)r.hour, (uint8_t)r.minute, (uint8_t)r.second,
                    (uint8_t)((r.weekday & 15u) | (r.year & 3u) << 4)};
    uint32_t dst = reg32(R_XHL) & 0xffffff;
    for(unsigned i = 0; i < 7; i++) poke(dst + i, v[i]);
    break;
  }
  case 0x04:
    if(reg8(R_XBC, 0) < 7) setLevel(reg8(R_XBC, 0), reg8(R_XBC, 1));
    break;
  case 0x05: {
    unsigned arg = reg8(R_XWA, 0), bg = (arg >> 4) & 3u, fg = arg & 3u;
    for(unsigned ch = 0; ch < 256; ch++)
      for(unsigned y = 0; y < 8; y++) {
        unsigned bits = rl_ngp_sysfont[ch][y], word = 0;
        for(unsigned x = 0; x < 8; x++) word |= ((bits >> (7 - x)) & 1u ? fg : bg) << (14 - 2 * x);
        uint32_t at = 0xa000u + 16u * ch + 2u * y;
        poke(at, (uint8_t)word);
        poke(at + 1, (uint8_t)(word >> 8));
      }
    break;
  }
  case 0x06: {
    uint32_t count = (reg32(R_XBC) & 0xffff) * 256u, src = reg32(R_XHL) & 0xffffff, dst = reg32(R_XDE) & 0x1fffff;
    if(!flashChip(reg8(R_XWA, 0), &f) || dst + count > f->rom.size()) { setRA3(0xff); break; }
    bool ok = true;
    for(uint32_t i = 0; i < count && ok; i++) {
      uint8_t want = peek(src + i);
      f->program(dst + i, want);
      ok = f->rom.read(dst + i) == want;
    }
    setRA3(ok ? 0x00 : 0xff);
    break;
  }
  case 0x07:
  case 0x08: {
    if(!flashChip(reg8(R_XWA, 0), &f)) { setRA3(0xff); break; }
    if(n == 0x07) {
      for(size_t b = 0; b + 1 < f->blocks.size(); b++) f->erase(f->blocks[b].offset);
    } else if(reg8(R_XBC, 1) < f->blocks.size()) {
      f->erase(f->blocks[reg8(R_XBC, 1)].offset);
    } else {
      setRA3(0xff);
      break;
    }
    f->status(N::Flash::Read);
    setRA3(0x00);
    break;
  }
  case 0x0d: {
    if(!flashChip(reg8(R_XWA, 0), &f)) { setRA3(0xff); break; }
    unsigned first = reg8(R_XBC, 1), cnt = reg8(R_XBC, 0) ? reg8(R_XBC, 0) : 1u;
    bool ok = true;
    for(unsigned b = first; b < first + cnt; b++) {
      if(b < f->blocks.size()) f->blocks[b].writable = false;
      else ok = false;
    }
    setRA3(ok ? 0x00 : 0xff);
    break;
  }
  case 0x0e:
    if(g_color) N::kge.write(0x87e2, reg8(R_XBC, 1) ? 0x80 : 0x00);
    break;
  case 0x17:
  case 0x18: setRWA3(0); break;
  case 0x14:
  case 0x1a: setRA3(0xff); break;
  default: setRA3(0x00); break;
  }
}

uint32_t userSlot(unsigned k) {
  switch(k) {
  case 0x03: return 0x6fb8; case 0x04: return 0x6fbc; case 0x05: return 0x6fc0; case 0x06: return 0x6fc4;
  case 0x0a: return 0x6fc8; case 0x0b: return 0x6fcc; case 0x0c: return 0x6fd0; case 0x10: return 0x6fd4;
  case 0x11: return 0x6fd8; case 0x12: return 0x6fdc; case 0x13: return 0x6fe0; case 0x18: return 0x6fe4;
  case 0x19: return 0x6fe8; case 0x1d: return 0x6ff0; case 0x1e: return 0x6ff4; case 0x1f: return 0x6ff8;
  case 0x20: return 0x6ffc;
  }
  return 0;
}

const unsigned kept[] = {0x01, 0x03, 0x04, 0x05, 0x06, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x10, 0x11, 0x12, 0x13, 0x18, 0x19, 0x1d, 0x1e, 0x1f, 0x20};

void reti() {
  uint32_t sp = N::cpu.TLCS900H::load(TLCS900H::XSP);
  uint16_t sr = (uint16_t)(peek(sp) | peek(sp + 1) << 8);
  uint32_t pc = ld32(sp + 2) & 0xffffff;
  N::cpu.TLCS900H::store(TLCS900H::XSP, sp + 6);
  N::cpu.TLCS900H::store(TLCS900H::SR, sr);
  N::cpu.TLCS900H::store(TLCS900H::PC, pc);
  N::cpu.TLCS900H::store(TLCS900H::INTNEST, N::cpu.TLCS900H::load(TLCS900H::INTNEST) - 1);
}

void vector(unsigned k) {
  N::cpu.step(CALL_CLOCKS);
  if(k == 0x3f) { g_unset++; return reti(); }
  if(k == 0x3e) return stop("an interrupt the BIOS does not take was entered");
  if(k == 0x01) { syscall(reg8(R_XWA, 1)); return reti(); }
  if(k == 0x08) { N::cpu.ram[0x6f85 - 0x4000] = N::cpu.ram[0x6f85 - 0x4000] | 0x80; return reti(); }
  if(k == 0x09) return stop("the watchdog expired");
  if(k == 0x0b) {
    N::cpu.ram[0x6f82 - 0x4000] = N::cpu.readIO(0xb0);
    N::cpu.writeIO(0x6f, 0x4e);
  }
  uint32_t slot = userSlot(k), target = slot ? ld32(slot) & 0xffffff : 0;
  if(!target || target == VECTOR(0x3f)) { g_unset++; return reti(); }
  g_forwarded++;
  N::cpu.TLCS900H::store(TLCS900H::PC, target);
}

uint64_t g_traceLeft = 0;
FILE* g_pics = nullptr;
FILE* g_trace = nullptr;

bool onInsn() {
  uint32_t pc = N::cpu.TLCS900H::load(TLCS900H::PC) & 0xffffff;
  if(g_traceLeft && g_trace) {
    g_traceLeft--;
    fprintf(g_trace, "%llu\t%llu\t%06x\t%08x\t%08x\t%08x\t%08x\t%08x\t%02x\t%u\n", (unsigned long long)g_frame,
            (unsigned long long)(N::cpu.Thread::clock() / N::cpu.Thread::scalar()), pc,
            (unsigned)N::cpu.TLCS900H::load(TLCS900H::XWA), (unsigned)N::cpu.TLCS900H::load(TLCS900H::XBC),
            (unsigned)N::cpu.TLCS900H::load(TLCS900H::XDE), (unsigned)N::cpu.TLCS900H::load(TLCS900H::XHL),
            (unsigned)N::cpu.TLCS900H::load(TLCS900H::XSP), (unsigned)N::cpu.TLCS900H::load(TLCS900H::F), (unsigned)N::cpu.IFF);
  }
  if(pc < 0xff0000) return false;
  if(g_stop) { N::cpu.step(16); return true; }
  if(pc >= SYSCALL(0) && pc < SYSCALL(SYSCALLS) && !(pc & 15)) {
    syscall((pc - SYSCALL(0)) >> 4);
    uint32_t sp = N::cpu.TLCS900H::load(TLCS900H::XSP);
    N::cpu.TLCS900H::store(TLCS900H::PC, ld32(sp) & 0xffffff);
    N::cpu.TLCS900H::store(TLCS900H::XSP, sp + 4);
    return true;
  }
  if(pc >= VECTOR(0) && pc < VECTOR(0x40) && !(pc & 15)) {
    vector((pc - VECTOR(0)) >> 4);
    return true;
  }
  char b[96];
  snprintf(b, sizeof b, "the BIOS area has no C function at 0x%06x", pc);
  stop(b);
  N::cpu.step(16);
  return true;
}

void buildBios() {
  auto put32 = [](uint32_t a, uint32_t v) { for(unsigned i = 0; i < 4; i++) g_bios[(a + i) & 0xffff] = (uint8_t)(v >> (8 * i)); };
  for(unsigned n = 0; n < SYSCALLS; n++) put32(0xfe00 + 4 * n, SYSCALL(n));
  for(unsigned k = 0; k < 0x40; k++) {
    bool keep = false;
    for(unsigned v : kept) keep |= v == k;
    put32(0xff00 + 4 * k, keep ? VECTOR(k) : VECTOR(0x3e));
  }
}

void boot() {
  bool colorCart = g_rom.size() > 0x23 && g_rom[0x23] == 0x10;
  for(uint32_t a = 0x6fb8; a < 0x7000; a += 4) st32(a, VECTOR(0x3f));
  poke(0x6f80, 0xff);
  poke(0x6f81, 0x03);
  poke(0x6f82, 0);
  poke(0x6f84, 0x40);
  poke(0x6f85, 0);
  poke(0x6f86, 0);
  poke(0x6f87, (uint8_t)opt.language);
  poke(0x6f91, g_color ? 0x10 : 0x00);
  N::cpu.writeIO(0x80, 0);
  N::cpu.writeIO(0x6f, 0x4e);
  N::cpu.writeIO(0x38, 0x30);
  N::cpu.writeIO(0x71, 0x04);
  N::cpu.writeIO(0xb3, 0x04);
  N::kge.write(0x8000, 0xc0);
  N::kge.write(0x8002, 0);
  N::kge.write(0x8003, 0);
  N::kge.write(0x8004, 160);
  N::kge.write(0x8005, 152);
  if(g_color) {
    N::kge.write(0x87e2, colorCart ? 0x00 : 0x80);
    if(!colorCart)
      for(unsigned p = 0; p < 0x40; p++) {
        uint16_t v = (uint16_t)(0x0fffu - (p & 7u) * 0x0222u);
        N::kge.write(0x8380 + 2 * p, (uint8_t)v);
        N::kge.write(0x8381 + 2 * p, (uint8_t)(v >> 8));
      }
  }
  N::cpu.int4.line = 1;
  if(opt.noBusWait)
    for(auto* b : {(N::CPU::Bus*)&N::cpu.io, (N::CPU::Bus*)&N::cpu.rom, (N::CPU::Bus*)&N::cpu.cram, (N::CPU::Bus*)&N::cpu.aram,
                   (N::CPU::Bus*)&N::cpu.vram, (N::CPU::Bus*)&N::cpu.cs0, (N::CPU::Bus*)&N::cpu.cs1, (N::CPU::Bus*)&N::cpu.cs2,
                   (N::CPU::Bus*)&N::cpu.cs3, (N::CPU::Bus*)&N::cpu.csx})
      b->debugging = 1;
  N::cpu.cs0.address = 0x200000; N::cpu.cs0.mask = 0x1fffff; N::cpu.cs0.enable = 1;
  N::cpu.cs1.address = 0x800000; N::cpu.cs1.mask = 0x3fffff; N::cpu.cs1.enable = 1;
  auto& rtc = N::cpu.rtc;
  rtc.year = 0x26; rtc.month = 0x01; rtc.day = 0x01; rtc.hour = 0; rtc.minute = 0; rtc.second = 0; rtc.weekday = 4; rtc.enable = 1;
  rtc.counter = 0;
  N::cpu.TLCS900H::store(TLCS900H::XSP, 0x6c00);
  N::cpu.IFF = 7;
  N::cpu.RFP = 0;
  N::cpu.TLCS900H::store(TLCS900H::INTNEST, 0);
  uint32_t entry = g_rom[0x1c] | g_rom[0x1d] << 8 | g_rom[0x1e] << 16;
  N::cpu.TLCS900H::store(TLCS900H::PC, entry);
}

uint16_t normalize(uint16_t value, unsigned depth) {
  uint64_t color = value;
  unsigned source = depth;
  while(source < 16) { color = (color << source) | color; source += source; }
  return (uint16_t)(color >> (source - 16));
}

uint32_t rgbOf(uint32_t v) {
  if(!g_color) {
    uint32_t l = normalize((uint16_t)(7u - (v & 7u)), 3) >> 8;
    return l << 16 | l << 8 | l;
  }
  uint32_t r = normalize(v & 15u, 4) >> 8, g = normalize((v >> 4) & 15u, 4) >> 8, b = normalize((v >> 8) & 15u, 4) >> 8;
  return r << 16 | g << 8 | b;
}

void be32(std::vector<uint8_t>& o, uint32_t v) { for(int i = 3; i >= 0; i--) o.push_back((uint8_t)(v >> (i * 8))); }
void chunk(std::vector<uint8_t>& o, const char* t, const std::vector<uint8_t>& d) {
  be32(o, (uint32_t)d.size());
  size_t s = o.size();
  for(int i = 0; i < 4; i++) o.push_back((uint8_t)t[i]);
  o.insert(o.end(), d.begin(), d.end());
  be32(o, (uint32_t)crc32(0, o.data() + s, (uInt)(o.size() - s)));
}
void writePng(const std::string& path, const std::vector<uint32_t>& px, uint32_t w, uint32_t h) {
  std::vector<uint8_t> raw;
  for(uint32_t y = 0; y < h; y++) {
    raw.push_back(0);
    for(uint32_t x = 0; x < w; x++) {
      uint32_t p = px[y * w + x];
      raw.push_back((uint8_t)(p >> 16)); raw.push_back((uint8_t)(p >> 8)); raw.push_back((uint8_t)p);
    }
  }
  uLongf cl = compressBound(raw.size());
  std::vector<uint8_t> comp(cl);
  compress2(comp.data(), &cl, raw.data(), raw.size(), 6);
  comp.resize(cl);
  std::vector<uint8_t> o = {0x89, 'P', 'N', 'G', 13, 10, 26, 10}, ihdr(13, 0);
  for(int i = 0; i < 4; i++) { ihdr[i] = (uint8_t)(w >> (24 - 8 * i)); ihdr[4 + i] = (uint8_t)(h >> (24 - 8 * i)); }
  ihdr[8] = 8; ihdr[9] = 2;
  chunk(o, "IHDR", ihdr); chunk(o, "IDAT", comp); chunk(o, "IEND", {});
  if(FILE* f = fopen(path.c_str(), "wb")) { fwrite(o.data(), 1, o.size(), f); fclose(f); }
}

void usage() {
  fprintf(stderr,
          "usage: ngp-oracle --rom FILE --out DIR [--frames N] [--input SCRIPT|@FILE] [--model ngp|ngpc]\n"
          "       [--language N] [--dump FROM:TO] [--no-bus-wait] [--bus-speed N]\n"
          "SCRIPT is relift's input script: <frame>[+<frames>]:p1.<control>, comma separated\n");
  exit(1);
}

bool readFile(const std::string& p, std::string& out) {
  FILE* f = fopen(p.c_str(), "rb");
  if(!f) return false;
  char b[4096];
  size_t n;
  while((n = fread(b, 1, sizeof b, f)) > 0) out.append(b, n);
  fclose(f);
  return true;
}

}

int main(int argc, char** argv) {
  for(int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { if(i + 1 >= argc) usage(); return argv[++i]; };
    if(a == "--rom") opt.rom = next();
    else if(a == "--out") opt.out = next();
    else if(a == "--frames") opt.frames = strtoull(next(), nullptr, 10);
    else if(a == "--input") opt.script = next();
    else if(a == "--no-bus-wait") opt.noBusWait = true;
    else if(a == "--input-lag") g_inputLag = strtoull(next(), nullptr, 10);
    else if(a == "--bus-speed") opt.speed = (unsigned)strtoul(next(), nullptr, 0);
    else if(a == "--language") opt.language = (unsigned)strtoul(next(), nullptr, 0);
    else if(a == "--model") { std::string m = next(); opt.model = m == "ngpc" ? 1 : m == "ngp" ? 0 : -2; if(opt.model == -2) usage(); }
    else if(a == "--dump") {
      unsigned long long x = 0, y = 0;
      if(sscanf(next(), "%llu:%llu", &x, &y) != 2) usage();
      opt.dumpFrom = x; opt.dumpTo = y;
    }
    else usage();
  }
  if(opt.rom.empty() || opt.out.empty()) usage();
  std::string text;
  if(!readFile(opt.rom, text)) { perror(opt.rom.c_str()); return 2; }
  g_rom.assign(text.begin(), text.end());
  size_t size = 0x80000;
  while(size < g_rom.size() && size < 0x400000) size <<= 1;
  if(g_rom.size() > 0x400000 || g_rom.size() < 0x40) { fprintf(stderr, "not a cartridge image\n"); return 2; }
  g_rom.resize(size, 0xff);
  if(!opt.script.empty()) {
    std::string s = opt.script;
    if(s[0] == '@' && !readFile(s.substr(1), s)) { fprintf(stderr, "cannot read %s\n", opt.script.c_str()); return 2; }
    if(s[0] == '@') s = s.substr(opt.script.size());
    if(!parseScript(s)) { fprintf(stderr, "bad input script\n"); return 2; }
  }
  g_color = opt.model >= 0 ? opt.model == 1 : g_rom[0x23] == 0x10;
  if(system(("mkdir -p '" + opt.out + "'").c_str())) {}

  buildBios();
  g_plat.sysPak = std::make_shared<vfs::directory>();
  g_plat.sysPak->append("bios.rom", std::span<const u8>(g_bios.data(), g_bios.size()));
  g_plat.cartPak = std::make_shared<vfs::directory>();
  g_plat.cartPak->setAttribute("title", nall::string{"oracle"});
  g_plat.cartPak->append("program.flash", std::span<const u8>(g_rom.data(), g_rom.size()));
  ares::platform = &g_plat;
  if(!N::load(g_root, g_color ? "[SNK] Neo Geo Pocket Color" : "[SNK] Neo Geo Pocket")) { fprintf(stderr, "ares load failed\n"); return 3; }
  if(auto p = g_root->find<ares::Node::Port>("Cartridge Slot")) { p->allocate(); p->connect(); }
  else { fprintf(stderr, "no cartridge slot\n"); return 3; }
  g_root->power();
  for(unsigned l = 0; l < 15; l++) g_volume[l] = pow(2, l * -2.0 / 6.0);
  g_volume[15] = 0;
  g_shadow.power();
  boot();
  if(const char* t = getenv("ORACLE_TRACE")) {
    g_traceLeft = strtoull(t, nullptr, 0);
    g_trace = fopen((opt.out + "/trace.tsv").c_str(), "w");
  }
  ares::ngpOracle.speed = opt.speed;
  ares::ngpOracle.insn = onInsn;
  ares::ngpOracle.boundary = onBoundary;
  ares::ngpOracle.pixel = onPixel;
  ares::ngpOracle.sample = onSample;
  ares::ngpOracle.ioWrite = onIoWrite;
  ares::ngpOracle.z80Psg = onZ80Psg;

  g_mix.f = fopen((opt.out + "/audio-mix.s16").c_str(), "wb");
  g_cpu.f = fopen((opt.out + "/audio-cpu.s16").c_str(), "wb");
  g_pics = fopen((opt.out + "/pictures.rgb").c_str(), "wb");
  FILE* ff = fopen((opt.out + "/frames.tsv").c_str(), "w");
  if(!ff || !g_mix.f || !g_cpu.f) { perror(opt.out.c_str()); return 2; }
  fputs("frame\tpicture\tram\tsamples\taudio_cpu\taudio_mix\n", ff);
  uint64_t framesRun = 0;
  for(g_frame = 0; g_frame < opt.frames && !g_stop; g_frame++) {
    g_mix.hash = g_cpu.hash = fnvStart();
    g_mix.n = g_cpu.n = 0;
    g_root->run();
    if(g_snap) {
      fprintf(stderr, "frame %llu: no CPU boundary before the next frame\n", (unsigned long long)(g_frame - 1));
      fflush(nullptr);
      _exit(4);
    }
    std::vector<uint32_t> rgb(160 * 152);
    auto& px = g_screen;
    uint64_t h = fnvStart();
    for(size_t i = 0; i < rgb.size(); i++) { rgb[i] = rgbOf(px[i]); fnv(h, rgb[i]); }
    uint64_t frame = g_frame, n = g_cpu.n, ch = g_cpu.hash, mh = g_mix.hash;
    g_snap = [ff, rgb = std::move(rgb), frame, h, n, ch, mh]() {
      uint64_t rh = fnvStart();
      for(uint32_t a = 0x4000; a < 0x8000; a++) fnv(rh, peek(a));
      fprintf(ff, "%llu\t%016llx\t%016llx\t%llu\t%016llx\t%016llx\n", (unsigned long long)frame, (unsigned long long)h,
              (unsigned long long)rh, (unsigned long long)n, (unsigned long long)ch, (unsigned long long)mh);
      if(g_pics) {
        std::vector<uint8_t> line(160 * 3);
        for(uint32_t y = 0; y < 152; y++) {
          for(uint32_t x = 0; x < 160; x++) {
            uint32_t p = rgb[y * 160 + x];
            line[3 * x] = (uint8_t)(p >> 16); line[3 * x + 1] = (uint8_t)(p >> 8); line[3 * x + 2] = (uint8_t)p;
          }
          fwrite(line.data(), line.size(), 1, g_pics);
        }
      }
      if(frame >= opt.dumpFrom && frame <= opt.dumpTo) {
        char name[64];
        snprintf(name, sizeof name, "/f%06llu.png", (unsigned long long)frame);
        writePng(opt.out + name, rgb, 160, 152);
        snprintf(name, sizeof name, "/ram%06llu.bin", (unsigned long long)frame);
        if(FILE* fr = fopen((opt.out + name).c_str(), "wb")) {
          for(uint32_t a = 0x4000; a < 0x8000; a++) fputc(peek(a), fr);
          fclose(fr);
        }
      }
    };
    framesRun = g_frame + 1;
  }
  if(g_snap) {
    g_dropSamples = true;
    g_traceLeft = 0;
    g_root->run();
    if(g_snap) {
      fprintf(stderr, "frame %llu: no final CPU boundary\n", (unsigned long long)(framesRun - 1));
      fflush(nullptr);
      _exit(4);
    }
  }
  fclose(ff);
  if(g_trace) fclose(g_trace);
  if(g_pics) fclose(g_pics);
  fclose(g_mix.f);
  fclose(g_cpu.f);
  FILE* fm = fopen((opt.out + "/meta.json").c_str(), "w");
  if(fm) {
    fprintf(fm, "{\n  \"oracle\": \"ngp-oracle\",\n  \"ares_commit\": \"0b928930af4cc59ed99e942996f0d3c815379388\",\n");
    fprintf(fm, "  \"model\": \"%s\",\n  \"frames\": %llu,\n  \"stop\": \"%s\",\n", g_color ? "ngpc" : "ngp", (unsigned long long)framesRun,
            g_stopWhy.c_str());
    fprintf(fm, "  \"samples\": %llu,\n  \"cpu_psg_writes\": %llu,\n  \"z80_psg_writes\": %llu,\n  \"forwarded\": %llu,\n  \"unset\": %llu,\n",
            (unsigned long long)g_cpu.total, (unsigned long long)g_cpuPsgWrites, (unsigned long long)g_z80Writes,
            (unsigned long long)g_forwarded, (unsigned long long)g_unset);
    fprintf(fm, "  \"calls\": [");
    for(unsigned n = 0; n < SYSCALLS; n++) fprintf(fm, "%s%llu", n ? ", " : "", (unsigned long long)g_calls[n]);
    fprintf(fm, "]\n}\n");
    fclose(fm);
  }
  fflush(nullptr);
  _exit(0);
}