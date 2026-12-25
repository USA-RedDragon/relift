/// Part of relift, MIT licensed. The few pieces of MAME's device and memory
/// interfaces that MAME's V810 core (src/devices/cpu/v810, used unmodified)
/// needs, so v810-step can build it without the rest of MAME. Written for
/// relift; no MAME code. Memory is a callback table the stepper fills in.
#ifndef RELIFT_MAME_SHIM_EMU_H
#define RELIFT_MAME_SHIM_EMU_H

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <map>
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

#define ATTR_COLD
#define NAME(x) x, #x

enum endianness_t { ENDIANNESS_LITTLE, ENDIANNESS_BIG };

enum { AS_PROGRAM = 0, AS_IO = 2 };
enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };
enum { INPUT_LINE_NMI = 32 };
enum { STATE_GENPC = -1, STATE_GENPCBASE = -2, STATE_GENFLAGS = -3 };

template <typename T> constexpr T BIT(T x, int n) noexcept { return (x >> n) & T(1); }
template <typename T> constexpr T BIT(T x, int n, int w) noexcept { return (x >> n) & ((T(1) << w) - 1); }

inline u16 swapendian_int16(u16 v) { return u16((v >> 8) | (v << 8)); }
inline u32 swapendian_int32(u32 v) { return __builtin_bswap32(v); }

template <typename... A> std::string string_format(const char *f, A... a)
{
	char b[256];
	std::snprintf(b, sizeof b, f, a...);
	return b;
}

namespace util { class disasm_interface { public: virtual ~disasm_interface() = default; }; }

/// The bus the stepper gives the CPU: one table for both spaces.
struct shim_bus
{
	std::function<u32(int space, offs_t addr, int size)> read;
	std::function<void(int space, offs_t addr, int size, u32 value)> write;
};

shim_bus &shim_the_bus();

template <int Width, int Shift, int Offset, endianness_t E> struct memory_access
{
	struct specific
	{
		int space = AS_PROGRAM;
		u8 read_byte(offs_t a) { return u8(shim_the_bus().read(space, a, 1)); }
		u16 read_word(offs_t a) { return u16(shim_the_bus().read(space, a, 2)); }
		u32 read_dword(offs_t a) { return shim_the_bus().read(space, a, 4); }
		void write_byte(offs_t a, u8 v) { shim_the_bus().write(space, a, 1, v); }
		void write_word(offs_t a, u16 v) { shim_the_bus().write(space, a, 2, v); }
		void write_dword(offs_t a, u32 v) { shim_the_bus().write(space, a, 4, v); }
	};
	struct cache : specific {};
};

struct address_space_config
{
	address_space_config(const char *, endianness_t, int, int, int) {}
};

class shim_space
{
public:
	explicit shim_space(int n) : m_n(n) {}
	template <typename T> void cache(T &c) { c.space = m_n; }
	template <typename T> void specific(T &c) { c.space = m_n; }
private:
	int m_n;
};

class device_t;
class machine_config {};
struct device_type_impl { const char *shortname; const char *fullname; };
using device_type = const device_type_impl &;

#define DECLARE_DEVICE_TYPE(Type, Class) extern const device_type_impl Type;
#define DEFINE_DEVICE_TYPE(Type, Class, Short, Full) const device_type_impl Type{Short, Full};

template <typename Sig> class device_delegate;
template <typename R, typename... A> class device_delegate<R(A...)>
{
public:
	explicit device_delegate(device_t &) {}
	template <typename F> void set(F &&f) { m_f = std::forward<F>(f); }
	void resolve() {}
	bool isnull() const { return !m_f; }
	R operator()(A... a) { return m_f(a...); }
private:
	std::function<R(A...)> m_f;
};

class device_state_entry
{
public:
	device_state_entry(int index, const char *name, void *ptr, int size) : m_index(index), m_name(name), m_ptr(ptr), m_size(size) {}
	device_state_entry &formatstr(const char *) { return *this; }
	device_state_entry &noshow() { return *this; }
	int index() const { return m_index; }
	const char *name() const { return m_name; }
	void *ptr() const { return m_ptr; }
	int size() const { return m_size; }
private:
	int m_index;
	const char *m_name;
	void *m_ptr;
	int m_size;
};

class device_memory_interface
{
public:
	using space_config_vector = std::vector<std::pair<int, const address_space_config *>>;
};

class device_t
{
public:
	device_t() { states.reserve(128); }
	virtual ~device_t() = default;
	std::map<std::string, std::pair<void *, std::size_t>> saved;
	std::vector<device_state_entry> states;
	int *icount = nullptr;
	bool io_map = false;
};

/// The parts of cpu_device and its interfaces the V810 core uses.
class cpu_device : public device_t, public device_memory_interface
{
public:
	cpu_device(const machine_config &, device_type, const char *, device_t *, u32) {}

	virtual void device_start() {}
	virtual void device_reset() {}
	virtual u32 execute_min_cycles() const noexcept { return 1; }
	virtual u32 execute_max_cycles() const noexcept { return 1; }
	virtual void execute_run() {}
	virtual bool execute_input_edge_triggered(int) const noexcept { return false; }
	virtual void execute_set_input(int, int) {}
	virtual device_memory_interface::space_config_vector memory_space_config() const { return {}; }
	virtual void state_string_export(const device_state_entry &, std::string &) const {}
	virtual std::unique_ptr<util::disasm_interface> create_disassembler() { return nullptr; }

	bool has_configured_map(int n) const { return n == AS_IO && io_map; }
	bool has_space(int n) const { return n == AS_PROGRAM || (n == AS_IO && io_map); }
	shim_space space(int n) { return shim_space(n); }

	template <typename T> device_state_entry &state_add(int index, const char *name, T &v)
	{
		states.emplace_back(index, name, &v, int(sizeof(T)));
		return states.back();
	}
	template <typename T> void save_item(T &v, const char *name) { saved[name] = {&v, sizeof(T)}; }
	void set_icountptr(int &c) { icount = &c; }
	void standard_irq_callback(int, offs_t) {}
	void debugger_instruction_hook(offs_t) {}
	void debugger_wait_hook() {}
	void logerror(const char *, ...) const {}
};

#endif
