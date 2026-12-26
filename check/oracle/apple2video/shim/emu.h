#ifndef RL_A2V_SHIM_EMU_H
#define RL_A2V_SHIM_EMU_H

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <iterator>
#include <memory>
#include <utility>
#include <vector>

#define ATTR_COLD
#define NAME(x) x
#define DECLARE_DEVICE_TYPE(T, C) class C; extern const device_type T;
#define DEFINE_DEVICE_TYPE(T, C, S, F) const device_type T = S;

#define INPUT_PORTS_START(name) void a2v_ports_##name() {
#define INPUT_PORTS_END }
#define INPUT_PORTS_NAME(name) (&a2v_ports_##name)
#define PORT_START(tag) (void)0;
#define PORT_INCLUDE(name) (void)0;
#define PORT_MODIFY(tag) (void)0;
#define PORT_CONFNAME(mask, def, name) (void)0;
#define PORT_CONFSETTING(value, name) (void)0;

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using u64 = uint64_t;
using device_type = const char *;
using ioport_constructor = void (*)();

template <typename T> constexpr T BIT(T x, int n) { return (x >> n) & T(1); }

struct rgb_t {
	uint32_t v = 0;
	rgb_t() = default;
	rgb_t(int r, int g, int b) : v(0xff000000u | (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b)) {}
	static rgb_t black() { return rgb_t(0, 0, 0); }
	uint8_t r() const { return (v >> 16) & 0xff; }
	uint8_t g() const { return (v >> 8) & 0xff; }
	uint8_t b() const { return v & 0xff; }
};

struct machine_config {};

struct attotime {
	int64_t ns = 0;
	attotime operator*(int k) const { return attotime{ns * k}; }
	int64_t seconds() const { return ns / 1000000000LL; }
};

struct rectangle {
	int m_min_x, m_max_x, m_min_y, m_max_y;
	rectangle(int min_x, int max_x, int min_y, int max_y) : m_min_x(min_x), m_max_x(max_x), m_min_y(min_y), m_max_y(max_y) {}
	int left() const { return m_min_x; }
	int right() const { return m_max_x; }
	int top() const { return m_min_y; }
	int bottom() const { return m_max_y; }
};

class bitmap_ind16 {
public:
	bitmap_ind16(int w, int h) : m_w(w), m_h(h), m_px(size_t(w) * h) {}
	uint16_t &pix(int y, int x) { return m_px[size_t(y) * m_w + x]; }
	uint16_t &pix(int y) { return m_px[size_t(y) * m_w]; }
	int bpp() const { return 16; }
	void fill(uint16_t v) { std::fill(m_px.begin(), m_px.end(), v); }
private:
	int m_w, m_h;
	std::vector<uint16_t> m_px;
};

class bitmap_rgb32 {
public:
	bitmap_rgb32(int w, int h) : m_w(w), m_px(size_t(w) * h) {}
	uint32_t &pix(int y) { return m_px[size_t(y) * m_w]; }
private:
	int m_w;
	std::vector<uint32_t> m_px;
};

struct running_machine {
	attotime now;
	attotime time() const { return now; }
};

struct screen_device {
	uint64_t frame = 0;
	uint64_t frame_number() const { return frame; }
	int width() const { return 910; }
	int height() const { return 262; }
	int hpos() const { return 0; }
	int vpos() const { return 0; }
	void update_partial(int, int) {}
};

class device_t {
public:
	device_t(const machine_config &, device_type, const char *, device_t *, uint32_t) {}
	virtual ~device_t() = default;
	running_machine &machine() { return *m_machine; }
	running_machine *m_machine = nullptr;
	template <typename T> void save_item(const T &) {}
	virtual void device_start() {}
	virtual void device_reset() {}
	virtual ioport_constructor device_input_ports() const { return nullptr; }
};

class device_palette_interface {
public:
	device_palette_interface(const machine_config &, device_t &) {}
	virtual ~device_palette_interface() = default;
	virtual uint32_t palette_entries() const noexcept = 0;
	void set_pen_color(int i, rgb_t c) { m_pens[i] = c; }
	rgb_t pen_color(int i) const { return m_pens[i]; }
private:
	rgb_t m_pens[256];
};

class device_video_interface {
public:
	device_video_interface(const machine_config &, device_t &) {}
	screen_device &screen() { return m_screen; }
	screen_device m_screen;
};

struct optional_ioport {
	uint32_t value = 0;
	optional_ioport(device_t &, const char *) {}
	uint32_t read_safe(uint32_t) const { return value; }
};

template <typename F> class device_delegate;
template <typename R, typename... A> class device_delegate<R(A...)> {
public:
	device_delegate(device_t &) {}
	bool isnull() const { return true; }
	void resolve() {}
	template <typename... T> void set(T &&...) {}
	void operator()(A...) const {}
};

#endif
