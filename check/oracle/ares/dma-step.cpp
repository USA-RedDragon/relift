/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * dma-step: drives ares' CPU bus timing (fc/cpu/timing.cpp: read, write and the OAM and
 * DMC DMA, built unmodified through the stub fc.hpp in dma-stub/) with its 2A03 APU
 * (fc/apu/*.cpp) from a script of CPU bus accesses and prints every CPU cycle's access.
 * Usage: dma-step [--pal] < script
 * Script: one CPU bus operation per line, "r <address>" (a read), "w <address> <byte>"
 * (a write) or "end"; operations run back to back from cycle 0. Memory reads return
 * a fixed function of the address; the 2 KiB of RAM is real; writes to $4000-$4013,
 * $4015 and $4017 reach the APU and a write to $4014 starts an OAM DMA.
 * Output: per CPU cycle "<cycle> R <address>" or "<cycle> W <address> <byte>" (the access on the bus,
 * including the DMA unit's, a read's data not shown; a cycle with no bus access, as a DMA
 * dummy read of $4016 or $4017 skipped, prints nothing), per operation "O <cycles taken>".
 */
#include <fc/fc.hpp>
#include <fc/apu/apu.cpp>

namespace ares::Famicom {
bool palRegion = false;
System system;
CPU cpu;
}

namespace ares::Famicom {
#include <fc/cpu/timing.cpp>
}

using namespace ares::Famicom;

static uint64_t cycles = 0;
static uint8_t ram[2048];
static char lastKind = 0;
static unsigned lastAddress = 0;
static unsigned lastData = 0;

static uint8_t synthByte(uint16_t address) { return (uint8_t)((address * 31 + 7) ^ (address >> 8)); }

namespace ares::Famicom {

auto CPU::readBus(n16 address) -> n8 {
  n8 data;
  if(address <= 0x1fff) data = ram[address & 0x7ff];
  else if(address == 0x4015) data = apu.readIO(address);
  else data = synthByte(address);
  lastKind = 'R';
  lastAddress = address;
  lastData = data;
  return data;
}

auto CPU::writeBus(n16 address, n8 data) -> void {
  lastKind = 'W';
  lastAddress = address;
  lastData = data;
  if(address <= 0x1fff) ram[address & 0x7ff] = data;
  else if(address == 0x4014) {
    io.oamDMAPage = data;
    io.oamDMAPending = 1;
  } else if(address >= 0x4000 && address <= 0x4017 && address != 0x4016) apu.writeIO(address, data);
}

auto CPU::step(u32 clocks) -> void {
  io.oddCycle ^= 1;
  if(lastKind == 'W') printf("%llu W %04x %02x\n", (unsigned long long)cycles, lastAddress, lastData);
  else if(lastKind == 'R') printf("%llu R %04x\n", (unsigned long long)cycles, lastAddress);
  lastKind = 0;
  cycles++;
  apu.pulse1.clock();
  apu.pulse2.clock();
  apu.triangle.clock();
  apu.noise.clock();
  apu.dmc.clock();
  apu.frame.main();
}

}

int main(int argc, char** argv) {
  palRegion = argc > 1 && std::string(argv[1]) == "--pal";
  for(unsigned i = 0; i < 2048; i++) ram[i] = synthByte(i);
  apu.pulse1.power(false);
  apu.pulse2.power(false);
  apu.triangle.power(false);
  apu.noise.power(false);
  apu.dmc.power(false);
  apu.frame.power(false);
  apu.setIRQ();
  char line[128];
  while(fgets(line, sizeof line, stdin)) {
    char kind[8];
    unsigned a = 0, v = 0;
    if(sscanf(line, "%7s %x %x", kind, &a, &v) < 1) continue;
    uint64_t start = cycles;
    if(kind[0] == 'r') cpu.read(a);
    else if(kind[0] == 'w') cpu.write(a, v);
    else break;
    printf("O %llu\n", (unsigned long long)(cycles - start));
  }
  return 0;
}
