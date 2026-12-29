"""Known-answer tests of scripts/coverage/generate.py.

Offline tests run the parsers on small synthetic sources. With
RELIFT_COVERAGE_KAT=1 the pinned upstream sources are fetched and every
committed table must come out byte-identical.
"""
import importlib.util
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SPEC = importlib.util.spec_from_file_location("coverage_generate", ROOT / "scripts/coverage/generate.py")
gen = importlib.util.module_from_spec(SPEC)
sys.modules["coverage_generate"] = gen
SPEC.loader.exec_module(gen)


class Fixed:
    def __init__(self, files):
        self.files = files

    def get(self, kind, pin, path):
        return self.files[path]


class Parsers(unittest.TestCase):
    def test_linux_tbl_selects_abis_and_offsets(self):
        tbl = "# c\n0\tcommon\tread\t\tsys_read\n1\tx32\twritev\t\tsys_x\n2\to32\topen\t\tsys_open\n3\tn32\tfork\t\tsys_fork\n"
        fetch = Fixed({"arch/mips/kernel/syscalls/syscall_n32.tbl": tbl})
        rows = gen.linux_rows("syscalls-mips-n32", "v0", fetch, ({"fork": "process"}, {}))
        self.assertEqual(rows, [("6003", "fork", "process")])

    def test_arm_kuser_rows_follow_fixed_address_labels(self):
        fetch = Fixed({
            "arch/arm/tools/syscall.tbl": "0 common restart_syscall sys_restart_syscall\n1 oabi old sys_old\n",
            "arch/arm/include/uapi/asm/unistd.h": (
                "#define __ARM_NR_BASE (__NR_SYSCALL_BASE+0x0f0000)\n"
                "#define __ARM_NR_get_tls (__ARM_NR_BASE+6)\n"
            ),
            "arch/arm/kernel/entry-armv.S": (
                "__kuser_helper_start:\n"
                "__kuser_cmpxchg64:\t@ 0xffff0f60\n"
                "\t.word 0 @ 0xffff0f80 not an entry\n"
                "__kuser_memory_barrier:   @ 0xffff0fa0\n"
                "__kuser_helper_version: @ 0xffff0ffc\n"
                "__kuser_helper_end:\n"
            ),
        })
        self.assertEqual(gen.linux_rows("syscalls-arm", "v0", fetch, ({}, {})), [
            ("0", "restart_syscall", "process"),
            ("0xf0006", "get_tls", "process"),
            ("0xffff0f60", "__kuser_cmpxchg64", "process"),
            ("0xffff0fa0", "__kuser_memory_barrier", "process"),
            ("0xffff0ffc", "__kuser_helper_version", "process"),
        ])

    def test_powerpc32_selects_common_nospu_and_32_bit_rows(self):
        tbl = ("0\tcommon\trestart_syscall\tsys_restart_syscall\n"
               "20\tnospu\tgetpid\tsys_getpid\n"
               "82\t32\tselect\tsys_old_select\n"
               "82\t64\tselect\tsys_ni_syscall\n"
               "123\tspu\tunused_spu_call\tsys_ni_syscall\n")
        fetch = Fixed({"arch/powerpc/kernel/syscalls/syscall.tbl": tbl})
        rows = gen.linux_rows("syscalls-ppc32", "v0", fetch, ({"select": "file"}, {}))
        self.assertEqual([(nr, name) for nr, name, _ in rows],
                         [("0", "restart_syscall"), ("20", "getpid"), ("82", "select")])

    def test_linux_group_overrides_beat_names(self):
        tbl = "0\tcommon\tmseal\t\tsys_mseal\n"
        fetch = Fixed({"arch/x86/entry/syscalls/syscall_64.tbl": tbl})
        rows = gen.linux_rows("syscalls-x86_64", "v0", fetch, ({"mseal": "memory"}, {("syscalls-x86_64", "mseal"): "process"}))
        self.assertEqual(rows, [("0", "mseal", "process")])

    def test_makefile_abis(self):
        text = "syscall_abis_32 += riscv\nsyscall_abis_64 += renameat rlimit\n"
        self.assertEqual(gen.makefile_abis(text, "64"), {"common", "64", "renameat", "rlimit"})
        self.assertEqual(gen.makefile_abis(text, "32"), {"common", "32", "riscv"})

    def test_bsd_options_and_unused_slots(self):
        master = (
            "0\tAUE_NULL\tALL\t{ int nosys(void); }   { indirect syscall }\n"
            "1\tAUE_EXIT\tALL\t{ void exit(int rval) NO_SYSCALL_STUB; }\n"
            "#if SOCKETS\n2\tAUE_SOCKET\tALL\t{ int socket(int a); }\n#else\n2\tAUE_NULL\tALL\t{ int nosys(void); }\n#endif\n"
            "#if CONFIG_EMBEDDED\n3\tAUE_NULL\tALL\t{ int embedded(void); }\n#else\n3\tAUE_NULL\tALL\t{ int enosys(void); } { old thing }\n#endif\n"
        )
        rows = gen.bsd_rows("t", Fixed({"bsd/kern/syscalls.master": master}))
        self.assertEqual(rows, [("0", "syscall", "indirect"), ("1", "exit", "AUE_EXIT"), ("2", "socket", "AUE_SOCKET"), ("3", "enosys", "unused")])

    def test_mach_table_conditionals_and_arm_traps(self):
        sw = (
            "const mach_trap_t       mach_trap_table[MACH_TRAP_TABLE_COUNT] = {\n"
            "/* 0 */ MACH_TRAP(kern_invalid, 0, 0, NULL),\n"
            "/* 1 */ MACH_TRAP(first_trap, 0, 0, NULL),\n"
            "#if defined(__LP64__) || defined(__arm64__)\n/* 2 */ MACH_TRAP(wide_trap, 0, 0, NULL),\n#else\n/* 2 */ MACH_TRAP(kern_invalid, 0, 0, NULL),\n#endif\n"
            "};\n"
        )
        traps = "#define MACH_ARM_TRAP_ABSTIME (-3)\n#define MACH_ARM_TRAP_CONTTIME (-4)\n"
        rows = gen.mach_rows("t", Fixed({"osfmk/kern/syscall_sw.c": sw, "osfmk/mach/arm/traps.h": traps}))
        self.assertEqual(rows, [
            ("1", "first_trap", "mach_trap_table"), ("2", "wide_trap", "mach_trap_table"),
            ("-3", "mach_absolute_time (arm64 trap)", "machine-dependent"),
            ("-4", "mach_continuous_time (arm64 trap)", "machine-dependent")])

    def test_mig_counts_skips_and_macros(self):
        defs = (
            "subsystem\n#if KERNEL_SERVER\n\tKernelServer\n#endif\n\tdemo\n\t100;\n"
            "#define PREFIX(NAME) CONCAT(_k_, NAME)\n#define CONCAT(a,b) a ## b\n"
            "routine PREFIX(first)(\n\tx : int);\n"
            "#if KERNEL_SERVER\nroutine hidden(\n\tx : int);\n#else\nskip;\n#endif\n"
            "simpleroutine third(\n\tx : int);\n"
            "#ifdef PRIVATE\nroutine fourth(\n\tx : int);\n#endif\n"
        )
        gen.MIG_SUBSYSTEMS, saved = ["demo"], gen.MIG_SUBSYSTEMS
        try:
            rows = gen.mig_rows("t", Fixed({"osfmk/mach/demo.defs": defs}))
        finally:
            gen.MIG_SUBSYSTEMS = saved
        self.assertEqual(rows, [("100", "_k_first", "demo"), ("102", "third", "demo"), ("103", "fourth", "demo")])

    def test_section_rows(self):
        rst = "The following section ids are used:\n\n==  ===\nId  Section\n==  ===\n 0  :ref:`custom section <x>`\n12  :ref:`data count section <y>`\n==  ===\n"
        rows = gen.section_rows({"wasm.tag": "wg-2.0"}, Fixed({"document/core/binary/modules.rst": rst}))
        self.assertEqual(rows, [("0", "Custom", "module"), ("12", "DataCount", "module")])

    def test_wasi_rows_sorted_with_threads(self):
        witx = '(@interface func (export "b_two")\n(@interface func (export "a_one")\n'
        rows = gen.wasi_rows({"wasi.commit": "c", "wasi.path": "p"}, Fixed({"p": witx}))
        self.assertEqual([r[0] for r in rows], ["a_one", "b_two", "thread-spawn"])

    def test_windows_rows_use_hex_and_pinned_build(self):
        import json
        data = {"Fam": {"11 24H2": {"NtB": 11, "NtA": 0}, "11 25H2": {"NtC": 1}}}
        pins = {"windows.head": "h", "windows.family": "Fam", "windows.build": "11 24H2"}
        rows = gen.windows_rows(pins, Fixed({"x64/json/nt-per-system.json": json.dumps(data)}), ({"NtA": "Security"}, {}))
        self.assertEqual(rows, [("0x0000", "NtA", "Security"), ("0x000b", "NtB", "System and other")])

    def test_newest_tag_pickers(self):
        self.assertEqual(gen.newest_linux(["v6.9", "v6.19", "v6.2", "v6.19-rc1"]), "v6.19")
        self.assertEqual(gen.newest_xnu(["xnu-1699.9.1", "xnu-12377.121.6", "xnu-12377.41.6"]), "xnu-12377.121.6")
        self.assertEqual(gen.newest_wasm(["wg-1.0", "wg-3.0", "wg-3.0.draft1"]), "wg-3.0")

    def test_every_table_has_header_and_pins_cover_placeholders(self):
        pins = gen.derive(gen.read_pins())
        for table in gen.TABLES:
            text = (ROOT / "scripts/coverage/headers" / (table + ".hdr")).read_text()
            for key in set(__import__("re").findall(r"\{([a-z0-9_.]+)\}", text)):
                self.assertTrue(key in pins or key in ("count", "last_id", "wasi_count", "wasm_major", "wasm_version"), (table, key))

    def test_committed_pins_match_the_table_headers(self):
        pins = gen.read_pins()
        for table, (_, rel) in gen.TABLES.items():
            first = [l for l in (ROOT / "docs/coverage" / rel).read_text().splitlines() if l.startswith("# source:")][0]
            if gen.TABLES[table][0] == "linux":
                self.assertIn("tag " + pins["linux.tag"], first)
            if gen.TABLES[table][0] == "xnu":
                self.assertIn("tag " + pins["xnu.tag"], first)


@unittest.skipUnless(os.environ.get("RELIFT_COVERAGE_KAT") == "1", "set RELIFT_COVERAGE_KAT=1 to fetch the pinned sources")
class KnownAnswer(unittest.TestCase):
    def test_every_table_regenerates_byte_identical(self):
        cache = os.environ.get("RELIFT_COVERAGE_CACHE") or tempfile.mkdtemp(prefix="coverage-kat-")
        out = subprocess.run([sys.executable, "-I", str(ROOT / "scripts/coverage/generate.py"), "check", "--cache", cache],
                             capture_output=True, text=True)
        self.assertEqual(out.returncode, 0, out.stdout + out.stderr)


if __name__ == "__main__":
    unittest.main()
