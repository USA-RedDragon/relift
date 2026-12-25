from pathlib import Path
import re
import sys

CORE = Path("runtime/core/include/relift")
CPUS = {
    "A64": "arm64",
    "ARM32": "arm32",
    "SM83": "sm83",
    "Z80": "z80",
    "MIPS": "mips",
    "RSP": "rsp",
}


def table(headers, rows):
    print("| " + " | ".join(headers) + " |")
    print("| " + " | ".join("---" for _ in headers) + " |")
    for row in rows:
        print("| " + " | ".join(row) + " |")


def code(text):
    return f"`{text}`"


def text(path):
    return re.sub(r"/\*.*?\*/|//[^\n]*", "", path.read_text(), flags=re.S)


def macro(path, name):
    pattern = rf"^#define ({re.escape(name)}(?:\([^\n]*?\))?)(?=\s|$)"
    return re.search(pattern, text(path), re.M)[1]


def declarations(path):
    part = re.split(r"\bRL_RUNTIME_API\s+", text(path))[1:]
    for rest in part:
        match = re.match(r"([^;{}#]+?\(.*?\))(?=\s*(?:;|#))", rest, re.S)
        if match:
            signature = " ".join(match[1].split())
            name = re.search(r"\b(\w+)\(", signature)[1]
            yield name, signature


def functions(header, *names):
    available = dict(declarations(CORE / f"{header}.h"))
    for signature in re.findall(r"^static inline ([^\n]+\))\s*\{", text(CORE / f"{header}.h"), re.M):
        name = re.search(r"\b(\w+)\(", signature)[1]
        available[name] = signature
    return [available[name] for name in names] if names else list(available.values())


def macros(path, names):
    return [macro(path, name) for name in names.split()]


def cpu_macros(cpu, names):
    return macros(Path(f"runtime/cpus/{cpu}/include/relift/{cpu}/mod.h"), names)


def bindings():
    config = text(Path("relift/src/mods/cpus.rs"))
    rows = []
    assert set(re.findall(r"pub const (\w+): HookCpu", config)) == CPUS.keys()
    for label, cpu in CPUS.items():
        body = re.search(rf"pub const {label}: HookCpu = HookCpu \{{(.*?)\}};", config, re.S)[1]
        header, args, fargs, ret = re.search(
            r'header: "([^"]+)".*?args: (\d+).*?fargs: (\d+).*?ret: (\w+)', body, re.S
        ).groups()
        assert header == f"relift/{cpu}/mod.h"
        rows.append((label, code(header), args, fargs, {"true": "Yes", "false": "No"}[ret]))
    table(("CPU", "Header", "Integer argument slots", "Floating-point argument slots", "Result binding"), rows)


def guests():
    cli = Path("relift/src")
    check = text(cli / "mods/check.rs").split("fn compile_source(", 1)[1].split("let bases:", 1)[0]
    checked = dict(re.findall(r'"([^"]+)"\s*=>\s*\(\s*super::cpus::(\w+)', check))
    rows = []
    needle = r"mods::guest::read_project\(crate::mods::cpus::(\w+),"
    registered = {p.stem: m[1] for p in cli.rglob("*.rs") if (m := re.search(needle, text(p)))}
    staged = r"hook_mods\(HookCpu::(\w+),"
    for p in Path("guests").glob("*/stage/src/**/*.rs"):
        if m := re.search(staged, p.read_text()):
            registered[p.parts[1]] = m[1].upper()
    for guest, title, module, offset in (
        ("switch", "Switch and Switch 2", "`main`, `subsdk0`, and other loaded code modules", "From the module's start"),
        ("linux", "AArch64 Linux", "`main` and normalized library file names", "From the module's load address"),
        ("gb", "Game Boy and Game Boy Color", "`rom`", "ROM file offset"),
        ("gba", "Game Boy Advance", "`rom`", "ROM file offset mapped from `0x08000000`"),
        ("nds", "Nintendo DS", "`arm9`, `arm7`, `ov<ID>`, `arm7_ov<ID>`", "From the binary or overlay's load address"),
        ("sms", "Master System, Game Gear, and SG-1000", "`rom`", "ROM file offset after any copier header is removed"),
        ("n64", "Nintendo 64", "`rdram`", "Physical RDRAM offset mapped in kseg0"),
    ):
        if guest == "switch":
            source = text(cli / "mods/bundled.rs")
            cpu = re.search(r"read_for\(\w+,\s*\w+,\s*\w+,\s*&(?:super::)?cpus::(\w+)\)", source)[1]
        else:
            cpu = registered.pop(guest)
        if guest in checked:
            assert checked[guest] == cpu
        rows.append((title, cpu, module, offset, "Yes" if guest in checked else "No"))
    assert not registered, f"undocumented hook guests: {registered}"
    table(("Guest", "CPU", "Module", "Offset", "Offline `mods check`"), rows)


