#include <fc/fc.hpp>
#include "platform.hpp"
#include <cstring>

namespace F = ares::Famicom;
using namespace orc;

namespace {

OraclePlatform g_plat;
ares::Node::System g_root;
uint32_t g_hdr = 16;
uint32_t g_last = 0;
uint32_t g_prgSize = 0;
bool g_fds = false;
std::string g_board, g_console, g_mirror;
uint32_t g_mapper = 0, g_prgRom = 0, g_chrRom = 0, g_prgRam = 0, g_chrRam = 0;
std::vector<uint8_t> g_prg, g_chr, g_save, g_chrram, g_bios, g_bank;
std::vector<std::vector<uint8_t>> g_sides;
FILE* g_ilog = nullptr;
uint64_t g_ilogLeft = 0;
FILE* g_ramLog = nullptr;
bool g_vblank = false;
std::vector<u32> g_shot;
uint32_t g_shotW = 283, g_shotH = 240;

F::Board::Interface* board() { return F::cartridge.board.get(); }

uint32_t fnv(const uint8_t* p, size_t n, uint32_t h = 2166136261u) {
  for(size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}

void translate(uint32_t addr, int& space, int64_t& off) {
  if(addr < 0x2000) { space = RAM; off = addr & 0x7ff; return; }
  if(addr < 0x4020) { space = UNK; off = -1; return; }
  if(g_fds) {
    if(addr < 0x6000) { space = UNK; off = -1; return; }
    if(addr < 0xe000) { space = FDSRAM; off = addr - 0x6000; return; }
    space = BIOS; off = addr - 0xe000; return;
  }
  auto* b = board();
  int64_t o = b ? b->oracleOffset(addr) : -3;
  if(o == -2) { space = UNK; off = -1; return; }
  if(o == -3) { space = OPEN; off = addr; return; }
  if(o == -1) { space = SRAM; off = addr & 0x1fff; return; }
  space = ROM;
  off = mirrorAddr((uint32_t)o, g_prgSize) + g_hdr;
}

void cpuInsn(unsigned pc) {
  if(g_vblank) {
    g_vblank = false;
    fprintf(g_ramLog, "%llu\t%08x\n", (unsigned long long)g_frame, fnv((const uint8_t*)F::cpu.ram.data(), 0x800));
  }
  g_last = pc;
  if(g_ilogLeft && g_ilog) {
    g_ilogLeft--;
    fprintf(g_ilog, "I\t%llu\t%04x\t%02x\t%02x\t%02x\t%02x\t%02x\n", ares::oracleHooks.cycles, pc, (unsigned)F::cpu.A, (unsigned)F::cpu.X,
            (unsigned)F::cpu.Y, (unsigned)F::cpu.S, (unsigned)(u8)F::cpu.P);
  }
  int space; int64_t off;
  translate(pc, space, off);
  uint8_t b[4] = {};
  if(space != UNK) for(int i = 0; i < 4; i++) {
    uint32_t a = (pc + i) & 0xffff;
    if(a >= 0x2000 && a < 0x4020) continue;
    b[i] = (uint8_t)F::cpu.readDebugger(a);
  }
  recExec(pc, space, space == UNK || space == OPEN ? -1 : off, b);
}

void cpuWrite(unsigned address, unsigned data) {
  if(g_ilogLeft && g_ilog) fprintf(g_ilog, "W\t%llu\t%04x\t%02x\n", ares::oracleHooks.cycles, address, data & 0xff);
  if(address < 0x2000) { recStore(RAM, address & 0x7ff, g_last, -1); return; }
  if(address < 0x4020) return;
  if(g_fds) {
    if(address >= 0x6000 && address < 0xe000) recStore(FDSRAM, address - 0x6000, g_last, -1);
    return;
  }
  auto* b = board();
  if(!b) return;
  if(b->oracleIsMapperReg(address)) recMapper(g_last, address, data, (const char*)b->oracleBanks());
  if(b->oracleOffset(address) == -1) recStore(SRAM, address & 0x1fff, g_last, -1);
}

void irqHook(const char* kind, unsigned pc) {
  if(g_ilogLeft && g_ilog) fprintf(g_ilog, "Q\t%llu\t%s\t%04x\n", ares::oracleHooks.cycles, kind, pc);
  unsigned vec = kind[0] == 'n' ? 0xfffa : kind[0] == 'r' ? 0xfffc : 0xfffe;
  recIrq(kind, F::ppu.io.ly, vec, pc);
}

void ppuLine(unsigned line) {
  if(line == F::ppu.vblankScanline()) g_vblank = true;
}

void frameReady() {
  auto px = F::ppu.screen->pixels(0);
  g_shot.assign(px.begin(), px.end());
  g_shotH = g_shot.size() / g_shotW;
}

uint32_t le32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint32_t nes2Size(uint32_t lsb, uint32_t msb, uint32_t mul) {
  if(msb == 0xf) return (1u << (lsb >> 2)) * ((lsb & 3) * 2 + 1);
  return ((msb << 8) | lsb) * mul;
}

bool fail(const char* msg) { fprintf(stderr, "fc-oracle: %s\n", msg); return false; }

bool diskSide(const uint8_t* in, size_t avail, std::vector<uint8_t>& out) {
  if(avail < 65500) return false;
  if(in[0x00] != 0x01 || in[0x38] != 0x02 || in[0x3a] != 0x03 || in[0x4a] != 0x04) return false;
  out.clear();
  uint16_t crc = 0;
  uint32_t offset = 0;
  auto hash = [&](uint8_t byte) {
    for(int bit = 0; bit < 8; bit++) {
      bool carry = crc & 1;
      crc = crc >> 1 | (uint16_t)((byte >> bit & 1) << 15);
      if(carry) crc ^= 0x8408;
    }
  };
  auto put = [&](uint8_t byte) { hash(byte); out.push_back(byte); };
  auto flush = [&] {
    hash(0); hash(0);
    out.push_back(crc & 0xff);
    out.push_back(crc >> 8);
    crc = 0;
  };
  for(int n = 0; n < 0xe00; n++) put(0);
  put(0x80);
  for(int n = 0; n < 0x38; n++) put(in[offset++]);
  flush();
  for(int n = 0; n < 0x80; n++) put(0);
  put(0x80);
  for(int n = 0; n < 2; n++) put(in[offset++]);
  flush();
  while(offset + 0x11 <= 65500 && in[offset] == 0x03) {
    uint32_t size = in[offset + 0x0d] | in[offset + 0x0e] << 8;
    if(in[offset + 0x10] != 0x04 || 65500 < offset + 0x11 + size) break;
    for(int n = 0; n < 0x80; n++) put(0);
    put(0x80);
    for(int n = 0; n < 0x10; n++) put(in[offset++]);
    flush();
    for(int n = 0; n < 0x80; n++) put(0);
    put(0x80);
    for(uint32_t n = 0; n < 1 + size; n++) put(in[offset++]);
    flush();
  }
  out.resize(0x12000, 0);
  return true;
}

bool loadDisk() {
  if(opt.fdsBios.empty()) return fail("a .fds image needs --fds-bios FILE (an 8192-byte Famicom Disk System BIOS; relift neither ships nor downloads one)");
  if(!loadFile(opt.fdsBios, g_bios)) return fail("cannot read the --fds-bios file");
  if(g_bios.size() != 8192) return fail("--fds-bios must be exactly 8192 bytes");
  const uint8_t* d = g_rom.data();
  size_t n = g_romSize;
  if(n >= 16 && !memcmp(d, "FDS\x1a", 4)) { d += 16; n -= 16; }
  else if(n % 65500 == 16) { d += 16; n -= 16; }
  std::vector<uint8_t> side;
  while(diskSide(d, n, side)) {
    g_sides.push_back(side);
    d += 65500;
    n -= 65500;
  }
  if(g_sides.empty()) return fail("no valid disk side in the .fds image");
  if(g_sides.size() > 4) g_sides.resize(4);
  g_fds = true;
  g_hdr = 0;
  g_prgSize = 0;
  g_board = "HVC-FMR";
  return true;
}

struct Parsed { bool ok = false; bool pal = false; };

Parsed parseInes() {
  Parsed r;
  const uint8_t* d = g_rom.data();
  if(g_romSize < 16 || memcmp(d, "NES\x1a", 4)) { fail("not an iNES or NES 2.0 image"); return r; }
  if(d[6] & 4) { fail("a trainer is not supported"); return r; }
  g_mapper = (d[7] >> 4) << 4 | d[6] >> 4;
  uint32_t mirror = ((d[6] & 8) >> 2) | (d[6] & 1);
  g_prgRom = d[4] * 0x4000u;
  g_chrRom = d[5] * 0x2000u;
  g_prgRam = 0;
  g_chrRam = g_chrRom == 0 ? 8192 : 0;
  bool nes2 = (d[7] & 0xc) == 0x8;
  uint32_t submapper = 0;
  if(nes2) {
    g_mapper |= (d[8] & 0xf) << 8;
    submapper = d[8] >> 4;
    g_prgRom = nes2Size(d[4], d[9] & 0xf, 0x4000);
    g_chrRom = nes2Size(d[5], d[9] >> 4, 0x2000);
    uint32_t a = d[10] & 0xf, b = d[10] >> 4, c = d[11] & 0xf, e = d[11] >> 4;
    g_prgRam = (a ? 64u << a : 0) + (b ? 64u << b : 0);
    g_chrRam = (c ? 64u << c : 0) + (e ? 64u << e : 0);
    r.pal = (d[12] & 3) == 1;
  }
  if((uint64_t)16 + g_prgRom + g_chrRom > g_romSize) { fail("the file is shorter than its header says"); return r; }
  std::string chip;
  if(!opt.board.empty()) {
    g_board = opt.board;
  } else {
    switch(g_mapper) {
    case 0: g_board = "HVC-NROM-256"; break;
    case 1: g_board = "HVC-SXROM"; chip = "MMC1B2"; if(!nes2) g_prgRam = 8192; break;
    case 2: g_board = "HVC-UOROM"; break;
    case 3: g_board = "HVC-CNROM"; break;
    case 4:
      if(submapper == 1 || submapper == 3) { fail("MMC6 and MC-ACC boards are not supported; pass --board"); return r; }
      g_board = "HVC-TLROM"; chip = "MMC3B"; if(!nes2) g_prgRam = 8192;
      break;
    case 7: g_board = "HVC-AOROM"; break;
    default: fprintf(stderr, "fc-oracle: iNES mapper %u is not mapped to a board; pass --board with an ares board name\n", g_mapper); return r;
    }
  }
  g_mirror = !mirror ? "horizontal" : "vertical";
  g_prgSize = g_prgRom;
  g_prg.assign(d + 16, d + 16 + g_prgRom);
  g_chr.assign(d + 16 + g_prgRom, d + 16 + g_prgRom + g_chrRom);
  g_save.assign(g_prgRam, 0);
  g_chrram.assign(g_chrRam, 0);
  auto p = std::make_shared<vfs::directory>();
  p->setAttribute("title", nall::string{"oracle"});
  p->setAttribute("region", nall::string{"NTSC-J, NTSC-U, PAL"});
  p->setAttribute("board", nall::string{g_board.c_str()});
  p->setAttribute("mirror", nall::string{g_mirror.c_str()});
  p->setAttribute("system", nall::string{"Regular"});
  if(!chip.empty()) p->setAttribute("chip", nall::string{chip.c_str()});
  p->setAttribute("chip/key", (uint64_t)0);
  if(g_prgRom) p->append("program.rom", std::span<const u8>(g_prg.data(), g_prg.size()));
  if(g_chrRom) p->append("character.rom", std::span<const u8>(g_chr.data(), g_chr.size()));
  if(g_prgRam) p->append("save.ram", std::span<const u8>(g_save.data(), g_save.size()));
  if(g_chrRam) p->append("character.ram", std::span<const u8>(g_chrram.data(), g_chrram.size()));
  g_plat.cartPak = p;
  r.ok = true;
  return r;
}

struct FC : Sys {
  const char* name() override { return g_fds ? "fds" : g_console.find("PAL") != std::string::npos ? "nes-pal" : g_console.find("NTSC-J") != std::string::npos ? "fc" : "nes"; }
  std::string describe() override {
    char b[512];
    snprintf(b, sizeof b,
             "{\"core\": \"ares fc\", \"console\": \"%s\", \"board\": \"%s\", \"ines_mapper\": %u, \"prg_rom\": %u, \"chr_rom\": %u, \"prg_ram\": %u, \"chr_ram\": %u, \"mirror\": \"%s\", \"fds_disk_sides\": %zu}",
             g_console.c_str(), g_board.c_str(), g_mapper, g_prgRom, g_chrRom, g_prgRam, g_chrRam, g_mirror.c_str(), g_sides.size());
    return b;
  }
  bool boot() override {
    bool pal = false;
    bool disk = opt.rom.size() >= 4 && (opt.rom.substr(opt.rom.size() - 4) == ".fds" || (g_romSize >= 4 && !memcmp(g_rom.data(), "FDS\x1a", 4)));
    if(disk) {
      if(!loadDisk()) return false;
      auto bp = std::make_shared<vfs::directory>();
      bp->setAttribute("title", nall::string{"oracle"});
      bp->setAttribute("region", nall::string{"NTSC-J"});
      bp->setAttribute("board", nall::string{"HVC-FMR"});
      bp->append("program.rom", std::span<const u8>(g_bios.data(), g_bios.size()));
      g_save.assign(0x8000, 0);
      g_chrram.assign(0x2000, 0);
      bp->append("save.ram", std::span<const u8>(g_save.data(), g_save.size()));
      bp->append("character.ram", std::span<const u8>(g_chrram.data(), g_chrram.size()));
      g_plat.cartPak = bp;
      auto dp = std::make_shared<vfs::directory>();
      dp->setAttribute("title", nall::string{"oracle"});
      for(size_t i = 0; i < g_sides.size(); i++) {
        std::string n = std::string("disk") + char('1' + i / 2) + ".side" + char('A' + i % 2);
        dp->append(n.c_str(), std::span<const u8>(g_sides[i].data(), g_sides[i].size()));
      }
      g_plat.diskPak = dp;
    } else {
      Parsed p = parseInes();
      if(!p.ok) return false;
      pal = p.pal;
    }
    std::string sys = opt.system;
    if(sys == "auto") sys = g_fds ? "fc" : pal ? "nes-pal" : "nes";
    if(g_fds && sys != "fc") return fail("a .fds image runs on --system fc");
    g_console = sys == "fc" ? "[Nintendo] Famicom (NTSC-J)" : sys == "nes-pal" ? "[Nintendo] Famicom (PAL)" : "[Nintendo] Famicom (NTSC-U)";
    ares::platform = &g_plat;
    if(!F::load(g_root, g_console.c_str())) return fail("ares load failed");
    if(auto p = g_root->find<ares::Node::Port>("Cartridge Slot")) { p->allocate(); p->connect(); }
    if(auto p = g_root->find<ares::Node::Port>("Controller Port 1")) p->allocate("Gamepad");
    if(g_fds) {
      if(auto p = g_root->find<ares::Node::Port>("Disk Slot")) { p->allocate(); p->connect(); }
      if(auto s = g_root->find<ares::Node::Setting::String>("State")) s->setValue("Disk 1: Side A");
    }
    ares::oracleHooks.cpuInsn = cpuInsn;
    ares::oracleHooks.cpuWrite = cpuWrite;
    ares::oracleHooks.interrupt = irqHook;
    ares::oracleHooks.ppuLine = ppuLine;
    ares::oracleHooks.frameReady = frameReady;
    g_ramLog = fopen((traceDir() + "/ramhash.tsv").c_str(), "w");
    fputs("frame\tram_fnv32\n", g_ramLog);
    if(const char* n = getenv("ORACLE_ILOG")) {
      g_ilogLeft = strtoull(n, nullptr, 0);
      g_ilog = fopen((traceDir() + "/insn.tsv").c_str(), "w");
    }
    g_root->power();
    setRandomButtons({"Up", "Down", "Left", "Right", "A", "B", "Select", "Start"});
    return true;
  }
  void runFrame() override {
    static const char* names[9] = {"Up", "Down", "Left", "Right", "A", "B", "Select", "Start", "Reset"};
    uint32_t mask = 0;
    for(int i = 0; i < 9; i++) if(buttonHeld(names[i])) mask |= 1u << i;
    recInput(mask);
    g_root->run();
    awaitVideo(g_frame + 1);
    std::vector<uint16_t> raw(g_shot.size());
    for(size_t i = 0; i < raw.size(); i++) raw[i] = (uint16_t)g_shot[i];
    recRawFrame(raw.data(), g_shotW, g_shotH);
    uint32_t sizeC = 0, sizeP = 0;
    const n8* chr = nullptr;
    const n8* prg = nullptr;
    if(auto* b = board()) {
      chr = b->oracleMemory(0, sizeC);
      prg = b->oracleMemory(1, sizeP);
    }
    uint8_t oam[256], cg[32];
    for(int i = 0; i < 256; i++) oam[i] = F::ppu.oam[i];
    for(int i = 0; i < 32; i++) cg[i] = F::ppu.cgram[i];
    uint32_t hc = chr ? fnv((const uint8_t*)chr, sizeC) : 0, hp = prg ? fnv((const uint8_t*)prg, sizeP) : 0;
    char row[320];
    snprintf(row, sizeof row, "%04x\t%02x\t%02x\t%02x\t%02x\t%02x\t%08x\t%08x\t%08x\t%08x\t%08x\t%08x\t%u\t%u\t%llu", (unsigned)F::cpu.PC,
             (unsigned)F::cpu.S, (unsigned)F::cpu.A, (unsigned)F::cpu.X, (unsigned)F::cpu.Y, (unsigned)(u8)F::cpu.P,
             fnv((const uint8_t*)F::cpu.ram.data(), 0x800), fnv((const uint8_t*)F::ppu.ciram.data(), 0x800), fnv(oam, 256), fnv(cg, 32), hc, hp,
             (unsigned)F::ppu.io.ly, (unsigned)F::ppu.io.lx, ares::oracleHooks.cycles);
    recState(row);
    if(g_ilog) fflush(g_ilog);
    if(g_ramLog) fflush(g_ramLog);
  }
};

}

namespace orc { Sys* makeFC() { return new FC; } }
