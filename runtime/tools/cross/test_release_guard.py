import os
from pathlib import Path
import platform
import shlex
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
GUARD = os.path.join(HERE, "release_guard.py")


def guard(*args):
    return subprocess.run([sys.executable, "-I", GUARD, *args], capture_output=True, text=True)


class ReleaseGuard(unittest.TestCase):
    def source(self, text):
        d = tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))
        with open(os.path.join(d, "x.c"), "w") as f:
            f.write(text)
        return d

    def test_a_clean_source_passes(self):
        self.assertEqual(guard("--sources", self.source("int f(void) { return 0; }\n")).returncode, 0)

    def test_executable_memory_in_a_runtime_source_fails(self):
        r = guard("--sources", self.source("void f(void) { mprotect(0, 1, PROT_EXEC); }\n"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("PROT_EXEC", r.stderr)

    def test_a_test_of_a_queried_protection_passes(self):
        text = "int f(MEMORY_BASIC_INFORMATION m) { return !!(m.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ |\n PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)); }\n"
        self.assertEqual(guard("--sources", self.source(text)).returncode, 0)

    def test_windows_protection_inspection_and_downgrade(self):
        text = """
        if (m->Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ)) return 1;
        if (prot & (PAGE_READWRITE | PAGE_EXECUTE_READWRITE)) dirty();
        switch (prot) { case PAGE_EXECUTE_READ: return PAGE_READONLY; }
        *access = original & ~FILE_MAP_EXECUTE;
        return access & FILE_MAP_EXECUTE ? guest : data;
        """
        self.assertEqual(guard("--sources", self.source(text)).returncode, 0)
        for call in ("VirtualProtect(p, n, PAGE_EXECUTE_READ, &old)",
                     "MapViewOfFile(h, original | FILE_MAP_EXECUTE, 0, 0, 0)",
                     "VirtualAlloc(p, n, flags, prot & PAGE_EXECUTE_READWRITE)"):
            with self.subTest(call=call):
                self.assertEqual(guard("--sources", self.source(text + call + ";")).returncode, 1)

    def test_system_loader_outside_hostlib_fails(self):
        text = 'LoadLibraryExW(L"iphlpapi.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);'
        self.assertEqual(guard("--sources", self.source(text)).returncode, 1)

    def test_a_mask_macro_of_executable_protections_passes(self):
        text = "#define EXEC_PROT (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE)\nint f(unsigned p) { return !!(p & EXEC_PROT); }\n"
        self.assertEqual(guard("--sources", self.source(text)).returncode, 0)

    def test_executable_memory_beside_a_mask_macro_fails(self):
        text = "#define EXEC_PROT (PAGE_EXECUTE | PAGE_EXECUTE_READ)\nvoid f(void) { DWORD o; VirtualProtect(0, 1, PAGE_EXECUTE_READ, &o); }\n"
        r = guard("--sources", self.source(text))
        self.assertEqual(r.returncode, 1)

    def test_executable_memory_beside_a_protection_test_fails(self):
        text = "int f(MEMORY_BASIC_INFORMATION m) { DWORD o; VirtualProtect(0, 1, PAGE_EXECUTE_READ, &o);\n return !!(m.Protect & PAGE_EXECUTE); }\n"
        r = guard("--sources", self.source(text))
        self.assertEqual(r.returncode, 1)
        self.assertIn("PAGE_EXECUTE_READ", r.stderr)

    def test_executable_memory_in_the_debug_stub_passes(self):
        text = "#if defined(RL_DEBUG_STUB)\n#if 1\nint a;\n#endif\nvoid f(void) { mprotect(0, 1, PROT_EXEC); }\n#endif\n"
        self.assertEqual(guard("--sources", self.source(text)).returncode, 0)

    def test_executable_memory_of_native_execution_passes(self):
        text = "#if defined(RL_NATIVE_EXEC) && defined(__linux__)\nvoid f(void) { mprotect(0, 1, PROT_EXEC); }\n#endif\n"
        self.assertEqual(guard("--sources", self.source(text)).returncode, 0)

    def test_executable_memory_after_native_execution_fails(self):
        text = "#if defined(RL_NATIVE_EXEC)\nint a;\n#else\nvoid f(void) { mprotect(0, 1, PROT_EXEC); }\n#endif\n"
        self.assertEqual(guard("--sources", self.source(text)).returncode, 1)

    def test_player_executable_mappings_fail(self):
        self_image = 'int fd = open("/proc/self/exe", O_RDONLY);\nmmap(p, n, PROT_READ | PROT_EXEC, MAP_PRIVATE | MAP_FIXED_NOREPLACE, fd, 0);\n'
        for label, text in (
            ("outside", "#if defined(RL_NATIVE_EXEC)\nint a;\n#endif\n" + self_image),
            ("inverted", "#if !defined(RL_NATIVE_EXEC)\n" + self_image + "#endif\n"),
            ("missing", "#if defined(__linux__)\n" + self_image + "#endif\n"),
            ("anonymous", "mmap(p, n, PROT_EXEC, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);\n"),
            ("writable", self_image.replace("PROT_READ", "PROT_READ | PROT_WRITE")),
            ("mprotect", "mprotect(p, n, PROT_READ | PROT_EXEC);\n"),
            ("another file", self_image.replace("/proc/self/exe", "/some/program")),
        ):
            with self.subTest(label=label):
                result = guard("--sources", self.source(text))
                self.assertEqual(result.returncode, 1)
                self.assertIn("maps executable memory (PROT_EXEC)", result.stderr)

    @unittest.skipUnless(sys.platform == "linux" and platform.machine() == "x86_64", "needs a Linux x86-64 compiler")
    def test_native_x64_player_object_has_no_executable_mapper_or_entry(self):
        runtime = Path(HERE).parents[1]
        compiler = shlex.split(os.environ.get("CC") or "cc")
        cc = compiler + ["-std=c11", "-O2", "-mcx16", "-I", str(runtime / "core"),
                         "-I", str(runtime / "core/include"), "-I", str(runtime / "cpus/x64/include"),
                         "-c", str(runtime / "cpus/x64/native_linux.c")]
        with tempfile.TemporaryDirectory() as d:
            obj = Path(d) / "native_linux.o"
            for flags in ([], ["-DRL_NO_NATIVE_EXEC"]):
                with self.subTest(flags=flags):
                    subprocess.run(cc + flags + ["-o", obj], check=True)
                    names = subprocess.check_output(["nm", obj], text=True)
                    self.assertIn("rl_x64_native_leaf", names)
                    for name in ("mmap", "native_restorer", "rl_x64_native_view", "rl_x64_native_run"):
                        self.assertEqual(any(line.split()[-1] == name for line in names.splitlines()), not flags, name)

    def test_executable_memory_after_the_debug_stub_fails(self):
        text = "#if defined(RL_DEBUG_STUB)\nint a;\n#else\nvoid f(void) { mprotect(0, 1, PROT_EXEC); }\n#endif\n"
        self.assertEqual(guard("--sources", self.source(text)).returncode, 1)

    def test_dlopen_in_a_runtime_source_fails(self):
        r = guard("--sources", self.source('void f(void) { dlopen("x", 0); }\n'))
        self.assertEqual(r.returncode, 1)
        self.assertIn("dlopen outside hostlib.c", r.stderr)

    def test_a_word_in_a_comment_passes(self):
        text = '/* fork/exec with MAP_JIT pages; PROT_EXEC; dlopen("x") */\n// LoadLibraryW and MAP_JIT\nint f(void) { return 0; }\n'
        self.assertEqual(guard("--sources", self.source(text)).returncode, 0)

    def test_executable_memory_after_a_comment_fails(self):
        r = guard("--sources", self.source("/* note */ void f(void) { mmap(0, 1, PROT_EXEC, MAP_JIT, -1, 0); } // x\n"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("MAP_JIT", r.stderr)

    def test_a_string_holding_a_comment_opener_does_not_hide_code(self):
        r = guard("--sources", self.source('const char *s = "/*";\nvoid f(void) { dlopen("x", 0); }\n/* */\n'))
        self.assertEqual(r.returncode, 1)
        self.assertIn("2: dlopen outside hostlib.c", r.stderr)

    def test_load_library_in_a_runtime_source_fails(self):
        self.assertEqual(guard("--sources", self.source('void f(void) { LoadLibraryW(L"x"); }\n')).returncode, 1)

    def test_a_driver_load_outside_hostlib_fails(self):
        r = guard("--sources", self.source("void f(void) { adrenotools_open_libvulkan(0, 0, 0, 0, 0, 0, 0, 0); }\n"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("adrenotools_open_libvulkan outside hostlib.c", r.stderr)

    def test_a_driver_load_in_hostlib_passes(self):
        d = tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))
        with open(os.path.join(d, "hostlib.c"), "w") as f:
            f.write("void f(void) { adrenotools_open_libvulkan(0, 0, 0, 0, 0, 0, 0, 0); }\n")
        self.assertEqual(guard("--sources", d).returncode, 0)

    def test_an_object_that_loads_a_driver_fails(self):
        d = tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))
        with open(os.path.join(d, "window.o"), "wb") as f:
            f.write(b"\x7fELF....\0adrenotools_open_libvulkan\0")
        r = guard("--objects", d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("imports a library loader", r.stderr)

    def test_executable_memory_fails(self):
        r = guard("--sources", self.source("int p = PROT_READ | PROT_EXEC;\n"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("PROT_EXEC", r.stderr)

    def test_a_hot_load_object_fails(self):
        d = tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))
        with open(os.path.join(d, "devload.o"), "wb") as f:
            f.write(b"\x7fELF....RELIFT_DEV_SOCKET\0")
        r = guard("--objects", d)
        self.assertEqual(r.returncode, 1)
        self.assertIn("hot-load", r.stderr)

    def elf(self, extra):
        elf = bytearray(0x200)
        elf[0:4] = b"\x7fELF"
        elf[4] = 2
        d = tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))
        path = os.path.join(d, "program")
        with open(path, "wb") as f:
            f.write(bytes(elf) + extra)
        return path

    def test_a_binary_with_the_cpu_interpreter_fails_the_interpreter_check(self):
        path = self.elf(b"\0rlgbd_exec_native\0")
        self.assertEqual(guard("--binary", path).returncode, 0)
        r = guard("--binary", path, "--no-interpreter")
        self.assertEqual(r.returncode, 1)
        self.assertIn("CPU interpreter (rlgbd_exec_native)", r.stderr)

    def test_a_binary_without_the_cpu_interpreter_passes_the_interpreter_check(self):
        self.assertEqual(guard("--binary", self.elf(b"\0rlgbd_control\0"), "--no-interpreter").returncode, 0)

    def test_a_writable_executable_segment_fails(self):
        import struct

        elf = bytearray(0x200)
        elf[0:4] = b"\x7fELF"
        elf[4] = 2
        struct.pack_into("<Q", elf, 0x20, 0x40)
        struct.pack_into("<HH", elf, 0x36, 56, 1)
        struct.pack_into("<II", elf, 0x40, 1, 7)
        d = tempfile.mkdtemp(dir=os.environ.get("TMPDIR"))
        path = os.path.join(d, "program")
        with open(path, "wb") as f:
            f.write(elf)
        r = guard("--binary", path)
        self.assertEqual(r.returncode, 1)
        self.assertIn("writable and executable", r.stderr)


if __name__ == "__main__":
    unittest.main()
