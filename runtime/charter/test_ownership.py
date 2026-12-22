import contextlib
import io
import unittest
from unittest.mock import patch

import check


class Ownership(unittest.TestCase):
    def rejects(self, rel, before, after, message):
        original = check.read
        body = original(rel)
        self.assertIn(before, body)
        with (
            patch.object(check, "read", side_effect=lambda name: body.replace(before, after, 1)
                         if name == rel else original(name)),
            patch.object(check, "check_ownership", return_value=[]),
        ):
            output = io.StringIO()
            with contextlib.redirect_stdout(output):
                self.assertEqual(check.main(), 1, output.getvalue())
            self.assertIn(f"FAIL {message}", output.getvalue())

    def test_window_entry_delegates_session_ownership(self):
        self.rejects("core/window.c", "return window_session_run(body, arg, code);",
                     "return body(arg);", "window_session_has_one_owner")

    def test_wasm_adapters_use_one_scheduled_quit_owner(self):
        for guest in ("gba", "n64"):
            body = check.read(f"host/wasm/{guest}.c")
            with self.subTest(guest=guest):
                self.assertNotRegex(body, r"\b(?:rl_sched_break|rl_process_exit)\s*\(")
                self.assertIn("rl_wasm_scheduled_break(&stop, run.k)", body)
                self.assertIn("run.check = rl_wasm_scheduled_check;", body)
                self.assertIn("run.check_user = &stop;", body)

    def test_wasm_adapter_cannot_bypass_scheduled_quit_owner(self):
        original = check.read
        for guest, forbidden in (("gba", "rl_sched_break(run.k);"), ("n64", "rl_process_exit(0);")):
            path = f"host/wasm/{guest}.c"
            body = original(path)
            needle = "rl_wasm_scheduled_break(&stop, run.k);"
            with self.subTest(guest=guest):
                self.assertIn(needle, body)
                mutated = body.replace(needle, forbidden, 1)
                with patch.object(check, "read", side_effect=lambda rel: mutated if rel == path else original(rel)):
                    self.assertIn(f"{path}: the adapter must not break the scheduler or exit directly",
                                  check.wasm_scheduled_quit_owner())

    def test_wasm_quit_objects_have_one_owner_per_primitive(self):
        self.assertEqual(check.wasm_scheduled_quit_owner(), [])

    def test_wasm_quit_rejects_macro_expanded_relocations(self):
        original = check.read
        bypasses = (
            ("void charter_quit(void) { QUIT(rl_sched_, break)(0); }", "rl_sched_break"),
            ("void (*charter_quit)(uint32_t) = QUIT(rl_process_, exit);", "rl_process_exit"),
        )
        path = "host/wasm/gba.c"
        for bypass, api in bypasses:
            mutated = original(path) + "\n#define QUIT(a, b) a ## b\n" + bypass + "\n"
            with (
                self.subTest(api=api),
                patch.object(check, "read", side_effect=lambda rel: mutated if rel == path else original(rel)),
            ):
                problems = check.wasm_scheduled_quit_owner()
                self.assertTrue(problems)
                self.assertTrue(all(
                    problem.startswith(f"{path}: ") and f"relocation to {api} belongs only in" in problem
                    for problem in problems
                ), problems)

    def test_an_unused_charter_allowance_must_be_removed(self):
        existing = check.load_allow
        unused = ("core/charter_nonexistent.c", "a64-isa")
        allowances, errors = existing()
        with (
            patch.object(check, "load_allow", return_value=(allowances | {unused: "fixture"}, errors)),
            patch.object(check, "check_ownership", return_value=[]),
            contextlib.redirect_stdout(io.StringIO()) as output,
        ):
            self.assertEqual(check.main(), 1, output.getvalue())
        report = output.getvalue()
        self.assertIn("FAIL every_allowance_is_used", report)
        self.assertIn("allow.txt: `core/charter_nonexistent.c a64-isa` matches nothing any more; remove it", report)

    def test_menu_allows_its_local_query_definition(self):
        self.assertEqual(check.audio_output_owner(check.read("core/menu.c")), [])

    def test_menu_does_not_query_audio_outside_snapshot(self):
        self.rejects("core/menu.c", "static output_caps output_capabilities(",
                     "void duplicate_query(void) { rl_audio_outputs(0, 0); }\n"
                     "static output_caps output_capabilities(", "menu_uses_audio_output_snapshot")


if __name__ == "__main__":
    unittest.main()
