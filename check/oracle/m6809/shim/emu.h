#ifndef RL_M6809_SHIM_EMU_H
#define RL_M6809_SHIM_EMU_H

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstdarg>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#define LSB_FIRST 1
#define ATTR_FORCE_INLINE __attribute__((always_inline))
#define ATTR_COLD
#define UNEXPECTED(x) (x)
#define NAME(x) x
template <typename T> constexpr T BIT(T x, int n) { return (x >> n) & T(1); }
#define fatalerror(...) do { std::fprintf(stderr, "fatalerror at %s:%d\n", __FILE__, __LINE__); std::abort(); } while (0)

enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };
enum { INPUT_LINE_NMI = 32 };
enum { AS_PROGRAM = 0, AS_OPCODES = 3 };
enum { ENDIANNESS_LITTLE = 0, ENDIANNESS_BIG = 1 };
enum { STATE_GENPC = 1000, STATE_GENPCBASE, STATE_GENFLAGS };

union PAIR16 {
	uint16_t w;
	struct { uint8_t l, h; } b;
};

struct rl_bus_hooks {
	uint8_t (*read)(uint16_t);
	void (*write)(uint16_t, uint8_t);
};
inline rl_bus_hooks g_rl_bus;

template <int AW, int DW, int AS, int E> struct memory_access {
	struct cache {
		uint8_t read_byte(uint16_t a) { return g_rl_bus.read(a); }
	};
	struct specific {
		uint8_t read_byte(uint16_t a) { return g_rl_bus.read(a); }
		void write_byte(uint16_t a, uint8_t v) { g_rl_bus.write(a, v); }
	};
};

struct address_space {
	template <class T> void cache(T &) {}
	template <class T> void specific(T &) {}
};

struct address_space_config {
	address_space_config(const char *, int, int, int) {}
};

namespace util {
struct disasm_interface {
	virtual ~disasm_interface() {}
};
}

struct machine_config {};
struct attotime {};
struct running_machine {
	const char *describe_context() const { return ""; }
	attotime time() const { return {}; }
};

using device_type = const char *;
#define DECLARE_DEVICE_TYPE(T, C) class C; extern const device_type T;
#define DEFINE_DEVICE_TYPE(T, C, S, F) const device_type T = S;

struct device_t;

struct devcb_write_line {
	explicit devcb_write_line(device_t &) {}
	int bind() { return 0; }
	void operator()(int) {}
};
struct devcb_read8 {
	devcb_read8(device_t &, int) {}
	int bind() { return 0; }
	bool isunset() const { return true; }
	uint8_t operator()(uint16_t) { return 0; }
};

struct device_state_entry {
	int m_index = 0;
	int index() const { return m_index; }
	device_state_entry &callimport() { return *this; }
	device_state_entry &noshow() { return *this; }
	device_state_entry &formatstr(const char *) { return *this; }
	device_state_entry &mask(uint64_t) { return *this; }
};

struct device_memory_interface {
	using space_config_vector = std::vector<std::pair<int, const address_space_config *>>;
};

struct device_t {
	running_machine m_machine;
	running_machine &machine() { return m_machine; }
};

inline std::string string_format(const char *fmt, ...) {
	char buf[256];
	va_list ap;
	va_start(ap, fmt);
	std::vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	return buf;
}
inline uint64_t attotime_to_clocks(const attotime &) { return 0; }

struct cpu_device : device_t, device_memory_interface {
	cpu_device(const machine_config &, device_type, const char *, device_t *, uint32_t) {}
	virtual ~cpu_device() {}

	virtual void device_start() {}
	virtual void device_reset() {}
	virtual void device_pre_save() {}
	virtual void device_post_load() {}
	virtual uint32_t execute_min_cycles() const noexcept { return 1; }
	virtual uint32_t execute_max_cycles() const noexcept { return 1; }
	virtual void execute_run() {}
	virtual void execute_set_input(int, int) {}
	virtual bool execute_input_edge_triggered(int) const noexcept { return false; }
	virtual uint64_t execute_clocks_to_cycles(uint64_t c) const noexcept { return c; }
	virtual uint64_t execute_cycles_to_clocks(uint64_t c) const noexcept { return c; }
	virtual space_config_vector memory_space_config() const { return {}; }
	virtual std::unique_ptr<util::disasm_interface> create_disassembler() { return nullptr; }
	virtual void state_import(const device_state_entry &) {}
	virtual void state_string_export(const device_state_entry &, std::string &) const {}

	address_space m_space;
	device_state_entry m_entry;
	address_space &space(int) { return m_space; }
	bool has_space(int) const { return false; }
	bool has_configured_map(int) const { return false; }
	template <class T> device_state_entry &state_add(int, const char *, T &) { return m_entry; }
	template <class T> void save_item(const T &) {}
	template <class T> void set_icountptr(T &) {}
	void standard_irq_callback(int, int) {}
	void debugger_instruction_hook(uint16_t) {}
	void debugger_exception_hook(int) {}
	void debugger_wait_hook() {}
	template <class... A> void logerror(const char *, A...) {}
};

#endif
