"""Check typed uses and local symbols, not C spellings. See ownership.md."""

from collections import defaultdict
from functools import cache
import json
import mmap
import os
import platform
from pathlib import Path
import shlex
import subprocess
import tempfile


WINDOW = "core/window.c"
XFB = "guests/gc/gxvk.c"
SMS = "guests/sms/sms.c"
MENU = "core/menu.c"


def units(root):
    for directory, dirs, files in os.walk(root):
        relative = Path(directory).relative_to(root)
        dirs[:] = sorted(
            d for d in dirs
            if d not in {"build", "third_party", "__pycache__"}
            and relative / d != Path("host/wasm")
        )
        for name in sorted(files):
            if name.endswith(".c"):
                yield (relative / name).as_posix()


@cache
def teak_include(root):
    flags = subprocess.check_output(
        ["make", "--no-print-directory", "-s", "charter-teak-include"],
        cwd=root,
        text=True,
    )
    return shlex.split(flags)


def compiler(root, unit):
    args = [
        "clang",
        "-std=gnu11",
        "-D_GNU_SOURCE",
        "-Wno-unknown-attributes",
        "-Werror=implicit-function-declaration",
        "-Icore/include",
        "-Icore",
        "-Icore/tests",
        "-I../gpus/flipperc/include",
    ]
    if platform.machine() in ("x86_64", "AMD64"):
        args.append("-mcx16")
    if unit.startswith("cpus/ppc/"):
        args += ["-Icpus/ppc", "-Icpus/ppc/include"]
    if unit.startswith("hosts/ps4/"):
        args += [
            "-DRL_CODE_WINDOWS",
            "-Ihosts/ps4",
            "-Iguests/gc",
            "-Iguests/gc/run",
            "-Iguests/gc/run/include",
            "-Icpus/ppc",
            "-Icpus/ppc/include",
        ]
    if unit.startswith("core/tests/android/"):
        args.append("-D__ANDROID__")
    if unit.startswith("host/wii/"):
        args += ["-Ihost/wii/tests/stub", "-DRL_CARTRIDGE", "-DRL_NO_DEBUG_STUB", "-DRL_NO_NATIVE_EXEC"]
    if unit == "tests/pacing/probe.c":
        args.append('-DPACING_SOURCE="pacing.c"')
    if unit.startswith("gpuapi/vk/"):
        guest = "switch"
    elif unit.startswith("guests/"):
        guest = unit.split("/")[1]
    else:
        guest = Path(unit).stem
    cpu = {
        "gba": "arm32",
        "n64": "mips",
        "gc": "ppc",
        "sms": "z80",
        "vectrex": "m6809",
        "ngp": "tlcs900h",
        "ws": "v30mz",
        "odyssey2": "mcs48",
        "pokemini": "s1c88",
        "channelf": "f8",
        "supervision": "mos6502",
        "c64": "mos6502",
        "pce": "mos6502",
        "apple2": "mos6502",
        "nes": "mos6502",
        "vb": "v810",
        "gb": "sm83",
        "linux": "x64",
        "orbis": "x64",
        "switch": "arm64",
        "nds": "arm32",
        "3ds": "arm32",
        "vita": "arm32",
        "ps1": "r3000a",
        "ps2": "r5900",
        "psp": "allegrex",
        "xbox": "x86",
        "wiiu": "ppc",
    }.get(guest)
    if cpu:
        args += [f"-Icpus/{cpu}", f"-Icpus/{cpu}/include"]
    if guest in {"nds", "3ds"}:
        args += teak_include(root)
    if guest in {"sms", "vectrex"}:
        args += ["-Ithird_party/emu2149"]
    if guest == "vectrex":
        args += ["-Ichips/via6522"]
    if guest == "c64":
        args += ["-Ichips/cia", "-Ichips/vic2", "-Ichips/sid"]
    args += [
        f"-Iguests/{guest}",
        f"-Iguests/{guest}/run",
        f"-Iguests/{guest}/run/include",
        f"-Iguests/{guest}/include",
        "-Icpus/rsp",
        "-Icpus/rsp/include",
        "-Iguests/gb/exact",
        "-Iguests/gb/exact/include",
        "-Igpuapi/vk",
        "-Igpuapi/vk/gen",
        "-Iguests/switch/vk",
        "-Iguests/switch/nvn",
    ]
    return args


