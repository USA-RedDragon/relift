#!/usr/bin/env python3
"""Host-side checks of the PS4 SDK pieces: stub libraries, startup objects, link script, headers.

Run: TMPDIR=<scratch dir> python3 -I runtime/hosts/ps4/sdk/tests/test_sdk.py
"""
import os
import re
import struct
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SDK = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(SDK))
import gen_stubs

TARGET = "--target=x86_64-pc-freebsd12-elf"
IMPORTS = SDK / "imports.txt"


def run(*args):
    done = subprocess.run([str(a) for a in args], capture_output=True, text=True)
    if done.returncode:
        raise AssertionError(f"{done.args[0]} failed: {done.stderr}")
    return done.stdout


def dynsyms(path):
    rows = []
    for line in run("llvm-readelf", "--dyn-syms", "-W", path).splitlines():
        f = line.split()
        if len(f) >= 8 and f[0].endswith(":") and f[0][:-1].isdigit():
            rows.append((f[7] if len(f) > 7 else "", f[6], f[3], f[4]))
    return rows


def needed(path):
    return re.findall(r"Shared library: \[(.*)\]", run("llvm-readelf", "-d", path))


def dump(path, name):
    scratch = Path(tempfile.mkdtemp(dir=os.environ["TMPDIR"]))
    target = scratch / "section.bin"
    run("llvm-objcopy", "-O", "binary", "--only-section=" + name, path, target)
    return target.read_bytes()


