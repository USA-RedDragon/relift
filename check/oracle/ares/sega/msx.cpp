/**
 * SPDX-License-Identifier: MIT
 * The MSX1 driver over the ares msx core (ISC).
 */
#include <msx/msx.hpp>
#include "tms.hpp"
#include <set>

namespace X = ares::MSX;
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
  for(u32 i = 0; i < 0x10000; i++) h = fnv(h, (u8)X::cpu.ram.read(i));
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
  auto px = X::vdp.screen->pixels(0);
  g_shot.assign(px.begin(), px.end());
}

X::Board::Interface* board() { return X::cartridge.board.get(); }

/** The space and file offset of a CPU address; the byte is read without side effects. */
uint8_t look(uint32_t addr, int& space, int64_t& off) {
  addr &= 0xffff;
  unsigned primary = X::cpu.slot[addr >> 14].primary;
  space = OPEN; off = addr;
  if(primary == 0) {
    if(addr < X::rom.bios.size()) { space = 3; off = addr; return g_bios[addr]; }
  } else if(primary == 1) {
    auto* b = board();
    int64_t o = b ? b->oracleOffset(addr) : -2;
    if(o >= 0) {
      if((uint64_t)o >= g_romSize) o = mirrorAddr((uint32_t)o, g_romSize);
      space = ROM; off = o;
      return g_rom[o];
    }
    if(b && o == -3) { space = UNK; off = -1; }
  } else if(primary == 3) {
    if(X::cpu.slot[3].secondary[addr >> 14] == 0) { space = RAM; off = addr; return X::cpu.ram.read(addr); }
  }
  return 0xff;
}

