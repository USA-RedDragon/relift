/// Part of relift, MIT licensed. v810-step: runs one instruction (or takes
/// one interrupt, the NMI or the address trap) of MAME's V810 core, built
/// unmodified from the pinned MAME commit over the shim in emu.h, per
/// input line, over a sparse 32-bit memory that logs every write.
///
/// Input, one line per case, hexadecimal fields:
///   variant pc psw eipc eipsw fepc fepsw ecr pir tkcw chcw adtre
///   r1 .. r31 seed w0 w1 event arg
/// variant 0 is the V810, 1 the NVC. Memory bytes nothing wrote read as a
/// hash of seed and address; the halfwords w0 and w1 are at pc and pc + 2.
/// event 0 runs one instruction, 1 takes the interrupt of level arg, 2 the
/// NMI, 3 the address trap (ADTRE is set to pc); an entry runs the one
/// instruction at its handler too, a MOV r0, r0 placed there.
///
/// Output, one line per case:
///   pc psw eipc eipsw fepc fepsw ecr pir tkcw chcw adtre r1 .. r31
///   cycles halt halted writes {addr size value}...
#include "emu.h"
#include "v810.h"

#include <cinttypes>
#include <iostream>
#include <sstream>
#include <unordered_map>

shim_bus &shim_the_bus()
{
	static shim_bus b;
	return b;
}

static u64 mix(u64 x)
{
	x += 0x9e3779b97f4a7c15ull;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
	return x ^ (x >> 31);
}

struct Mem
{
	std::unordered_map<u32, u8> bytes;
	u64 seed = 0;
	std::vector<std::tuple<u32, int, u32>> writes;

	u8 get(u32 a)
	{
		auto it = bytes.find(a);
		if (it != bytes.end())
			return it->second;
		return u8(mix(seed ^ (u64(a) << 1)) >> 24);
	}
	u32 read(u32 a, int size)
	{
		u32 v = 0;
		for (int i = 0; i < size; i++)
			v |= u32(get(a + i)) << (8 * i);
		return v;
	}
	void write(u32 a, int size, u32 v, bool log)
	{
		for (int i = 0; i < size; i++)
			bytes[a + i] = u8(v >> (8 * i));
		if (log)
			writes.emplace_back(a, size, v);
	}
};

template <typename T> static T *saved(device_t &d, const char *name)
{
	return static_cast<T *>(d.saved.at(name).first);
}

int main()
{
	Mem mem;
	shim_the_bus().read = [&](int, offs_t a, int size) { return mem.read(a, size); };
	shim_the_bus().write = [&](int, offs_t a, int size, u32 v) { mem.write(a, size, v, true); };
	machine_config mc;
	v810_device v810(mc, "v810", nullptr, 20000000);
	nintendo_nvc_device nvc(mc, "nvc", nullptr, 20000000);
	cpu_device *cpus[2] = {&v810, &nvc};
	for (auto *c : cpus)
		c->device_start();
	std::string line;
	while (std::getline(std::cin, line))
	{
		std::istringstream in(line);
		std::vector<u64> f;
		std::string tok;
		while (in >> tok)
			f.push_back(std::stoull(tok, nullptr, 16));
		if (f.size() < 12 + 31 + 5)
			continue;
		cpu_device &c = *cpus[f[0] & 1];
		c.device_reset();
		u32 *reg = saved<u32>(c, "m_reg");
		*saved<u16>(c, "m_irq_state") = 0;
		*saved<bool>(c, "m_nmi_pending") = false;
		*saved<u8>(c, "m_nmi_line") = CLEAR_LINE;
		u32 pc = u32(f[1]);
		reg[64] = pc;
		const int sys[11] = {37, 32, 33, 34, 35, 36, 38, 39, 56, 57, -1};
		for (int i = 32; i < 64; i++)
			reg[i] = 0;
		for (int i = 0; sys[i] >= 0; i++)
			reg[sys[i]] = u32(f[2 + i]);
		reg[0] = 0;
		for (int i = 1; i < 32; i++)
			reg[i] = u32(f[11 + i]);
		mem.bytes.clear();
		mem.writes.clear();
		mem.seed = f[43];
		mem.write(pc, 2, u32(f[44]), false);
		mem.write(pc + 2, 2, u32(f[45]), false);
		u32 event = u32(f[46]), arg = u32(f[47]);
		if (event == 1)
		{
			mem.write(0xfffffe00 | (arg << 4), 2, 0, false);
			c.execute_set_input(int(arg), ASSERT_LINE);
		}
		else if (event == 2)
		{
			mem.write(0xffffffd0, 2, 0, false);
			c.execute_set_input(INPUT_LINE_NMI, ASSERT_LINE);
		}
		else if (event == 3)
			reg[57] = pc;
		*c.icount = 1;
		c.execute_run();
		int cycles = 1 - *c.icount;
		std::printf("%x", reg[64]);
		for (int i = 0; sys[i] >= 0; i++)
			std::printf(" %x", reg[sys[i]]);
		for (int i = 1; i < 32; i++)
			std::printf(" %x", reg[i]);
		std::printf(" %x %x %x %zx", cycles, int(*saved<bool>(c, "m_halt")), int(*saved<bool>(c, "m_halted")), mem.writes.size());
		for (auto &[a, s, v] : mem.writes)
			std::printf(" %x %x %x", a, s, v);
		std::printf("\n");
		if (event == 1)
			c.execute_set_input(int(arg), CLEAR_LINE);
		else if (event == 2)
			c.execute_set_input(INPUT_LINE_NMI, CLEAR_LINE);
	}
	return 0;
}
