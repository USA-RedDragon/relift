// SPDX-License-Identifier: MIT
// sega-oracle: options, the input script and the trace writers. See
// README.md for the files a run writes.
#include "oracle.hpp"
#include <zlib.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>
#include <tuple>
#include <unordered_map>

namespace orc {

Opt opt;
uint64_t g_frame = 0;
std::vector<uint8_t> g_rom;
uint32_t g_romSize = 0;

namespace {

struct ExecRec {
  uint32_t count = 0, first = 0, changes = 0;
  uint8_t bytes[4] = {};
  uint8_t cpu = 0;
  uint8_t space = 0;
  uint32_t pc = 0;
  int64_t off = 0;
  int32_t wcpu = -1;
  uint32_t wpc = 0;
  int64_t src = -1;
};
std::unordered_map<uint64_t, ExecRec> g_exec;
struct Wr { uint32_t pc = 0; int8_t cpu = -1; int64_t src = -1; };
std::vector<Wr> g_wr[8];
/** Every byte form an instruction in RAM, cartridge RAM or the open bus ran with. */
struct RamForm { int cpu; int space; uint32_t pc; int64_t off; uint32_t first; };
std::map<std::tuple<int, int, uint32_t, int64_t, uint32_t>, RamForm> g_ramForms;
FILE *f_map = nullptr, *f_irq = nullptr, *f_frames = nullptr, *f_raw = nullptr, *f_input = nullptr, *f_state = nullptr;
FILE *f_audio = nullptr, *f_z80load = nullptr, *f_dma = nullptr, *f_rel = nullptr;
uint64_t n_irqRows = 0, n_mapper = 0, n_z80load = 0, n_dma = 0, n_rel = 0, n_relFiles = 0;
std::map<uint32_t, uint32_t> g_relHash;
uint32_t g_lastRelHash = 0;
uint64_t g_aHash = 1469598103934665603ull, g_aN = 0;
struct IrqAgg { uint64_t count = 0, first = 0, last = 0; };
std::map<std::string, IrqAgg> g_irqAgg;
std::string g_trace;

struct Ev { uint64_t frame, hold; std::string name; };
std::vector<Ev> g_ev;
std::vector<std::string> g_randNames;
std::string lower(std::string s) { for(auto& c : s) c = tolower((unsigned char)c); return s; }
uint64_t splitmix(uint64_t x) {
  x += 0x9e3779b97f4a7c15ull;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
  return x ^ (x >> 31);
}

void mkdirs(const std::string& p) { std::string c = "mkdir -p '" + p + "'"; if(system(c.c_str())) {} }
FILE* openOut(const std::string& name) {
  FILE* f = fopen((g_trace + "/" + name).c_str(), "wb");
  if(!f) { perror(name.c_str()); exit(2); }
  return f;
}

uint64_t key(int cpu, int space, uint32_t pc, int64_t off) {
  return (uint64_t)cpu << 59 | (uint64_t)space << 56 | (uint64_t)pc << 24 | (uint64_t)((off + 1) & 0xffffff);
}
const char* kSpace[] = {"rom", "ram", "sram", "bios", "z80ram", "unk", "open", "sdram"};
const char* kCpu[] = {"z80", "m68k", "sh2m", "sh2s"};
bool isRamSpace(int space) { return space == RAM || space == SRAM || space == OPEN || space == Z80RAM || space == SDRAM; }
uint32_t hashBytes(const uint8_t* p, size_t n) {
  uint32_t h = 2166136261u;
  for(size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
  return h;
}

void be32(std::vector<uint8_t>& o, uint32_t v) { for(int i = 3; i >= 0; i--) o.push_back(v >> (i * 8)); }
void chunk(std::vector<uint8_t>& o, const char* t, const std::vector<uint8_t>& d) {
  be32(o, d.size());
  size_t s = o.size();
  for(int i = 0; i < 4; i++) o.push_back(t[i]);
  o.insert(o.end(), d.begin(), d.end());
  be32(o, crc32(0, o.data() + s, o.size() - s));
}
bool writePng(const std::string& path, const uint32_t* px, uint32_t w, uint32_t h, size_t pitch) {
  uint32_t ow = w > 640 ? 320 : w;
  std::vector<uint8_t> raw;
  raw.reserve((size_t)(ow * 3 + 1) * h);
  for(uint32_t y = 0; y < h; y++) {
    raw.push_back(0);
    for(uint32_t x = 0; x < ow; x++) {
      uint32_t p = px[y * (pitch / 4) + (uint64_t)x * w / ow];
      raw.push_back(p >> 16); raw.push_back(p >> 8); raw.push_back(p);
    }
  }
  uLongf cl = compressBound(raw.size());
  std::vector<uint8_t> comp(cl);
  compress2(comp.data(), &cl, raw.data(), raw.size(), 6);
  comp.resize(cl);
  std::vector<uint8_t> o = {0x89, 'P', 'N', 'G', 13, 10, 26, 10}, ihdr(13, 0);
  for(int i = 0; i < 4; i++) { ihdr[i] = ow >> (24 - 8 * i); ihdr[4 + i] = h >> (24 - 8 * i); }
  ihdr[8] = 8; ihdr[9] = 2;
  chunk(o, "IHDR", ihdr); chunk(o, "IDAT", comp); chunk(o, "IEND", {});
  FILE* f = fopen(path.c_str(), "wb");
  if(!f) return false;
  fwrite(o.data(), 1, o.size(), f);
  fclose(f);
  return true;
}

void loadInput(const std::string& path) {
  FILE* f = fopen(path.c_str(), "r");
  if(!f) { fprintf(stderr, "cannot read input script %s\n", path.c_str()); exit(2); }
  char line[256];
  while(fgets(line, sizeof line, f)) {
    if(line[0] == '#' || line[0] == '\n') continue;
    unsigned long long fr = 0, hold = 4;
    char nm[64] = {};
    if(sscanf(line, "%llu %63s %llu", &fr, nm, &hold) >= 2) g_ev.push_back({fr, hold, lower(nm)});
  }
  fclose(f);
}

std::string sha256File(const std::string& path) {
  std::string c = "sha256sum '" + path + "'";
  FILE* p = popen(c.c_str(), "r");
  char b[128] = {};
  if(p) { if(fgets(b, sizeof b, p)) {} pclose(p); }
  return std::string(b).substr(0, 64);
}

uint32_t g_vcrc = 0, g_vw = 0, g_vh = 0, g_vcalls = 0;
std::atomic<uint64_t> g_videoTotal{0};
void writeFrameRow() {
  if(f_audio) fprintf(f_audio, "%llu\t%llu\t%016llx\n", (unsigned long long)g_frame, (unsigned long long)g_aN, (unsigned long long)g_aHash);
  g_aN = 0;
  g_aHash = 1469598103934665603ull;
  fprintf(f_frames, "%llu\t%08x\t%u\t%u\t%u\n", (unsigned long long)g_frame, g_vcrc, g_vw, g_vh, g_vcalls);
  g_vcalls = 0;
}

}  // namespace

bool buttonHeld(const std::string& name0) {
  std::string name = lower(name0);
  for(auto& e : g_ev) if(e.name == name && g_frame >= e.frame && g_frame < e.frame + e.hold) return true;
  if(g_frame >= opt.randFrom && !g_randNames.empty()) {
    uint64_t blk = (g_frame - opt.randFrom) / opt.randBlock;
    for(size_t i = 0; i < g_randNames.size(); i++) if(g_randNames[i] == name) {
      uint64_t r = splitmix((uint64_t)opt.seed * 0x10001ull + blk * 64 + i);
      uint32_t odds = (name == "start" || name == "pause") ? 24 : 3;
      return (r % odds) == 0;
    }
  }
  return false;
}
void setRandomButtons(std::vector<std::string> names) { for(auto& n : names) g_randNames.push_back(lower(n)); }

void recExec(int cpu, uint32_t pc, int space, int64_t off, const uint8_t b[4]) {
  if(isRamSpace(space)) {
    uint32_t w = (uint32_t)b[0] << 24 | b[1] << 16 | b[2] << 8 | b[3];
    auto k = std::make_tuple(cpu, space, pc, off, w);
    if(!g_ramForms.count(k)) g_ramForms[k] = RamForm{cpu, space, pc, off, (uint32_t)g_frame};
  }
  auto& r = g_exec[key(cpu, space, pc, off)];
  if(r.count++ == 0) {
    r.first = (uint32_t)g_frame; r.cpu = cpu; r.space = space; r.pc = pc; r.off = off; memcpy(r.bytes, b, 4);
    if(space == RAM || space == Z80RAM || space == SDRAM) {
      auto& wr = g_wr[space];
      if((uint64_t)off < wr.size()) { r.wcpu = wr[off].cpu; r.wpc = wr[off].pc; r.src = wr[off].src; }
    }
  } else if((space == RAM || space == SRAM || space == Z80RAM || space == SDRAM) && memcmp(r.bytes, b, 4)) {
    r.changes++;
    memcpy(r.bytes, b, 4);
  }
}
void recExec(uint32_t pc, int space, int64_t off, const uint8_t b[4]) { recExec(Z80, pc, space, off, b); }
void recStore(int space, uint32_t off, int cpu, uint32_t pc, int64_t romSrc) {
  auto& w = g_wr[space];
  if(w.empty()) w.resize(space == Z80RAM ? 0x2000 : space == SDRAM ? 0x40000 : 0x10000);
  if(off >= w.size()) return;
  w[off].cpu = cpu; w[off].pc = pc; w[off].src = romSrc;
}
void recStore(uint32_t off, uint32_t pc, int64_t romSrc) { recStore(RAM, off, Z80, pc, romSrc); }
void recMapper(uint32_t pc, uint32_t reg, uint32_t val, const std::string& desc) {
  if(!f_map) return;
  fprintf(f_map, "%llu\t%04x\t%04x\t%02x\t%s\n", (unsigned long long)g_frame, pc, reg, val, desc.c_str());
  n_mapper++;
}
void recIrq(int cpu, const char* kind, uint32_t line, uint32_t vec, uint32_t pc) {
  auto& a = g_irqAgg[std::string(kCpu[cpu]) + "\t" + kind];
  if(a.count++ == 0) a.first = g_frame;
  a.last = g_frame;
  if(n_irqRows < 200000) {
    fprintf(f_irq, "%llu\t%u\t%s\t%s\t%06x\t%06x\n", (unsigned long long)g_frame, line, kCpu[cpu], kind, vec, pc);
    n_irqRows++;
  }
}
void recIrq(const char* kind, uint32_t line, uint32_t vec, uint32_t pc) { recIrq(Z80, kind, line, vec, pc); }
void recZ80Load(uint32_t pc, uint32_t addr, uint32_t val) {
  if(!f_z80load) return;
  if(n_z80load < 4000000) fprintf(f_z80load, "%llu\t%06x\t%04x\t%02x\n", (unsigned long long)g_frame, pc, addr, val);
  n_z80load++;
}
void recDma(uint32_t line, const char* type, uint32_t src, int64_t srcRom, const char* dk, uint32_t dst, uint32_t len, uint32_t incr) {
  if(!f_dma) return;
  fprintf(f_dma, "%llu\t%u\t%s\t%06x\t%lld\t%s\t%05x\t%u\t%u\n", (unsigned long long)g_frame, line, type, src, (long long)srcRom, dk, dst, len, incr);
  n_dma++;
}
void recZ80Release(const char* kind, uint32_t pc, const uint8_t* ram) {
  if(!f_rel) return;
  uint32_t h = hashBytes(ram, 0x2000);
  auto it = g_relHash.find(h);
  bool isNew = it == g_relHash.end();
  uint32_t idx;
  if(isNew) {
    idx = (uint32_t)g_relHash.size();
    g_relHash[h] = idx;
    char name[64];
    snprintf(name, sizeof name, "z80ram_at_release/%04u.bin", idx);
    FILE* f = fopen((g_trace + "/" + name).c_str(), "wb");
    if(f) { fwrite(ram, 1, 0x2000, f); fclose(f); }
    n_relFiles++;
  } else idx = it->second;
  if(isNew || h != g_lastRelHash || n_rel < 2000)
    fprintf(f_rel, "%llu\t%s\t%06x\t%08x\t%04u.bin\t%s\n", (unsigned long long)g_frame, kind, pc, h, idx, isNew ? "new" : "same-as-earlier");
  g_lastRelHash = h;
  n_rel++;
}
void recAudio(const double* s, unsigned ch) {
  if(!f_audio) return;
  for(unsigned c = 0; c < ch; c++) {
    uint64_t b;
    memcpy(&b, &s[c], 8);
    for(int i = 0; i < 8; i++) g_aHash = (g_aHash ^ ((b >> (8 * i)) & 0xff)) * 1099511628211ull;
  }
  g_aN++;
}

std::string traceDir() { return g_trace; }
void recRawFrame(const uint16_t* px, uint32_t w, uint32_t h) {
  uint32_t crc = crc32(0, (const Bytef*)px, w * h * 2);
  fprintf(f_raw, "%llu\t%08x\t%u\t%u\n", (unsigned long long)g_frame, crc, w, h);
  if(g_frame >= opt.rawFrom && g_frame <= opt.rawTo) {
    char name[64];
    snprintf(name, sizeof name, "raw/f%06llu.bin", (unsigned long long)g_frame);
    FILE* f = fopen((g_trace + "/" + name).c_str(), "wb");
    if(f) { fwrite(px, 2, (size_t)w * h, f); fclose(f); }
  }
}
void recInputRow(const std::string& cols) { fprintf(f_input, "%llu\t%s\n", (unsigned long long)g_frame, cols.c_str()); }
bool loadFile(const std::string& path, std::vector<uint8_t>& out) {
  FILE* f = fopen(path.c_str(), "rb");
  if(!f) return false;
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fseek(f, 0, SEEK_SET);
  out.assign(n, 0);
  bool ok = fread(out.data(), 1, n, f) == (size_t)n;
  fclose(f);
  return ok;
}
std::string fileSha256(const std::string& path) { return sha256File(path); }
void recInput(uint32_t mask) { fprintf(f_input, "%llu\t%02x\n", (unsigned long long)g_frame, mask); }
void recState(const std::string& row) { fprintf(f_state, "%llu\t%s\n", (unsigned long long)g_frame, row.c_str()); }
void onVideo(const uint32_t* data, uint32_t pitch, uint32_t w, uint32_t h) {
  uint32_t crc = 0;
  for(uint32_t y = 0; y < h; y++) crc = crc32(crc, (const Bytef*)((const uint8_t*)data + (size_t)y * pitch), w * 4);
  g_vcrc = crc; g_vw = w; g_vh = h; g_vcalls++;
  if(opt.shot && (g_frame % opt.shot == 0 || g_frame + 1 == opt.frames)) {
    char name[64];
    snprintf(name, sizeof name, "shots/f%06llu.png", (unsigned long long)g_frame);
    writePng(g_trace + "/" + name, data, w, h, pitch);
  }
  g_videoTotal.fetch_add(1, std::memory_order_release);
}
void awaitVideo(uint64_t calls) {
  while(g_videoTotal.load(std::memory_order_acquire) < calls) std::this_thread::yield();
}

}  // namespace orc

using namespace orc;

static void usage() {
  fprintf(stderr,
          "usage: sega-oracle [--rom FILE] --id NAME --out DIR [--system auto|ms|gg|sg|cv|msx|md|32x]\n"
          "       [--mapper auto|sega|codemasters|korea|coleco|megacart|xin1|linear|ascii8|ascii16|konami|konami-scc] [--bios [FILE]] [--no-cart-ram] [--frames N]\n"
          "       [--input SCRIPT] [--rand-from FRAME] [--seed N] [--rand-block N] [--shot N]\n"
          "       [--raw-dump FROM:TO] [--fw DIR] [--vdp-log] [--ym-log] [--quiet]\n"
          "input script lines: FRAME BUTTON [HOLD_FRAMES] (default hold 4); buttons Up Down Left Right 1 2 A B C Start Pause\n"
          "ORACLE_ILOG=N writes the first N instructions to insn.tsv\n");
  exit(1);
}

int main(int argc, char** argv) {
  for(int i = 1; i < argc; i++) {
    std::string a = argv[i];
    auto next = [&]() -> const char* { if(i + 1 >= argc) usage(); return argv[++i]; };
    if(a == "--rom") opt.rom = next();
    else if(a == "--id") opt.id = next();
    else if(a == "--out") opt.outDir = next();
    else if(a == "--system") opt.system = next();
    else if(a == "--mapper") opt.mapper = next();
    else if(a == "--frames") opt.frames = strtoull(next(), nullptr, 0);
    else if(a == "--input") opt.input = next();
    else if(a == "--rand-from") opt.randFrom = strtoull(next(), nullptr, 0);
    else if(a == "--seed") opt.seed = strtoul(next(), nullptr, 0);
    else if(a == "--rand-block") opt.randBlock = strtoul(next(), nullptr, 0);
    else if(a == "--shot") opt.shot = strtoull(next(), nullptr, 0);
    else if(a == "--quiet") opt.quiet = true;
    else if(a == "--raw-dump") {
      unsigned long long x = 0, y = 0;
      if(sscanf(next(), "%llu:%llu", &x, &y) != 2) usage();
      opt.rawFrom = x; opt.rawTo = y;
    }
    else if(a == "--no-cart-ram") opt.cartRam = false;
    else if(a == "--fw") opt.fwDir = next();
    else if(a == "--vdp-log") opt.vdpLog = true;
    else if(a == "--ym-log") opt.ymLog = true;
    else if(a == "--bios") {
      opt.bios = true;
      if(i + 1 < argc && strncmp(argv[i + 1], "--", 2) != 0) opt.biosFile = argv[++i];
    }
    else usage();
  }
  bool console = opt.system == "cv" || opt.system == "msx";
  if((opt.rom.empty() && !console) || opt.id.empty() || opt.outDir.empty()) usage();
  if(opt.randBlock == 0) opt.randBlock = 1;
  if(!opt.rom.empty()) {
    FILE* f = fopen(opt.rom.c_str(), "rb");
    if(!f) { perror(opt.rom.c_str()); return 2; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    g_rom.assign(n + 16, 0);
    if(fread(g_rom.data(), 1, n, f) != (size_t)n) return 2;
    fclose(f);
    g_romSize = n;
  }
  std::string sys = opt.system;
  size_t dot = opt.rom.find_last_of('.');
  std::string ext = dot == std::string::npos ? "" : lower(opt.rom.substr(dot));
  if(sys == "auto" && g_rom.size() >= 0x110 && memcmp(&g_rom[0x100], "SEGA 32X", 8) == 0) sys = "32x";
  if(sys == "auto" && g_rom.size() >= 0x110 && memcmp(&g_rom[0x100], "SEGA", 4) == 0) sys = "md";
  if(sys == "auto") sys = ext == ".32x" ? "32x" : (ext == ".md" || ext == ".gen" || ext == ".smd") ? "md" : ext == ".gg" ? "gg" : (ext == ".sg" || ext == ".sc") ? "sg" : ext == ".col" ? "cv" : (ext == ".mx1") ? "msx" : "ms";
  if(sys != "ms" && sys != "gg" && sys != "sg" && sys != "cv" && sys != "msx" && sys != "md" && sys != "32x") usage();
  bool mega = sys == "md" || sys == "32x";
  if((sys == "cv" || sys == "msx") && opt.biosFile.empty()) { fprintf(stderr, "--system %s needs --bios FILE\n", sys.c_str()); return 2; }
  g_trace = opt.outDir + "/" + opt.id;
  mkdirs(g_trace + "/shots");
  mkdirs(g_trace + "/raw");
  if(!opt.input.empty()) loadInput(opt.input);
  f_frames = openOut("frames.tsv");
  if(!mega) {
    f_raw = openOut("frames_raw.tsv");
    f_input = openOut("input.tsv");
    f_state = openOut("state.tsv");
    f_map = openOut("mapper.tsv");
    fputs("frame\tz80_pc\treg\tvalue\tbanks_after\n", f_map);
  } else {
    mkdirs(g_trace + "/z80ram_at_release");
    f_audio = openOut("audio.tsv");
    fputs("frame\tsamples\tfnv64\n", f_audio);
    f_z80load = openOut("z80load.tsv");
    fputs("frame\tm68k_pc\tz80addr\tvalue\n", f_z80load);
    f_dma = openOut("dma.tsv");
    fputs("frame\tline\ttype\tsrc\tsrc_rom_offset\tdst_kind\tdst\tlen_words\tincrement\n", f_dma);
    f_rel = openOut("z80rel.tsv");
    fputs("frame\tkind\tm68k_pc\thash\tdump\tnote\n", f_rel);
  }
  f_irq = openOut("irq.tsv");
  fputs("frame\tline\tcpu\tkind\tvector\tpc\n", f_irq);
  fputs("frame\tcrc32\twidth\theight\tvideo_calls\n", f_frames);

  Sys* S = mega ? makeMD(sys == "32x") : sys == "sg" ? makeSG() : sys == "cv" ? makeCV() : sys == "msx" ? makeMSX() : makeMS(sys == "gg");
  if(!S->boot()) { fprintf(stderr, "boot failed\n"); return 3; }
  auto t0 = std::chrono::steady_clock::now();
  for(g_frame = 0; g_frame < opt.frames; g_frame++) {
    S->runFrame();
    writeFrameRow();
    if(!opt.quiet && g_frame % 1000 == 999) {
      double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
      fprintf(stderr, "%s: frame %llu  %.1f fps  exec records %zu\n", opt.id.c_str(), (unsigned long long)g_frame + 1, (g_frame + 1) / s, g_exec.size());
    }
  }
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
  uint64_t framesRun = g_frame;

  std::vector<const ExecRec*> v;
  v.reserve(g_exec.size());
  for(auto& kv : g_exec) v.push_back(&kv.second);
  std::sort(v.begin(), v.end(), [](const ExecRec* a, const ExecRec* b) {
    if(a->cpu != b->cpu) return a->cpu < b->cpu;
    if(a->space != b->space) return a->space < b->space;
    if(a->pc != b->pc) return a->pc < b->pc;
    return a->off < b->off;
  });
  FILE* fe = openOut("exec.tsv");
  FILE* fr = openOut("ramcode.tsv");
  fputs("cpu\tpc\tregion\toffset\tfirst_frame\tcount\tbytes\n", fe);
  fputs("cpu\tpc\tregion\toffset\twriter_cpu\twriter_pc\trom_src_offset\tfirst_frame\tcount\tchanges\tbytes\n", fr);
  uint64_t nRom = 0, nRam = 0, nOther = 0;
  for(auto r : v) {
    char hx[16];
    snprintf(hx, sizeof hx, "%02x%02x%02x%02x", r->bytes[0], r->bytes[1], r->bytes[2], r->bytes[3]);
    char off[24];
    if(r->off < 0) strcpy(off, "-"); else snprintf(off, sizeof off, "%llx", (unsigned long long)r->off);
    fprintf(fe, "%s\t%06x\t%s\t%s\t%u\t%u\t%s\n", kCpu[r->cpu], r->pc, kSpace[r->space], off, r->first, r->count, hx);
    if(r->space == ROM) {
      nRom++;
    } else if(r->space == RAM || r->space == Z80RAM || r->space == SDRAM) {
      nRam++;
      char wp[32], src[24];
      if(r->wcpu < 0) strcpy(wp, "-\t-"); else snprintf(wp, sizeof wp, "%s\t%06x", kCpu[r->wcpu], r->wpc);
      if(r->src < 0) strcpy(src, "-"); else snprintf(src, sizeof src, "%llx", (unsigned long long)r->src);
      fprintf(fr, "%s\t%06x\t%s\t%s\t%s\t%s\t%u\t%u\t%u\t%s\n", kCpu[r->cpu], r->pc, kSpace[r->space], off, wp, src, r->first, r->count, r->changes, hx);
    } else {
      nOther++;
    }
  }
  fclose(fr);
  for(auto& kv : g_ramForms) {
    auto& f = kv.second;
    fprintf(fe, "%s\t%06x\t%s\t%llx\t%u\t1\t%08x\n", kCpu[f.cpu], f.pc, kSpace[f.space], (unsigned long long)f.off, f.first, std::get<4>(kv.first));
  }
  fclose(fe);
  fclose(f_frames);
  if(f_raw) fclose(f_raw);
  if(f_input) fclose(f_input);
  if(f_state) fclose(f_state);
  if(f_audio) fclose(f_audio);
  if(f_z80load) fclose(f_z80load);
  if(f_dma) fclose(f_dma);
  if(f_rel) fclose(f_rel);
  FILE* fs = openOut("irq_summary.tsv");
  fputs("cpu\tkind\tcount\tfirst_frame\tlast_frame\tdetail_rows_truncated\n", fs);
  for(auto& kv : g_irqAgg)
    fprintf(fs, "%s\t%llu\t%llu\t%llu\t%s\n", kv.first.c_str(), (unsigned long long)kv.second.count, (unsigned long long)kv.second.first,
            (unsigned long long)kv.second.last, n_irqRows >= 200000 ? "yes" : "no");
  fclose(fs);
  fclose(f_irq);
  if(f_map) fclose(f_map);

  FILE* fm = openOut("meta.json");
  fprintf(fm, "{\n  \"rom_id\": \"%s\",\n  \"rom_size\": %u,\n  \"rom_sha256\": \"%s\",\n  \"system\": \"%s\",\n  \"ares_commit\": \"0b928930\",\n",
          opt.id.c_str(), g_romSize, opt.rom.empty() ? "" : sha256File(opt.rom).c_str(), S->name());
  fprintf(fm, "  \"frames\": %llu,\n  \"input_script\": \"%s\",\n  \"random_from_frame\": %lld,\n  \"seed\": %u,\n  \"random_block_frames\": %u,\n",
          (unsigned long long)framesRun, opt.input.empty() ? "" : opt.input.substr(opt.input.find_last_of('/') + 1).c_str(),
          opt.randFrom == UINT64_MAX ? -1LL : (long long)opt.randFrom, opt.seed, opt.randBlock);
  fprintf(fm, "  \"run_seconds\": %.2f,\n  \"exec_records\": %zu,\n  \"exec_rom\": %llu,\n  \"exec_ram\": %llu,\n  \"exec_other\": %llu,\n",
          secs, g_exec.size(), (unsigned long long)nRom, (unsigned long long)nRam, (unsigned long long)nOther);
  if(mega)
    fprintf(fm, "  \"z80load_rows\": %llu,\n  \"dma_rows\": %llu,\n  \"z80_release_events\": %llu,\n  \"z80_release_distinct_dumps\": %llu,\n",
            (unsigned long long)n_z80load, (unsigned long long)n_dma, (unsigned long long)n_rel, (unsigned long long)n_relFiles);
  fprintf(fm, "  \"mapper_rows\": %llu,\n  \"irq_rows\": %llu,\n  \"system_info\": %s\n}\n", (unsigned long long)n_mapper,
          (unsigned long long)n_irqRows, S->describe().c_str());
  fclose(fm);
  if(!opt.quiet)
    fprintf(stderr, "%s: done, %llu frames in %.1fs, %zu exec records\n", opt.id.c_str(), (unsigned long long)framesRun, secs, g_exec.size());
  return 0;
}
