/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * ay-step: drives ares' AY-3-8910 and the MSX mix of msx/psg/psg.cpp from a script and prints
 * every sample. Usage: ay-step < script
 * Script: one event per line, "<clock> a <byte>" (register select), "<clock> w <byte>" (write
 * the selected register), "<clock> r" (read it; prints "r <value>"), "<clock> i <port> <byte>"
 * (sets the value a read of port 0 or 1 returns) or "<clock> end"; clocks are CPU clocks and do
 * not decrease. A sample is made every 16 clocks; sample k is complete at clock 16k and an event
 * at clock t is applied after every sample complete by t. A write to register 14 or 15 prints
 * "p <port> <value>". Output per sample: "l0 l1 l2 mono" (the three n4 levels ares' clock()
 * returns, then the mix as a hexadecimal float).
 */
#include <ares/ares.hpp>
#include <cmath>
#include <component/audio/ay38910/ay38910.hpp>

using namespace ares;

struct Chip : AY38910 {
  f64 volume[16];
  u8 input[2] = {0xff, 0xff};
  uint64_t samples = 0;

  Chip() {
    AY38910::power();
    for(u32 level : range(16)) volume[level] = 1.0 / pow(2, 1.0 / 2 * (15 - level));
  }

  auto readIO(n1 port) -> n8 override { return input[port]; }
  auto writeIO(n1 port, n8 data) -> void override { printf("p %u %u\n", (u32)port, (u32)data); }

  void sample() {
    auto channels = AY38910::clock();
    f64 output = 0.0;
    output += volume[channels[0]];
    output += volume[channels[1]];
    output += volume[channels[2]];
    printf("%u %u %u %a\n", (u32)channels[0], (u32)channels[1], (u32)channels[2], (double)(output / 3.0));
    samples++;
  }

  void until(uint64_t t) { while((samples + 1) * 16 <= t) sample(); }
};

int main() {
  Chip chip;
  char line[128];
  while(fgets(line, sizeof line, stdin)) {
    unsigned long long t;
    char kind[8];
    unsigned v = 0, w = 0;
    if(sscanf(line, "%llu %7s %u %u", &t, kind, &v, &w) < 2) continue;
    chip.until(t);
    if(kind[0] == 'a') chip.select(v);
    else if(kind[0] == 'w') chip.write(v);
    else if(kind[0] == 'r') printf("r %u\n", (u32)chip.read());
    else if(kind[0] == 'i') chip.input[v & 1] = w;
  }
  return 0;
}
