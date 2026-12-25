#ifndef RL_VX_SHIM_EMU_H
#define RL_VX_SHIM_EMU_H

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#define ATTR_COLD
#define NAME(x) x
#define FUNC(x) &x
#define TIMER_CALLBACK_MEMBER(name) void name(int param)
#define DECLARE_DEVICE_TYPE(T, C) class C; extern const device_type T;
#define DEFINE_DEVICE_TYPE(T, C, S, F) const device_type T = S;

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using s32 = int32_t;
using s64 = int64_t;
using offs_t = uint32_t;
using device_type = const char *;

enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };
enum { AS_PROGRAM = 0 };
constexpr int64_t ATTOSECONDS_PER_SECOND_V = 1000000000000000000LL;
#define ATTOSECONDS_PER_SECOND ATTOSECONDS_PER_SECOND_V

template <typename T> constexpr T BIT(T x, int n) { return (x >> n) & T(1); }

class attotime {
public:
	constexpr attotime() : m_t(0) {}
	static constexpr attotime from_total(__int128 t) { attotime a; a.m_t = t; return a; }
	static const attotime zero;
	static const attotime never;
	static attotime from_nsec(int64_t n) { return from_total(__int128(n) * 1000000000LL); }
	static attotime from_double(double d) { return from_total((__int128)(d * 1e18)); }
	static attotime from_hz(double hz) { return from_double(1.0 / hz); }
	bool is_never() const { return m_t >= (__int128(INT64_MAX) * 1000000000LL); }
	int64_t seconds() const { return (int64_t)(m_t / ATTOSECONDS_PER_SECOND_V); }
	int64_t attoseconds() const { return (int64_t)(m_t % ATTOSECONDS_PER_SECOND_V); }
	double as_double() const { return (double)seconds() + (double)attoseconds() * 1e-18; }
	__int128 total() const { return m_t; }
	attotime operator+(const attotime &o) const { return is_never() || o.is_never() ? never : from_total(m_t + o.m_t); }
	attotime operator-(const attotime &o) const { return from_total(m_t - o.m_t); }
	attotime operator/(int d) const { return from_total(m_t / d); }
	bool operator<=(const attotime &o) const { return m_t <= o.m_t; }
	bool operator<(const attotime &o) const { return m_t < o.m_t; }
	bool operator>(const attotime &o) const { return m_t > o.m_t; }
	bool operator>=(const attotime &o) const { return m_t >= o.m_t; }
	bool operator==(const attotime &o) const { return m_t == o.m_t; }
private:
	__int128 m_t;
};

inline const attotime attotime::zero = attotime();
inline const attotime attotime::never = attotime::from_total(__int128(INT64_MAX) * 1000000000LL);

struct rgb_t {
	uint32_t v = 0;
	rgb_t() = default;
	rgb_t(uint32_t x) : v(x) {}
	rgb_t(int r, int g, int b) : v(0xff000000u | (r << 16) | (g << 8) | b) {}
	static rgb_t white() { return rgb_t(255, 255, 255); }
	static rgb_t black() { return rgb_t(0, 0, 0); }
	operator uint32_t() const { return v; }
};

struct machine_config {};
struct device_t;
struct running_machine;

struct emu_timer {
	running_machine *rm = nullptr;
	std::function<void(int)> cb;
	attotime when = attotime::never;
	attotime period = attotime::never;
	int param = 0;
	uint64_t seq = 0;
	bool oneshot_free = false;
	void adjust(attotime delay, int p = 0, attotime per = attotime::never);
	attotime expire() const { return when; }
	attotime remaining() const;
	bool enabled() const { return !when.is_never(); }
};

struct timer_expired_delegate {
	std::function<void(int)> f;
	timer_expired_delegate() {}
	template <class T> timer_expired_delegate(void (T::*fn)(int), T *o) : f([o, fn](int p) { (o->*fn)(p); }) {}
};

struct scheduler_t;

struct running_machine {
	attotime now;
	uint64_t seq = 0;
	scheduler_t *sched = nullptr;
	bool side_effects_disabled() const { return false; }
	const char *describe_context() const { return ""; }
	attotime time() const { return now; }
	scheduler_t &scheduler() { return *sched; }
	uint32_t rand() { return 0x12345u; }
};

struct scheduler_t {
	running_machine *rm;
	std::vector<std::unique_ptr<emu_timer>> timers;
	emu_timer *timer_alloc(timer_expired_delegate d) {
		timers.push_back(std::make_unique<emu_timer>());
		emu_timer *t = timers.back().get();
		t->rm = rm;
		t->cb = d.f;
		return t;
	}
	void timer_set(attotime delay, timer_expired_delegate d, int param = 0) {
		emu_timer *t = timer_alloc(d);
		t->oneshot_free = true;
		t->adjust(delay, param);
	}
	bool step_until(attotime limit);
};

inline void emu_timer::adjust(attotime delay, int p, attotime per) {
	when = delay.is_never() ? attotime::never : rm->now + delay;
	seq = ++rm->seq;
	param = p;
	period = per;
}
inline attotime emu_timer::remaining() const { return when.is_never() ? attotime::never : when - rm->now; }

inline bool scheduler_t::step_until(attotime limit) {
	emu_timer *best = nullptr;
	for (auto &t : timers)
		if (!t->when.is_never() && t->when <= limit && (!best || t->when < best->when || (t->when == best->when && t->seq < best->seq)))
			best = t.get();
	if (!best)
		return false;
	rm->now = best->when;
	int p = best->param;
	bool once = best->oneshot_free;
	if (best->period.is_never())
		best->when = attotime::never;
	else {
		best->when = best->when + best->period;
		best->seq = ++rm->seq;
	}
	if (once)
		best->when = attotime::never;
	if (best->cb)
		best->cb(p);
	return true;
}