def dependencies(root, unit):
    result = subprocess.run(
        [*compiler(root, unit), "-MM", "-MG", "-MT", "unit", unit],
        cwd=root,
        capture_output=True,
        text=True,
    )
    paths = shlex.split(result.stdout.partition(":")[2].replace("\\\n", " "))
    deps = {
        os.path.relpath(p, root) if os.path.isabs(p) else os.path.normpath(p)
        for p in paths
    }
    return deps, result.stderr if result.returncode else ""


LOCAL = {
    WINDOW: ("S01", ("window_session_run", "session_body", "session_done")),
    XFB: ("S02", ("deliver_xfb_frame",)),
    SMS: ("S04", ("cart_ram", "cart_ram_read", "cart_ram_write", "cart_ram_offset")),
    MENU: ("S08", ("output_capabilities", "rl_audio_outputs")),
}


def linkage(root, unit):
    step, names = LOCAL[unit]
    with tempfile.TemporaryDirectory() as work:
        obj = Path(work) / "owner.o"
        subprocess.run(
            [*compiler(root, unit), "-O0", "-c", unit, "-o", obj],
            cwd=root,
            check=True,
            capture_output=True,
            text=True,
        )
        symbols = subprocess.check_output(["nm", "-P", obj], text=True)
    local = {
        name.removeprefix("_")
        for name, binding, *_ in map(str.split, symbols.splitlines())
        if binding == "t"
    }
    return [
        f"{step} {unit}: {name} must have internal linkage"
        for name in names
        if name not in local
    ]


def walk(node, parents=()):
    yield node, parents
    for child in node.get("inner", ()):
        yield from walk(child, (*parents, node))


def uncast(node):
    while node.get("kind") in ("ImplicitCastExpr", "ParenExpr"):
        node = node["inner"][0]
    return node


def reference(node):
    decl = node.get("referencedDecl", {})
    return decl.get("name") if decl.get("kind") == "FunctionDecl" else None


def callee(node):
    if node.get("kind") == "CallExpr":
        return reference(uncast(node["inner"][0]))
    return None


def context(parents):
    return next(
        p
        for p in reversed(parents)
        if p.get("kind") not in ("ImplicitCastExpr", "ParenExpr")
    )


def variable(expr):
    return uncast(expr).get("referencedDecl", {}).get("id")


def const_result(decl, target):
    """Declaration ID of the immutable result, not a same-named local."""
    for node, _ in walk(decl):
        if (
            node.get("kind") == "VarDecl"
            and node.get("inner")
            and node["type"]["qualType"].startswith("const ")
            and callee(node["inner"][0]) == target
        ):
            return node["id"]
    return None


def image_copies(decl, fields):
    """Allow exactly the bytes read for this machine and its mapper extent."""
    params = [n for n in decl["inner"] if n.get("kind") == "ParmVarDecl"]
    if len(params) != 3 or not params[2]["type"]["qualType"].startswith("const "):
        return set()
    machine, length = params[0]["id"], params[2]["id"]
    reads = [n["inner"][1:] for n, _ in walk(decl) if callee(n) == "fread"]
    if len(reads) != 1:
        return set()
    image, size, count, _ = reads[0]
    if (
        uncast(size).get("value") != "1"
        or variable(count) != length
        or uncast(image).get("referencedDecl", {}).get("kind") != "VarDecl"
    ):
        return set()
    allowed = set()
    for node, _ in walk(decl):
        if callee(node) == "memcpy":
            dest, src, amount = map(uncast, node["inner"][1:])
            if (
                fields.get(dest.get("referencedMemberDecl")) == ("sms", "cart_ram")
                and variable(dest["inner"][0]) == machine
                and variable(src) == variable(image)
                and variable(amount) == length
            ):
                allowed.add(dest["id"])
    return allowed


