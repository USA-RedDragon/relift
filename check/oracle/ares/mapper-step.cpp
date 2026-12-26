/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * mapper-step: drives ares' cartridge boards (fc/cartridge/board/hvc-*.cpp, built unmodified
 * through the stub fc.hpp in mapper-stub/) from a script of CPU bus accesses and PPU address
 * bus events. Interface::main, load and save are the few lines of board.cpp the stepper needs.
 * Usage: mapper-step < script
 * Script: one event per line, cycles are CPU cycles since power and do not decrease:
 *   "cfg <mapper> <submapper> <prg rom> <chr rom> <chr ram> <prg ram> <mirror 0 h 1 v> <seed>"  first line
 *   "<cycle> w <addr> <byte>"   CPU write ($4020-$ffff)
 *   "<cycle> r <addr>"          CPU read; the data bus holds the last value read or written
 *   "<cycle> a <addr>"          the PPU puts addr on its address bus (A12 watchers)
 *   "<cycle> pr <addr>"         PPU read of $0000-$3fff
 *   "<cycle> pw <addr> <byte>"  PPU write of $0000-$3fff
 *   "<cycle> end"
 * Output: after each event "E <cycle> <kind> <value> <irq> <8 PRG offsets> <16 CHR offsets>
 * <4 nametable pages>" (offsets of the first and last byte of each 8 KiB CPU window and each
 * 1 KiB PPU window, found through six copies of the board whose PRG or CHR memory holds its own offset),
 * and "I <cycle> <level>" whenever the CPU's IRQ input changes.
 */
#include <fc/fc.hpp>
namespace ares::Famicom::Board {
#include <fc/cartridge/board/hvc-axrom.cpp>
#include <fc/cartridge/board/hvc-cnrom.cpp>
#include <fc/cartridge/board/hvc-hkrom.cpp>
#include <fc/cartridge/board/hvc-nrom.cpp>
#include <fc/cartridge/board/hvc-sxrom.cpp>
#include <fc/cartridge/board/hvc-txrom.cpp>
#include <fc/cartridge/board/hvc-uxrom.cpp>
}

namespace ares::Famicom {
System system;
CPU cpu;
PPU ppu;
Cartridge cartridge;
}

using namespace ares::Famicom;

namespace ares::Famicom::Board {

auto Interface::main() -> void {
  tick();
}

auto Interface::tick() -> void {
  cartridge.step(cartridge.rate());
  cartridge.synchronize(cpu);
}

auto Interface::load(Memory::Readable<n8>& memory, string name) -> bool {
  if(auto fp = pak->read(name)) {
    memory.allocate(fp->size(), 0xff);
    memory.load(fp);
    return true;
  }
  return false;
}

auto Interface::load(Memory::Writable<n8>& memory, string name) -> bool {
  if(auto fp = pak->read(name)) {
    memory.allocate(fp->size(), 0xff);
    memory.load(fp);
    return true;
  }
  return false;
}

auto Interface::save(Memory::Writable<n8>& memory, string name) -> bool {
  return false;
}

}

struct Config {
  unsigned mapper = 0, submapper = 0, prg = 0, chrRom = 0, chrRam = 0, prgRam = 0, mirror = 0, seed = 1;
};

static uint32_t rngState;
static uint8_t rng() {
  rngState ^= rngState << 13;
  rngState ^= rngState >> 17;
  rngState ^= rngState << 5;
  return (uint8_t)(rngState >> 11);
}

struct Instance {
  std::vector<uint8_t> prgRom, chrRom, chrRam, prgRam;
  ares::VFS::Pak pak;
  std::unique_ptr<Board::Interface> board;
  bool irq = false;

  auto build(const Config& c, unsigned mode) -> bool {
    rngState = c.seed * 2654435761u + 12345;
    bool encodePrg = mode >= 4, encodeChr = mode >= 1 && mode <= 3;
    unsigned shift = 8 * (encodePrg ? mode - 4 : encodeChr ? mode - 1 : 0);
    prgRom.assign(c.prg, 0);
    for(unsigned i = 0; i < c.prg; i++) prgRom[i] = encodePrg ? (uint8_t)(i >> shift) : rng();
    chrRom.assign(c.chrRom, 0);
    for(unsigned i = 0; i < c.chrRom; i++) chrRom[i] = encodeChr ? (uint8_t)(i >> shift) : rng();
    chrRam.assign(c.chrRam, 0xff);
    if(encodeChr) for(unsigned i = 0; i < c.chrRam; i++) chrRam[i] = (uint8_t)(i >> shift);
    prgRam.assign(c.prgRam, 0xff);
    string id;
    switch(c.mapper) {
    case 0: id = "HVC-NROM"; break;
    case 1: id = "HVC-SXROM"; break;
    case 2: id = "HVC-UOROM"; break;
    case 94: id = "HVC-UN1ROM"; break;
    case 180: id = "HVC-UNROMA"; break;
    case 3: id = "HVC-CNROM"; break;
    case 185: id = "HVC-CNROM-SEC"; break;
    case 7: id = "HVC-AOROM"; break;
    case 4: id = c.submapper == 1 ? "HVC-HKROM" : c.submapper == 3 ? "MC-ACC" : "HVC-TLROM"; break;
    default: return false;
    }
    pak = std::make_shared<vfs::directory>();
    pak->append("program.rom", std::span<const u8>(prgRom.data(), prgRom.size()));
    if(c.prgRam) pak->append("save.ram", std::span<const u8>(prgRam.data(), prgRam.size()));
    if(c.chrRom) pak->append("character.rom", std::span<const u8>(chrRom.data(), chrRom.size()));
    if(c.chrRam) pak->append("character.ram", std::span<const u8>(chrRam.data(), chrRam.size()));
    pak->setAttribute("mirror", c.mirror ? "vertical" : "horizontal");
    if(c.mapper == 185) pak->setAttribute("chip/key", "0x11");
    Board::Interface* p = nullptr;
    if(!p) p = Board::HVC_NROM::create(id);
    if(!p) p = Board::HVC_AxROM::create(id);
    if(!p) p = Board::HVC_CNROM::create(id);
    if(!p) p = Board::HVC_HKROM::create(id);
    if(!p) p = Board::HVC_SxROM::create(id);
    if(!p) p = Board::HVC_TxROM::create(id);
    if(!p) p = Board::HVC_UxROM::create(id);
    if(!p) return false;
    board.reset(p);
    board->pak = pak;
    board->load();
    board->power();
    return true;
  }
};

