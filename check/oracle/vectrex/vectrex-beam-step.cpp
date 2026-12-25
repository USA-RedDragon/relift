#include "emu.h"

#define private public
#define protected public
#include "6522via.h"
#include "vectrex.h"
#undef private
#undef protected

#include <new>

namespace {

constexpr double CLOCK_HZ = 1500000.0;

struct runner {
	running_machine rm;
	scheduler_t sch;
	machine_config mc;
	cpu_device cpu;
	mc1408_device dac;
	ay8910_device ay;
	vector_device vec;
	vectrex_cart_slot_device cart;
	mos6522_device via;
	vectrex_state st;
	int last_index = 0;

	runner() : via(mc, "via6522_0", nullptr, 1500000), st(mc, "vectrex", "root")
	{
		sch.rm = &rm;
		rm.sched = &sch;
		device_t::g_machine = &rm;
		st.m_maincpu.p = &cpu;
		st.m_dac.p = &dac;
		st.m_ay8912.p = &ay;
		st.m_vector.p = &vec;
		st.m_cart.p = &cart;
		st.m_via6522_0.p = &via;
		via.readpa_handler().set([this] { return st.via_pa_r(); });
		via.readpb_handler().set([this] { return st.via_pb_r(); });
		via.writepa_handler().set([this](uint8_t d) { st.via_pa_w(d); });
		via.writepb_handler().set([this](uint8_t d) { st.via_pb_w(d); });
		via.ca2_handler().set([this](int s) { st.via_ca2_w(s); });
		via.cb2_handler().set([this](int s) { st.via_cb2_w(s); });
		via.irq_handler().set([this](int s) { st.via_irq(s); });
		via.device_start();
		st.vectrex_state::video_start();
		via.device_reset();
		last_index = st.m_point_index;
	}

	attotime at(uint64_t cycle) const { return via.clocks_to_attotime(cycle); }

	double cycles(attotime t) const { return (double)t.total() / (1e18 / CLOCK_HZ); }

	void drain()
	{
		while (last_index != st.m_point_index) {
			last_index = (last_index + 1) % NVECT;
			const auto &p = st.m_points[last_index];
			std::printf("P %.4f %d %d %d\n", cycles(rm.now), p.x, p.y, p.intensity);
		}
	}

	void run_to(attotime t)
	{
		while (sch.step_until(t))
			drain();
		rm.now = t;
	}

	void write(uint64_t cycle, unsigned reg, unsigned value)
	{
		run_to(at(cycle));
		st.via_w(reg, (uint8_t)value);
		drain();
	}
};

}

int main()
{
	runner &r = *new (std::calloc(1, sizeof(runner))) runner();
	std::printf("H %d %d %d %d\n", r.st.m_x_center, r.st.m_y_center, r.st.m_x_max, r.st.m_y_max);
	char cmd[16];
	unsigned long long cycle;
	unsigned reg, value;
	while (std::scanf("%15s", cmd) == 1) {
		if (cmd[0] == 'w') {
			if (std::scanf("%llu %u %u", &cycle, &reg, &value) != 3)
				return 1;
			r.write(cycle, reg & 15u, value & 255u);
		} else if (cmd[0] == 'e') {
			if (std::scanf("%llu", &cycle) != 1)
				return 1;
			r.run_to(r.at(cycle));
			r.drain();
			std::printf("E %llu\n", cycle);
		} else {
			return 1;
		}
	}
	return 0;
}
