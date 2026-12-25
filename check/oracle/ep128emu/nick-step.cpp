/// SPDX-License-Identifier: GPL-2.0-or-later
///
/// Part of relift's oracle tooling, GPL-2.0-or-later because it links
/// ep128emu (Istvan Varga, GPL-2.0-or-later), whose src/nick.cpp and
/// src/memory.cpp it builds unmodified. Nothing in relift links this
/// program; it runs as a separate process and only its printed output is
/// compared.
///
/// Reads the ep-step script format (check/oracle/mame/ep/ep-step.cpp) and
/// runs ep128emu's NICK on it with the video RAM in segments FC-FF: 57
/// slots a scanline, slot k of the run at T-state ceil(k * 256 / 57);
/// port 80-83 writes at T-state t come after every slot that starts at or
/// before t. Prints "pal INDEX RRGGBB" for ep128emu's colour of each colour
/// byte (convertPixelToRGB scaled to 0-255 and rounded) and "line N - HEX"
/// for each scanline: the 736 colour bytes of slots 8-53 (ep128emu's line
/// buffer holds slots 7-54).
#include "ep128emu.hpp"
#include "memory.hpp"
#include "nick.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

class StepNick : public Ep128::Nick {
 public:
  explicit StepNick(Ep128::Memory &m) : Ep128::Nick(m) {}
  long n = 0;
 protected:
  void drawLine(const uint8_t *buf, size_t nBytes) override
  {
    std::vector<uint8_t> px;
    size_t i = 0;
    while (i < nBytes && px.size() < 48 * 16) {
      uint8_t k = buf[i++];
      const uint8_t *d = buf + i;
      switch (k) {
      case 0x01:
        px.insert(px.end(), 16, d[0]);
        break;
      case 0x02:
        px.insert(px.end(), 8, d[0]);
        px.insert(px.end(), 8, d[1]);
        break;
      case 0x03:
        for (int b = 7; b >= 0; b--)
          px.insert(px.end(), 2, d[(d[2] >> b) & 1]);
        break;
      case 0x04:
        for (int c = 0; c < 4; c++)
          px.insert(px.end(), 4, d[c]);
        break;
      case 0x06:
        for (int h = 0; h < 2; h++)
          for (int b = 7; b >= 0; b--)
            px.push_back(d[h * 3 + ((d[h * 3 + 2] >> b) & 1)]);
        break;
      case 0x08:
        for (int c = 0; c < 8; c++)
          px.insert(px.end(), 2, d[c]);
        break;
      default:
        std::fprintf(stderr, "nick-step: group type %02x\n", k);
        std::exit(2);
      }
      i += k;
    }
    px.resize(48 * 16, 0);
    std::printf("line %ld - ", n++);
    for (size_t x = 16; x < 16 + 736; x++)
      std::printf("%02x", px[x]);
    std::printf("\n");
  }
};

int main()
{
  Ep128::Memory mem;
  std::vector<uint8_t> vram(0x10000, 0);
  std::vector<std::string> script;
  std::string ln;
  while (std::getline(std::cin, ln)) {
    std::string::size_type h = ln.find('#');
    if (h != std::string::npos)
      ln.erase(h);
    std::istringstream is(ln);
    std::string op;
    if (!(is >> op))
      continue;
    if (op == "v") {
      std::string a, b;
      is >> a;
      unsigned addr = std::stoul(a, nullptr, 16);
      while (is >> b)
        vram[(addr++) & 0xFFFF] = uint8_t(std::stoul(b, nullptr, 16));
    }
    else {
      script.push_back(ln);
    }
  }
  mem.loadSegment(0xFC, false, vram.data(), vram.size());
  StepNick nick(mem);
  nick.writePort(0, 0);
  nick.writePort(1, 0);
  nick.writePort(2, 0);
  nick.writePort(3, 0xF0);
  for (int i = 0; i < 256; i++) {
    float r, g, b;
    Ep128::Nick::convertPixelToRGB(uint8_t(i), r, g, b);
    std::printf("pal %02x %02x%02x%02x\n", i, int(std::lround(r * 255.0f)), int(std::lround(g * 255.0f)),
                int(std::lround(b * 255.0f)));
  }
  long long slot = 0;
  auto slot_t = [](long long k) { return (k * 256 + 56) / 57; };
  for (const std::string &s : script) {
    std::istringstream is(s);
    std::string op;
    long long t;
    is >> op >> t;
    while (slot_t(slot) <= t) {
      nick.runOneSlot();
      slot++;
    }
    if (op == "o") {
      std::string p, v;
      is >> p >> v;
      unsigned port = std::stoul(p, nullptr, 16) & 0xFF;
      if (port >= 0x80 && port <= 0x83)
        nick.writePort(uint16_t(port & 3), uint8_t(std::stoul(v, nullptr, 16)));
    }
    else if (op == "e") {
      break;
    }
  }
  return 0;
}