struct device_t {
	machine_config *mc;
	device_type type;
	const char *m_tag;
	uint32_t m_clock;
	static running_machine *g_machine;
	device_t(const machine_config &c, device_type t, const char *tag, device_t *, uint32_t clk) : type(t), m_tag(tag), m_clock(clk) {}
	virtual ~device_t() {}
	virtual void device_start() {}
	virtual void device_reset() {}
	virtual void machine_start() {}
	virtual void video_start() {}
	running_machine &machine() const { return *g_machine; }
	const char *tag() const { return m_tag; }
	uint32_t clock() const { return m_clock; }
	attotime clocks_to_attotime(uint64_t n) const {
		int64_t period = ATTOSECONDS_PER_SECOND_V / m_clock;
		return attotime::from_total((__int128)period * n);
	}
	uint64_t attotime_to_clocks(const attotime &t) const {
		int64_t period = ATTOSECONDS_PER_SECOND_V / m_clock;
		return (uint64_t)(t.total() / period);
	}
	template <class T, class U> emu_timer *timer_alloc(void (T::*fn)(int), U *o) {
		T *t = static_cast<T *>(o);
		return machine().scheduler().timer_alloc(timer_expired_delegate(fn, t));
	}
	template <class T> void save_item(const T &) {}
	template <class... A> void logerror(const char *, A...) {}
};
inline running_machine *device_t::g_machine = nullptr;

struct address_map {
	struct entry {
		template <class... A> entry &rw(A...) { return *this; }
		entry &ram() { return *this; }
		entry &rom() { return *this; }
		entry &noprw() { return *this; }
		entry &mirror(int) { return *this; }
		entry &share(const char *) { return *this; }
	};
	entry e;
	entry &operator()(int, int) { return e; }
};

struct devcb_write_line {
	std::function<void(int)> f;
	explicit devcb_write_line(device_t &) {}
	struct proxy {
		devcb_write_line *h;
		void set(std::function<void(int)> g) { h->f = g; }
	};
	proxy bind() { return proxy{this}; }
	void operator()(int s) { if (f) f(s); }
};
struct devcb_write8 {
	std::function<void(uint8_t)> f;
	explicit devcb_write8(device_t &) {}
	struct proxy {
		devcb_write8 *h;
		void set(std::function<void(uint8_t)> g) { h->f = g; }
	};
	proxy bind() { return proxy{this}; }
	void operator()(uint8_t s) { if (f) f(s); }
};
struct devcb_read8 {
	std::function<uint8_t()> f;
	devcb_read8(device_t &, int) {}
	struct proxy {
		devcb_read8 *h;
		void set(std::function<uint8_t()> g) { h->f = g; }
	};
	proxy bind() { return proxy{this}; }
	bool isunset() const { return !f; }
	uint8_t operator()() { return f(); }
};

struct driver_device;

struct ioport_port_s {
	int val = 0x80;
	int read() const { return val; }
};
struct ioport_ptr {
	ioport_port_s *p;
	ioport_port_s *operator->() { return p; }
};
struct required_ioport {
	ioport_port_s s;
	required_ioport(device_t &, const char *) {}
	ioport_port_s *operator->() { return &s; }
};
template <int N> struct optional_ioport_array {
	ioport_port_s s[N];
	optional_ioport_array(device_t &, std::initializer_list<const char *>) {}
	ioport_port_s *operator[](int i) { return &s[i]; }
};
template <class T> struct required_shared_ptr {
	T buf[0x400] = {};
	required_shared_ptr(device_t &, const char *) {}
	T &operator[](int i) { return buf[i]; }
};
template <class T> struct required_device {
	T *p = nullptr;
	required_device(device_t &, const char *) {}
	T *operator->() const { return p; }
};
template <class T> struct optional_device {
	T *p = nullptr;
	optional_device(device_t &, const char *) {}
	T *operator->() const { return p; }
	T &operator*() const { return *p; }
	explicit operator bool() const { return p != nullptr; }
};

struct cpu_device {
	struct space_s_t {
		template <class... A> void install_readwrite_handler(A...) {}
		template <class... A> void install_read_handler(A...) {}
	} sp;
	space_s_t &space(int) { return sp; }
	attotime cycles_to_attotime(uint64_t c) const { return attotime::from_total((__int128)(ATTOSECONDS_PER_SECOND_V / 1500000) * c); }
	uint32_t clock() const { return 6000000; }
	uint64_t clocks_to_cycles(uint64_t c) const { return c / 4; }
	void set_input_line(int, int) {}
	void pulse_input_line(int, attotime) {}
	attotime minimum_quantum_time() const { return attotime::zero; }
};
struct mc1408_device {
	void write(int) {}
};
struct ay8910_device {
	void address_w(uint8_t) {}
	void data_w(uint8_t) {}
	uint8_t data_r() { return 0xff; }
};
struct vectrex_cart_slot_device {
	bool exists() const { return false; }
	int get_type() const { return 0; }
	int get_vec3d() const { return 0; }
	void write_bank(uint8_t) {}
	uint8_t read_rom(offs_t) { return 0xff; }
	void write_ram(offs_t, uint8_t) {}
};
struct device_slot_interface {};
enum { VECTREX_SRAM = 2, VEC3D_MINEST = 1, VEC3D_CCOAST = 2, VEC3D_NARROW = 3 };

template <class... A> inline int read8sm_delegate(A...) { return 0; }
template <class... A> inline int write8sm_delegate(A...) { return 0; }

struct driver_device : device_t {
	ioport_port_s ip;
	driver_device(const machine_config &c, device_type t, const char *tag) : device_t(c, t, tag, nullptr, 0) {}
	ioport_ptr ioport(const char *) { return ioport_ptr{&ip}; }
};

#endif
