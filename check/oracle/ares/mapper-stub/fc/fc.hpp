/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). Stands in for ares' fc/fc.hpp so that
 * fc/cartridge/board/hvc-*.cpp build alone: the thread, CPU, PPU and cartridge members
 * the boards touch. The stepper drives Board::Interface::main once per CPU cycle.
 */
#pragma once
#include <ares/ares.hpp>
#include <functional>
#include <memory>

namespace ares::Famicom {
  struct Thread {
    auto step(u32) -> void {}
    template<typename T> auto synchronize(T&) -> void {}
  };

  struct System {
    auto cpuDivider() const -> u32 { return 12; }
  };
  extern System system;

  struct CPU {
    n1 irq;
    auto irqLine(bool line) -> void { irq = line; }
  };
  extern CPU cpu;

  struct PPU {
    u32 lastCIRAM = 0;
    auto readCIRAM(n11 address) -> n8 { lastCIRAM = address; return 0; }
    auto writeCIRAM(n11 address, n8) -> void { lastCIRAM = address; }
  };
  extern PPU ppu;

  struct Cartridge : Thread {
    auto rate() const -> u32 { return system.cpuDivider(); }
  };
  extern Cartridge cartridge;

  #include <fc/cartridge/board/board.hpp>
}