def storage_use(owner, node, parents, bound, copies):
    parent = context(parents)
    if owner == ("guests/sms/run/run.c", "battery_mount"):
        return node["id"] in copies
    if owner == ("guests/sms/run/run.c", "sms_battery_flush"):
        return (
            callee(parent) in ("rl_file_save_write", "rl_file_save_write_exclusive")
            and uncast(parent["inner"][2]) is node
            and bound
            and variable(parent["inner"][3]) == bound
        )
    if owner == (SMS, "cart_ram"):
        return parent.get("kind") == "InitListExpr"
    if (
        parent.get("kind") != "ArraySubscriptExpr"
        or uncast(parent["inner"][0]) is not node
    ):
        return False

    outer = context(parents[: next(i for i, p in enumerate(parents) if p is parent)])
    index = uncast(parent["inner"][1])
    if owner == (SMS, "cart_ram_read"):
        return callee(index) == "cart_ram_offset" and outer.get("kind") == "ReturnStmt"
    return (
        owner == (SMS, "cart_ram_write")
        and bound
        and variable(index) == bound
        and outer.get("opcode") in ("!=", "=")
        and uncast(outer["inner"][0]) is parent
    )


def masks_address(expr):
    value = uncast(expr)
    if value.get("kind") != "BinaryOperator" or value["opcode"] != "&":
        return False
    addr, mask = map(uncast, value["inner"])
    if (
        addr.get("referencedDecl", {}).get("kind") != "ParmVarDecl"
        or mask.get("opcode") != "-"
    ):
        return False
    length, one = map(uncast, mask["inner"])
    return length.get("name") == "len" and one.get("value") == "1"


def reaches(edges, targets):
    result = set(targets)
    while True:
        more = {fn for fn, refs in edges.items() if refs & result} - result
        if not more:
            return result
        result.update(more)


def top_level(ast):
    """Read Clang's JSON dump one top-level declaration at a time."""
    with mmap.mmap(ast.fileno(), 0, access=mmap.ACCESS_READ) as data:
        children = b'\n  "inner": [\n'
        start = data.find(children)
        if start == -1:
            return
        start += len(children)
        while data[start : start + 3] != b"  ]":
            end = data.find(b"\n    }", start)
            if end == -1:
                raise ValueError("incomplete Clang declaration")
            end += len(b"\n    }")
            header = data.find(b'\n      "inner": [', start, end)
            literal_data = (
                end - start > 1 << 20
                and header != -1
                and data.find(b'"kind": "VarDecl"', start, header) != -1
                and all(
                    data.find(ref, header, end) == -1
                    for ref in (b'"kind": "DeclRefExpr"', b'"kind": "MemberExpr"')
                )
            )
            if literal_data:
                yield json.loads(data[start:header].rstrip().removesuffix(b",") + b"}")
            else:
                yield json.loads(data[start:end])
            newline = data.find(b"\n", end)
            if newline == -1:
                raise ValueError("incomplete Clang translation unit")
            start = newline + 1


class DeliveryGraph:
    """Link the GC runtime's function and global pointer references."""

    def __init__(self):
        self.edges = defaultdict(set)
        self.publications = set()
        self.definitions = {}

    def problems(self):
        decoded = reaches(self.edges, {(None, "gx_scanline")})
        published = reaches(self.edges, self.publications)
        return sorted(
            f"S02 {self.definitions[s]}: {s[1]}: field delivery belongs to deliver_xfb_frame"
            for s in decoded & published
        )


