/// SPDX-License-Identifier: MIT
/// The Mega Drive and Mega 32X driver over the ares md core (ISC).
#include <md/md.hpp>
#include "platform.hpp"
#include <cstring>
#include <zlib.h>

namespace G = ares::MegaDrive;
using namespace orc;

namespace {

OraclePlatform g_plat;
ares::Node::System g_root;
uint32_t g_lastM68k = 0, g_lastZ80 = 0;
uint64_t g_insn = 0;
std::string g_region;
struct Rd { uint32_t addr, word; uint64_t insn; } g_ring[4]; unsigned g_ringPos = 0;
struct Ld { bool valid = false; uint32_t dst = 0; int64_t src = -1; } g_ld;

G::Board::Interface* board() { return G::cartridge.board.get(); }

/** The space and offset (ROM file offset, or RAM offset) of a 68000 bus address. */
inline void translate68(uint32_t addr, int& space, int64_t& off) {
  addr &= 0xffffff;
  if(addr < 0x800000 || (G::Mega32X() && addr < 0xa00000)) {
    auto* b = board(); int64_t o = b ? b->oracleOffset(addr) : -1;
    if(o >= 0) { space = ROM; off = o; return; }
    space = SRAM; off = addr; return;
  }
  if(addr >= 0xe00000) { space = RAM; off = addr & 0xffff; return; }
  if(addr >= 0xa00000 && addr < 0xa10000) { space = Z80RAM; off = addr & 0x1fff; return; }
  space = UNK; off = addr;
}

uint8_t ramByte(uint32_t a) { a &= 0xffff; uint16_t w = G::cpu.ram[a >> 1]; return a & 1 ? w & 0xff : w >> 8; }

void m68kInsn(unsigned pc) {
  g_lastM68k = pc; g_insn++;
  int space; int64_t off; translate68(pc, space, off);
  uint8_t b[4] = {};
  if(space == ROM) memcpy(b, &g_rom[off], 4);
  else if(space == RAM) for(int i = 0; i < 4; i++) b[i] = ramByte(off + i);
  else if(space == Z80RAM) for(int i = 0; i < 4; i++) b[i] = G::apu.ram.read((off + i) & 0x1fff);
  recExec(M68K, pc, space, space == UNK || space == SRAM ? -1 : off, b);
}

/** The same for a Z80 address; the 0x8000 window is the 68000 bus through the bank register. */
inline void translateZ80(uint32_t addr, int& space, int64_t& off) {
  if(addr < 0x4000) { space = Z80RAM; off = addr & 0x1fff; return; }
  if(addr >= 0x8000) { translate68(((uint32_t)G::apu.state.bank << 15 | (addr & 0x7fff)), space, off); return; }
  space = UNK; off = addr;
}

void z80Insn(void*, unsigned pc) {
  g_lastZ80 = pc; g_ld.valid = false;
  int space; int64_t off; translateZ80(pc, space, off);
  uint8_t b[4] = {};
  for(int i = 0; i < 4; i++) {
    int s2; int64_t o2; translateZ80((pc + i) & 0xffff, s2, o2);
    if(s2 == Z80RAM) b[i] = G::apu.ram.read(o2 & 0x1fff);
    else if(s2 == ROM) b[i] = g_rom[o2];
    else if(s2 == RAM) b[i] = ramByte(o2);
  }
  recExec(Z80, pc, space, space == UNK || space == SRAM ? -1 : off, b);
  if(b[0] == 0xed && (b[1] == 0xa0 || b[1] == 0xa8 || b[1] == 0xb0 || b[1] == 0xb8)) {
    int s2; int64_t o2; translateZ80(G::apu.hl.word, s2, o2);
    g_ld.valid = true; g_ld.dst = G::apu.de.word; g_ld.src = s2 == ROM ? o2 : -1;
  }
}

void romRead(unsigned address, unsigned word) {
  g_ring[g_ringPos++ & 3] = {address & ~1u, word, g_insn};
}

/** Best effort: a store whose value equals a byte of a ROM word read by the same 68000 instruction came from that ROM offset. */
int64_t romSource68(unsigned value, bool isWord) {
  for(int k = 0; k < 4; k++) {
    auto& r = g_ring[(g_ringPos - 1 - k) & 3];
    if(r.insn != g_insn || r.addr == ~0u) continue;
    auto* b = board(); int64_t o = b ? b->oracleOffset(r.addr) : -1; if(o < 0) continue;
    if(isWord) { if(r.word == (value & 0xffff)) return o; }
    else { if((r.word >> 8) == (value & 0xff)) return o; if((r.word & 0xff) == (value & 0xff)) return o + 1; }
  }
  return -1;
}

void z80Write(unsigned code, unsigned data) {
  bool apu = code >> 17 & 1; uint32_t off = code & 0x1fff;
  if(apu) {
    int64_t src = (g_ld.valid && g_ld.dst == off) ? g_ld.src : -1;
    if(g_ld.valid && (g_ld.dst & 0xe000) != 0 && g_ld.dst != off) src = -1;
    recStore(Z80RAM, off, Z80, g_lastZ80, src);
  } else {
    recStore(Z80RAM, off, M68K, g_lastM68k, romSource68(data, false));
    recZ80Load(g_lastM68k, off, data);
  }
}

void wramWrite(unsigned address, unsigned data, bool upper, bool lower) {
  uint32_t off = address & 0xffff;
  if(upper && lower) { int64_t s = romSource68(data, true); recStore(RAM, off & ~1u, M68K, g_lastM68k, s); recStore(RAM, off | 1, M68K, g_lastM68k, s >= 0 ? s + 1 : -1); }
  else if(upper) recStore(RAM, off & ~1u, M68K, g_lastM68k, romSource68(data >> 8, false));
  else if(lower) recStore(RAM, off | 1, M68K, g_lastM68k, romSource68(data & 0xff, false));
}

void busHook(const char* what, unsigned value) {
  bool release = (what[0] == 'b' && value == 0) || (what[0] == 'r' && value == 1);
  if(!release) return;
  recZ80Release(what[0] == 'b' ? "bus_release" : "reset_release", g_lastM68k, (const uint8_t*)G::apu.ram.data());
}

void dmaHook(unsigned mode, unsigned source, unsigned length, unsigned target, unsigned address, unsigned incr, unsigned vline) {
  const char* type = mode < 2 ? "load" : mode == 2 ? "fill" : "copy";
  const char* dk = target == 1 ? "vram" : target == 3 ? "cram" : target == 5 ? "vsram" : "other";
  uint32_t src = mode < 2 ? ((mode & 1) << 23 | source << 1) : source;
  int64_t rom = -1;
  if(mode < 2) { auto* b = board(); if(b) rom = b->oracleOffset(src); }
  recDma(vline, type, src, rom, dk, address, length, incr);
}

/** The SH-2 views of the 32X: boot ROM, cartridge window, SDRAM. */
uint32_t g_lastSh2 = 0;
inline void translateSh2(uint32_t addr, int& space, int64_t& off) {
  uint32_t a = addr & 0x1fffffff;
  if(a < 0x4000) { space = BIOS; off = a; return; }
  if(a >= 0x02000000 && a <= 0x03ffffff) {
    auto* b = board(); int64_t o = b ? b->oracleOffsetSh2(a & 0xffffff) : -1;
    if(o >= 0) { space = ROM; off = o; return; }
    space = UNK; off = a; return;
  }
  if(a >= 0x06000000 && a <= 0x0603ffff) { space = SDRAM; off = a & 0x3ffff; return; }
  space = UNK; off = a;
}
void sh2Insn(int which, unsigned pc) {
  g_lastSh2 = pc;
  int space; int64_t off; translateSh2(pc, space, off);
  uint8_t b[4] = {};
  for(int i = 0; i < 4; i++) {
    int s2; int64_t o2; translateSh2(pc + i, s2, o2);
    if(s2 == ROM) b[i] = g_rom[o2];
    else if(s2 == SDRAM) { uint16_t w = G::m32x.sdram[(o2 >> 1) & 0x1ffff]; b[i] = o2 & 1 ? w & 0xff : w >> 8; }
    else if(s2 == BIOS) { auto& br = which ? G::m32x.shs.bootROM : G::m32x.shm.bootROM; uint16_t w = br[(o2 >> 1) % br.size()]; b[i] = o2 & 1 ? w & 0xff : w >> 8; }
  }
  recExec(which ? SH2S : SH2M, pc, space, space == UNK ? -1 : off, b);
}
int which_sh2() { return SH2M; }
void sh2Write(unsigned address, unsigned data, bool upper, bool lower) {
  uint32_t off = address & 0x3ffff;
  if(upper) recStore(SDRAM, off & ~1u, which_sh2(), g_lastSh2, -1);
  if(lower) recStore(SDRAM, off | 1, which_sh2(), g_lastSh2, -1);
}

void irqHook(int cpu, const char* kind, unsigned level, unsigned pc) {
  if(cpu >= 2) recIrq(cpu == 2 ? SH2M : SH2S, kind, G::vdp.vcounter(), 0x40 + level, pc);
  else if(cpu == 0) recIrq(M68K, kind, G::vdp.vcounter(), 0x60 + level * 4, pc);
  else recIrq(Z80, kind, G::vdp.vcounter(), kind[0] == 'n' ? 0x66 : 0x38, pc);
}

FILE* g_vdpLog = nullptr;
/** One vdp.tsv row: kind (r read, w write, d DMA source read, a acknowledge), the VDP master clock, address or level, value. */
void vdpPort(char kind, unsigned long long clock, unsigned address, unsigned data) {
  fprintf(g_vdpLog, "%c\t%llu\t%x\t%x\n", kind, clock, address, data);
}
/** A frame row: the VDP master clock, the CRC-32 of the active words (little endian), width and height; CRC 0 for an interlaced frame. */
void vdpFrame(unsigned long long clock, const unsigned short* words, unsigned width, unsigned height) {
  uint32_t crc = 0;
  if(words) {
    std::vector<uint8_t> b((size_t)width * height * 2);
    for(size_t i = 0; i < (size_t)width * height; i++) b[2 * i] = words[i] & 0xff, b[2 * i + 1] = words[i] >> 8;
    crc = crc32(0, b.data(), b.size());
  }
  fprintf(g_vdpLog, "f\t%llu\t%08x\t%u\t%u\n", clock, crc, width, height);
  if(words && g_frame >= opt.rawFrom && g_frame <= opt.rawTo) {
    char name[64];
    snprintf(name, sizeof name, "/raw/vdp%06llu.bin", (unsigned long long)g_frame);
    if(FILE* f = fopen((traceDir() + name).c_str(), "wb")) { fwrite(words, 2, (size_t)width * height, f); fclose(f); }
  }
}

FILE* g_ymLog = nullptr;
FILE* g_ymPcm = nullptr;
void ymEvent(char kind, unsigned long long samples, unsigned port, unsigned data) {
  if(kind == 'w') fprintf(g_ymLog, "%llu\t%u\t%u\n", samples, port, data);
  else fprintf(g_ymLog, "%llu\tr\n", samples);
}
void ymSample(int left, int right) {
  int16_t s[2] = {(int16_t)left, (int16_t)right};
  fwrite(s, 2, 2, g_ymPcm);
}

struct MD : Sys {
  bool x32;
  MD(bool x) : x32(x) {}
  const char* name() override { return x32 ? "32x" : "md"; }
  std::string describe() override {
    return "{\"core\": \"ares md\", \"console\": \"" + std::string(x32 ? "Mega 32X (" : "Mega Drive (") + g_region + ")\", \"mapper\": \"standard (ares)\", \"tmss\": false, \"bios\": false}";
  }
  bool boot() override {
    std::string hdr((const char*)&g_rom[0x1f0], 16);
    while(!hdr.empty() && hdr.back() == ' ') hdr.pop_back();
    bool j = false, u = false, e = false;
    if(hdr == "JAPAN") j = true; else if(hdr == "EUROPE") e = true;
    else if(hdr.find('J') != std::string::npos || hdr.find('K') != std::string::npos || hdr.find('U') != std::string::npos || hdr.find('E') != std::string::npos) {
      j = hdr.find('J') != std::string::npos || hdr.find('K') != std::string::npos; u = hdr.find('U') != std::string::npos; e = hdr.find('E') != std::string::npos;
    } else if(hdr.size() == 1) {
      int v = hdr[0] >= '0' && hdr[0] <= '9' ? hdr[0] - '0' : hdr[0] >= 'A' && hdr[0] <= 'F' ? hdr[0] - 'A' + 10 : 0;
      j = v & 1; u = v & 4; e = v & 8;
    } else j = u = e = true;
    g_region = u ? "NTSC-U" : j ? "NTSC-J" : "PAL";
    auto d = std::make_shared<vfs::directory>();
    d->setAttribute("title", nall::string{"oracle"});
    d->setAttribute("region", nall::string{g_region.c_str()});
    d->setAttribute("bootable", true);
    if(x32) d->setAttribute("mega32x", true);
    d->append("program.rom", std::span<const u8>(g_rom.data(), g_romSize & ~1u));
    if(g_rom[0x1b0] == 'R' && g_rom[0x1b1] == 'A') fprintf(stderr, "warning: ROM declares save RAM; the oracle runs without it\n");
    g_plat.cartPak = d;
    ares::platform = &g_plat;
    if(x32) {
      static std::vector<uint8_t> fw[3];
      const char* names[3] = {"vector.rom", "sh2.boot.mrom", "sh2.boot.srom"};
      auto sp = std::make_shared<vfs::directory>();
      for(int i = 0; i < 3; i++) {
        FILE* f = fopen((opt.fwDir + "/" + names[i]).c_str(), "rb"); if(!f) { fprintf(stderr, "32X firmware %s/%s missing (--fw DIR)\n", opt.fwDir.c_str(), names[i]); return false; }
        fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET); fw[i].resize(n); if(fread(fw[i].data(), 1, n, f) != (size_t)n) return false; fclose(f);
        sp->append(names[i], std::span<const u8>(fw[i].data(), fw[i].size()));
      }
      g_plat.sysPak = sp;
    }
    nall::string cfg{x32 ? "[Sega] Mega 32X (" : "[Sega] Mega Drive (", g_region.c_str(), ")"};
    if(!G::load(g_root, cfg)) { fprintf(stderr, "ares load failed\n"); return false; }
    if(auto p = g_root->find<ares::Node::Port>("Cartridge Slot")) { p->allocate(); p->connect(); }
    if(auto p = g_root->find<ares::Node::Port>("Controller Port 1")) { p->allocate("Control Pad"); p->connect(); }
    for(auto& r : g_ring) r.addr = ~0u, r.insn = ~0ull;
    ares::oracleHooks.m68kInsn = m68kInsn;
    ares::oracleHooks.z80Insn = z80Insn;
    ares::oracleHooks.irq = irqHook;
    ares::oracleHooks.mdZ80Write = z80Write;
    ares::oracleHooks.mdWram = wramWrite;
    ares::oracleHooks.mdRomRead = romRead;
    ares::oracleHooks.mdBus = busHook;
    ares::oracleHooks.vdpDma = dmaHook;
    if(opt.vdpLog) {
      g_vdpLog = fopen((traceDir() + "/vdp.tsv").c_str(), "w");
      if(!g_vdpLog) { fprintf(stderr, "cannot write vdp.tsv\n"); return false; }
      ares::oracleHooks.vdpPort = vdpPort;
      ares::oracleHooks.vdpFrame = vdpFrame;
    }
    if(opt.ymLog) {
      g_ymLog = fopen((traceDir() + "/ym.tsv").c_str(), "w");
      g_ymPcm = fopen((traceDir() + "/ym.pcm").c_str(), "wb");
      if(!g_ymLog || !g_ymPcm) { fprintf(stderr, "cannot write ym.tsv\n"); return false; }
      ares::oracleHooks.ymEvent = ymEvent;
      ares::oracleHooks.ymSample = ymSample;
    }
    if(x32) { ares::oracleHooks.sh2Insn = sh2Insn; ares::oracleHooks.sh2Write = sh2Write; }
    g_root->power();
    setRandomButtons({"Up", "Down", "Left", "Right", "A", "B", "C", "Start"});
    return true;
  }
  void runFrame() override {
    g_root->run();
    awaitVideo(g_frame + 1);
  }
};

}

namespace orc { Sys* makeMD(bool x32) { return new MD(x32); } }
