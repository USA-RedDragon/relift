from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from ownership import dependencies


ROOT = Path(__file__).resolve().parents[1]


class NativeOwnershipTest(unittest.TestCase):
    def test_teak_dependency_resolves_in_both_guests(self):
        for unit in ("guests/nds/run/tests/test_run.c", "guests/3ds/srv_dsp.c"):
            with self.subTest(unit=unit):
                paths, error = dependencies(ROOT, unit)
                self.assertFalse(error, error)
                self.assertIn("cpus/teak/include/relift/teak/dispatch.h", paths)

    def test_native_owners_pass_type_and_linkage_checks(self):
        owners = [
            "core/window.c",
            "guests/gc/gxvk.c",
            "guests/sms/sms.c",
            "guests/sms/run/run.c",
            "guests/vita/display.c",
            "core/menu.c",
        ]
        result = subprocess.run(
            [sys.executable, "-B", "charter/check.py", "--ownership", *owners],
            cwd=ROOT,
            capture_output=True,
            text=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_compilable_ownership_violations_are_rejected(self):
        with tempfile.TemporaryDirectory() as tmp:
            top = Path(tmp)
            root = top / "runtime"
            shutil.copytree(
                ROOT,
                root,
                ignore=shutil.ignore_patterns("build", "__pycache__", "third_party"),
            )
            shutil.copytree(
                ROOT.parent / "gpus/flipperc/include", top / "gpus/flipperc/include"
            )
            shutil.copytree(
                ROOT / "third_party/renderdoc", root / "third_party/renderdoc"
            )
            shutil.copytree(
                ROOT / "third_party/emu2149", root / "third_party/emu2149"
            )
            (top / "core/emit/src").mkdir(parents=True)
            shutil.copyfile(
                ROOT.parent / "core/emit/src/prelude.h", top / "core/emit/src/prelude.h"
            )
            fixtures = {
                "core/charter_duplicate_pump.c": (
                    "S01",
                    """
#include <relift/window.h>
void duplicate_pump(const rl_window_backend *b, bool (*done)(void *), void *arg)
{
    void (*pump)(bool (*)(void *), void *) = b->run;
    pump(done, arg);
}
""",
                ),
                "guests/gc/charter_duplicate_decode.c": (
                    "S02",
                    """
#include "gxcopy.h"
void duplicate_publish(uint64_t *, uint64_t);
void duplicate_decode(const uint8_t *in, uint8_t *out, unsigned width,
                      uint64_t *sequence, uint64_t field)
{
    gx_scanline(in, out, width);
    duplicate_publish(sequence, field);
}
""",
                ),
                "guests/gc/charter_duplicate_publish.c": (
                    None,
                    """
#include <stdint.h>
void duplicate_publish(uint64_t *sequence, uint64_t field) { *sequence = field; }
""",
                ),
                "core/charter_duplicate_outputs.c": (
                    "S08",
                    """
#include <relift/audio.h>
uint32_t duplicate_outputs(const rl_audio_backend *b, char (*names)[128], uint32_t max)
{
    return b->outputs(names, max);
}
""",
                ),
            }
            sms = "guests/sms/run/run.c"
            original = (root / sms).read_text()
            shortened = original.replace(
                "rl_file_save_write(save, m->cart_ram, len)",
                "rl_file_save_write(save, m->cart_ram, 1)",
            )
            self.assertNotEqual(original, shortened)
            fixtures[sms] = ("S04", shortened)
            positive = "guests/gc/charter_independent_decode.c"
            fixtures[positive] = (
                None,
                """
#include "gxcopy.h"
struct unrelated_loop { void (*run)(void); };
void independent_decode(const uint8_t *in, uint8_t *out, unsigned width, struct unrelated_loop *loop)
{
    gx_scanline(in, out, width);
    loop->run();
}
""",
            )
            for unit, (_, text) in fixtures.items():
                (root / unit).write_text(text)
                compiled = subprocess.run(
                    [
                        "clang",
                        "-std=gnu11",
                        "-D_GNU_SOURCE",
                        "-Werror=implicit-function-declaration",
                        "-Icore",
                        "-Icore/include",
                        "-Icpus/z80",
                        "-Icpus/z80/include",
                        "-Iguests/sms",
                        "-Iguests/sms/run/include",
                        "-Ithird_party/emu2149",
                        "-I../gpus/flipperc/include",
                        "-fsyntax-only",
                        unit,
                    ],
                    cwd=root,
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(compiled.returncode, 0, compiled.stderr)
            result = subprocess.run(
                [sys.executable, "-B", "charter/check.py", "--ownership", *fixtures],
                cwd=root,
                capture_output=True,
                text=True,
            )
            for unit, (rule, _) in fixtures.items():
                if rule:
                    with self.subTest(rule=rule):
                        self.assertIn(
                            f"{rule} {unit}:",
                            result.stdout,
                            result.stdout + result.stderr,
                        )
            self.assertNotIn(positive, result.stdout)
            self.assertEqual(result.returncode, 1, result.stderr)
