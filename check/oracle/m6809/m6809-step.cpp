#include <algorithm>
#include <cctype>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>
#include <sstream>

#define protected public
#define private public
#include "emu.h"

static int g_rl_kind = 0;
static int g_rl_idle_count = 0;
static int g_rl_halt_ticks = -1;
static int g_rl_budget = 0;
struct rl_event { int addr; int val; int kind; };
static std::vector<rl_event> g_log;
static void g_rl_idle(int c) {
	for (int i = 0; i < c; i++) g_log.push_back({-1, 0, 3});
}
static void g_rl_halt(int icount) {
	if (g_rl_halt_ticks < 0) g_rl_halt_ticks = g_rl_budget - icount;
}

#include "m6809.cpp"
#undef protected
#undef private

struct J {
	enum T { Null, Num, Str, Arr, Obj } t = Null;
	double n = 0;
	std::string s;
	std::vector<J> a;
	std::vector<std::string> ok;
	std::vector<J> ov;
	const J *get(const char *k) const {
		for (size_t i = 0; i < ok.size(); i++) if (ok[i] == k) return &ov[i];
		return nullptr;
	}
	uint32_t num(const char *k, uint32_t d = 0) const {
		auto *v = get(k);
		return v && v->t == Num ? (uint32_t)(int64_t)v->n : d;
	}
	std::string str(const char *k) const {
		auto *v = get(k);
		return v && v->t == Str ? v->s : "";
	}
};

static void skip(const char *&p) { while (*p && std::isspace((unsigned char)*p)) p++; }
static J parse(const char *&p) {
	J j;
	skip(p);
	if (*p == '{') {
		p++; j.t = J::Obj; skip(p);
		while (*p != '}') {
			skip(p);
			J k = parse(p);
			skip(p); if (*p == ':') p++;
			J v = parse(p);
			j.ok.push_back(k.s);
			j.ov.push_back(v);
			skip(p); if (*p == ',') p++;
			skip(p);
		}
		p++;
	} else if (*p == '[') {
		p++; j.t = J::Arr; skip(p);
		while (*p != ']') {
			j.a.push_back(parse(p));
			skip(p); if (*p == ',') p++;
			skip(p);
		}
		p++;
	} else if (*p == '"') {
		p++; j.t = J::Str;
		while (*p != '"') { if (*p == '\\') p++; j.s += *p++; }
		p++;
	} else if (!std::strncmp(p, "null", 4)) {
		p += 4;
	} else {
		char *e; j.t = J::Num; j.n = std::strtod(p, &e); p = e;
	}
	return j;
}

static uint8_t g_mem[65536];
static bool g_known[65536];
static bool g_touched[65536];
static bool g_in_init[65536];
static uint32_t g_fill;

static uint8_t filler(uint16_t a) {
	uint64_t x = ((uint64_t)g_fill << 16 | a) + 0x9E3779B97F4A7C15ull;
	x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
	x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
	x ^= x >> 31;
	return (uint8_t)(x >> 24);
}
static uint8_t bus_read(uint16_t a) {
	if (!g_known[a]) {
		g_known[a] = true;
		g_mem[a] = filler(a);
		g_in_init[a] = true;
		g_touched[a] = true;
	}
	g_touched[a] = true;
	g_log.push_back({a, g_mem[a], g_rl_kind ? 2 : 0});
	return g_mem[a];
}
static void bus_write(uint16_t a, uint8_t v) {
	if (!g_known[a]) { g_known[a] = true; }
	g_mem[a] = v;
	g_touched[a] = true;
	g_log.push_back({a, v, 1});
}

static void regs_json(std::ostream &o, const mc6809_device &c, const char *key, const std::vector<std::pair<int, int>> &ram) {
	o << "\"" << key << "\":{\"pc\":" << c.m_pc.w << ",\"s\":" << c.m_s.w << ",\"u\":" << c.m_u.w
	  << ",\"x\":" << c.m_x.w << ",\"y\":" << c.m_y.w << ",\"a\":" << (int)c.m_q.r.a << ",\"b\":" << (int)c.m_q.r.b
	  << ",\"dp\":" << (int)c.m_dp << ",\"cc\":" << (int)c.m_cc << ",\"ram\":[";
	for (size_t i = 0; i < ram.size(); i++) o << (i ? "," : "") << "[" << ram[i].first << "," << ram[i].second << "]";
	o << "]}";
}

static void set_line(mc6809_device &c, const std::string &w) {
	if (w == "nmi") { c.m_lds_encountered = true; c.execute_set_input(INPUT_LINE_NMI, ASSERT_LINE); }
	else if (w == "firq") c.execute_set_input(M6809_FIRQ_LINE, ASSERT_LINE);
	else if (w == "irq") c.execute_set_input(M6809_IRQ_LINE, ASSERT_LINE);
}

static void run_insn(mc6809_device &c) {
	do c.execute_one(); while (c.m_state != 0 && g_rl_halt_ticks < 0);
}

