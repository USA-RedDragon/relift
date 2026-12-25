/// Part of relift, MIT licensed; contains no MAME code. Runs MAME's SAA1099
/// device (src/devices/sound/saa1099.cpp, BSD-3-Clause, built unmodified) at
/// 8 MHz from a script on stdin and prints, one line per sample (31250 Hz),
/// the left and right integers it hands its stream (the channel sum before
/// MAME scales it by 1/(32768 * 6)). Script format as
/// check/oracle/saa1099/saasound-step.cpp.
#include "emu.h"

#include <iostream>
#include <sstream>

#define protected public
#define private public
#include "saa1099.h"
#undef private
#undef protected

static shim_sched g_sched;
shim_sched &shim_the_sched() { return g_sched; }

struct op
{
	char kind;
	long at;
	unsigned v;
};

int main()
{
	std::vector<op> ops;
	long end = 0;
	std::string ln;
	while (std::getline(std::cin, ln)) {
		auto h = ln.find('#');
		if (h != std::string::npos)
			ln.resize(h);
		std::istringstream is(ln);
		char k;
		if (!(is >> k))
			continue;
		long at;
		is >> at;
		if (k == 'e') {
			end = at;
			continue;
		}
		std::string v;
		is >> v;
		ops.push_back(op{k, at, unsigned(std::strtoul(v.c_str(), nullptr, 16))});
	}
	machine_config cfg;
	saa1099_device saa(cfg, "saa", nullptr, 8000000);
	saa.start();
	sound_stream &st = *saa.m_stream;
	size_t i = 0;
	for (long s = 0; s < end; s++) {
		for (; i < ops.size() && ops[i].at <= s; i++) {
			if (ops[i].kind == 'a')
				saa.control_w(u8(ops[i].v));
			else
				saa.data_w(u8(ops[i].v));
		}
		st.m_out[0].assign(1, 0);
		st.m_out[1].assign(1, 0);
		st.m_samples = 1;
		saa.sound_stream_update(st);
		std::printf("%d %d\n", st.m_out[0][0], st.m_out[1][0]);
	}
	return 0;
}
