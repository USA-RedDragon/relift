"""Mutation tests for the build's HID snapshot guard."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest


SWITCH = Path(__file__).resolve().parents[1]
RUNTIME = SWITCH.parents[1]


class SnapshotGuardTests(unittest.TestCase):
    def check_mutation(self, path, old, new, access):
        # Run the actual guard on copies; no tracked source is ever modified.
        with TemporaryDirectory(dir=os.environ.get("TMPDIR", Path.cwd())) as directory:
            runtime = Path(directory)
            switch = runtime / "guests/switch"
            (switch / "tests").mkdir(parents=True)
            (runtime / "core").mkdir()
            for source in SWITCH.glob("*hid*.[ch]"):
                shutil.copyfile(source, switch / source.name)
            shutil.copyfile(RUNTIME / "core/ports.c", runtime / "core/ports.c")
            checker = switch / "tests/check_hid_snapshot.py"
            shutil.copyfile(SWITCH / "tests/check_hid_snapshot.py", checker)

            def run_checker():
                return subprocess.run([sys.executable, str(checker)], capture_output=True, text=True)

            clean = run_checker()
            self.assertEqual(clean.returncode, 0, clean.stderr)
            target = runtime / path
            source = target.read_text()
            self.assertEqual(source.count(old), 1, f"ambiguous mutation in {path}: {old}")
            target.write_text(source.replace(old, new, 1))
            result = run_checker()
            self.assertNotEqual(result.returncode, 0, f"guard accepted live access: {access}")
            self.assertRegex(result.stderr, rf"{target.name}:\d+: unexpected HID input access: {access}")

    def test_publisher_cannot_read_port_live(self):
        self.check_mutation(
            "guests/switch/srv_hid_dev.c",
            "rl_ports_eval(g_port_ref[player][c], s)",
            "rl_ports_read(g_port_ref[player][c])",
            "rl_ports_read",
        )

    def test_publisher_cannot_reselect_rail(self):
        self.check_mutation(
            "guests/switch/srv_hid_mouse.c",
            "bool on = tick->mouse.captured;",
            "bool on = pick_side() == NM_TYPE_JOY_LEFT;",
            "pick_side",
        )

    def test_publisher_cannot_read_live_side_field(self):
        self.check_mutation(
            "guests/switch/srv_hid_mouse.c",
            "bool on = tick->mouse.captured;",
            "bool on = m.side == SIDE_LEFT;",
            r"m\.side",
        )

    def test_port_evaluation_cannot_resample_its_snapshot(self):
        self.check_mutation(
            "core/ports.c",
            "    float best = 0.0f;\n    uint64_t now = g_nholds",
            "    rl_input_snapshot live;\n    rl_input_sample(&live);\n    s = &live;\n"
            "    float best = 0.0f;\n    uint64_t now = g_nholds",
            "rl_input_sample",
        )

    def test_port_evaluation_cannot_call_a_resampling_wrapper(self):
        self.check_mutation(
            "core/ports.c",
            "    float best = 0.0f;\n    uint64_t now = g_nholds",
            "    float best = rl_ports_read_binding(\"mouse:left\", 0);\n    uint64_t now = g_nholds",
            "rl_ports_read_binding",
        )

    def test_relocated_sampling_call_is_not_a_valid_acquisition(self):
        self.check_mutation(
            "guests/switch/srv_hid_mouse.c",
            "    bool valid = rl_input_hid_snapshot(source, consume, &tick->input, &tick->mouse);\n"
            "    pthread_mutex_unlock(&m_lock);\n    return valid;\n}\n\n"
            "void hid_nmouse_update(const hid_tick *tick)\n{",
            "    pthread_mutex_unlock(&m_lock);\n    return true;\n}\n\n"
            "void hid_nmouse_update(const hid_tick *tick)\n{\n"
            "    hid_tick live;\n    (void)rl_input_hid_snapshot(NULL, true, &live.input, &live.mouse);",
            "rl_input_hid_snapshot",
        )

    def test_publisher_cannot_clear_live_mouse_input(self):
        self.check_mutation(
            "guests/switch/srv_hid_mouse.c",
            "bool on = tick->mouse.captured;",
            "rl_mouse_hid_clear();\n        bool on = tick->mouse.captured;",
            "rl_mouse_hid_clear",
        )

    def test_publisher_cannot_use_resampling_wrappers(self):
        for call, name in [
            ('rl_ports_read_binding("mouse:left", 0)', "rl_ports_read_binding"),
            ('relift_input("p1", "a")', "relift_input"),
            ('relift_setting_binding_value("input.menu")', "relift_setting_binding_value"),
        ]:
            with self.subTest(wrapper=name):
                self.check_mutation(
                    "guests/switch/srv_hid_dev.c", "rl_ports_eval(g_port_ref[player][c], s)", call, name
                )


if __name__ == "__main__":
    unittest.main()
