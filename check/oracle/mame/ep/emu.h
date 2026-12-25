/// Part of relift, MIT licensed. The pieces of MAME's device, timer, memory,
/// sound and screen interfaces that MAME's Enterprise DAVE and NICK devices
/// (src/mame/enterprise, used unmodified) need, so ep-step can build them
/// without the rest of MAME. Written for relift; no MAME code. Time is a
/// count of attoseconds since the start of the run; timers fire from
/// shim_run_until in time order.
#ifndef RELIFT_MAME_EP_SHIM_EMU_H
#define RELIFT_MAME_EP_SHIM_EMU_H
#define __EMU_H__

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <string>
#include <utility>
#include <vector>

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using s8 = std::int8_t;
using s16 = std::int16_t;
using s32 = std::int32_t;
using s64 = std::int64_t;
using offs_t = u32;
using attoseconds_t = s64;

#define ATTR_COLD
#define NAME(x) x, #x
#define FUNC(x) &x, #x
#define TIMER_CALLBACK_MEMBER(name) void name(s32 param)

enum endianness_t { ENDIANNESS_LITTLE, ENDIANNESS_BIG };
enum { AS_PROGRAM = 0, AS_DATA = 1, AS_IO = 2 };
enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };

template <typename T> constexpr T BIT(T x, int n) noexcept { return (x >> n) & T(1); }

inline void osd_printf_info(const char *, ...) {}
[[noreturn]] inline void fatalerror(const char *f, ...)
{
	va_list a;
	va_start(a, f);
	std::vfprintf(stderr, f, a);
	va_end(a);
	std::exit(3);
}

struct attotime
{
	static constexpr s64 PER_SECOND = 1000000000000000000LL;
	s64 as = 0;
	bool forever = false;
	static constexpr attotime from_nsec(s64 ns) { attotime t; t.as = ns * 1000000000LL; return t; }
	static attotime from_hz(u32 hz) { attotime t; t.as = PER_SECOND / hz; return t; }
	static attotime from_ticks(u64 n, u32 hz) { attotime t; t.as = s64((__int128)n * PER_SECOND / hz); return t; }
	static const attotime never;
	static const attotime zero;
};
inline const attotime attotime::never = [] { attotime t; t.forever = true; return t; }();
inline const attotime attotime::zero = attotime();

struct emu_timer
{
	std::function<void(s32)> fn;
	bool armed = false;
	s64 expire = 0;
	s64 period = 0;
	s32 param = 0;
	void adjust(attotime start, s32 p = 0, attotime per = attotime::never);
};

struct shim_sched
{
	s64 now = 0;
	std::vector<std::unique_ptr<emu_timer>> timers;
};
shim_sched &shim_the_sched();

inline void emu_timer::adjust(attotime start, s32 p, attotime per)
{
	param = p;
	if (start.forever) {
		armed = false;
		return;
	}
	armed = true;
	expire = shim_the_sched().now + start.as;
	period = per.forever ? 0 : per.as;
}

/// Fire every timer due at or before t, earliest first (ties in allocation
/// order), then set the time to t.
inline void shim_run_until(s64 t)
{
	shim_sched &s = shim_the_sched();
	for (;;) {
		emu_timer *best = nullptr;
		for (auto &e : s.timers)
			if (e->armed && e->expire <= t && (!best || e->expire < best->expire))
				best = e.get();
		if (!best)
			break;
		s.now = best->expire;
		if (best->period)
			best->expire += best->period;
		else
			best->armed = false;
		best->fn(best->param);
	}
	s.now = t;
}

struct machine_config {};
using device_type = const char *;
#define DEFINE_DEVICE_TYPE(Type, Class, Short, Full) device_type const Type = Short;
#define DECLARE_DEVICE_TYPE(Type, Class) extern device_type const Type;

struct running_machine
{
	u32 sample_rate() const { return 48000; }
	const char *describe_context() const { return ""; }
};

#define STRUCT_MEMBER(s, m) s, #m

class device_t
{
public:
	device_t(const machine_config &, device_type, const char *, device_t *, u32 clock) : m_clock(clock) {}
	virtual ~device_t() = default;
	u32 clock() const { return m_clock; }
	running_machine &machine() { static running_machine m; return m; }
	template <typename... A> void save_item(A &&...) {}
	template <typename... A> void logerror(A &&...) {}
	template <typename T> emu_timer *timer_alloc(void (T::*m)(s32), const char *, T *obj)
	{
		auto t = std::make_unique<emu_timer>();
		t->fn = [m, obj](s32 p) { (obj->*m)(p); };
		emu_timer *r = t.get();
		shim_the_sched().timers.push_back(std::move(t));
		return r;
	}
	void start() { device_start(); }
	void reset() { device_reset(); }

protected:
	virtual void device_start() {}
	virtual void device_reset() {}
	virtual void device_clock_changed() {}

private:
	u32 m_clock;
};

