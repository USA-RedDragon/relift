/**
 * Part of relift's checker (check/oracle/ares). The ares sources it is built
 * with are ISC; this file is MIT and the two never share a binary with relift.
 * kge-step: runs ares' K1GE/K2GE (ngp/kge: memory, window, plane, sprite, dac) from a script
 * and prints what the chip does. Usage: kge-step [--k1] < script
 * Script: one event per line, "<clock> w <address> <byte> <priv>" (CPU address 0x8000-0xBFFF in
 * hexadecimal, byte in hexadecimal, priv 0 or 1), "<clock> r <address>" or "<clock> end"; clocks
 * are system clocks (6.144 MHz) from power on and do not decrease. The raster loop is KGE::main
 * of ares with its clock made explicit: pixel x of line y renders at the line's first clock + 3x.
 * An event at clock t is applied after every chip action before t and before the chip's action at t,
 * as the CPU thread of the whole system runs ahead of the video thread at equal clocks. Output:
 * "r <clock> <address> <byte>" for a read, "line <clock> <ti0|int4> <level>" for each assignment
 * to an interrupt line, "frame <clock>" followed by 152 lines of 160 hexadecimal values at each
 * frame boundary, and "end <clock>".
 */
#include <ares/ares.hpp>

namespace ares::NeoGeoPocket {
struct Model {
  inline static bool color = true;
  inline static auto NeoGeoPocket() -> bool { return !color; }
  inline static auto NeoGeoPocketColor() -> bool { return color; }
};
struct CPUShim {
  bool priv = true;
  auto privilegedMode() const -> bool { return priv; }
};
CPUShim cpu;
#include <ares/inline.hpp>
Scheduler scheduler;
#include <ngp/kge/kge.hpp>
}

extern "C" void co_delete(cothread_t) {}

namespace ares::NeoGeoPocket {
KGE kge;
#include <ngp/kge/memory.cpp>
#include <ngp/kge/window.cpp>
#include <ngp/kge/plane.cpp>
#include <ngp/kge/sprite.cpp>
#include <ngp/kge/dac.cpp>
}

using namespace ares;
using namespace ares::NeoGeoPocket;

struct ScriptEvent {
  uint64_t t;
  char kind;
  unsigned address;
  unsigned data;
  unsigned priv;
};

static std::vector<ScriptEvent> events;
static size_t cursor = 0;
static uint64_t clk = 0;
static uint64_t endTime = 0;
static u32 pixels[160 * 152];

static void applyUntil(uint64_t limit, bool inclusive) {
  while(cursor < events.size() && (inclusive ? events[cursor].t <= limit : events[cursor].t < limit)) {
    ScriptEvent& e = events[cursor++];
    if(e.kind == 'w') {
      cpu.priv = e.priv;
      kge.write(e.address, e.data);
    } else if(e.kind == 'r') {
      printf("r %llu %04x %02x\n", (unsigned long long)e.t, e.address, (unsigned)kge.read(e.address));
    }
  }
}

static bool act() {
  if(clk >= endTime) return false;
  applyUntil(clk, true);
  return true;
}

static void line(const char* name, unsigned level) {
  printf("line %llu %s %u\n", (unsigned long long)clk, name, level);
}

static bool runLine() {
  auto& io = kge.io;
  if(io.vcounter < 152) {
    n8 y = io.vcounter;
    kge.dac.output = pixels + y * 160;
    if(!act()) return false;
    kge.sprite.begin(y);
    for(n8 x : range(160)) {
      if(!act()) return false;
      kge.dac.run(x, y);
      io.hcounter += 3;
      clk += 3;
    }
    if(!act()) return false;
    if(io.vcounter <= 150) {
      io.hblankActive = 1;
      line("ti0", !io.hblankEnableIRQ);
    }
  }

  clk += 515 - io.hcounter;
  if(!act()) return false;
  io.hcounter = 0;
  io.hblankActive = 0;
  line("ti0", 1);

  io.vcounter++;
  if(io.vcounter == 152) {
    io.vblankActive = 1;
    line("int4", !io.vblankEnableIRQ);
    printf("frame %llu\n", (unsigned long long)clk);
    for(u32 y : range(152)) {
      for(u32 x : range(160)) printf("%03x", (unsigned)pixels[y * 160 + x]);
      printf("\n");
    }
  }
  if(io.vcounter == io.vlines) {
    io.hblankActive = 1;
    line("ti0", !io.hblankEnableIRQ);
  }
  if(io.vcounter > io.vlines) {
    io.vcounter = 0;
    io.vblankActive = 0;
    io.characterOver = 0;
    line("int4", 1);
  }
  return true;
}

int main(int argc, char** argv) {
  Model::color = !(argc > 1 && std::string(argv[1]) == "--k1");
  char text[160];
  while(fgets(text, sizeof text, stdin)) {
    unsigned long long t;
    char kind[8];
    unsigned a = 0, d = 0, p = 1;
    if(sscanf(text, "%llu %7s %x %x %u", &t, kind, &a, &d, &p) < 2) continue;
    if(kind[0] == 'e') endTime = t;
    else events.push_back({t, kind[0], a, d, p});
  }
  kge.sprite.power();
  kge.window.power();
  kge.plane1.power();
  kge.plane2.power();
  kge.dac.power();
  for(auto& attribute : kge.attributes) attribute = {};
  for(auto& character : kge.characters) for(auto& y : character) for(auto& x : y) x = 0;
  kge.background = {};
  kge.led = {};
  kge.io = {};
  while(runLine()) {}
  applyUntil(endTime, true);
  printf("end %llu\n", (unsigned long long)endTime);
  return 0;
}
