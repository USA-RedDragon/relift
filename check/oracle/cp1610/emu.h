#ifndef RELIFT_CP1610_ORACLE_EMU_H
#define RELIFT_CP1610_ORACLE_EMU_H

#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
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
#define DEFINE_DEVICE_TYPE(a, b, c, d)
#define DECLARE_DEVICE_TYPE(a, b)
#define NAME(x) x

enum { AS_PROGRAM = 0 };
enum endianness_t { ENDIANNESS_LITTLE, ENDIANNESS_BIG };
enum { CLEAR_LINE = 0, ASSERT_LINE = 1 };
enum { INPUT_LINE_NMI = 32 };
enum { STATE_GENPC = -1, STATE_GENPCBASE = -2, STATE_GENFLAGS = -3 };

class machine_config {};
class device_t {};

struct address_space_config {
    address_space_config(const char *, endianness_t, int, int, int) {}
};

struct bus_event {
    uint16_t addr;
    uint16_t value;
    bool write;
};

class address_space {
public:
    std::map<uint16_t, uint16_t> mem;
    std::map<uint16_t, uint16_t> initial;
    std::vector<bus_event> log;
    std::function<uint16_t()> fresh;

    uint16_t peek(uint16_t a) {
        auto it = mem.find(a);
        if (it != mem.end())
            return it->second;
        uint16_t v = fresh();
        mem[a] = v;
        initial[a] = v;
        return v;
    }
    uint16_t read_word(offs_t a) {
        uint16_t v = peek(uint16_t(a));
        log.push_back({uint16_t(a), v, false});
        return v;
    }
    void write_word(offs_t a, uint16_t v) {
        mem[uint16_t(a)] = v;
        log.push_back({uint16_t(a), v, true});
    }
};

struct device_state_entry {
    int index() const { return 0; }
};

struct state_entry_ref {
    state_entry_ref &formatstr(const char *) { return *this; }
    state_entry_ref &noshow() { return *this; }
};

namespace util {
class disasm_interface {
public:
    class data_buffer {};
    virtual ~disasm_interface() = default;
    virtual u32 opcode_alignment() const = 0;
    virtual offs_t disassemble(std::ostream &stream, offs_t pc, const data_buffer &opcodes, const data_buffer &params) = 0;
};
}

template <typename T>
inline std::string string_format(const char *, T...) {
    return std::string();
}

template <typename R, typename... A>
class devcb_fn {
public:
    std::function<R(A...)> fn;
    template <typename O>
    devcb_fn(O &, R d) : fn([d](A...) { return d; }) {}
    R operator()(A... a) { return fn(a...); }
    devcb_fn &bind() { return *this; }
};

class devcb_write16 {
public:
    std::function<void(uint16_t)> fn = [](uint16_t) {};
    template <typename O>
    explicit devcb_write16(O &) {}
    void operator()(uint16_t v) { fn(v); }
    devcb_write16 &bind() { return *this; }
};

using devcb_read8 = devcb_fn<uint8_t, int>;
using devcb_read16 = devcb_fn<uint16_t>;

class device_memory_interface {
public:
    using space_config_vector = std::vector<std::pair<int, const address_space_config *>>;
};

class cpu_device : public device_t, public device_memory_interface {
public:
    address_space bus;

    cpu_device(const machine_config &, int, const char *, device_t *, uint32_t) {}
    virtual ~cpu_device() = default;

protected:
    virtual void device_start() {}
    virtual void device_reset() {}
    virtual uint32_t execute_min_cycles() const noexcept { return 1; }
    virtual uint32_t execute_max_cycles() const noexcept { return 1; }
    virtual bool execute_input_edge_triggered(int) const noexcept { return false; }
    virtual void execute_run() {}
    virtual void execute_set_input(int, int) {}
    virtual space_config_vector memory_space_config() const { return {}; }
    virtual void state_string_export(const device_state_entry &, std::string &) const {}
    virtual std::unique_ptr<util::disasm_interface> create_disassembler() { return nullptr; }

    address_space &space(int) { return bus; }
    template <typename T>
    void save_item(T &) {}
    template <typename T>
    state_entry_ref state_add(int, const char *, T &) { return state_entry_ref(); }
    void set_icountptr(int &) {}
    template <typename... T>
    void logerror(const char *, T...) {}
    void debugger_instruction_hook(offs_t) {}
    void standard_irq_callback(int, offs_t) {}
};

#define CP1610 0

#endif
