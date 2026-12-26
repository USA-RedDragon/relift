/**
 * SPDX-License-Identifier: MIT
 * Part of relift's checker (check/oracle/ares). Stands in for ares' fc/fc.hpp so that
 * fc/ppu/ppu.cpp builds alone: the CPU, system, cartridge and scheduler members the PPU
 * touches. The PPU's per-scanline coroutine runs on a ucontext the stepper drives.
 */
#pragma once
#include <ares/ares.hpp>
#include <functional>
#include <memory>

namespace ares::Famicom {
  struct Region {
    static inline auto NTSCJ() -> bool { return false; }
    static inline auto NTSCU() -> bool { return false; }
    static inline auto PAL() -> bool { return false; }
    static inline auto Dendy() -> bool { return false; }
  };

  auto ppuYield() -> void;

  struct Thread {
    auto create(double, std::function<void ()>) -> void;
    auto step(u32) -> void {}
    template<typename T> auto synchronize(T&) -> void;
    auto serialize(serializer&) -> void {}
  };

  struct System {
    enum class Model : u32 { Famicom, VsUniSystem };
    enum class Region : u32 { NTSCJ, NTSCU, PAL, Dendy };
    Model modelValue = Model::Famicom;
    Region regionValue = Region::NTSCU;
    auto model() const -> Model { return modelValue; }
    auto region() const -> Region { return regionValue; }
    auto frequency() const -> f64 { return 21477272.0; }
  };
  extern System system;

  struct Scheduler {
    auto exit(Event) -> void;
  };
  extern Scheduler scheduler;

  struct CPU {
    struct IO {
      n8 openBus;
    } io;
    n1 nmi;
    auto nmiLine(bool line) -> void { nmi = line; }
  };
  extern CPU cpu;

  struct PakFile {
    auto size() const -> u32 { return 0; }
    auto read(u8*, u32) -> void {}
  };
  struct Pak {
    auto read(string) -> std::shared_ptr<PakFile> { return {}; }
    auto attribute(string) -> string { return {}; }
  };

  struct Cartridge {
    std::shared_ptr<Pak> pak;
    auto readCHR(n32 address, n8 data = 0x00) -> n8;
    auto writeCHR(n32 address, n8 data) -> void;
    auto ppuAddressBus(n14 address) -> void;
    auto scanline(n32) -> void {}
  };
  extern Cartridge cartridge;

  struct OracleHooks {
    std::function<void (u32)> ppuLine;
    std::function<void ()> frameReady;
  };
  extern OracleHooks oracleHooks;

  #include <fc/ppu/ppu.hpp>

  template<typename T> auto Thread::synchronize(T&) -> void { ppuYield(); }
}