def check_ast(unit, ast, graph):
    fields = {}
    ids = {}
    problems = []
    source = unit
    seen = set()
    for decl in top_level(ast):
        loc = decl.get("loc", {})
        source = loc.get("file", source)
        if decl.get("kind") == "RecordDecl":
            fields.update(
                {
                    field["id"]: (decl.get("name"), field.get("name"))
                    for field in decl.get("inner", ())
                    if field.get("kind") == "FieldDecl"
                }
            )
        if decl.get("kind") not in ("VarDecl", "FunctionDecl") or "name" not in decl:
            continue
        scope = unit if decl.get("storageClass") == "static" else None
        name = decl.get("mangledName", decl["name"])
        symbol = ids[decl["id"]] = ids.get(decl.get("previousDecl"), (scope, name))
        if not decl.get("inner"):
            continue
        if decl["kind"] == "FunctionDecl" and not any(
            c.get("kind") == "CompoundStmt" for c in decl["inner"]
        ):
            continue
        fn = decl.get("name")

        owner = (os.path.normpath(source), fn)
        refs, calls, slots = [], [], []
        dependencies = set()
        publishes = False
        bound, copies = None, set()
        if owner == (SMS, "cart_ram_write"):
            bound = const_result(decl, "cart_ram_offset")
        elif owner in (
            ("guests/sms/run/run.c", "sms_run_saved"),
            ("guests/sms/run/run.c", "sms_battery_flush"),
        ):
            bound = const_result(decl, "battery_size")
        elif owner == ("guests/sms/run/run.c", "battery_mount"):
            copies = image_copies(decl, fields)

        def deny(step, reason):
            problems.append(f"{step} {unit}: {fn}: {reason}")

        for node, parents in walk(decl):
            kind = node.get("kind")
            ref = reference(node)
            if ref:
                refs.append(ref)
            if kind == "DeclRefExpr":
                target = ids.get(
                    node["referencedDecl"]["id"], (None, ref) if ref else None
                )
                if target is not None:
                    dependencies.add(target)
            if kind == "ReturnStmt" and owner == (
                "guests/sms/run/run.c",
                "battery_size",
            ):
                value = uncast(node["inner"][0])
                if value.get("opcode") == "+":
                    mask, one = map(uncast, value["inner"])
                    if (
                        fields.get(mask.get("referencedMemberDecl"))
                        == ("sms", "cart_ram_mask")
                        and one.get("value") == "1"
                    ):
                        slots.append("extent")
                elif value.get("value") != "0":
                    deny("S04", "battery image must cover the mapper extent")
            if kind == "ReturnStmt" and owner == (SMS, "cart_ram_offset"):
                if not masks_address(node["inner"][0]):
                    deny(
                        "S04",
                        "the mapper must mask the address to the cartridge extent",
                    )
                slots.append("mask")
            if kind == "CallExpr":
                target = callee(node)
                calls.append(target)
                if unit == "guests/sms/run/run.c" and target == "battery_mount":
                    if not bound or variable(node["inner"][3]) != bound:
                        deny("S04", "mount requires the complete battery image")
                if (
                    owner == (WINDOW, "window_session_run")
                    and target == "pthread_create"
                ):
                    if reference(uncast(node["inner"][3])) != "session_body":
                        deny("S01", "create the session thread with session_body")
            if kind == "BinaryOperator" and node["opcode"] == "=":
                left, right = map(uncast, node["inner"])

                if (
                    left.get("opcode") == "*"
                    and right.get("type", {}).get("qualType") == "uint64_t"
                ):
                    publishes = True
            if kind != "MemberExpr":
                continue
            field = fields.get(node.get("referencedMemberDecl"))
            parent = context(parents)
            write = parent.get("opcode") == "=" and uncast(parent["inner"][0]) is node
            if field == ("rl_window_backend", "run") and not write:
                slots.append("pump")
                if (
                    owner != (WINDOW, "window_session_run")
                    or parent.get("kind") != "CallExpr"
                    or uncast(parent["inner"][0]) is not node
                    or reference(uncast(parent["inner"][1])) != "session_done"
                ):
                    deny("S01", "only window_session_run may take the window pump")
            if field == ("rl_audio_backend", "outputs") and not write:
                slots.append("outputs")
                if owner != (MENU, "rl_audio_outputs"):
                    deny("S08", "only rl_audio_outputs may query the backend")
            if field == ("rl_gxvk", "fno") and (
                write
                or parent.get("kind") == "CompoundAssignOperator"
                or parent.get("opcode") in ("&", "++", "--")
            ):
                slots.append("publish")
                if owner not in ((XFB, "deliver_xfb_frame"), (XFB, "rl_gxvk_copy")):
                    deny("S02", "unexpected frame publication")
            if field in (("sms", "cart_ram"), ("cart_ram_view", "bytes")):
                if not storage_use(owner, node, parents, bound, copies):
                    deny("S04", "mapped storage requires cart_ram_offset")
                if unit == SMS:
                    slots.append("storage")

        if owner == ("guests/sms/run/run.c", "battery_size") and slots != ["extent"]:
            deny("S04", "battery image extent must come from the cartridge mask")
        if owner == ("guests/sms/run/run.c", "battery_mount") and len(copies) != 1:
            deny("S04", "copy the entire validated image into cartridge RAM once")
        if graph is not None and owner != (XFB, "deliver_xfb_frame"):
            graph.definitions[symbol] = unit
            graph.edges[symbol].update(dependencies)
            if publishes or "publish" in slots:
                graph.publications.add(symbol)
        if symbol != (WINDOW, "window_session_run") and dependencies & {
            (WINDOW, "session_body"),
            (WINDOW, "session_done"),
        }:
            deny("S01", "session callbacks belong to window_session_run")
        if fn not in ("cart_ram_read", "cart_ram_write") and dependencies & {
            (SMS, "cart_ram"),
            (SMS, "cart_ram_offset"),
        }:
            deny("S04", "raw cartridge view belongs to the bounded accessors")
        if (MENU, "rl_audio_outputs") in dependencies and symbol != (
            MENU,
            "output_capabilities",
        ):
            deny("S08", "query audio devices through output_capabilities")

        if unit not in LOCAL or fn not in LOCAL[unit][1]:
            continue
        seen.add(fn)
        required = {
            "window_session_run": (["pthread_create", "pthread_join"], ["pump"]),
            "deliver_xfb_frame": (["gx_scanline", "gx_scanline"], ["publish"]),
            "cart_ram": ([], ["storage"]),
            "cart_ram_offset": ([], ["mask"]),
            "cart_ram_read": (["cart_ram", "cart_ram_offset"], ["storage"]),
            "cart_ram_write": (["cart_ram", "cart_ram_offset"], ["storage", "storage"]),
            "output_capabilities": (["rl_audio_outputs"], []),
            "rl_audio_outputs": ([], ["outputs", "outputs"]),
        }
        primitives, uses = required.get(fn, ([], []))
        if slots != uses or any(
            calls.count(e) != primitives.count(e)
            or refs.count(e) != primitives.count(e)
            for e in primitives
        ):
            deny(LOCAL[unit][0], "missing, indirect or duplicated primitive")
    if unit in LOCAL:
        step, names = LOCAL[unit]
        problems.extend(
            f"{step} {unit}: missing definition of {n}" for n in names if n not in seen
        )
    return problems