static void run_case(mc6809_device &c, const J &cs, std::ostream &out) {
	std::memset(g_known, 0, sizeof g_known);
	std::memset(g_touched, 0, sizeof g_touched);
	std::memset(g_in_init, 0, sizeof g_in_init);
	g_fill = cs.num("fill");
	const J *ini = cs.get("initial");
	std::vector<int> listed;
	if (const J *ram = ini->get("ram"))
		for (auto &e : ram->a) {
			int a = (int)e.a[0].n & 0xffff;
			g_mem[a] = (uint8_t)e.a[1].n;
			if (!g_known[a]) listed.push_back(a);
			g_known[a] = true;
			g_in_init[a] = true;
		}
	c.m_pc.w = ini->num("pc"); c.m_ppc.w = c.m_pc.w;
	c.m_s.w = ini->num("s"); c.m_u.w = ini->num("u");
	c.m_x.w = ini->num("x"); c.m_y.w = ini->num("y");
	c.m_q.r.a = ini->num("a"); c.m_q.r.b = ini->num("b");
	c.m_dp = ini->num("dp"); c.m_cc = ini->num("cc");
	c.m_nmi_asserted = c.m_nmi_line = c.m_firq_line = c.m_irq_line = false;
	c.m_lds_encountered = false; c.m_free_run = false;
	c.m_state = 0; c.m_temp.w = 0; c.m_ea.w = 0;

	std::string irq = cs.str("irq"), wake = cs.str("wake");
	if (irq == "reset") c.device_reset();
	else set_line(c, irq);

	g_log.clear();
	g_rl_halt_ticks = -1;
	g_rl_budget = 200;
	c.m_icount = g_rl_budget;
	run_insn(c);
	int ticks = g_rl_budget - c.m_icount;
	bool halted = g_rl_halt_ticks >= 0;
	int halt_at = -1;
	if (halted) {
		ticks = g_rl_halt_ticks;
		halt_at = (int)g_log.size();
		if (!wake.empty()) {
			set_line(c, wake);
			g_rl_halt_ticks = -1;
			c.m_icount = g_rl_budget;
			run_insn(c);
			ticks += g_rl_budget - c.m_icount;
			halted = g_rl_halt_ticks >= 0;
		}
	}

	std::vector<std::pair<int, int>> iram, fram;
	std::map<int, int> initial_vals;
	if (const J *ram = ini->get("ram"))
		for (auto &e : ram->a) initial_vals[(int)e.a[0].n & 0xffff] = (int)e.a[1].n;
	for (auto &ev : g_log)
		if (ev.addr >= 0 && ev.kind != 1 && !initial_vals.count(ev.addr)) {
			bool written_before = false;
			for (auto &p : g_log) {
				if (&p == &ev) break;
				if (p.addr == ev.addr && p.kind == 1) { written_before = true; break; }
			}
			if (!written_before) initial_vals[ev.addr] = ev.val;
		}
	for (auto &kv : initial_vals) iram.push_back(kv);
	std::map<int, int> final_vals;
	for (auto &kv : initial_vals) final_vals[kv.first] = g_mem[kv.first];
	for (int a = 0; a < 65536; a++) if (g_touched[a]) final_vals[a] = g_mem[a];
	for (auto &kv : final_vals) fram.push_back(kv);

	out << "{\"name\":\"" << cs.str("name") << "\"";
	if (!irq.empty()) out << ",\"irq\":\"" << irq << "\"";
	if (!wake.empty()) out << ",\"wake\":\"" << wake << "\"";
	if (cs.get("fill")) out << ",\"fill\":" << g_fill;
	out << ",";
	mc6809_device tmp(machine_config{}, nullptr, nullptr, 0);
	tmp.m_pc.w = ini->num("pc"); tmp.m_s.w = ini->num("s"); tmp.m_u.w = ini->num("u");
	tmp.m_x.w = ini->num("x"); tmp.m_y.w = ini->num("y"); tmp.m_q.r.a = ini->num("a");
	tmp.m_q.r.b = ini->num("b"); tmp.m_dp = ini->num("dp"); tmp.m_cc = ini->num("cc");
	if (irq == "reset") { tmp.m_dp = 0; tmp.m_cc |= 0x50; }
	regs_json(out, tmp, "initial", iram);
	out << ",";
	regs_json(out, c, "final", fram);
	static const char *kn[] = {"read", "write", "dummy", "idle"};
	out << ",\"ticks\":" << ticks << ",\"halted\":" << (halted ? "true" : "false");
	if (halt_at >= 0) out << ",\"halt_at\":" << halt_at;
	out << ",\"cycles\":[";
	for (size_t i = 0; i < g_log.size(); i++) {
		auto &e = g_log[i];
		out << (i ? "," : "");
		if (e.addr < 0) out << "[null,null,\"idle\"]";
		else out << "[" << e.addr << "," << e.val << ",\"" << kn[e.kind] << "\"]";
	}
	out << "]}\n";
}

int main() {
	g_rl_bus.read = bus_read;
	g_rl_bus.write = bus_write;
	mc6809_device cpu(machine_config{}, nullptr, nullptr, 1000000);
	cpu.device_start();
	std::ios::sync_with_stdio(false);
	std::string line;
	while (std::getline(std::cin, line)) {
		if (line.find_first_not_of(" \t\r") == std::string::npos) continue;
		const char *p = line.c_str();
		J cs = parse(p);
		run_case(cpu, cs, std::cout);
	}
	return 0;
}
