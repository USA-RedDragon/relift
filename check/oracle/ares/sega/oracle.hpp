// SPDX-License-Identifier: MIT
// sega-oracle: a headless ares (ISC) Master System, Game Gear, SG-1000,
// ColecoVision and MSX1 that runs a cartridge for a number of frames and writes trace files. The
// ares sources it is built with are ISC; this file is MIT. See README.md.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace orc {

/** The command line. */
struct Opt {
  std::string rom, id, outDir, input, system = "auto", mapper = "auto";
  uint64_t frames = 600, shot = 0, randFrom = UINT64_MAX;
  uint32_t seed = 1, randBlock = 6;
  bool quiet = false;
  uint64_t rawFrom = UINT64_MAX, rawTo = 0;
  bool cartRam = true;
  bool bios = false;
  std::string biosFile;
  /** The directory of the 32X firmware: vector.rom, sh2.boot.mrom, sh2.boot.srom. */
  std::string fwDir;
  /** Mega Drive: write vdp.tsv, every VDP port access and the picture CRC of each frame (--vdp-log). */
  bool vdpLog = false;
  /** Mega Drive: write ym.tsv (YM2612 port writes and restarts by sample index) and ym.pcm (every sample, int16 left and right) (--ym-log). */
  bool ymLog = false;
};
extern Opt opt;
/** The index of the frame being run. */
extern uint64_t g_frame;
/** The image in file order, padded with 16 zero bytes past g_romSize. */
extern std::vector<uint8_t> g_rom;
extern uint32_t g_romSize;

/** Where the bytes of an executed instruction came from. */
enum Space { ROM = 0, RAM = 1, SRAM = 2, BIOS = 3, Z80RAM = 4, UNK = 5, OPEN = 6, SDRAM = 7 };

/** The processors a trace row can name. */
enum Cpu { Z80 = 0, M68K = 1, SH2M = 2, SH2S = 3 };

void recExec(uint32_t pc, int space, int64_t off, const uint8_t bytes[4]);
void recMapper(uint32_t pc, uint32_t reg, uint32_t val, const std::string& desc);
void recIrq(const char* kind, uint32_t line, uint32_t vector, uint32_t pc);
void recStore(uint32_t off, uint32_t pc, int64_t romSrc);

/** The same records for a system with several processors. */
void recExec(int cpu, uint32_t pc, int space, int64_t off, const uint8_t bytes[4]);
void recIrq(int cpu, const char* kind, uint32_t line, uint32_t vector, uint32_t pc);
/** A store of one byte into RAM, Z80 RAM or SDRAM by the processor at pc; romSrc is the ROM offset the value was copied from, or -1. */
void recStore(int space, uint32_t off, int cpu, uint32_t pc, int64_t romSrc);
/** A byte the 68000 wrote into the Z80's RAM. */
void recZ80Load(uint32_t m68kPc, uint32_t z80addr, uint32_t value);
/** A VDP DMA: the type is load, fill or copy, the destination vram, cram, vsram or other. */
void recDma(uint32_t line, const char* type, uint32_t src, int64_t srcRom, const char* dstKind, uint32_t dst, uint32_t len, uint32_t incr);
/** The Z80 given the bus back or released from reset: its 8 KiB of RAM is dumped when the content is new. */
void recZ80Release(const char* kind, uint32_t m68kPc, const uint8_t* ram8k);
/** One output sample of one stream; hashed per frame into audio.tsv. */
void recAudio(const double* samples, unsigned channels);

/** Whether the input script holds the named button in the current frame. */
bool buttonHeld(const std::string& name);
void setRandomButtons(std::vector<std::string> names);

void recRawFrame(const uint16_t* px, uint32_t w, uint32_t h);
void recInput(uint32_t mask);
/** One input.tsv row after the frame number, tab separated columns as text. */
void recInputRow(const std::string& cols);
bool loadFile(const std::string& path, std::vector<uint8_t>& out);
std::string fileSha256(const std::string& path);
void recState(const std::string& row);
std::string traceDir();
void onVideo(const uint32_t* data, uint32_t pitch, uint32_t w, uint32_t h);
/** Blocks until the video thread has delivered the given number of pictures in all, so each one is attributed to its own frame. */
void awaitVideo(uint64_t calls);

struct Sys {
  virtual ~Sys() {}
  virtual bool boot() = 0;
  virtual void runFrame() = 0;
  virtual const char* name() = 0;
  /** A JSON object for meta.json. */
  virtual std::string describe() = 0;
};
Sys* makeMS(bool gg);
Sys* makeSG();
Sys* makeCV();
Sys* makeMSX();
Sys* makeMD(bool x32);

/** nall's mirror(): the offset an address past the end of a ROM of any size reads. */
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

/**
 * The CPU T-state of the start of VDP line `line` of frame k, rounded up, as
 * relift's runtime maps VDP to CPU time (CPU 3579545 Hz, VDP 10738636 Hz, 684
 * VDP clocks a line), so both sides hash RAM at the same instant.
 */
inline uint64_t edgeCycle(uint64_t k, uint64_t lines, uint64_t line) {
  const unsigned __int128 second = 0x7FFFFFFFFFFFFFFFull;
  const unsigned __int128 cpuStep = second / 3579545u, vdpStep = second / 10738636u;
  unsigned __int128 p = (unsigned __int128)(k * lines + line) * 684u;
  return (uint64_t)((p * vdpStep + cpuStep - 1) / cpuStep);
}

}  // namespace orc
