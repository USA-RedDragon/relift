/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * ppu-step: drives ares' 2C02, 2C07 and UA6538 picture units (fc/ppu/*.cpp, built unmodified
 * through the stub fc.hpp in ppu-stub/) from a script. The unit's scanline coroutine runs on
 * a ucontext that yields after each dot, where ares yields to the CPU thread.
 * Usage: ppu-step [--pal|--dendy] < script
 * Script: one event per line, cycles are CPU cycles completed since power and do not decrease:
 *   "c <addr> <hex bytes>" cartridge CHR RAM bytes (any cycle, before the first dot is best)
 *   "<cycle> w <addr> <byte>" register write ($2000-$3fff, CPU open bus = last value seen)
 *   "<cycle> r <addr>" register read
 *   "<cycle> o <byte>" OAM DMA byte ($2004 write)
 *   "<cycle> m <mode>" nametable mirroring: 0 horizontal, 1 vertical, 2 single low, 3 single high
 *   "<cycle> end"
 * Output: per CPU cycle "<nmi> <A12 rises>", per read "R <addr> <value> <nmi>", per frame
 * "F <frame> <hash of the 256x240 9-bit pixels>".
 */
#include <fc/fc.hpp>
#include <fc/ppu/ppu.cpp>
#include <ucontext.h>

namespace ares::Famicom {
System system;
Scheduler scheduler;
CPU cpu;
Cartridge cartridge;
OracleHooks oracleHooks;
}

using namespace ares::Famicom;

static uint8_t chr[8192];
static unsigned mirrorMode = 1;
static uint32_t a12Rises = 0;
static bool a12Last = false;
static uint64_t frames = 0;
static uint64_t dotsDone = 0;
static uint64_t dotsTarget = 0;
static unsigned outputOffset = 16;
static ucontext_t mainCtx, ppuCtx;
static std::function<void ()> entry;
static char stack[1 << 18];

static void trampoline() {
  while(true) entry();
}

namespace ares::Famicom {

auto ppuYield() -> void {
  if(++dotsDone >= dotsTarget) swapcontext(&ppuCtx, &mainCtx);
}

auto Thread::create(double, std::function<void ()> main) -> void {
  entry = main;
  getcontext(&ppuCtx);
  ppuCtx.uc_stack.ss_sp = stack;
  ppuCtx.uc_stack.ss_size = sizeof stack;
  ppuCtx.uc_link = &mainCtx;
  makecontext(&ppuCtx, trampoline, 0);
}

static uint64_t frameHash() {
  uint64_t h = 1469598103934665603ull;
  auto pixels = ppu.screen->pixels();
  for(u32 y = 0; y < 240; y++) {
    for(u32 x = 0; x < 256; x++) {
      uint32_t v = pixels[y * 283 + x + outputOffset] & 0x1ff;
      h = (h ^ (v & 0xff)) * 1099511628211ull;
      h = (h ^ (v >> 8)) * 1099511628211ull;
    }
  }
  return h;
}

static int dumpFrame = -1;

auto Scheduler::exit(Event event) -> void {
  if(event != Event::Frame) return;
  frames++;
  printf("F %llu %016llx\n", (unsigned long long)frames, (unsigned long long)frameHash());
  if(dumpFrame >= 0 && (uint64_t)dumpFrame == frames) {
    auto pixels = ppu.screen->pixels();
    for(u32 y = 0; y < 240; y++) {
      printf("Y %u", y);
      for(u32 x = 0; x < 256; x++) printf(" %x", (u32)(pixels[y * 283 + x + outputOffset] & 0x1ff));
      printf("\n");
    }
  }
}

auto Cartridge::readCHR(n32 address, n8 data) -> n8 {
  if(address & 0x2000) {
    unsigned a = mirrorMode == 0 ? (address >> 1 & 0x400) : mirrorMode == 1 ? (address & 0x400) : mirrorMode == 2 ? 0 : 0x400;
    return ppu.readCIRAM(a | (n10)address);
  }
  return chr[address & 0x1fff];
}

auto Cartridge::writeCHR(n32 address, n8 data) -> void {
  if(address & 0x2000) {
    unsigned a = mirrorMode == 0 ? (address >> 1 & 0x400) : mirrorMode == 1 ? (address & 0x400) : mirrorMode == 2 ? 0 : 0x400;
    return ppu.writeCIRAM(a | (n10)address, data);
  }
  chr[address & 0x1fff] = data;
}

auto Cartridge::ppuAddressBus(n14 address) -> void {
  bool a12 = address & 0x1000;
  if(a12 && !a12Last) a12Rises++;
  a12Last = a12;
}

}

static uint64_t cycles = 0;
static uint8_t bus = 0;

static void runTo(uint64_t t) {
  auto region = ares::Famicom::system.regionValue;
  uint64_t divCpu = region == System::Region::PAL ? 16 : region == System::Region::Dendy ? 15 : 12;
  uint64_t divPpu = region == System::Region::NTSCU ? 4 : 5;
  dotsTarget = t * divCpu / divPpu + 1;
  while(dotsDone < dotsTarget) swapcontext(&mainCtx, &ppuCtx);
}

static void until(uint64_t t) {
  while(cycles < t) {
    cycles++;
    runTo(cycles);
    printf("%u %u\n", (u32)cpu.nmi, a12Rises);
    a12Rises = 0;
  }
}

int main(int argc, char** argv) {
  std::string mode = argc > 1 ? argv[1] : "";
  if(mode == "--pal") { ares::Famicom::system.regionValue = System::Region::PAL; outputOffset = 18; }
  else if(mode == "--dendy") { ares::Famicom::system.regionValue = System::Region::Dendy; outputOffset = 18; }
  for(int i = 1; i + 1 < argc; i++) if(std::string(argv[i]) == "--dump") dumpFrame = atoi(argv[i + 1]);
  ares::platform = new ares::Platform;
  ares::setRunAhead(true);
  auto root = std::make_shared<ares::Core::Object>();
  ppu.load(root);
  ppu.power(false);
  static char line[40000];
  while(fgets(line, sizeof line, stdin)) {
    if(line[0] == 'c') {
      unsigned a = 0;
      int n = 0;
      if(sscanf(line + 1, "%x %n", &a, &n) < 1) continue;
      const char* p = line + 1 + n;
      unsigned v;
      int k;
      while(sscanf(p, "%2x%n", &v, &k) == 1) { chr[a++ & 0x1fff] = v; p += k; }
      continue;
    }
    unsigned long long t;
    char kind[8];
    unsigned a = 0, v = 0;
    if(sscanf(line, "%llu %7s %x %x", &t, kind, &a, &v) < 2) continue;
    until(t);
    runTo(t);
    if(kind[0] == 'w') {
      cpu.io.openBus = bus;
      ppu.writeIO(a, v);
      bus = v;
    } else if(kind[0] == 'r') {
      u8 d = ppu.readIO(a);
      bus = d;
      printf("R %x %u %u\n", a & 7, (u32)d, (u32)cpu.nmi);
    } else if(kind[0] == 'o') {
      cpu.io.openBus = bus;
      ppu.writeIO(0x2004, a);
      bus = a;
    } else if(kind[0] == 'm') {
      mirrorMode = a;
    }
  }
  return 0;
}
