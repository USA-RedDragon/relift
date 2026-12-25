/// Part of relift, MIT licensed; contains no MAME code. Runs MAME's DAVE
/// and NICK devices (src/mame/enterprise, BSD-3-Clause, built unmodified)
/// wired as MAME's ep64 driver wires them (8 MHz clocks, NICK's VIRQ on
/// DAVE's INT1), from a script on stdin, and prints what they output.
///
/// Script lines (times are Z80 T-states at 4 MHz, non-decreasing; numbers
/// hex except times and levels; '#' starts a comment):
///   v ADDR BYTE...   video RAM bytes, before the run
///   o T PORT VALUE   OUT to a DAVE (A0-BF) or NICK (80-83) port
///   i T PORT         IN from a DAVE port
///   e T              run to T and stop
/// Output lines (times in T-states):
///   pal INDEX RRGGBB      NICK's colour for each colour byte
///   dac T LEFT RIGHT      DAVE's D/A outputs after a change at T
///   irq T LEVEL           DAVE's IRQ output after a change at T
///   in T PORT VALUE       an IN's result
///   line N ROW HEX        scanline N (from 0) drawn into frame row ROW:
///                         one colour byte per pixel for the 736 pixels of
///                         slots 8-53, '..' for a pixel the line left alone
#include "emu.h"
#include "machine/rescap.h"
#include "screen.h"
#include "video/resnet.h"

#include <iostream>
#include <map>
#include <sstream>

#define protected public
#define private public
#include "dave.h"
#include "nick.h"
#undef private
#undef protected

static shim_sched g_sched;
shim_sched &shim_the_sched() { return g_sched; }

static s64 to_t(s64 as) { return as / 250000000000LL; }
static s64 from_t(s64 t) { return t * 250000000000LL; }

int main()
{
	machine_config cfg;
	dave_device dave(cfg, "u3", nullptr, 8000000);
	nick_device nick(cfg, "u4", nullptr, 8000000);
	int lh = 0, rh = 0, irq = 0;
	dave.lh_wr().set([&](u8 v) { lh = v; std::printf("dac %lld %d %d\n", (long long)to_t(g_sched.now), lh, rh); });
	dave.rh_wr().set([&](u8 v) { rh = v; std::printf("dac %lld %d %d\n", (long long)to_t(g_sched.now), lh, rh); });
	dave.irq_wr().set([&](int s) {
		if (s != irq) {
			irq = s;
			std::printf("irq %lld %d\n", (long long)to_t(g_sched.now), irq);
		}
	});
	nick.virq_wr_callback().set([&](int s) { dave.int1_w(s); });

	std::string ln;
	std::vector<std::string> script;
	while (std::getline(std::cin, ln)) {
		auto h = ln.find('#');
		if (h != std::string::npos)
			ln.erase(h);
		std::istringstream is(ln);
		std::string op;
		if (!(is >> op))
			continue;
		if (op == "v") {
			std::string a, b;
			is >> a;
			unsigned addr = std::stoul(a, nullptr, 16);
			while (is >> b)
				nick.space(0).mem[(addr++) & 0xffff] = u8(std::stoul(b, nullptr, 16));
		} else {
			script.push_back(ln);
		}
	}

	dave.start();
	nick.start();
	dave.reset();
	nick.reset();

	std::map<u32, int> index;
	for (int i = 0; i < 256; i++) {
		u32 c = nick.m_palette[i] & 0xffffff;
		std::printf("pal %02x %06x\n", i, c);
		index.emplace(c, i);
	}

	emu_timer *line = nullptr;
	for (auto &t : g_sched.timers)
		if (t->armed && t->period == from_t(256))
			line = t.get();
	if (!line) {
		std::fprintf(stderr, "ep-step: no scanline timer\n");
		return 2;
	}
	long n = 0;
	auto orig = line->fn;
	line->fn = [&](s32 p) {
		orig(p);
		int row = nick.m_render_line;
		if (row >= 312) {
			n++;
			return;
		}
		u32 *px = &nick.m_bitmap[nick.m_frame].pix(row);
		std::string out;
		out.reserve(736 * 2);
		char b[4];
		for (int x = 128; x < 128 + 736; x++) {
			if (x >= nick.m_dest_pos) {
				out += "..";
				continue;
			}
			auto it = index.find(px[x] & 0xffffff);
			std::snprintf(b, sizeof b, "%02x", it == index.end() ? 0 : it->second);
			out += b;
		}
		std::printf("line %ld %d %s\n", n++, row, out.c_str());
	};

	for (const auto &s : script) {
		std::istringstream is(s);
		std::string op;
		long long t;
		is >> op >> t;
		shim_run_until(from_t(t));
		if (op == "o") {
			std::string p, v;
			is >> p >> v;
			unsigned port = std::stoul(p, nullptr, 16) & 0xff;
			u8 val = u8(std::stoul(v, nullptr, 16));
			if (port >= 0x80 && port <= 0x83) {
				switch (port & 3) {
				case 0: nick.fixbias_w(val); break;
				case 1: nick.border_w(val); break;
				case 2: nick.lpl_w(val); break;
				default: nick.lph_w(val); break;
				}
			} else {
				dave.io_w(port, val);
			}
		} else if (op == "i") {
			std::string p;
			is >> p;
			unsigned port = std::stoul(p, nullptr, 16) & 0xff;
			std::printf("in %lld %02x %02x\n", t, port, dave.io_r(port));
		} else if (op == "e") {
			break;
		}
	}
	return 0;
}
