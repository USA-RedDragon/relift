/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). Stands in for ares' fc/fc.hpp so that
 * fc/apu/apu.cpp builds alone: the few CPU, system and scheduler members the APU touches.
 */
#pragma once
#include <ares/ares.hpp>

namespace ares::Famicom {
  extern bool palRegion;
  struct Region {
    static inline auto PAL() -> bool { return palRegion; }
  };

  struct Thread {
    template<typename... P> auto create(P&&...) -> void {}
    template<typename... P> auto step(P&&...) -> void {}
    template<typename... P> auto synchronize(P&&...) -> void {}
    auto serialize(serializer&) -> void {}
  };

  struct System {
    auto frequency() const -> f64 { return 21477272.0; }
    auto cpuDivider() const -> u8 { return 12; }
  };
  extern System system;

  struct CPU {
    struct IO {
      n8 openBus;
      n1 apuLine;
      n1 dmcDMAPending;
      n1 dmcDummyRead;
    } io;
    auto apuLine(bool line) -> void { io.apuLine = line; }
    auto dmcDMAPending() -> void { io.dmcDMAPending = 1; io.dmcDummyRead = 0; }
  };
  extern CPU cpu;

  #include <fc/apu/apu.hpp>
}
