/// SPDX-License-Identifier: MIT
/// Part of relift's checker (check/oracle/ares). The ares sources it is built
/// with are ISC; this file is MIT and the two never share a binary with relift.
/// m68k-step: runs ONE instruction of ares' MC68000 core per SingleStepTests/680x0 JSON test.
/// Usage: m68k-step [--check] [--quiet] < tests.json
/// Input: one test object per line, or a whole SST file (a JSON array); plain JSON on stdin (zcat first).
/// Output: the test with the final state, the bus transactions and the cycle count ares produced;
/// with --check, whether they match the file's final state, and a summary on standard error.
#include <ares/ares.hpp>
#include <component/processor/m68000/m68000.hpp>
#include <algorithm>
#include <map>
#include <unordered_map>
#include "json.hpp"

using namespace ares;

struct Sim : M68000 {
  std::unordered_map<uint32_t, uint8_t> mem;
  uint32_t clocks = 0, pendingWait = 0;
  /** A bus transaction: kind r, w or n (idle cycles). */
  struct Ev { char kind; uint32_t clk; uint32_t addr; char size; uint32_t val; };
  std::vector<Ev> ev;
  std::vector<uint32_t> written;

  auto idle(u32 c) -> void override { clocks += c; ev.push_back({'n', c, 0, 0, 0}); }
  auto wait(u32 c) -> void override { clocks += c; pendingWait += c; }
  uint8_t rb(uint32_t a) { auto i = mem.find(a & 0xffffff); return i == mem.end() ? 0 : i->second; }
  auto read(n1 upper, n1 lower, n24 a, n16) -> n16 override {
    uint32_t v = rb(a) << 8 | rb(a + 1);
    char sz = upper && lower ? 'w' : 'b';
    uint32_t val = sz == 'w' ? v : upper ? (v >> 8) : (v & 0xff);
    ev.push_back({'r', pendingWait, (uint32_t)(a | (lower && !upper ? 1 : 0)), sz, val}); pendingWait = 0;
    return v;
  }
  auto write(n1 upper, n1 lower, n24 a, n16 d) -> void override {
    if(upper) { mem[a & 0xffffff] = d >> 8; written.push_back(a & 0xffffff); }
    if(lower) { mem[(a + 1) & 0xffffff] = d; written.push_back((a + 1) & 0xffffff); }
    char sz = upper && lower ? 'w' : 'b';
    uint32_t val = sz == 'w' ? (uint32_t)d : upper ? (d >> 8 & 0xff) : (d & 0xff);
    ev.push_back({'w', pendingWait, (uint32_t)(a | (lower && !upper ? 1 : 0)), sz, val}); pendingWait = 0;
  }
};

static uint64_t U(const JV& o, const char* k) { auto p = o.get(k); return p ? p->asU64() : 0; }
static const char* RN[] = {"d0","d1","d2","d3","d4","d5","d6","d7","a0","a1","a2","a3","a4","a5","a6"};

static uint64_t g_n = 0, g_pass = 0, g_regpass = 0, g_cpass = 0;
static std::map<Str, uint64_t> g_failByField;
static std::map<Str, std::pair<uint64_t, uint64_t>> g_byOp;