def symbols(group):
    core = CORE / "mod.h"
    if group == "hooks":
        yield "Bindings", cpu_macros("arm64", "RL_REG RL_ARG RL_FARG RL_RET")
        yield "Early return", macros(core, "rl_return rl_return_u64 rl_return_f32 rl_return_f64")
        for label, cpu, names in (
            ("A64", "arm64", "X SP W S D S_LANE rl_set_s rl_set_d rl_set_s_lane FLAG rl_set_flag"),
            ("ARM32", "arm32", "R SP FLAG rl_set_flag"),
            ("SM83", "sm83", "R SP rl_set_r FLAG rl_set_flag"),
            ("Z80", "z80", "R SP rl_set_r FLAG rl_set_flag"),
            ("MIPS", "mips", "R HI LO SP RA F32 F64 rl_set_f32 rl_set_f64 FLAG rl_set_flag"),
            ("RSP (header only)", "rsp", "R VR_LANE rl_set_vr_lane"),
        ):
            yield label, cpu_macros(cpu, names)
    elif group == "memory":
        for label, names in (
            ("Addresses", "RL_ADDR rl_ptr rl_guest_addr rl_stack_alloc"),
            ("Loads", "rl_u8 rl_u16 rl_u32 rl_u64 rl_f32 rl_f64"),
            ("Stores", "rl_put_u8 rl_put_u16 rl_put_u32 rl_put_u64 rl_put_f32 rl_put_f64"),
            ("Strings", "rl_str rl_streq"),
            ("Field views", "RL_GUEST_STRUCT RL_FIELD RL_SET"),
        ):
            yield label, macros(core, names)
        yield "Persistent allocation", functions("mods", "relift_guest_memory")
        for label, cpu, names in (
            ("A64 and MIPS calls", "arm64", "rl_call rl_call_f32 rl_call_f64"),
            ("ARM32 calls", "arm32", "rl_call"),
            ("Z80 calls", "z80", "rl_call rl_call_u16"),
        ):
            yield label, cpu_macros(cpu, names)
    elif group == "callbacks":
        yield "Pad filter", macros(core, "RL_PAD_FILTER") + functions("pad", "rl_pad_filter_add")
        yield "GPU constant patch", macros(core, "RL_PROGRAM_CONST") + functions("progconst", "rl_prog_const_add")
        yield "RomFS stand-in", macros(core, "RL_ROMFS_STAND_IN") + functions("romfs", "rl_romfs_stand_in_add")
        yield "Sound classification", macros(core, "RL_SOUND_CLASSES") + functions("pad_audio", "rl_pad_audio_classes")
    else:
        raise ValueError(group)


def enum_members(header, name):
    body = re.search(rf"enum {name}\s*{{([^}}]+)}};", text(CORE / f"{header}.h"))[1]
    for member in body.split(","):
        member = " ".join(member.split())
        if member:
            key, equal, value = member.partition(" = ")
            yield code(key), code(value) if equal else "Implicit"


def struct_fields(header, names):
    src = text(CORE / f"{header}.h")
    for name in names:
        body = re.search(rf"typedef struct {name}\s*{{([^}}]+)}}\s*{name};", src)[1]
        yield code(name), "; ".join(code(" ".join(field.split())) for field in body.split(";") if field.strip())


def settings():
    descriptions = {
        "bool": "Truth value for a bool.",
        "int": "`int64_t` for an integer.",
        "float": "`double` for a float setting.",
        "enum": "`uint32_t` index into the declared choices, starting at zero.",
        "is": "Truth value for the named enum choice.",
        "pressed": "Truth value when the action's press counter changed since this call site last read it.",
    }
    core = CORE / "mod.h"
    names = re.findall(r"^#define relift_setting_(\w+)\(", text(core), re.M)
    table(("C form", "Result"), ((code(macro(core, f"relift_setting_{name}")), descriptions[name]) for name in names))


match sys.argv[1:]:
    case ["guests"]:
        guests()
    case ["bindings"]:
        bindings()
    case ["functions", header, *names]:
        table(("C function",), ((code(signature),) for signature in functions(header, *names)))
    case ["settings"]:
        settings()
    case ["enum", header, name]:
        table((code(name), "Value"), enum_members(header, name))
    case ["structs", header, *names]:
        table(("C type", "Members"), struct_fields(header, names))
    case ["symbols", group]:
        table(("Use", "C form"), ((label, ", ".join(map(code, sigs))) for label, sigs in symbols(group)))
    case _:
        raise SystemExit("expected guests, bindings, settings, symbols, functions, enum, or structs")