void z80Insn(void*, unsigned pc) {
  g_il.insn(X::cpu, pc);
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

void msxWrite(unsigned address, unsigned data) {
  unsigned primary = X::cpu.slot[address >> 14].primary;
  if(primary == 1) {
    auto* b = board();
    if(b && b->oracleIsMapperReg(address)) recMapper(g_last, address, data, (const char*)b->oracleBanks());
  } else if(primary == 3 && X::cpu.slot[3].secondary[address >> 14] == 0) {
    recStore(address, g_last, -1);
  }
}

void portHook(bool out, unsigned port, unsigned data) { g_il.port(out, port, data); }

void irqHook(int, const char* kind, unsigned, unsigned pc) {
  g_il.irq(kind, pc);
  recIrq(kind, static_cast<ares::TMS9918&>(X::vdp).io.vcounter, X::cpu.IM == 2 ? ((uint32_t)X::cpu.ir.byte.hi << 8 | 0xff) : 0x38, pc);
}

void mapButtons() {
  static const struct { const char* label; const char* name; } keys[] = {
    {"0 わ を", "0"},
    {"1 ! ぬ", "1"},
    {"2 \" ふ", "2"},
    {"3 # あ ぁ", "3"},
    {"4 $ う ぅ", "4"},
    {"5 % え ぇ", "5"},
    {"6 & お ぉ", "6"},
    {"7 ’ や ゃ", "7"},
    {"8 ( ゆ ゅ", "8"},
    {"9 ) よ ょ", "9"},
    {"- = ほ", "-"},
    {"^ ~ へ", "^"},
    {"¥ | ー", "yen"},
    {"@ ‘ \"", "@"},
    {"[ { 。", "["},
    {"; + れ", ";"},
    {": * け", ":"},
    {"] } む", "]"},
    {", < ね `", ","},
    {". > る 。", "."},
    {"/ ? め .", "/"},
    {"- ろ", "_"},
    {"A ち", "a"},
    {"B こ", "b"},
    {"C そ", "c"},
    {"D し", "d"},
    {"E い ぃ", "e"},
    {"F は", "f"},
    {"G き", "g"},
    {"H く", "h"},
    {"I に", "i"},
    {"J ま", "j"},
    {"K の", "k"},
    {"L り", "l"},
    {"M も", "m"},
    {"N み", "n"},
    {"O ら", "o"},
    {"P せ", "p"},
    {"Q た", "q"},
    {"R す", "r"},
    {"S と", "s"},
    {"T か", "t"},
    {"U な", "u"},
    {"V ひ", "v"},
    {"W て", "w"},
    {"X さ", "x"},
    {"Y ん", "y"},
    {"Z つ っ", "z"},
    {"SHIFT", "shift"},
    {"CTRL", "ctrl"},
    {"GRAPH", "graph"},
    {"CAPS", "caps"},
    {"かな", "kana"},
    {"F1 F6", "f1"},
    {"F2 F7", "f2"},
    {"F3 F8", "f3"},
    {"F4 F9", "f4"},
    {"F5 F10", "f5"},
    {"ESC", "esc"},
    {"TAB", "tab"},
    {"STOP", "stop"},
    {"BS", "bs"},
    {"SELECT", "select"},
    {"RETURN", "return"},
    {"SPACE", "space"},
    {"CLS/HOME", "home"},
    {"INS", "ins"},
    {"DEL", "del"},
    {"←", "left"},
    {"↑", "up"},
    {"↓", "down"},
    {"→", "right"},
    {"*", "kp*"},
    {"+", "kp+"},
    {"/", "kp/"},
    {"0", "kp0"},
    {"1", "kp1"},
    {"2", "kp2"},
    {"3", "kp3"},
    {"4", "kp4"},
    {"5", "kp5"},
    {"6", "kp6"},
    {"7", "kp7"},
    {"8", "kp8"},
    {"9", "kp9"},
    {"-", "kp-"},
    {",", "kp,"},
    {".", "kp."},
    {"実行", "exec"},
    {"取消", "cancel"},
  };
  static const char* joy[6] = {"Up", "Down", "Left", "Right", "A", "B"};
  static const char* jn[6] = {"up", "down", "left", "right", "fire", "fire2"};
  static const char* ja[6] = {"", "", "", "", "a", "b"};
  std::unordered_map<std::string, std::string> keyName;
  for(auto& k : keys) keyName[k.label] = k.name;
  for(auto& n : g_root->find<ares::Node::Input::Button>()) {
    std::string label = (const char*)n->name(), port = portOf(n);
    if(port == "Keyboard") {
      auto it = keyName.find(label);
      if(it != keyName.end()) g_plat.btns[n.get()] = Btn{{"k:" + it->second}, 32};
      continue;
    }
    if(port != "Controller Port 1" && port != "Controller Port 2") continue;
    std::string pre = port == "Controller Port 2" ? "p2." : "";
    unsigned shift = port == "Controller Port 2" ? 8 : 0;
    for(int j = 0; j < 6; j++) {
      if(label != joy[j]) continue;
      Btn b{{pre + jn[j]}, (unsigned)j + shift};
      if(*ja[j]) b.names.push_back(pre + ja[j]);
      g_plat.btns[n.get()] = b;
    }
  }
}

struct MSX : Sys {
  const char* name() override { return "msx"; }
  std::string describe() override {
    return "{\"core\": \"ares msx\", \"console\": \"MSX (NTSC)\", \"mapper\": \"" + g_board + "\", \"bios\": true, \"bios_file\": \"" +
           opt.biosFile.substr(opt.biosFile.find_last_of('/') + 1) + "\", \"bios_sha256\": \"" + fileSha256(opt.biosFile) + "\"}";
  }
  bool boot() override {
    if(!loadFile(opt.biosFile, g_bios) || g_bios.empty() || g_bios.size() > 0x8000) { fprintf(stderr, "--bios must be an MSX BIOS of at most 32768 bytes\n"); return false; }
    g_bios.resize(0x8000, 0xff);
    static const char* boards[][2] = {{"linear", "Linear"}, {"linear-page2", "LinearPage2"}, {"ascii8", "ASC8"}, {"ascii16", "ASC16"},
                                      {"ascii16r", "ASC16R"}, {"konami", "Konami"}, {"konami-scc", "KonamiSCC"}, {"mirrored", "Mirrored"}};
    g_board = "";
    for(auto& b : boards) if(opt.mapper == b[0]) g_board = b[1];
    if(g_board.empty()) {
      if(opt.mapper != "auto") { fprintf(stderr, "unknown --mapper %s\n", opt.mapper.c_str()); return false; }
      g_board = g_romSize <= 0x8000 ? "Linear" : "Konami";
    }
    g_plat.sysName = "MSX";
    g_plat.cartName = "MSX Cartridge";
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
    if(!X::load(g_root, "[Microsoft] MSX (NTSC)")) { fprintf(stderr, "ares load failed\n"); return false; }
    if(g_romSize) if(auto p = g_root->find<ares::Node::Port>("Cartridge Slot")) { p->allocate(); p->connect(); }
    if(auto p = g_root->find<ares::Node::Port>("Keyboard")) { p->allocate("Japanese"); p->connect(); }
    for(const char* pn : {"Controller Port 1", "Controller Port 2"})
      if(auto p = g_root->find<ares::Node::Port>(pn)) p->allocate("Gamepad");
    mapButtons();
    ares::oracleHooks.z80Insn = z80Insn;
    ares::oracleHooks.irq = irqHook;
    ares::oracleHooks.msWrite = msxWrite;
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
    uint64_t m = g_plat.mask();
    std::set<std::string> held;
    for(auto& kv : g_plat.btns)
      if(kv.second.names[0].compare(0, 2, "k:") == 0 && buttonHeld(kv.second.names[0])) held.insert(kv.second.names[0]);
    std::string keys;
    for(auto& k : held) keys += (keys.empty() ? "" : ",") + k;
    char row[64];
    snprintf(row, sizeof row, "%08x", (unsigned)(m & 0xffff));
    recInputRow(std::string(row) + "\t" + (keys.empty() ? "-" : keys));
    g_root->run();
    auto raw = tmsRaw(g_shot);
    recRawFrame(raw.data(), 256, 192);
    uint32_t hv = 2166136261u, hc = 2166136261u;
    for(u32 i = 0; i < 0x4000; i++) hv = fnv(hv, (u8)static_cast<ares::TMS9918&>(X::vdp).vram.read(i));
    auto& v = static_cast<ares::TMS9918&>(X::vdp);
    for(unsigned x : {(unsigned)v.dac.io.displayEnable, (unsigned)v.dac.io.colorBackground, (unsigned)v.irqFrame.enable, (unsigned)v.io.videoMode,
                      (unsigned)v.io.vramMode, (unsigned)v.background.io.nameTableAddress, (unsigned)v.background.io.colorTableAddress,
                      (unsigned)v.background.io.patternTableAddress, (unsigned)v.sprite.io.zoom, (unsigned)v.sprite.io.size,
                      (unsigned)v.sprite.io.attributeTableAddress, (unsigned)v.sprite.io.patternTableAddress})
      hc = fnv(hc, (uint8_t)x);
    for(int i = 0; i < 4; i++) hc = fnv(hc, (uint8_t)(X::cpu.slot[i].primary | X::cpu.slot[i].secondary[i] << 2));
    auto& c = X::cpu;
    char st[256];
    snprintf(st, sizeof st, "%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%08x\t%08x\t%08x\t%u\t%u", (unsigned)c.PC, (unsigned)c.SP,
             (unsigned)c.af.word, (unsigned)c.bc.word, (unsigned)c.de.word, (unsigned)c.hl.word, (unsigned)c.ix.word, (unsigned)c.iy.word,
             ramHash(), hv, hc, (unsigned)v.io.vcounter, (unsigned)v.io.hcounter);
    recState(st);
    g_il.flush();
  }
};

}

namespace orc { Sys* makeMSX() { return new MSX(); } }