int main(int argc, char** argv) {
  bool check = false, quiet = false;
  for(int i = 1; i < argc; i++) { if(!strcmp(argv[i], "--check")) check = true; if(!strcmp(argv[i], "--quiet")) quiet = true; }
  Str all; { char buf[1 << 16]; size_t n; while((n = fread(buf, 1, sizeof buf, stdin)) > 0) all.append(buf, n); }
  std::vector<std::pair<size_t, size_t>> spans;
  { size_t N = all.size(); int depth = 0; size_t start = 0; bool instr = false;
    for(size_t i = 0; i < N; i++) {
      char c = all[i];
      if(instr) { if(c == '\\') i++; else if(c == '"') instr = false; continue; }
      if(c == '"') instr = true;
      else if(c == '{') { if(depth == 0) start = i; depth++; }
      else if(c == '}') { depth--; if(depth == 0) spans.push_back({start, i + 1}); }
    } }
  FILE* out = quiet ? fopen("/dev/null", "w") : stdout;
  static Sim z;
  for(auto& sp : spans) {
    JV t; JP p{all.data() + sp.first, all.data() + sp.second};
    if(!p.parse(t)) { fprintf(stderr, "bad json\n"); continue; }
    auto ini = t.get("initial"); if(!ini) continue;
    z.mem.clear(); z.ev.clear(); z.written.clear(); z.clocks = 0; z.pendingWait = 0;
    z.power();
    for(auto& r : ini->get("ram")->a) z.mem[r.a[0].asU64() & 0xffffff] = r.a[1].asU64();
    for(int i = 0; i < 8; i++) z.r.d[i] = U(*ini, RN[i]);
    for(int i = 0; i < 7; i++) z.r.a[i] = U(*ini, RN[8 + i]);
    uint32_t sr = U(*ini, "sr");
    z.r.c = sr >> 0 & 1; z.r.v = sr >> 1 & 1; z.r.z = sr >> 2 & 1; z.r.n = sr >> 3 & 1; z.r.x = sr >> 4 & 1;
    z.r.i = sr >> 8 & 7; z.r.s = sr >> 13 & 1; z.r.t = sr >> 15 & 1;
    if(z.r.s) { z.r.a[7] = U(*ini, "ssp"); z.r.sp = U(*ini, "usp"); } else { z.r.a[7] = U(*ini, "usp"); z.r.sp = U(*ini, "ssp"); }
    auto pf = ini->get("prefetch");
    z.r.ir = pf->a[0].asU64(); z.r.irc = pf->a[1].asU64(); z.r.ird = z.r.ir;
    z.r.pc = (uint32_t)(U(*ini, "pc") + 4);
    z.r.stop = false; z.r.reset = false;
    z.instruction();

    uint64_t fin[26]; const char* fn[26];
    int k = 0;
    for(int i = 0; i < 8; i++) { fn[k] = RN[i]; fin[k++] = z.r.d[i]; }
    for(int i = 0; i < 7; i++) { fn[k] = RN[8 + i]; fin[k++] = z.r.a[i]; }
    fn[k] = "usp"; fin[k++] = z.r.s ? z.r.sp : z.r.a[7];
    fn[k] = "ssp"; fin[k++] = z.r.s ? z.r.a[7] : z.r.sp;
    fn[k] = "sr"; fin[k++] = z.readSR();
    fn[k] = "pc"; fin[k++] = (uint32_t)(z.r.pc - 4);
    uint32_t pf0 = z.r.ir, pf1 = z.r.irc;

    std::vector<uint32_t> addrs;
    for(auto& r : ini->get("ram")->a) addrs.push_back(r.a[0].asU64() & 0xffffff);
    for(auto a : z.written) addrs.push_back(a);
    std::sort(addrs.begin(), addrs.end()); addrs.erase(std::unique(addrs.begin(), addrs.end()), addrs.end());

    Str nm = t.get("name") ? t.get("name")->s : "";
    Str o = "{\"name\":\"" + nm + "\",\"initial\":";
    { size_t kk = all.find("\"initial\":", sp.first); size_t s = kk + 10; int dd = 0, j = s;
      for(; j < (int)sp.second; j++) { if(all[j] == '{') dd++; else if(all[j] == '}') { dd--; if(!dd) { j++; break; } } }
      o += all.substr(s, j - s); }
    o += ",\"final\":{";
    for(int i = 0; i < k; i++) o += (i ? "," : "") + Str("\"") + fn[i] + "\":" + std::to_string(fin[i]);
    o += ",\"prefetch\":[" + std::to_string(pf0) + "," + std::to_string(pf1) + "],\"ram\":[";
    for(size_t i = 0; i < addrs.size(); i++) o += (i ? "," : "") + Str("[") + std::to_string(addrs[i]) + "," + std::to_string(z.rb(addrs[i])) + "]";
    o += "]},\"transactions\":[";
    for(size_t i = 0; i < z.ev.size(); i++) {
      auto& e = z.ev[i]; o += (i ? "," : "");
      if(e.kind == 'n') o += "[\"n\"," + std::to_string(e.clk) + "]";
      else o += Str("[\"") + e.kind + "\"," + std::to_string(e.clk) + "," + std::to_string(e.addr) + ",\"." + e.size + "\"," + std::to_string(e.val) + "]";
    }
    o += "],\"length\":" + std::to_string(z.clocks);

    if(check) {
      auto fe = t.get("final"); bool regok = true; std::vector<Str> bad;
      for(int i = 0; i < k; i++) {
        auto e = fe->get(fn[i]); if(e && e->asU64() != fin[i]) { regok = false; bad.push_back(fn[i]); g_failByField[fn[i]]++; }
      }
      auto pe = fe->get("prefetch");
      if(pe && (pe->a[0].asU64() != pf0 || pe->a[1].asU64() != pf1)) { regok = false; bad.push_back("prefetch"); g_failByField["prefetch"]++; }
      for(auto& r : fe->get("ram")->a) if(z.rb(r.a[0].asU64()) != r.a[1].asU64()) { regok = false; bad.push_back("ram"); g_failByField["ram"]++; break; }
      uint64_t sl = t.get("length") ? t.get("length")->asU64() : 0;
      bool cok = sl == z.clocks;
      if(!cok) g_failByField["length"]++;
      bool ok = regok && cok;
      g_n++; g_regpass += regok; g_cpass += cok; g_pass += ok;
      Str key = nm.substr(nm.find('[') == Str::npos ? 0 : nm.find('[') + 1);
      key = key.substr(0, key.find(' '));
      auto& b = g_byOp[key]; b.first++; b.second += ok;
      o += Str(",\"match\":") + (ok ? "true" : "false") + ",\"regs_match\":" + (regok ? "true" : "false") + ",\"length_match\":" + (cok ? "true" : "false") + ",\"sst_length\":" + std::to_string(sl);
      if(!bad.empty()) { o += ",\"bad\":["; for(size_t i = 0; i < bad.size(); i++) o += (i ? "," : "") + Str("\"") + bad[i] + "\""; o += "]"; }
    }
    o += "}\n";
    fputs(o.c_str(), out);
  }
  if(check) {
    fprintf(stderr, "m68k-step check: %llu tests, all-match %llu (%.2f%%), regs+ram+prefetch match %llu, length match %llu\n",
      (unsigned long long)g_n, (unsigned long long)g_pass, g_n ? 100.0 * g_pass / g_n : 0.0, (unsigned long long)g_regpass, (unsigned long long)g_cpass);
    for(auto& kv : g_failByField) fprintf(stderr, "  field %s differs in %llu tests\n", kv.first.c_str(), (unsigned long long)kv.second);
    for(auto& kv : g_byOp) if(kv.second.second != kv.second.first) fprintf(stderr, "  mnemonic %s: %llu/%llu\n", kv.first.c_str(), (unsigned long long)kv.second.second, (unsigned long long)kv.second.first);
  }
  return 0;
}
