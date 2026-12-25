//! The parts of MAME's device framework that the unmodified minx core
//! (src/devices/cpu/minx) uses, reduced to what one instruction at a time
//! needs: a flat 24-bit program space that logs every access, a cycle
//! counter and no-op debugger and save-state hooks. Part of relift, MIT.
#ifndef RELIFT_MINX_SHIM_EMU_H
#define RELIFT_MINX_SHIM_EMU_H

#include <cstdint>
#include <cstdio>
#include <memory>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

using u8 = uint8_t;
using u16 = uint16_t;
using u32 = uint32_t;
using offs_t = uint32_t;

#define ATTR_COLD
#define NAME(x) x, #x

enum endianness_t { ENDIANNESS_LITTLE, ENDIANNESS_BIG };
enum { AS_PROGRAM = 0 };
enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };
enum { STATE_GENPC = -1, STATE_GENPCBASE = -2, STATE_GENFLAGS = -3 };

class machine_config {};
class device_t {};

struct device_type_t {};
#define DECLARE_DEVICE_TYPE(type, cls) extern device_type_t type;
#define DEFINE_DEVICE_TYPE(type, cls, short, full) device_type_t type;

class address_space_config {
public:
    address_space_config(const char *, endianness_t, int, int, int) {}
};

/// One bus access the core made.
struct shim_access {
    bool write;
    uint32_t addr;
    uint8_t value;
};

/// The program space: reads come from `read_cb` (the harness's lazy random
/// memory), writes go to `write_cb`; both are logged.
class address_space {
public:
    uint8_t (*read_cb)(void *, uint32_t) = nullptr;
    void (*write_cb)(void *, uint32_t, uint8_t) = nullptr;
    void *ctx = nullptr;
    std::vector<shim_access> log;

    uint8_t read_byte(offs_t a) {
        a &= 0xFFFFFF;
        uint8_t v = read_cb(ctx, a);
        log.push_back({false, a, v});
        return v;
    }
    void write_byte(offs_t a, uint8_t v) {
        a &= 0xFFFFFF;
        write_cb(ctx, a, v);
        log.push_back({true, a, v});
    }
};

using space_config_vector = std::vector<std::pair<int, const address_space_config *>>;

struct device_memory_interface {
    using space_config_vector = ::space_config_vector;
};

class device_state_entry {
public:
    int index() const { return 0; }
    device_state_entry &formatstr(const char *) { return *this; }
    device_state_entry &noshow() { return *this; }
};

namespace util {
class disasm_interface {
public:
    class data_buffer {};
    virtual ~disasm_interface() = default;
    virtual u32 opcode_alignment() const = 0;
    virtual offs_t disassemble(std::ostream &stream, offs_t pc, const data_buffer &opcodes,
                               const data_buffer &params) = 0;
};
}

template <typename... T> std::string string_format(const char *, T...) { return std::string(); }

class cpu_device : public device_t {
public:
    cpu_device(const machine_config &, device_type_t, const char *, device_t *, uint32_t) {}
    virtual ~cpu_device() = default;

    address_space shim_space;
    int *shim_icount = nullptr;

protected:
    virtual void device_start() = 0;
    virtual void device_reset() = 0;
    virtual uint32_t execute_min_cycles() const noexcept = 0;
    virtual uint32_t execute_max_cycles() const noexcept = 0;
    virtual void execute_run() = 0;
    virtual void execute_set_input(int, int) = 0;
    virtual space_config_vector memory_space_config() const = 0;
    virtual void state_string_export(const device_state_entry &, std::string &) const = 0;
    virtual std::unique_ptr<util::disasm_interface> create_disassembler() = 0;

    address_space &space(int) { return shim_space; }
    template <typename T> void save_item(T &, const char *) {}
    template <typename T> device_state_entry &state_add(int, const char *, T &) {
        static device_state_entry e;
        return e;
    }
    void set_icountptr(int &c) { shim_icount = &c; }
    void debugger_instruction_hook(offs_t) {}
    void debugger_wait_hook() {}
    int standard_irq_callback(int, offs_t) { return 0; }
};

#endif
