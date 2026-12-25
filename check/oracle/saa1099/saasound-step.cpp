/// Part of relift, MIT licensed; contains no SAASound code. Runs SAASound's
/// SAA1099 device (Dave Hooper and Simon Owen, BSD-3-Clause, built
/// unmodified from the pinned commit by build.sh) from a script on stdin and
/// prints its raw output, one line per sample: the left and right sums of
/// the six amplifiers before SAASound's output scaling and filter. The device
/// is clocked at 8 MHz and sampled at 31250 Hz without oversampling, so one
/// sample is 256 input clocks, as in relift.
///
/// Script lines ('#' starts a comment):
///   a SAMPLE REG        address (register select) write before SAMPLE
///   d SAMPLE DATA       data write to the selected register before SAMPLE
///   e SAMPLES           run to SAMPLES and stop
/// Numbers are decimal for SAMPLE and SAMPLES, hex for REG and DATA.
#include "SAASound.h"
#include "types.h"
#include "SAADevice.h"

#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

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
	CSAADevice *d = new CSAADevice();
	d->_SetClockRate(8000000);
	d->_SetSampleRate(31250);
	d->_SetOversample(0);
	size_t i = 0;
	for (long s = 0; s < end; s++) {
		for (; i < ops.size() && ops[i].at <= s; i++) {
			if (ops[i].kind == 'a')
				d->_WriteAddress((unsigned char)ops[i].v);
			else
				d->_WriteData((unsigned char)ops[i].v);
		}
		unsigned l = 0, r = 0;
		d->_TickAndOutputStereo(l, r, 0x3f);
		std::printf("%u %u\n", l, r);
	}
	return 0;
}
