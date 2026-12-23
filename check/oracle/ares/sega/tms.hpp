/**
 * SPDX-License-Identifier: MIT
 * What the ColecoVision and MSX drivers share: the ares platform with a
 * button table, the instruction log and the picture and state helpers.
 */
#pragma once
#include <ares/ares.hpp>
#include <cstring>
#include <unordered_map>
#include "oracle.hpp"

namespace orc {

/** One scripted button: the names that hold it and its bit in input.tsv. */
struct Btn { std::vector<std::string> names; unsigned bit; };

struct TmsPlatform : ares::Platform {
  const char *sysName = "", *cartName = "";
  std::shared_ptr<vfs::directory> cartPak, sysPak = std::make_shared<vfs::directory>();
  std::unordered_map<const void*, Btn> btns;
  auto pak(ares::Node::Object node) -> std::shared_ptr<vfs::directory> override {
    if(node->name() == sysName) return sysPak;
    return cartPak;
  }
  auto video(ares::Node::Video::Screen, const u32* data, u32 pitch, u32 width, u32 height) -> void override {
    onVideo(data, pitch, width, height);
  }
  auto audio(ares::Node::Audio::Stream stream) -> void override {
    f64 samples[2];
    while(stream->pending()) stream->read(samples);
  }
  auto input(ares::Node::Input::Input node) -> void override {
    if(auto button = std::dynamic_pointer_cast<ares::Core::Input::Button>(node)) {
      auto it = btns.find(node.get());
      bool v = false;
      if(it != btns.end()) for(auto& n : it->second.names) v = v || buttonHeld(n);
      button->setValue(v);
    }
  }
  /** The mask of the mapped buttons that the script holds in this frame. */
  uint64_t mask() const {
    uint64_t m = 0;
    for(auto& kv : btns) {
      if(kv.second.bit >= 32 && kv.second.bit < 63) continue;
      for(auto& n : kv.second.names) if(buttonHeld(n)) { m |= 1ull << kv.second.bit; break; }
    }
    return m;
  }
};

/** The name of the port a button's device is plugged into, or "". */
inline std::string portOf(ares::Node::Object n) {
  auto dev = n->parent().lock();
  auto port = dev ? dev->parent().lock() : nullptr;
  return port ? std::string((const char*)port->name()) : std::string();
}

struct Ilog {
  FILE* f = nullptr;
  uint64_t left = 0;
  void open() {
    if(const char* n = getenv("ORACLE_ILOG")) {
      left = strtoull(n, nullptr, 0);
      f = fopen((traceDir() + "/insn.tsv").c_str(), "w");
    }
  }
  bool on() const { return left && f; }
  template<class Cpu> void insn(Cpu& c, unsigned pc) {
    if(!on()) return;
    left--;
    fprintf(f, "I\t%llu\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%04x\t%02x\n", ares::oracleHooks.msCycles, pc, (unsigned)c.af.word,
            (unsigned)c.bc.word, (unsigned)c.de.word, (unsigned)c.hl.word, (unsigned)c.ix.word, (unsigned)c.iy.word, (unsigned)c.SP,
            (unsigned)c.ir.byte.lo);
  }
  void port(bool out, unsigned port, unsigned data) {
    if(on()) fprintf(f, "%c\t%llu\t%02x\t%02x\n", out ? 'O' : 'N', ares::oracleHooks.msCycles, port & 0xff, data & 0xff);
  }
  void irq(const char* kind, unsigned pc) {
    if(on()) fprintf(f, "Q\t%llu\t%s\t%04x\n", ares::oracleHooks.msCycles, kind, pc);
  }
  void flush() { if(f) fflush(f); }
};

inline uint32_t fnv(uint32_t h, uint8_t b) { return (h ^ b) * 16777619u; }

/** The 256x192 picture of a TMS9918 screen buffer as palette indices. */
inline std::vector<uint16_t> tmsRaw(const std::vector<u32>& px) {
  std::vector<uint16_t> raw(256 * 192);
  for(uint32_t y = 0; y < 192; y++)
    for(uint32_t x = 0; x < 256; x++) raw[y * 256 + x] = (uint16_t)px[(y + 27) % 243 * 284 + (x + 13) % 284];
  return raw;
}

inline std::string hexOf(const uint8_t* b) {
  char h[16];
  snprintf(h, sizeof h, "%02x%02x%02x%02x", b[0], b[1], b[2], b[3]);
  return h;
}

}