static const unsigned kInst = 7;
static Instance inst[kInst];
static bool lastIrq = false;
static uint64_t cycles = 0;
static uint8_t bus = 0;

static void until(uint64_t t) {
  while(cycles < t) {
    cycles++;
    for(auto& i : inst) {
      cpu.irq = 0;
      i.board->main();
      i.irq = cpu.irq;
    }
    if(inst[0].irq != lastIrq) {
      lastIrq = inst[0].irq;
      printf("I %llu %u\n", (unsigned long long)cycles, lastIrq ? 1u : 0u);
    }
  }
}

static uint32_t decodeAt(uint32_t (*probe)(int, uint32_t), uint32_t address, int first) {
  return probe(first, address) | probe(first + 1, address) << 8 | probe(first + 2, address) << 16;
}

static uint32_t prgProbe(int k, uint32_t address) { return inst[k].board->readPRG(address, 0); }
static uint32_t chrProbe(int k, uint32_t address) { return inst[k].board->readCHR(address, 0); }

static void report(uint64_t t, const char* kind, int value, bool hasChr) {
  printf("E %llu %s %d %u", (unsigned long long)t, kind, value, inst[0].irq ? 1u : 0u);
  for(unsigned w = 0; w < 4; w++) {
    uint32_t a = 0x8000 + w * 0x2000;
    printf(" %x %x", decodeAt(prgProbe, a, 4), decodeAt(prgProbe, a + 0x1fff, 4));
  }
  for(unsigned w = 0; w < 8; w++) {
    if(!hasChr) { printf(" - -"); continue; }
    uint32_t a = w * 0x400;
    printf(" %x %x", decodeAt(chrProbe, a, 1), decodeAt(chrProbe, a + 0x3ff, 1));
  }
  for(unsigned nt = 0; nt < 4; nt++) {
    ppu.lastCIRAM = 0;
    inst[0].board->readCHR(0x2000 + nt * 0x400, 0);
    printf(" %u", ppu.lastCIRAM >> 10 & 1);
  }
  printf("\n");
}

int main() {
  ares::platform = new ares::Platform;
  static char line[256];
  Config cfg;
  bool configured = false;
  while(fgets(line, sizeof line, stdin)) {
    if(!strncmp(line, "cfg ", 4)) {
      if(sscanf(line + 4, "%u %u %u %u %u %u %u %u", &cfg.mapper, &cfg.submapper, &cfg.prg, &cfg.chrRom, &cfg.chrRam, &cfg.prgRam, &cfg.mirror, &cfg.seed) < 8) return 2;
      for(unsigned k = 0; k < kInst; k++) if(!inst[k].build(cfg, k)) return 2;
      configured = true;
      continue;
    }
    if(!configured) continue;
    unsigned long long t;
    char kind[8];
    unsigned a = 0, v = 0;
    if(sscanf(line, "%llu %7s %x %x", &t, kind, &a, &v) < 2) continue;
    until(t);
    int value = -1;
    std::string k = kind;
    if(k == "w") {
      for(auto& i : inst) i.board->writePRG(a, v);
      bus = v;
    } else if(k == "r") {
      value = inst[0].board->readPRG(a, bus);
      bus = value;
    } else if(k == "a") {
      for(auto& i : inst) i.board->ppuAddressBus(a & 0x3fff);
    } else if(k == "pr") {
      value = inst[0].board->readCHR(a, 0xa5);
    } else if(k == "pw") {
      for(auto& i : inst) i.board->writeCHR(a, v);
    } else if(k != "end") {
      continue;
    }
    if(k == "end") break;
    report(t, kind, value, cfg.chrRom || cfg.chrRam);
  }
  return 0;
}