HEADERS = {
    "core/include/relift/window.h",
    "core/include/relift/audio.h",
    "guests/gc/gxcopy.h",
    "guests/sms/sms.h",
}


def gc_object(unit):
    return (
        unit.startswith("guests/gc/")
        or unit == "core/tests/runner.c"
        or os.path.dirname(unit) in ("core", "cpus/ppc")
    )


def inspect(root, unit, graph):
    deps, error = dependencies(root, unit)
    if error and not unit.startswith("guests/switch/tests/nvn_compile_fail/"):
        return [f"{unit}: dependency check failed: {error}"]
    if not gc_object(unit) and unit not in LOCAL and not deps.intersection(HEADERS):
        return []

    sdk = (
        "orbis/",
        "pm4/",
        "vp9/",
        "vulkan/",
        "SDL3/",
        "opus/",
        "dav1d/",
        "windows.h",
        "android/",
        "jni.h",
    )
    recover = unit not in LOCAL and any(p.startswith(sdk) for p in deps)
    try:
        with tempfile.TemporaryFile(mode="w+", encoding="utf-8") as ast:
            result = subprocess.run(
                [
                    *compiler(root, unit),
                    "-fsyntax-only",
                    "-ferror-limit=0",
                    "-Xclang",
                    "-ast-dump=json",
                    unit,
                ],
                cwd=root,
                stdout=ast,
                stderr=subprocess.PIPE,
                text=True,
            )
            if not recover or not ast.tell() or result.returncode < 0:
                result.check_returncode()
            problems = check_ast(
                unit,
                ast,
                graph if gc_object(unit) or "guests/gc/gxcopy.h" in deps else None,
            )
        if unit in LOCAL:
            problems.extend(linkage(root, unit))
        return problems
    except subprocess.CalledProcessError as err:
        diagnostic = (
            err.stderr
            if isinstance(err.stderr, str)
            else err.stderr.decode(errors="replace")
        )
        return [f"{LOCAL.get(unit, ('',))[0]} {unit}: {diagnostic}"]


def check_units(root, sources):
    graph = DeliveryGraph()
    problems = []
    for unit in sorted(sources):
        problems.extend(inspect(root, unit, graph))
    return problems + graph.problems()


def check_unit(root, unit):
    return check_units(root, [unit])


def check(root, selected=None):
    root = Path(root)
    if selected is not None:
        return check_units(root, selected)
    sources = set(units(root))
    problems = [f"{unit}: missing owner" for unit in LOCAL if unit not in sources]
    return problems + check_units(root, sources)