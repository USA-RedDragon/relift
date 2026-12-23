/**
 * SPDX-License-Identifier: MIT
 * The ColecoVision driver over the ares cv core (ISC).
 */
#include <cv/cv.hpp>
#include "tms.hpp"

namespace C = ares::ColecoVision;
using namespace orc;

namespace {

TmsPlatform g_plat;
ares::Node::System g_root;
Ilog g_il;
uint32_t g_last = 0;
std::string g_board;
std::vector<uint8_t> g_bios;
FILE* g_ramLog = nullptr;
uint64_t g_ramFrame = 0, g_ramEdge = 0;
std::vector<u32> g_shot;

uint32_t ramHash() {
  uint32_t h = 2166136261u;
  for(u32 i = 0; i < 0x400; i++) h = fnv(h, (u8)C::cpu.ram.read(i));
  return h;
}

/** Hashes work RAM into ramhash.tsv at the first boundary at or after the start of line 192 of each frame. */
void cpuBoundary() {
  while(ares::oracleHooks.msCycles >= g_ramEdge) {
    fprintf(g_ramLog, "%llu\t%08x\n", (unsigned long long)g_ramFrame, ramHash());
    fflush(g_ramLog);
    g_ramEdge = edgeCycle(++g_ramFrame, 262, 192);
  }
}

void frameReady() {
  auto px = C::vdp.screen->pixels(0);
  g_shot.assign(px.begin(), px.end());
}

C::Board::Interface* board() { return C::cartridge.board.get(); }

/** The space and file offset of a CPU address; the byte is read without side effects. */
uint8_t look(uint32_t addr, int& space, int64_t& off) {
  addr &= 0xffff;
  auto& io = C::cpu.io;
  if(addr < 0x2000 && !io.replaceBIOS) { space = 3; off = addr; return C::system.bios[addr]; }
  if(addr < 0x8000 && addr >= 0x2000 && addr < 0x6000 && !io.replaceRAM) { space = OPEN; off = addr; return 0xff; }
  if(addr < 0x8000 && (addr >= 0x6000 || io.replaceRAM || io.replaceBIOS)) {
    if(addr >= 0x6000 && !io.replaceRAM) { space = RAM; off = addr & 0x3ff; return C::cpu.ram.read(addr - 0x6000); }
    space = UNK; off = -1; return C::cpu.expansion.read(addr);
  }
  if(addr < 0x8000) { space = OPEN; off = addr; return 0xff; }
  auto* b = board();
  if(!b) { space = OPEN; off = addr; return 0; }
  int64_t o = b->oracleOffset(addr - 0x8000);
  if(o < 0) { space = UNK; off = -1; return 0xff; }
  if((uint64_t)o >= g_romSize) o = mirrorAddr((uint32_t)o, g_romSize);
  space = ROM; off = o;
  return g_rom[o];
}

void z80Insn(void*, unsigned pc) {
  g_il.insn(C::cpu, pc);
  g_last = pc;
  uint8_t b[4];
  int space = 0; int64_t off = 0;
  for(int i = 0; i < 4; i++) {
    int s; int64_t o;
    b[i] = look(pc + i, s, o);
    if(i == 0) { space = s; off = o; }
  }
  recExec(pc, space, off, b);
}

void cvWrite(unsigned address, unsigned data) {
  if(address >= 0x8000) {
    auto* b = board();
    if(b && b->oracleIsMapperReg(address - 0x8000)) recMapper(g_last, address, data, (const char*)b->oracleBanks());
    return;
  }
  if(address >= 0x6000) recStore(address & 0x3ff, g_last, -1);
}

void portHook(bool out, unsigned port, unsigned data) { g_il.port(out, port, data); }

void irqHook(int, const char* kind, unsigned, unsigned pc) {
  g_il.irq(kind, pc);
  recIrq(kind, C::vdp.io.vcounter, kind[0] == 'n' ? 0x66 : 0x38, pc);
}

void mapButtons() {
  struct Row { const char* label; const char* name; const char* alt; unsigned bit; };
  static const Row rows[] = {
    {"Up", "up", "", 0}, {"Down", "down", "", 1}, {"Left", "left", "", 2}, {"Right", "right", "", 3},
    {"L", "fire", "a", 4}, {"R", "fire2", "b", 5},
    {"1", "k1", "", 16}, {"2", "k2", "", 17}, {"3", "k3", "", 18}, {"4", "k4", "", 19}, {"5", "k5", "", 20}, {"6", "k6", "", 21},
    {"7", "k7", "", 22}, {"8", "k8", "", 23}, {"9", "k9", "", 24}, {"*", "kstar", "", 25}, {"0", "k0", "", 26}, {"#", "kpound", "", 27}};
  for(auto& n : g_root->find<ares::Node::Input::Button>()) {
    std::string label = (const char*)n->name(), port = portOf(n);
    if(label == "Reset" && port.empty()) { g_plat.btns[n.get()] = Btn{{"reset"}, 63}; continue; }
    unsigned shift = port == "Controller Port 2" ? 8 : 0;
    std::string pre = port == "Controller Port 2" ? "p2." : "";
    for(auto& r : rows) {
      if(label != r.label) continue;
      unsigned bit = r.bit >= 16 ? r.bit + (shift ? 12 : 0) : r.bit + shift;
      Btn b{{pre + r.name}, bit};
      if(*r.alt) b.names.push_back(pre + r.alt);
      g_plat.btns[n.get()] = b;
    }
  }
}

struct CV : Sys {
  const char* name() override { return "cv"; }
  std::string describe() override {
    return "{\"core\": \"ares cv\", \"console\": \"ColecoVision (NTSC)\", \"mapper\": \"" + g_board + "\", \"bios\": true, \"bios_file\": \"" +
           opt.biosFile.substr(opt.biosFile.find_last_of('/') + 1) + "\", \"bios_sha256\": \"" + fileSha256(opt.biosFile) + "\"}";
  }
  bool boot() override {
    if(!loadFile(opt.biosFile, g_bios) || g_bios.size() != 0x2000) { fprintf(stderr, "--bios must be an 8192-byte ColecoVision BIOS\n"); return false; }
    g_board = opt.mapper == "megacart" ? "megacart" : opt.mapper == "xin1" ? "xin1" : "coleco";
    if(opt.mapper == "auto" && g_romSize > 0x8000) g_board = "megacart";
    g_plat.sysName = "ColecoVision";
    g_plat.cartName = "ColecoVision Cartridge";
    auto sd = std::make_shared<vfs::directory>();
    sd->append("bios.rom", std::span<const u8>(g_bios.data(), g_bios.size()));
    g_plat.sysPak = sd;
    auto d = std::make_shared<vfs::directory>();
    d->setAttribute("title", nall::string{"oracle"});
    d->setAttribute("region", nall::string{"NTSC"});
    d->setAttribute("board", nall::string{g_board.c_str()});
    if(g_romSize) d->append("program.rom", std::span<const u8>(g_rom.data(), g_romSize));
    g_plat.cartPak = d;
    ares::platform = &g_plat;
    if(!C::load(g_root, "[Coleco] ColecoVision (NTSC)")) { fprintf(stderr, "ares load failed\n"); return false; }
    if(g_romSize) if(auto p = g_root->find<ares::Node::Port>("Cartridge Slot")) { p->allocate(); p->connect(); }
    for(const char* pn : {"Controller Port 1", "Controller Port 2"})
      if(auto p = g_root->find<ares::Node::Port>(pn)) p->allocate("Gamepad");
    mapButtons();
    ares::oracleHooks.z80Insn = z80Insn;
    ares::oracleHooks.irq = irqHook;
    ares::oracleHooks.msWrite = cvWrite;
    ares::oracleHooks.cpuBoundary = cpuBoundary;
    ares::oracleHooks.frameReady = frameReady;
    g_ramLog = fopen((traceDir() + "/ramhash.tsv").c_str(), "w");
    g_ramEdge = edgeCycle(0, 262, 192);
    g_il.open();
    if(g_il.f) ares::oracleHooks.msPort = portHook;
    g_root->power();
    setRandomButtons({"up", "down", "left", "right", "fire", "fire2"});
    return true;
  }
  void runFrame() override {
    char m[32];
    snprintf(m, sizeof m, "%016llx", (unsigned long long)g_plat.mask());
    recInputRow(m);
    g_root->run();
    auto raw = tmsRaw(g_shot);
    recRawFrame(raw.data(), 256, 192);
    uint32_t hv = 2166136261u, hc = 2166136261u;
    for(u32 i = 0; i < 0x4000; i++) hv = fnv(hv, (u8)C::vdp.vram.read(i));
    auto& v = C::vdp;
    for(unsigned x : {(unsigned)v.dac.io.displayEnable, (unsigned)v.dac.io.colorBackground, (unsigned)v.irqFrame.enable, (unsigned)v.io.videoMode,
                      (unsigned)v.io.vramMode, (unsigned)v.background.io.nameTableAddress, (unsigned)v.background.io.colorTableAddress,
                      (unsigned)v.background.io.patternTableAddress, (unsigned)v.sprite.io.zoom, (unsigned)v.sprite.io.size,
                      (unsigned)v.sprite.io.attributeTableAddress, (unsigned)v.sprite.io.patternTableAddress})
      hc = fnv(hc, (uint8_t)x);
    auto& c = C::cpu;
    char row[256];
    snprintf(row, sizeof row, "%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%08x\t%08x\t%08x\t%u\t%u", (unsigned)c.PC, (unsigned)c.SP,
             (unsigned)c.af.word, (unsigned)c.bc.word, (unsigned)c.de.word, (unsigned)c.hl.word, (unsigned)c.ix.word, (unsigned)c.iy.word,
             ramHash(), hv, hc, (unsigned)v.io.vcounter, (unsigned)v.io.hcounter);
    recState(row);
    g_il.flush();
  }
};

}

namespace orc { Sys* makeCV() { return new CV(); } }