class Sdk(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.work = Path(tempfile.mkdtemp(dir=os.environ["TMPDIR"]))
        cls.libs = gen_stubs.parse(IMPORTS.read_text())
        gen_stubs.build(cls.libs, cls.work / "stubs", "clang", "ld.lld")
        for name in ("crt1", "crtlib"):
            run("clang", TARGET, "-c", SDK / f"{name}.S", "-o", cls.work / f"{name}.o")

    def test_module_tls_uses_the_dynamic_model_not_the_executable_block(self):
        src = self.work / "tlsmod.c"
        src.write_text("static _Thread_local volatile int a = 7;\nstatic _Thread_local volatile int z;\n"
                       "__attribute__((noinline)) static int *pa(void) { return &a; }\n"
                       "__attribute__((noinline)) static int *pz(void) { return &z; }\n"
                       "__attribute__((visibility(\"default\"))) int relift_test_main(const char *d)"
                       "{ (void)d; return *pa() + *pz(); }\n")
        run("clang", TARGET, "-fPIC", "-O1", "-c", src, "-o", self.work / "tlsmod.o")
        run("clang", TARGET, "-c", SDK / "crtlib.S", "-o", self.work / "crtlib.o")
        stubs = self.work / "tlsstubs"
        run("python3", "-I", SDK / "gen_stubs.py", SDK / "imports.txt", stubs)
        def link(mode, name):
            out = self.work / name
            run("ld.lld", *mode, "--eh-frame-hdr", "--gc-sections", "-z", "max-page-size=0x4000", "-T", SDK / "link.ld",
                "--export-dynamic-symbol=relift_test_main", "-o", out, self.work / "tlsmod.o", self.work / "crtlib.o",
                *sorted(stubs.glob("lib*.so")))
            return run("llvm-objdump", "-d", out)
        shared = link(["-shared", "-Bsymbolic"], "tls_shared.elf")
        self.assertIn("__tls_get_addr", shared)
        self.assertNotIn("%fs:", shared)
        pie = link(["-pie"], "tls_pie.elf")
        self.assertIn("%fs:", pie, "control: -pie relaxes to the executable's block, which is why modules must not use it")

    def test_loader_and_startup_share_constructor_state(self):
        cases = [("crt1", "__libc_start_init"), ("crtlib", "module_start")]
        if "PS4_RUNTIME_DIR" in os.environ:
            cases.append((None, "__libc_start_init"))
        for crt, entry in cases:
            src = self.work / "ctor.c"
            src.write_text("extern void " + entry + "(void);\n"
                           "extern void (*__init_array_start[])(void), (*__init_array_end[])(void);\n"
                           "static int runs; __attribute__((constructor)) static void mark(void) { runs++; }\n"
                           "int main(void) { return runs; }\n"
                           "static int init_runs; void _init(void) { init_runs++; }\n"
                           "#ifdef HAVE_CRT\nvoid __libc_start_main(void) {}\n#endif\n"
                           "void begin(void) {\n"
                           "#ifdef LOADER\n"
                           "_init();\n"
                           "for (void (**p)(void)=__init_array_start;p!=__init_array_end;p++) (*p)();\n"
                           "#endif\n"
                           + entry + "();\n"
                           "__asm__ volatile(\"syscall\" : : \"a\"(60), \"D\"(runs != 1 || (CHECK_INIT && init_runs != 1)) : \"rcx\", \"r11\", \"memory\"); }\n")
            for loader in ((False, True) if crt else (False,)):
                exe = self.work / "ctor"
                obj = self.work / "ctor.o"
                run("clang", "-c", "-mstackrealign", "-fno-pie", "-fno-pic",
                    "-DHAVE_CRT" if crt else "-UHAVE_CRT", "-DLOADER" if loader else "-ULOADER",
                    f"-DCHECK_INIT={int(crt != 'crtlib')}", src, "-o", obj)
                startup = self.work / f"{crt}.o" if crt else Path(os.environ["PS4_RUNTIME_DIR"]) / "libc.a"
                run("ld.lld", "-static", "-e", "begin", "--gc-sections", obj, startup, "-o", exe)
                self.assertNotIn("INTERP", run("readelf", "-lW", exe))
                run(exe)

    def test_imports_cover_the_baseline(self):
        base = set((SDK / "tests/baseline-undefined.txt").read_text().split())
        listed = {s for syms in self.libs.values() for s in syms}
        self.assertLessEqual(base, listed)
        self.assertEqual(set(self.libs), {"libkernel", "libSceGnmDriver", "libSceVideoOut", "libScePad",
                                          "libSceUserService"})

    def test_each_stub_library_exports_exactly_its_symbols(self):
        for lib, syms in self.libs.items():
            path = self.work / "stubs" / f"{lib}.so"
            defined = {n for n, ndx, typ, _ in dynsyms(path) if ndx != "UND" and n}
            self.assertEqual(defined, set(syms), lib)
            self.assertTrue(all(t == "FUNC" for n, ndx, t, _ in dynsyms(path) if ndx != "UND" and n))
            self.assertIn(f"Library soname: [{lib}.so]", run("llvm-readelf", "-d", path))

    def test_parse_rejects_bad_lines_and_duplicates(self):
        for bad in ("libkernel", "libkernel a b", "kernel foo", "libkernel 9x", "libkernel a\nlibkernel a"):
            with self.assertRaises(SystemExit, msg=bad):
                gen_stubs.parse(bad)
        self.assertEqual(gen_stubs.parse("# c\nlibx a  # t\nlibx b\n"), {"libx": ["a", "b"]})

    def test_nid_token_becomes_the_symbol(self):
        self.assertEqual(gen_stubs.symbol_name("nid:AbCdEfGhIjK"), "AbCdEfGhIjK")
        self.assertEqual(gen_stubs.parse("libx nid:AbCdEfGhIjK"), {"libx": ["nid:AbCdEfGhIjK"]})

    def test_crt1_symbols_and_relocations(self):
        o = self.work / "crt1.o"
        nm = {l.split()[-1]: l.split()[-2] for l in run("llvm-nm", o).splitlines() if l.strip()}
        for sym, kind in (("_start", "T"), ("_sceProcessParam", "D"), ("_sceLibcParam", "D"), ("_sceKernelMemParam", "D"),
                          ("_sceKernelFsParam", "D"), ("__dso_handle", "D"), ("main", "U"), ("__libc_start_main", "U"),
                          ("_init", "w"), ("_fini", "w")):
            self.assertEqual(nm.get(sym), kind, sym)
        param = dump(o, ".data.sce_process_param")
        size, magic, count, sdk = struct.unpack_from("<QIII", param)
        self.assertEqual((size, magic, count, len(param)), (0x50, 0x4942524F, 3, 0x50))
        self.assertEqual(param[8:12], b"ORBI")
        self.assertGreater(sdk, 0)
        relocs = run("llvm-readelf", "-r", "-W", o)
        block = relocs.split("'.rela.data.sce_process_param'")[1].split("Relocation section")[0]
        got = re.findall(r"^([0-9a-f]+)\s+[0-9a-f]+\s+R_X86_64_64\s+\S+\s+(\S+)", block, re.M)
        self.assertEqual([(int(off, 16), sym) for off, sym in got],
                         [(0x38, "_sceLibcParam"), (0x40, "_sceKernelMemParam"), (0x48, "_sceKernelFsParam")])

    def test_sdk_version_is_the_lowest_supported_firmware(self):
        for name, sect in (("crt1", ".data.sce_process_param"), ("crtlib", ".data.sce_module_param")):
            blob = dump(self.work / f"{name}.o", sect)
            sdk = struct.unpack_from("<I", blob, 0x10 if name == "crt1" else 0x10)[0]
            self.assertEqual(sdk, 0x05050001, name)

    def test_crtlib_symbols_and_module_param(self):
        o = self.work / "crtlib.o"
        nm = {l.split()[-1]: l.split()[-2] for l in run("llvm-nm", o).splitlines() if l.strip()}
        for sym, kind in (("module_start", "T"), ("module_stop", "T"), ("_sceModuleParam", "D"), ("__dso_handle", "D")):
            self.assertEqual(nm.get(sym), kind, sym)
        param = dump(o, ".data.sce_module_param")
        size, magic, version, sdk = struct.unpack_from("<QIII", param)
        self.assertEqual((size, magic, version), (0x18, 0x3C13F4BF, 1))
        self.assertGreater(sdk, 0)

    def test_link_records_needed_libraries_and_imports(self):
        src = self.work / "t.c"
        src.write_text("int sceKernelUsleep(unsigned); int scePadInit(void);\n"
                       "int __libc_start_main(void);\n"
                       "int main(void){ return sceKernelUsleep(1) + scePadInit(); }\n"
                       "int __libc_start_main(void){ return main(); }\n")
        run("clang", TARGET, "-fPIC", "-c", src, "-o", self.work / "t.o")
        out = self.work / "t.elf"
        stubs = self.work / "stubs"
        run("ld.lld", "-pie", "--eh-frame-hdr", "--gc-sections", "-z", "max-page-size=0x4000", "-T", SDK / "link.ld",
            self.work / "crt1.o", self.work / "t.o", stubs / "libkernel.so", stubs / "libScePad.so", "-o", out)
        self.assertEqual(sorted(needed(out)), ["libScePad.so", "libkernel.so"])
        und = {n for n, ndx, _, _ in dynsyms(out) if ndx == "UND" and n}
        self.assertEqual(und, {"sceKernelUsleep", "scePadInit"})
        syms = {l.split()[-1] for l in run("llvm-nm", out).splitlines() if l.strip()}
        for s in ("__eh_frame_start", "__eh_frame_end", "__eh_frame_hdr_start", "__eh_frame_hdr_end", "__text_start",
                  "_sceProcessParam"):
            self.assertIn(s, syms)
        addr = int(next(l.split()[0] for l in run("llvm-nm", out).splitlines() if l.endswith(" _sceProcessParam")), 16)
        phdrs = re.findall(r"LOAD\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)\s+\S+\s+(0x[0-9a-f]+)\s+(0x[0-9a-f]+)",
                           run("llvm-readelf", "-l", "-W", out))
        off = next(int(o, 16) + addr - int(v, 16) for o, v, fs, ms in phdrs if int(v, 16) <= addr < int(v, 16) + int(fs, 16))
        image = out.read_bytes()
        self.assertEqual(struct.unpack_from("<QI", image, off), (0x50, 0x4942524F))

    def test_relift_sdk_link_inventory_rejects_foreign_stubs(self):
        source = self.work / "inventory.c"
        source.write_text("int sceKernelUsleep(unsigned); int sceGnmSubmitDone(void);\n"
                          "int scePadInit(void); int sceVideoOutOpen(void); int sceUserServiceInitialize(void);\n"
                          "int main(void) { return sceKernelUsleep(1) + sceGnmSubmitDone() + scePadInit()\n"
                          "    + sceVideoOutOpen() + sceUserServiceInitialize(); }\n"
                          "int __libc_start_main(void) { return main(); }\n")
        obj = self.work / "inventory.o"
        run("clang", TARGET, "-fPIC", "-c", source, "-o", obj)
        runtime = self.work / "runtime"
        runtime.mkdir()
        archives = [runtime / n for n in ("libunwind.a", "libc.a", "libclang_rt.builtins.a")]
        for archive in archives:
            run("llvm-ar", "rcs", archive)
        elf = self.work / "inventory.elf"
        deps = elf.with_suffix(".d")
        libs = [self.work / "stubs" / f"lib{n}.so" for n in
                ("kernel", "SceGnmDriver", "SceVideoOut", "ScePad", "SceUserService")]
        run("ld.lld", "-pie", "--eh-frame-hdr", "--gc-sections", "-z", "max-page-size=0x4000", "-T", SDK / "link.ld",
            f"--dependency-file={deps}", self.work / "crt1.o", obj, *archives, *libs, "-o", elf)
        checker = SDK.parent / "tests/check_link.py"
        command = [sys.executable, "-IB", checker, elf, runtime, "--relift-sdk"]
        run(*command)
        deps.write_text(deps.read_text().replace(str(libs[0]), str(self.work / libs[0].name)))
        with self.assertRaisesRegex(AssertionError, "unexpected SDK link inputs"):
            run(*command)

    def test_module_layout_matches_what_the_loader_needs(self):
        src = self.work / "m.c"
        src.write_text("int sceKernelUsleep(unsigned);\nint g = 5;\n"
                       "__attribute__((visibility(\"default\"))) int relift_test_main(const char *d)"
                       "{ (void)d; return g + sceKernelUsleep(1); }\n")
        run("clang", TARGET, "-fPIC", "-O1", "-c", src, "-o", self.work / "m.o")
        out = self.work / "m.elf"
        run("ld.lld", "-shared", "-Bsymbolic", "--eh-frame-hdr", "--gc-sections", "-z", "max-page-size=0x4000", "-T", SDK / "link.ld",
            "--export-dynamic-symbol=relift_test_main", "-o", out, self.work / "m.o", self.work / "crtlib.o",
            self.work / "stubs" / "libkernel.so")
        loads = re.findall(r"LOAD\s+0x[0-9a-f]+\s+(0x[0-9a-f]+)\s+\S+\s+\S+\s+\S+\s+(\S+)",
                           run("llvm-readelf", "-l", "-W", out))
        self.assertEqual(int(loads[0][0], 16), 0)
        self.assertEqual(loads[0][1], "R")
        syms = run("llvm-nm", out)
        for s in ("__init_array_start", "__init_array_end", "__fini_array_start", "__fini_array_end", "_sceModuleParam"):
            self.assertIn(s, syms)
        sections = run("llvm-readelf", "-S", "-W", out)
        self.assertIn(".data.sce_module_param", sections)
        self.assertRegex(sections, r"\.data\.rel\.ro\s+PROGBITS")

    def test_headers_compile_with_layout_assertions(self):
        src = self.work / "h.c"
        src.write_text("#include <orbis/libkernel.h>\n#include <orbis/VideoOut.h>\n#include <orbis/Pad.h>\n"
                       "#include <orbis/UserService.h>\nint f(void){ return ORBIS_OK + ORBIS_PAD_BUTTON_CROSS; }\n")
        run("clang", TARGET, "-std=c11", "-Wall", "-Wextra", "-Werror", "-ffreestanding", "-fsyntax-only",
            f"-I{SDK / 'include'}", src)

    def test_direct_memory_calls_have_the_documented_signatures(self):
        src = self.work / "sig.c"
        src.write_text("#include <orbis/libkernel.h>\n#include <stdint.h>\n"
                       "#define IS(f, t) _Static_assert(_Generic(&f, t: 1, default: 0), #f)\n"
                       "IS(sceKernelAvailableDirectMemorySize, int32_t (*)(int64_t, int64_t, size_t, int64_t *, size_t *));\n"
                       "IS(sceKernelAllocateDirectMemory, int32_t (*)(int64_t, int64_t, size_t, size_t, int, int64_t *));\n"
                       "IS(sceKernelMapDirectMemory, int32_t (*)(void **, size_t, int, int, int64_t, size_t));\n"
                       "IS(sceKernelReleaseDirectMemory, int32_t (*)(int64_t, size_t));\n")
        run("clang", TARGET, "-std=c11", "-ffreestanding", "-fsyntax-only", f"-I{SDK / 'include'}", src)
        gx = (SDK.parent / "gxgnm.c").read_text()
        match = re.search(r"sceKernelAvailableDirectMemorySize\(([^;]*)\);", gx, re.S)
        self.assertIsNotNone(match, "expected an uncast direct-memory call")
        call = match.group(1)
        self.assertIn("&where", call)
        self.assertIn("&avail", call)
        self.assertNotIn("avail_fn", gx)

    def test_header_layout_assertion_fires_when_wrong(self):
        src = self.work / "bad.c"
        src.write_text("#include <orbis/Pad.h>\n_Static_assert(sizeof(OrbisPadData) == 1, \"control\");\n")
        with self.assertRaises(AssertionError):
            run("clang", TARGET, "-std=c11", "-ffreestanding", "-fsyntax-only", f"-I{SDK / 'include'}", src)


if __name__ == "__main__":
    unittest.main(verbosity=2)
