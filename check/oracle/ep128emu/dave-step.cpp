/// SPDX-License-Identifier: GPL-2.0-or-later
///
/// Part of relift's oracle tooling, GPL-2.0-or-later because it links
/// ep128emu (Istvan Varga, GPL-2.0-or-later), whose src/dave.cpp it builds
/// unmodified. Nothing in relift links this program; it runs as a separate
/// process and only its printed output is compared.
///
/// Reads the ep-step script format (check/oracle/mame/ep/ep-step.cpp) and
/// runs ep128emu's DAVE on it: one DAVE cycle per 16 Z80 T-states (DAVE's
/// 250 kHz clock; ep128emu's runOneCycle() divides its 500 kHz call rate by
/// two), port writes after the cycle at the same T-state. Prints "dac T L R"
/// when the summed left/right levels change (ep128emu's output divided back
/// to the 0-252 range of the 6-bit amplitude sums), "irq T LEVEL" when the
/// IRQ output changes, and "in T PORT VALUE" for reads. INT1 and INT2
/// are held low from the start, as in relift's Dave-only run.
#include "ep128emu.hpp"
#include "dave.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

class StepDave : public Ep128::Dave {
 public:
  int irq = 0;
 protected:
  void interruptRequest() override { irq = 1; }
  void clearInterruptRequest() override { irq = 0; }
};

int main()
{
  StepDave d;
  d.reset(true);
  d.setInt1State(0);
  d.setInt2State(0);
  std::vector<std::string> script;
  std::string ln;
  while (std::getline(std::cin, ln)) {
    std::string::size_type h = ln.find('#');
    if (h != std::string::npos)
      ln.erase(h);
    std::istringstream is(ln);
    std::string op;
    if (!(is >> op) || op == "v")
      continue;
    script.push_back(ln);
  }
  unsigned l = 0, r = 0;
  int irq = 0;
  long long now = 0;
  auto emit = [&](long long t) {
    uint32_t a = d.runOneCycle();
    d.runOneCycle();
    unsigned nl = (a >> 7) & 0x1FF, nr = a >> 23;
    if (nl != l || nr != r) {
      l = nl;
      r = nr;
      std::printf("dac %lld %u %u\n", t, l, r);
    }
  };
  auto check_irq = [&](long long t) {
    if (d.irq != irq) {
      irq = d.irq;
      std::printf("irq %lld %d\n", t, irq);
    }
  };
  for (const std::string &s : script) {
    std::istringstream is(s);
    std::string op;
    long long t;
    is >> op >> t;
    while (now + 16 <= t) {
      now += 16;
      emit(now);
      check_irq(now);
    }
    if (op == "o") {
      std::string p, v;
      is >> p >> v;
      unsigned port = std::stoul(p, nullptr, 16) & 0xFF;
      unsigned val = std::stoul(v, nullptr, 16) & 0xFF;
      if (port >= 0xA0 && port <= 0xBF)
        d.writePort(uint16_t(port), uint8_t(val));
      check_irq(t);
    }
    else if (op == "i") {
      std::string p;
      is >> p;
      unsigned port = std::stoul(p, nullptr, 16) & 0xFF;
      std::printf("in %lld %02x %02x\n", t, port, d.readPort(uint16_t(port)));
    }
    else if (op == "e") {
      break;
    }
  }
  return 0;
}
