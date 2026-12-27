import hashlib
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).with_name("main_stop.py")
SENTINEL = "owner-only-fixture-marker"


class MainStopTest(unittest.TestCase):
    def setUp(self):
        scratch = tempfile.TemporaryDirectory(prefix=SENTINEL)
        self.addCleanup(scratch.cleanup)
        self.directory = Path(scratch.name)
        self.rom = self.directory / "rom.bin"
        self.report = self.directory / "stop.txt"
        self.unit = self.directory / "unit.c"
        self.evidence = self.directory / "evidence.json"
        self.data = bytearray(b"\xff" * (128 * 1024))
        self.data[4:8] = bytes.fromhex("00001234")
        self.data[0x100:0x106] = bytes.fromhex("4ef900001234")
        self.data[0x110:0x114] = bytes.fromhex("00001234")
        self.data[0x120:0x126] = bytes.fromhex("203c00001234")
        self.data[0x1234:0x1238] = bytes.fromhex("303c4e75")
        self.rom.write_bytes(self.data)
        self.stop()

    def stop(self, target=0x1234, transfer="jump", cpu=0):
        field = "at" if transfer == "none" else "target"
        site = "" if transfer == "none" else "site: 0x100\n"
        self.report.write_text(
            f"relift stop report 1\nkind: missed code\nsummary: {SENTINEL}\n"
            f"guest layer: segacd\ncpu id: {cpu}\ntransfer: {transfer}\n"
            f"{field}: {target:#x} ({SENTINEL})\n{site}"
            "target words 0x1234: 303c 4e75\nend of report\n",
            encoding="ascii",
        )

    def invoke(self, *options, inputs=None, expected_status=0):
        args = [self.rom, self.report, *options] if inputs is None else inputs
        result = subprocess.run(
            [sys.executable, "-B", str(SCRIPT), *map(str, args)],
            capture_output=True, text=True, timeout=5,
        )
        self.assertEqual(result.returncode, expected_status, result.stderr)
        self.assertEqual(result.stderr, "")
        self.assertNotIn(SENTINEL, result.stdout)
        report = json.loads(result.stdout)
        self.assertTrue(all(type(n) is int and n >= 0 for n in report.values()))
        self.assertNotIn("0x1234", result.stdout)
        self.assertNotIn("303c", result.stdout)
        return report

    def check(self, report, **expected):
        self.assertEqual({key: report.get(key) for key in expected}, expected)

    def test_site_classifier_distinguishes_68000_control_transfer_forms(self):
        for form, instruction in {
            "jmp_an": "4ed0", "jmp_an_displacement": "4ee80010",
            "jmp_an_indexed": "4ef00010", "jmp_abs_short": "4ef81234",
            "jmp_abs_long": "4ef900001234", "jmp_pc_displacement": "4efa0010",
            "jmp_pc_indexed": "4efb0010", "jsr_an": "4e90",
            "jsr_an_displacement": "4ea80010", "jsr_an_indexed": "4eb00010",
            "jsr_abs_short": "4eb81234", "jsr_abs_long": "4eb900001234",
            "jsr_pc_displacement": "4eba0010", "jsr_pc_indexed": "4ebb0010",
            "rts": "4e75", "rtr": "4e77", "rte": "4e73", "branch": "51c8fffe",
        }.items():
            with self.subTest(form=form):
                data = bytes.fromhex(instruction)
                self.data[0x100:0x106] = data.ljust(6, b"\xff")
                self.rom.write_bytes(self.data)
                self.write_unit({0x100: len(data)})
                report = self.invoke(self.unit)
                self.check(report, site_emitted=1, **{f"site_kind_{form}": 1})
                self.assertEqual(sum(n for key, n in report.items() if key.startswith("site_kind_")), 1)
        self.data[0x100:0x106] = bytes.fromhex("4efb0110ffff")
        self.rom.write_bytes(self.data)
        self.check(self.invoke(), site_emitted=0, site_kind_unknown=1)
        self.stop(transfer="none")
        self.check(self.invoke(self.unit), site_emitted=0, site_kind_unknown=1)

    def test_emitted_move_fallthrough_matches_target_and_counts_contiguous_predecessors(self):
        self.data[0xfa:0x102] = bytes.fromhex("4e71203c00002010")
        self.rom.write_bytes(self.data)
        self.write_unit({0xf6: 2, 0xfa: 2, 0xfc: 4, 0x100: 2})
        self.stop(0x102)
        self.check(self.invoke(self.unit), site_kind_move=1, site_move_long=1, site_emitted=1,
                   site_emitted_length=2, site_fallthrough_matches_target=1,
                   site_contiguous_emitted_predecessors=2, emitted_boundary=0)
        self.check(self.invoke(), site_kind_move=1, site_fallthrough_matches_target=0,
                   site_contiguous_emitted_predecessors=0)
        self.data[0x100:0x102] = bytes.fromhex("2050")
        self.rom.write_bytes(self.data)
        self.check(self.invoke(self.unit), site_kind_movea=1, site_move_long=1,
                   site_fallthrough_matches_target=1)
        self.data[0x100:0x102] = bytes.fromhex("4ed0")
        self.rom.write_bytes(self.data)
        self.check(self.invoke(self.unit), site_kind_jmp_an=1, site_fallthrough_matches_target=0)

    def test_move_classifier_checks_encoding_and_emitted_length(self):
        for opcode, kind, width in [("10c0", "move", "byte"), ("307c1234", "movea", "word"),
                                    ("1040", "unknown", None), ("183d", "unknown", None)]:
            with self.subTest(opcode=opcode):
                data = bytes.fromhex(opcode)
                self.data[0x100:0x106] = data.ljust(6, b"\xff")
                self.rom.write_bytes(self.data)
                self.write_unit({0x100: 6})
                self.stop(0x106)
                expected = {f"site_kind_{kind}": 1}
                if width is not None:
                    expected[f"site_move_{width}"] = 1
                self.check(self.invoke(self.unit), site_fallthrough_matches_target=0, **expected)

    def test_target_decodes_only_as_plausible_not_an_established_boundary(self):
        report = self.invoke()
        available = report.get("decoder_available", 0)
        self.check(report, decoder_unavailable=1 - available,
                   target_direct_decode_plausible=available,
                   target_direct_decode_length=4 * available,
                   emitted_boundary=0, reachable_boundary=0, plausible_boundary=0)
        self.stop(0x1fffe)
        for rejected in ("303c", "4afc", "ffff"):
            self.data[-2:] = bytes.fromhex(rejected)
            self.rom.write_bytes(self.data)
            self.check(self.invoke(), target_direct_decode_plausible=0,
                       target_direct_decode_length=0)

    def test_optional_decoder_failure_leaves_an_identical_integer_schema(self):
        without_decoder = subprocess.run(
            [sys.executable, "-B", "-I", "-S", str(SCRIPT), str(self.rom), str(self.report)],
            capture_output=True, text=True, timeout=5,
        )
        self.assertEqual(without_decoder.returncode, 0)
        self.assertEqual(without_decoder.stderr, "")
        report = json.loads(without_decoder.stdout)
        self.assertEqual(report.keys(), self.invoke().keys())
        self.check(report, decoder_available=0, decoder_unavailable=1,
                   target_direct_decode_plausible=0, site_kind_jmp_abs_long=1)

    def write_unit(self, rows):
        body = "".join(f"    {{ UINT64_C(0x{a:x}), {n}u, RL_FN_MAY_UNWIND, segacd_main_{a:x} }},\n"
                       for a, n in rows.items())
        self.unit.write_text("static const rl_fn_entry fns[] = {\n" + body
                             + "};\nconst rl_unit rl_unit_segacd_main = {\n", encoding="ascii")

    def test_bare_stop_does_not_treat_alignment_or_identical_bytes_as_code(self):
        self.check(
            self.invoke(), target_even=1, target_in_boot_rom=1, transfer_jump=1,
            raw_be_long_matches=4, raw_be_short_matches=4, reset_vector_matches=1,
            relift_unit_supplied=0, emitted_boundary=0, evidence_supplied=0,
            reachable_boundary=0, plausible_boundary=0, routine_entry=0,
            table_references=0, constant_references=0, reachable_flow_references=0,
        )

    def test_emitted_instruction_start_is_not_a_routine_or_its_interior(self):
        self.data[0x130:0x134] = bytes.fromhex("4eb81234")
        self.rom.write_bytes(self.data)
        self.unit.write_text(
            "static const rl_fn_entry fns[] = {\n"
            "    { UINT64_C(0x100), 6u, RL_FN_MAY_UNWIND, segacd_main_100 },\n"
            "    { UINT64_C(0x130), 4u, RL_FN_MAY_UNWIND, segacd_main_130 },\n"
            "    { UINT64_C(0x1234), 4u, RL_FN_MAY_UNWIND, segacd_main_1234 },\n"
            "};\nconst rl_unit rl_unit_segacd_main = {\n", encoding="ascii",
        )
        self.check(self.invoke(self.unit), relift_unit_supplied=1,
                   emitted_boundary=1, inside_emitted_instruction=0, routine_entry=0,
                   emitted_absolute_calls=1, emitted_absolute_jumps=1,
                   emitted_absolute_site_to_target=1, emitted_site_jumps=1,
                   reachable_flow_references=0)
        self.stop(transfer="call")
        self.check(self.invoke(self.unit), transfer_call=1, emitted_absolute_site_to_target=1,
                   emitted_site_jumps=1, emitted_site_calls=0)
        self.stop(0x1236)
        self.check(self.invoke(self.unit), emitted_boundary=0, inside_emitted_instruction=1,
                   emitted_absolute_jumps=0, emitted_absolute_site_to_target=0)

    def test_owner_evidence_distinguishes_reachability_plausibility_and_references(self):
        evidence = {
            "rom_sha256": hashlib.sha256(self.data).hexdigest(),
            "decoded": [[0x100, 6, "reachable"], [0x1234, 4, "reachable"],
                        [0x1236, 2, "speculative"]],
            "routines": [0x1234],
            "references": [[0x100, 0x1234, "jump"], [0x110, 0x1234, "table"],
                           [0x122, 0x1234, "constant"], [0x120, 0x1234, "call"]],
        }
        self.evidence.write_text(json.dumps(evidence), encoding="ascii")
        self.check(self.invoke("-", self.evidence), evidence_supplied=1,
                   reachable_boundary=1, plausible_boundary=0, routine_entry=1,
                   table_references=1, constant_references=1, reachable_flow_references=1,
                   reachable_site_to_target=1, reachable_site_matches_reported_transfer=1)
        self.stop(transfer="call")
        self.check(self.invoke("-", self.evidence), reachable_site_to_target=1,
                   reachable_site_matches_reported_transfer=0)
        self.stop(0x1236)
        self.check(self.invoke("-", self.evidence), reachable_boundary=0,
                   inside_reachable_instruction=1, plausible_boundary=1,
                   routine_entry=0, reachable_flow_references=0)
        evidence["rom_sha256"] = "0" * 64
        self.evidence.write_text(json.dumps(evidence), encoding="ascii")
        self.assertEqual(self.invoke("-", self.evidence, expected_status=2), {"input_errors": 1})

    def test_alignment_mapping_and_transfer_are_independent(self):
        for target, kind, even, inside in [
            (0x1235, "call", 0, 1), (0x20000, "entry", 1, 0),
            (0x20001, "resume", 0, 0), (0x1234, "none", 1, 1),
        ]:
            with self.subTest(transfer=kind):
                self.stop(target, kind)
                self.check(self.invoke(), target_even=even, target_in_boot_rom=inside,
                           **{f"transfer_{kind}": 1})

    def test_input_errors_never_echo_raw_data_or_paths(self):
        self.assertEqual(self.invoke(inputs=[], expected_status=2), {"input_errors": 1})
        self.assertEqual(self.invoke(self.unit, expected_status=2), {"input_errors": 1})
        self.stop(cpu=1)
        self.assertEqual(self.invoke(expected_status=2), {"input_errors": 1})
        self.stop(transfer=SENTINEL)
        self.assertEqual(self.invoke(expected_status=2), {"input_errors": 1})
        self.report.write_bytes(b"\xff" + SENTINEL.encode())
        self.assertEqual(self.invoke(expected_status=2), {"input_errors": 1})


if __name__ == "__main__":
    unittest.main()