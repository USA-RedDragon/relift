/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * apu-step: drives ares' 2A03 APU (fc/apu/*.cpp, built unmodified through the stub fc.hpp
 * in apu-stub/) from a script and prints every CPU cycle's channel outputs and mix.
 * Usage: apu-step [--pal] < script
 * Script: one event per line, "<cycle> w <address> <byte>" (register write), "<cycle> r"
 * (a $4015 read with open bus 0x20), "<cycle> d" (a CPU read with the DMC DMA serviced
 * as ares' CPU::dma does, sprite DMA idle) or "<cycle> end". Cycles are CPU cycles
 * completed since power and do not decrease. A cycle k is output once the APU has run k cycles.
 * Output per cycle: "pulse triangle noise dmc mix irq"; per read "R status irq"; per DMA
 * "D cycles_stolen".
 */
#include <fc/fc.hpp>
#include <fc/apu/apu.cpp>

namespace ares::Famicom {
bool palRegion = false;
System system;
CPU cpu;
}

using namespace ares::Famicom;

static uint64_t cycles = 0;
static uint8_t oddCycle = 0;

static uint8_t synthByte(uint16_t address) { return (uint8_t)((address * 31 + 7) ^ (address >> 8)); }

static void tick() {
  u32 pulseOutput = apu.pulse1.clock() + apu.pulse2.clock();
  u32 triangleOutput = apu.triangle.clock();
  u32 noiseOutput = apu.noise.clock();
  u32 dmcOutput = apu.dmc.clock();
  apu.frame.main();
  s32 output = 0;
  output += apu.pulseDAC[pulseOutput];
  output += apu.dmcTriangleNoiseDAC[dmcOutput][triangleOutput][noiseOutput];
  if(output > 32767) output = 32767;
  cycles++;
  oddCycle = cycles & 1;
  printf("%u %u %u %u %d %u\n", pulseOutput, triangleOutput, noiseOutput, dmcOutput, output, (u32)cpu.io.apuLine);
}

static void until(uint64_t t) { while(cycles < t) tick(); }

static uint32_t dma() {
  uint64_t start = cycles;
  tick();
  while(cpu.io.dmcDMAPending) {
    if(oddCycle) {
      cpu.io.dmcDummyRead = 1;
      tick();
    } else if(cpu.io.dmcDMAPending && cpu.io.dmcDummyRead) {
      u8 byte = synthByte(apu.dmc.dmaAddress());
      tick();
      apu.dmc.setDMABuffer(byte);
      cpu.io.dmcDMAPending = 0;
    } else {
      cpu.io.dmcDummyRead = 1;
      tick();
    }
  }
  return (uint32_t)(cycles - start);
}

int main(int argc, char** argv) {
  palRegion = argc > 1 && std::string(argv[1]) == "--pal";
  for(u32 amp : range(32)) {
    apu.pulseDAC[amp] = amp == 0 ? 0 : 32768.0 * 95.88 / (8128.0 / amp + 100.0);
  }
  for(u32 dmcAmp : range(128)) {
    for(u32 triangleAmp : range(16)) {
      for(u32 noiseAmp : range(16)) {
        if(dmcAmp == 0 && triangleAmp == 0 && noiseAmp == 0) {
          apu.dmcTriangleNoiseDAC[dmcAmp][triangleAmp][noiseAmp] = 0;
        } else {
          apu.dmcTriangleNoiseDAC[dmcAmp][triangleAmp][noiseAmp]
          = 32768.0 * 159.79 / (100.0 + 1.0 / (triangleAmp / 8227.0 + noiseAmp / 12241.0 + dmcAmp / 22638.0));
        }
      }
    }
  }
  apu.pulse1.power(false);
  apu.pulse2.power(false);
  apu.triangle.power(false);
  apu.noise.power(false);
  apu.dmc.power(false);
  apu.frame.power(false);
  apu.setIRQ();
  char line[128];
  while(fgets(line, sizeof line, stdin)) {
    unsigned long long t;
    char kind[8];
    unsigned a = 0, v = 0;
    if(sscanf(line, "%llu %7s %x %x", &t, kind, &a, &v) < 2) continue;
    until(t);
    if(kind[0] == 'w') apu.writeIO(a, v);
    else if(kind[0] == 'r') {
      cpu.io.openBus = 0x20;
      u8 data = apu.readIO(0x4015);
      printf("R %u %u\n", (u32)data, (u32)cpu.io.apuLine);
    } else if(kind[0] == 'd') {
      if(cpu.io.dmcDMAPending) printf("D %u\n", dma());
      else printf("D 0\n");
    }
  }
  return 0;
}
