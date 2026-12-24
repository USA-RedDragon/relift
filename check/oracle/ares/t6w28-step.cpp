/**
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * t6w28-step: drives ares' T6W28 and the mix of ngp/psg/psg.cpp (PSG or DAC output) from a
 * script and prints every sample. Usage: t6w28-step < script
 * Script: one event per line, "<clock> l <byte>" (left port), "<clock> r <byte>" (right port),
 * "<clock> a <byte>" (left DAC), "<clock> b <byte>" (right DAC), "<clock> s <byte>" (the I/O 0xB8
 * select: 0x55 PSG, 0xAA DAC) or "<clock> end"; clocks are system clocks (6.144 MHz) and do
 * not decrease. A sample is made every 32 clocks; sample k is complete at clock 32k and an
 * event at clock t is applied after every sample complete by t. Output per sample: the eight
 * n4 attenuations ares' clock() returns (15 in DAC mode), then the left and right stream
 * frames as hexadecimal floats.
 */
#include <ares/ares.hpp>
#include <cmath>
#include <component/audio/t6w28/t6w28.hpp>

using namespace ares;

struct Chip : T6W28 {
  f64 volume[16];
  bool psg = false;
  n8 dacLeft;
  n8 dacRight;
  uint64_t samples = 0;

  Chip() {
    T6W28::power();
    for(u32 level : range(15)) volume[level] = pow(2, level * -2.0 / 6.0);
    volume[15] = 0;
  }

  auto writePitch(u32) -> void override {}

  void sample() {
    f64 left = 0.0, right = 0.0;
    n4 att[8] = {15, 15, 15, 15, 15, 15, 15, 15};
    if(psg) {
      auto channels = T6W28::clock();
      for(u32 i : range(8)) att[i] = channels[i];
      left += volume[channels[0]];
      left += volume[channels[1]];
      left += volume[channels[2]];
      left += volume[channels[3]];
      left /= 4.0;
      right += volume[channels[4]];
      right += volume[channels[5]];
      right += volume[channels[6]];
      right += volume[channels[7]];
      right /= 4.0;
    } else {
      left += dacLeft / 255.0;
      right += dacRight / 255.0;
    }
    for(u32 i : range(8)) printf("%u ", (u32)att[i]);
    printf("%a %a\n", (double)left, (double)right);
    samples++;
  }

  void until(uint64_t t) { while((samples + 1) * 32 <= t) sample(); }
};

int main() {
  Chip chip;
  char line[128];
  while(fgets(line, sizeof line, stdin)) {
    unsigned long long t;
    char kind[8];
    unsigned v = 0;
    if(sscanf(line, "%llu %7s %u", &t, kind, &v) < 2) continue;
    chip.until(t);
    switch(kind[0]) {
    case 'l': chip.writeLeft(v); break;
    case 'r': chip.writeRight(v); break;
    case 'a': chip.dacLeft = v; break;
    case 'b': chip.dacRight = v; break;
    case 's':
      if(v == 0x55) chip.psg = true;
      if(v == 0xaa) chip.psg = false;
      break;
    }
  }
  return 0;
}
