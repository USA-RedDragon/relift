#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace orc {

struct Opt {
  std::string rom, id, outDir, input, system = "auto", board, fdsBios;
  uint64_t frames = 600, shot = 0, randFrom = UINT64_MAX;
  uint32_t seed = 1, randBlock = 6;
  bool quiet = false;
  uint64_t rawFrom = UINT64_MAX, rawTo = 0;
};
extern Opt opt;
extern uint64_t g_frame;
extern std::vector<uint8_t> g_rom;
extern uint32_t g_romSize;

enum Space { ROM = 0, RAM = 1, SRAM = 2, BIOS = 3, FDSRAM = 4, UNK = 5, OPEN = 6, DISK = 7 };

void recExec(uint32_t pc, int space, int64_t off, const uint8_t bytes[4]);
void recStore(int space, uint32_t off, uint32_t pc, int64_t romSrc);
void recMapper(uint32_t pc, uint32_t reg, uint32_t val, const std::string& desc);
void recIrq(const char* kind, uint32_t line, uint32_t vector, uint32_t pc);
void recAudio(const double* samples, unsigned channels);
void recRawFrame(const uint16_t* px, uint32_t w, uint32_t h);
void recInput(uint32_t mask);
void recState(const std::string& row);
bool buttonHeld(const std::string& name);
void setRandomButtons(std::vector<std::string> names);
bool loadFile(const std::string& path, std::vector<uint8_t>& out);
std::string fileSha256(const std::string& path);
std::string traceDir();
void onVideo(const uint32_t* data, uint32_t pitch, uint32_t w, uint32_t h);
void awaitVideo(uint64_t calls);

struct Sys {
  virtual ~Sys() {}
  virtual bool boot() = 0;
  virtual void runFrame() = 0;
  virtual const char* name() = 0;
  virtual std::string describe() = 0;
};
Sys* makeFC();

inline uint32_t mirrorAddr(uint32_t addr, uint32_t size) {
  if(!size) return 0;
  uint32_t base = 0, mask = 1u << 31;
  while(addr >= size) {
    while(!(addr & mask)) mask >>= 1;
    addr -= mask;
    if(size > mask) { size -= mask; base += mask; }
    mask >>= 1;
  }
  return base + addr;
}

}
