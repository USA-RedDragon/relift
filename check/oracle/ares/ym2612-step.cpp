/// SPDX-License-Identifier: MIT
/// Part of relift's checker (check/oracle/ares). The ares sources it is built
/// with are ISC; this file is MIT and the two never share a binary with relift.
/// ym2612-step: drives ares' YM2612 as md/opn2/opn2.cpp and md/apu/bus.cpp do
/// from a script and prints every sample. Usage: ym2612-step < script
/// Script: one event per line, "<n> w <port> <byte>" (port 0-3 as the Z80 sees
/// $4000-$4003) or "<n> end"; n is the number of samples made before the event
/// and does not decrease. Output per sample: "left right" as decimal integers.
#include <ares/ares.hpp>
#include <component/audio/ym2612/ym2612.hpp>

using namespace ares;

struct Chip : YM2612 {
  uint64_t samples = 0;
  Chip() { YM2612::power(); }
  void until(uint64_t n) {
    while(samples < n) {
      auto s = YM2612::clock();
      printf("%d %d\n", (int)s[0], (int)s[1]);
      samples++;
    }
  }
  void port(unsigned p, unsigned v) {
    switch(p & 3) {
    case 0: writeAddress(0 << 8 | v); break;
    case 1: writeData(v); break;
    case 2: writeAddress(1 << 8 | v); break;
    case 3: writeData(v); break;
    }
  }
};

int main() {
  Chip chip;
  char line[128];
  while(fgets(line, sizeof line, stdin)) {
    unsigned long long n;
    char kind[8];
    unsigned p = 0, v = 0;
    if(sscanf(line, "%llu %7s %u %u", &n, kind, &p, &v) < 2) continue;
    chip.until(n);
    if(kind[0] == 'w') chip.port(p, v);
  }
  return 0;
}
