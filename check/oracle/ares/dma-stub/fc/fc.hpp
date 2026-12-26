/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). Stands in for ares' fc/fc.hpp so that
 * fc/apu/apu.cpp and fc/cpu/timing.cpp (the DMA) build alone: the CPU, system and scheduler members they touch.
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
    struct Debugger {
      auto interrupt(string_view) -> void {}
    } debugger;
    struct Flags {
      bool i = 0;
    } P;
    struct Hooks {
      std::function<void(n16, n8)> cpuWrite;
    } oracleHooks;
    struct IO {
      n1 interruptPending;
      n1 resetPending;
      n1 nmiPending;
      n1 nmiLine;
      n1 irqLine;
      n1 apuLine;
      n1 oddCycle;
      n1 dmcDMAPending;
      n1 dmcDummyRead;
      n1 oamDMAPending;
      n8 oamDMAPage;
      n8 openBus;
      n1 rwLine;
    } io;
    auto rate() const -> u32 { return 12; }
    auto readBus(n16 address) -> n8;
    auto writeBus(n16 address, n8 data) -> void;
    auto step(u32 clocks) -> void;
    auto read(n16 address) -> n8;
    auto write(n16 address, n8 data) -> void;
    auto lastCycle() -> void;
    auto cancelNmi() -> void;
    auto delayIrq() -> void;
    auto irqPending() -> bool;
    auto nmi(n16& vector) -> void;
    auto dmcDMAPending() -> void;
    auto dma(n16 address) -> void;
    auto nmiLine(bool) -> void;
    auto irqLine(bool) -> void;
    auto apuLine(bool) -> void;
  };
  extern CPU cpu;

  #include <fc/apu/apu.hpp>
}
