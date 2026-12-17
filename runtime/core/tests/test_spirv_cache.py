"""Linux integration test for the optional on-disk SPIR-V validation cache."""

import os
from pathlib import Path
import platform
import resource
import subprocess
import sys
import tempfile
import unittest

CORE = Path(__file__).resolve().parents[1]
HAS_GLIBC = (sys.platform == "linux" and "CS_GNU_LIBC_VERSION" in os.confstr_names
             and os.confstr("CS_GNU_LIBC_VERSION"))


@unittest.skipUnless(HAS_GLIBC and platform.machine() in {"x86_64", "aarch64", "i386", "i686"},
                     "requires a supported Linux glibc loader")
class SpirvCache(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory()
        self.addCleanup(scratch.cleanup)
        self.directory = d = Path(scratch.name)
        self.checker = d / "checker"
        self.validator = d / "validator"
        self.calls = d / "calls"
        self.cache = d / "cache"
        self.cache.mkdir()
        self.cc = cc = os.environ.get("CC", "cc")
        self.env = dict(os.environ, RELIFT_SPIRV_VAL=str(self.validator), RELIFT_SPIRV_VAL_CACHE=str(self.cache))
        resource.setrlimit(resource.RLIMIT_CORE, (0, 0))
        subprocess.run([cc, "-D_GNU_SOURCE", "-DRL_CHECKS", "-Wl,--gc-sections,--wrap=popen",
                        "-ffunction-sections", "-I", str(CORE / "include"), "-I", str(CORE),
                        *(str(CORE / f) for f in ("spirvval.c", "datacheck.c", "filesave.c", "finish.c")),
                        "-pthread", "-x", "c", "-", "-o", self.checker], check=True, input=r'''
#include "spirvval.h"
#include <stdio.h>
#include <stdlib.h>

FILE *__real_popen(const char *command, const char *type);
FILE *__wrap_popen(const char *command, const char *type) {
    // Place a new higher-priority DSO after dependency discovery, just before real validation.
    const char *dest = getenv("TEST_INSTALL_DSO_ON_VALIDATION");
    if (dest && type[0] == 'w' && rename("queued.so", dest)) exit(2);
    return __real_popen(command, type);
}

int main(int argc, char **argv) {
    uint32_t word = argc > 1 ? strtoul(argv[1], 0, 10) : 0;
    rl_spirv_check(&word, 1, "cache test module");
}
''', text=True)

    def build_validator(self, *args):
        subprocess.run([self.cc, "-x", "c", "-", *args, "-o", self.validator], check=True,
                       cwd=self.directory, input=r'''
#include <stdio.h>
#include <stdint.h>
#ifdef SHARED_VALIDATOR
extern int rejects(uint32_t word);
#else
static int rejects(uint32_t word) { return word == 0; }
#endif
int main(void) {
    uint32_t word;
    FILE *f = fopen("calls", "ab");
    if (!f || fputc('x', f) == EOF || fclose(f)) return 2;
    return fread(&word, sizeof word, 1, stdin) != 1 || rejects(word);
}
''', text=True)

    def check(self, word, expected_calls, valid=True, **overrides):
        p = subprocess.run([self.checker, str(word)], env=dict(self.env, **overrides),
                           cwd=self.directory, capture_output=True, text=True)
        self.assertEqual(p.returncode == 0, valid, f"validator exit={p.returncode}: {p.stderr}")
        self.assertEqual(self.calls.stat().st_size, expected_calls)
        return p

    def build_shared_validator(self):
        libs = self.directory / "private-libs"
        libs.mkdir()
        library = libs / "libcache-validator.so"
        self.build_library(library, 0)
        self.build_validator("-DSHARED_VALIDATOR", f"-L{libs}", "-Wl,-rpath,$ORIGIN/private-libs",
                             "-lcache-validator")
        return library

    def build_library(self, path, rejected_word):
        subprocess.run([self.cc, "-shared", "-fPIC", "-x", "c", "-", "-o", path], check=True,
                       input=f"int rejects(unsigned word) {{ return word == {rejected_word}; }}\n", text=True)

    def test_warm_exact_bytes_and_validator_identity(self):
        self.build_validator()
        self.check(1, 1)
        self.check(1, 1)
        self.check(2, 2)
        entries = [p for p in self.cache.iterdir() if p.read_bytes() == (1).to_bytes(4, sys.byteorder)]
        self.assertEqual(len(entries), 1)
        for suffix in (b"x", b"xx", b"xxx", b"xxxx"):
            with entries[0].open("ab") as f:
                f.write(suffix)
            self.check(1, 3 + len(suffix) - 1)
        self.check(0, 7, valid=False)
        self.check(0, 8, valid=False)
        # Make a same-size change to executable bytes and preserve its mtime.
        s = self.validator.stat()
        with self.validator.open("r+b") as f:
            f.seek(-1, os.SEEK_END)
            last = f.read(1)
            f.seek(-1, os.SEEK_END)
            f.write(bytes([last[0] ^ 1]))
        os.utime(self.validator, ns=(s.st_atime_ns, s.st_mtime_ns))
        self.check(1, 9)
        self.check(1, 9)
        self.check(1, 10, RELIFT_SPIRV_VAL_CACHE="")
        self.check(1, 11, RELIFT_SPIRV_VAL_CACHE="")
        # Even with identical hashes, a v3 success must not be reused.
        for entry in self.cache.iterdir():
            self.assertTrue(entry.name.startswith("v4-"))
            entry.rename(entry.with_name("v3-" + entry.name[3:]))
        self.check(1, 12)
        self.check(1, 12)

    def test_only_replacing_shared_library_invalidates_success(self):
        library = self.build_shared_validator()
        replacement = library.with_name("libreplacement.so")
        self.build_library(replacement, 1)
        self.check(1, 1)
        self.check(1, 1)
        replacement.replace(library)
        self.check(1, 2, valid=False, RELIFT_SPIRV_VAL_CACHE="")
        self.check(1, 3, valid=False)

    def test_ld_library_path_affects_startup_dso_without_reselecting_it(self):
        library = self.build_shared_validator()
        accept = self.directory / "accept"
        reject = self.directory / "reject"
        accept.mkdir()
        reject.mkdir()
        # Both search paths select the same DSO, whose behavior reads the environment.
        subprocess.run([self.cc, "-shared", "-fPIC", "-x", "c", "-", "-o", library],
                       check=True, text=True, input=r'''
#include <stdlib.h>
#include <string.h>
int rejects(unsigned word) {
    const char *path = getenv("LD_LIBRARY_PATH");
    const char *base = path ? strrchr(path, '/') : 0;
    return (word == 1 && base && !strcmp(base, "/reject")) ||
           (word == 2 && path && !*path);
}
''')
        with self.subTest(change="different search paths"):
            self.check(1, 1, LD_LIBRARY_PATH=str(accept))
            self.check(1, 1, LD_LIBRARY_PATH=str(accept))
            self.check(1, 2, valid=False, LD_LIBRARY_PATH=str(reject), RELIFT_SPIRV_VAL_CACHE="")
            self.check(1, 3, valid=False, LD_LIBRARY_PATH=str(reject))
        with self.subTest(change="unset to empty"):
            self.calls.unlink()
            self.env.pop("LD_LIBRARY_PATH", None)
            self.check(2, 1)
            self.check(2, 1)
            self.check(2, 2, valid=False, LD_LIBRARY_PATH="", RELIFT_SPIRV_VAL_CACHE="")
            self.check(2, 3, valid=False, LD_LIBRARY_PATH="")

    def test_arrow_in_library_path_cannot_reuse_stale_success(self):
        decoy = self.directory / "decoy.so"
        self.build_library(decoy, 0)
        for absolute in (True, False):
            with self.subTest(absolute=absolute):
                self.calls.unlink(missing_ok=True)
                for entry in self.cache.iterdir():
                    entry.unlink()
                # Without a SONAME, the link records the pathname in DT_NEEDED.
                # The loader lists it as a bare path; the arrow is part of the name.
                name = f"arrow-{absolute} => {decoy}"
                library = self.directory / name
                library.parent.mkdir(parents=True)
                self.build_library(library, 0)
                self.build_validator("-DSHARED_VALIDATOR", "-x", "none", str(library) if absolute else name)
                replacement = library.with_name("replacement.so")
                self.build_library(replacement, 1)
                self.check(1, 1)
                replacement.replace(library)
                self.check(1, 2, valid=False, RELIFT_SPIRV_VAL_CACHE="")
                self.check(1, 3, valid=False)
                self.assertEqual(list(self.cache.iterdir()), [])

    def test_changed_loader_search_during_validation_does_not_cache_success(self):
        fallback = self.build_shared_validator()
        self.build_library(fallback, 1)
        preferred = self.directory / "preferred-libs"
        preferred.mkdir()
        installed = preferred / fallback.name
        self.build_library(self.directory / "queued.so", 0)
        # While the higher-priority directory is empty the fallback would reject.
        self.check(1, 1, valid=False, LD_LIBRARY_PATH=str(preferred), RELIFT_SPIRV_VAL_CACHE="")
        self.check(1, 2, LD_LIBRARY_PATH=str(preferred), TEST_INSTALL_DSO_ON_VALIDATION=str(installed))
        installed.unlink()
        self.check(1, 3, valid=False, LD_LIBRARY_PATH=str(preferred))

    def test_unresolved_library_cannot_reuse_cached_success(self):
        library = self.build_shared_validator()
        self.check(1, 1)
        self.check(1, 1)
        library.unlink()
        p = self.check(1, 1, valid=False)
        self.assertIn(library.name, p.stderr)
        self.assertEqual(len(list(self.cache.iterdir())), 1)

    def test_newline_in_loaded_library_path_disables_cache(self):
        library = self.build_shared_validator()
        # The loader expands $ORIGIN; a legal path needn't be a safe text record.
        nested = self.directory / "line\nbreak"
        nested.mkdir()
        preferred = nested / library.name
        self.build_library(preferred, 2)
        self.build_validator("-DSHARED_VALIDATOR", f"-L{library.parent}",
                             "-Wl,-rpath,$ORIGIN/line\nbreak", "-lcache-validator")
        self.check(1, 1)
        self.check(1, 2)
        self.check(2, 3, valid=False)
        self.assertEqual(list(self.cache.iterdir()), [])

    def test_shell_validator_stays_uncached(self):
        self.validator.write_text("#!/bin/sh\nprintf x >> calls\ncat >/dev/null\n")
        self.validator.chmod(0o700)
        self.check(1, 1)
        self.check(1, 2)
        self.assertEqual(list(self.cache.iterdir()), [])


if __name__ == "__main__":
    unittest.main()