class address_map;
struct address_map_constructor
{
	address_map_constructor() = default;
	template <typename F, typename T> address_map_constructor(F, const char *, T *) {}
};

struct address_map_entry
{
	template <typename A, typename B> address_map_entry &rw(A, const char *, B, const char *) { return *this; }
	template <typename A> address_map_entry &r(A, const char *) { return *this; }
	template <typename A> address_map_entry &w(A, const char *) { return *this; }
	address_map_entry &ram() { return *this; }
};

class address_map
{
public:
	address_map_entry &operator()(offs_t, offs_t) { return m_e; }

private:
	address_map_entry m_e;
};

struct address_space_config
{
	address_space_config() = default;
	address_space_config(const char *, endianness_t, int, int, int, address_map_constructor = address_map_constructor()) {}
};

/// One byte-wide space: a 64K array, or callbacks when set.
class address_space
{
public:
	std::vector<u8> mem = std::vector<u8>(0x10000, 0);
	std::function<u8(offs_t)> rd;
	std::function<void(offs_t, u8)> wr;
	u8 read_byte(offs_t a) { return rd ? rd(a) : mem[a & 0xffff]; }
	void write_byte(offs_t a, u8 v)
	{
		if (wr)
			wr(a, v);
		else
			mem[a & 0xffff] = v;
	}
};

class device_memory_interface
{
public:
	using space_config_vector = std::vector<std::pair<int, const address_space_config *>>;
	device_memory_interface(const machine_config &, device_t &) {}
	virtual ~device_memory_interface() = default;
	address_space &space(int n = 0) { return m_spaces[n & 3]; }

protected:
	virtual space_config_vector memory_space_config() const = 0;

private:
	address_space m_spaces[4];
};

/// A stream the caller fills: set m_samples, call the device's update, read
/// m_out (one vector per output, values put_int was given); with no
/// m_samples set it makes nothing.
class sound_stream
{
public:
	int m_samples = 0;
	std::vector<s32> m_out[2];
	void update() {}
	int samples() const { return m_samples; }
	void set_sample_rate(u32) {}
	void put_int(int o, int i, s32 v, s32)
	{
		if (o < 0 || o > 1 || i < 0)
			return;
		if (m_out[o].size() <= size_t(i))
			m_out[o].resize(size_t(i) + 1);
		m_out[o][size_t(i)] = v;
	}
};

class device_sound_interface
{
public:
	device_sound_interface(const machine_config &, device_t &) {}
	virtual ~device_sound_interface() = default;
	sound_stream *stream_alloc(int, int, u32) { return &m_stream; }

protected:
	virtual void sound_stream_update(sound_stream &) = 0;

private:
	sound_stream m_stream;
};

/// A devcb output: bind().set(f) stores f; calling it calls f if set.
template <typename... Args> class shim_devcb
{
public:
	struct binder
	{
		shim_devcb *p;
		template <typename F> void set(F f) { p->m_fn = f; }
	};
	explicit shim_devcb(device_t &) {}
	binder bind() { return binder{this}; }
	void operator()(Args... a)
	{
		if (m_fn)
			m_fn(a...);
	}

private:
	std::function<void(Args...)> m_fn;
};
using devcb_write_line = shim_devcb<int>;
using devcb_write8 = shim_devcb<u8>;

struct rgb_t
{
	u32 v = 0;
	rgb_t() = default;
	rgb_t(u8 r, u8 g, u8 b) : v((u32(r) << 16) | (u32(g) << 8) | b) {}
	operator u32() const { return v; }
	u8 r() const { return u8(v >> 16); }
	u8 g() const { return u8(v >> 8); }
	u8 b() const { return u8(v); }
};

struct rectangle {};

class bitmap_rgb32
{
public:
	void allocate(int w, int h)
	{
		m_w = w;
		m_h = h;
		m_px.assign(size_t(w) * h, 0xff00ffu);
	}
	int width() const { return m_w; }
	int height() const { return m_h; }
	u32 &pix(int y, int x = 0) { return m_px[size_t(y) * m_w + x]; }

private:
	int m_w = 0, m_h = 0;
	std::vector<u32> m_px;
};

inline void copybitmap(bitmap_rgb32 &, bitmap_rgb32 &, int, int, int, int, const rectangle &) {}

#endif
