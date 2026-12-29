import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name("mode1_probe.py")


def report(cpu, target, site, kind="missed code"):
    return (f"relift stop report 1\nkind: {kind}\nguest layer: segacd\ncpu: m68k\n"
            f"cpu id: {cpu}\ntarget: {target}\nsite: {site}\n"
            "target words: private-sentinel\nregisters:\nprivate-sentinel\nend of report\n").encode()


class StopTest(unittest.TestCase):
    def test_unresolved_table_accepts_only_bounded_static_classes(self):
        from mode1_probe import stop_lines

        raw = report(2, "0x5f28", "unknown").replace(
            b"registers:", b"summary: Sub call table unresolved\nregisters:")
        plain = stop_lines(raw)
        self.assertEqual(plain[-1], "table_stop\tunresolved")
        header = b"SCT1\nhardware or external input\n"
        for bits, name in enumerate(("no writer found statically", "constant write observed",
                                     "value unknown", "constant and unknown writes", "walk truncated")):
            lanes = bytearray(0x120)
            lanes[0x5f29 - 0x5ee0] = bits
            record = header + lanes
            self.assertEqual(stop_lines(raw, table=record), plain + (
                "table_boundary\thardware or external input", f"table_writer\t{name}"))
        for bad in (record[:-1], record + b"x", record.replace(b"SCT1", b"SCT2"),
                    record.replace(b"hardware or external input", b"private-sentinel"), header + bytes([8]) * 0x120):
            self.assertEqual(stop_lines(raw, table=bad), plain)
        changed = raw.replace(b"unresolved", b"changed")
        self.assertEqual(stop_lines(changed, table=record), stop_lines(changed))

    def test_cdd_clock_categories_require_matching_boundary(self):
        from mode1_probe import table_lines

        for label, boundary in ((b"width", b"unmodeled device write"),
                                (b"byte even", b"unmodeled device write"),
                                (b"byte odd", b"unmodeled device write"),
                                (b"long fader then clock", b"unmodeled device write"),
                                (b"long clock then status", b"unmodeled device write"),
                                (b"value not admitted", b"unmodeled device write"),
                                (b"value unknown", b"unknown register or count")):
            record = b"SCT2\n" + boundary + b"\nCDD clock: " + label + b"\n" + bytes(0x120)
            self.assertIn("table_device\tCDD clock: " + label.decode(), table_lines(0x5f28, record))
            self.assertEqual(table_lines(0x5f28, record.replace(label, b"private-sentinel")), ())
            self.assertEqual(table_lines(0x5f28, record.replace(boundary, b"startup ended")), ())

    def test_locked_tas_requires_the_intrinsic_boundary(self):
        from mode1_probe import table_lines

        name = b"reset and LEDs: TAS: next reads flags"
        record = b"SCT2\nunsupported startup path\n" + name + b"\n" + bytes(0x120)
        self.assertIn("table_device\t" + name.decode(), table_lines(0x5f28, record))
        self.assertEqual(table_lines(0x5f28, record.replace(name, name + b"-sentinel")), ())
        self.assertEqual(table_lines(0x5f28, record.replace(b"TAS", b"logic")), ())
        self.assertEqual(table_lines(0x5f28, record.replace(b"unsupported startup path", b"hardware or external input")), ())

    def test_reset_read_forms_only_match_a_failed_read(self):
        from mode1_probe import table_lines

        for form in (b"bit test zero", b"bit test LED", b"bit test version", b"bit test RES0", b"byte read",
                     b"word read", b"stored read", b"masked read", b"other read", b"long move to register",
                     b"long move to memory", b"MOVEM", b"compare", b"logic", b"arithmetic",
                     b"bit set: next reads flags", b"bit clear: next replaces flags", b"bit change: flags unresolved",
                     b"arithmetic: flags unresolved", b"logic: next replaces flags", b"arithmetic: next reads flags",
                     b"masked read: next reads flags"):
            name = b"reset and LEDs: " + form
            record = b"SCT2\nhardware or external input\n" + name + b"\n" + bytes(0x120)
            self.assertIn("table_device\t" + name.decode(), table_lines(0x5f28, record))
            self.assertEqual(table_lines(0x5f28, record.replace(name, name + b"-sentinel")), ())
            self.assertEqual(table_lines(0x5f28, record.replace(b"hardware or external input", b"unmodeled device write")), ())

    def test_read_device_labels_reject_unknown_or_write_only_names(self):
        from mode1_probe import table_lines

        header = b"SCT2\nhardware or external input\n"
        tail = b"\n" + bytes(0x120)
        for name in (b"Word RAM", b"backup RAM", b"PCM", b"unmapped", b"reset and LEDs", b"memory control",
                     b"CDC mode", b"CDC register", b"CDC host", b"CDC DMA", b"stopwatch", b"communication flags",
                     b"Main command", b"Sub status", b"timer", b"interrupt mask", b"fader", b"CDD clock",
                     b"CDD status", b"CDD command", b"font", b"graphics", b"subcode", b"other gate"):
            self.assertIn("table_device\t" + name.decode(), table_lines(0x5f28, header + name + tail))
        for name in (b"private-sentinel", b"CDD clock: byte even", b"multiple registers", b"CDD clock: value unknown"):
            self.assertEqual(table_lines(0x5f28, header + name + tail), ())
        self.assertEqual(table_lines(0x5f28, b"SCT2\nunmodeled device write\nMain command" + tail), ())

    def test_table_device_requires_a_known_class_and_matching_boundary(self):
        from mode1_probe import table_lines

        record = b"SCT2\nunmodeled device write\nfont\n" + bytes(0x120)
        self.assertEqual(table_lines(0x5f28, record), (
            "table_boundary\tunmodeled device write", "table_writer\tno writer found statically", "table_device\tfont"))
        for bad in (record[:-1], record + b"x", record.replace(b"font", b"private-sentinel"),
                    record.replace(b"unmodeled device write", b"unknown PRG source")):
            self.assertEqual(table_lines(0x5f28, bad), ())

    def test_below_module_classifies_vectors_table_and_writer_without_addresses(self):
        from mode1_probe import stop_lines

        flags = bytearray(0x6000)
        flags[0x80:0x82] = bytes([1, 1])
        flags[0x5ee0:0x5ee6] = bytes([2] * 6)
        flags[0x5f2a:0x5f2c] = bytes([1, 2])
        flags[0x500:0x502] = bytes([4, 4])
        for target, area, writer in (
            (0x80, "vectors", "Main CPU"),
            (0x5ee0, "call table", "Sub CPU"),
            (0x5f2a, "call table", "Main and Sub CPUs"),
            (0xff, "vectors", "none"),
            (0x100, "other", "none"),
            (0x500, "other", "DMA"),
        ):
            lines = stop_lines(report(2, hex(target), "unknown"), bytes(0x80000), flags)
            self.assertEqual(lines[-2:], (f"target_sub_area\t{area}", f"target_writer\t{writer}"))

    def test_sub_prg_map_adds_only_placement_presence_and_analysis_labels(self):
        from mode1_probe import stop_lines

        flags = bytearray(0x80000)
        for address, value in [(0x500, 7), (0x6020, 2), (0x7000, 1)]:
            flags[address] = value
        for address, placement, recovered, entry in (
            (0x500, "below module", "present", "function start"),
            (0x6020, "inside module", "absent", "instruction only"),
            (0x7000, "retained upload", "present", "nothing"),
            (0x7100, "outside upload", "absent", "nothing"),
        ):
            self.assertEqual(stop_lines(report(2, hex(address), "unknown"), flags)[-3:],
                             (f"target_placement\t{placement}", f"target_recovered\t{recovered}",
                              f"target_analysis\t{entry}"))

    def test_normal_exit_without_completion_is_reported(self):
        from mode1_probe import run_result

        self.assertEqual(run_result(b"", 0, ()),
                         ("not run", ("stop\tnormal exit without completion", "progress\tunavailable")))
        data = bytearray(0x1010)
        for released, label in ((0, "Sub not released"), (1, "Sub released")):
            self.assertEqual(run_result(data, 0, (), released),
                             ("not run", ("stop\tnormal exit without completion", f"progress\t{label}")))
        data[0x100A:0x100C] = b"\x49\xd3"
        self.assertEqual(run_result(data, 0, (), 1),
                         ("not run", ("stop\tnormal exit without completion", "progress\tmodule init reached")))
        data[0x1000:0x1002] = b"\x13\x57"
        self.assertEqual(run_result(data, 0, ()),
                         ("fail", ("stop\tnormal exit without completion", "progress\tprobe started")))
        data[-2:] = b"\xa5\x5a"
        self.assertEqual(run_result(data, 0, ()), ("fail", ()))

    def test_poll_record_is_a_version_and_two_allowlisted_labels(self):
        from mode1_probe import read_poll, run_result

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "poll"
            for data in (b"", b"\x03\x02\x01", b"\x01\x02\xff", b"\x01\x02\x01X"):
                path.write_bytes(data)
                self.assertIsNone(read_poll(path))
            path.write_bytes(b"\x01\x02\x01")
            waits = read_poll(path)
        self.assertEqual(waits, ("Sub communication flag", "Main communication flag"))
        _, lines = run_result(b"", 0, (), 1, ("frame limit", "STOP waiting for interrupt"), waits)
        self.assertEqual(lines[-2:], ("main_wait\tSub communication flag", "sub_wait\tunclassified"))
        _, lines = run_result(b"", 0, (), 1, ("guest stop", "still running"), waits)
        self.assertEqual(lines[-1], "sub_wait\tunclassified")
        self.assertFalse(any(line.startswith("main_wait\t") for line in lines))

    def test_activity_since_release_is_not_a_wait(self):
        from mode1_probe import read_poll, run_result

        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "poll"
            for raw in (bytes([3, 9, 9, 4, 0]), bytes([3, 9, 9, 0, 16]), bytes([3, 9, 9, 0, 0, 0])):
                path.write_bytes(raw)
                self.assertIsNone(read_poll(path))
            path.write_bytes(bytes([3, 9, 9, 5, 17]))
            self.assertEqual(read_poll(path)[-1], "reset range reads only; no flag access")
            path.write_bytes(bytes([3, 9, 9, 5, 11]))
            waits = read_poll(path)
        _, lines = run_result(b"", 0, (), 1, ("frame limit", "still running"), waits)
        self.assertEqual(lines[-2:], ("main_expansion_activity\treads; flag reads",
                                      "sub_bus_activity\treads and writes; flag writes"))
        _, lines = run_result(b"", 0, (), 1, ("frame limit", "STOP waiting for interrupt"), waits)
        self.assertFalse(any("activity" in line for line in lines))

    def test_image_limit_counts_only_selected_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            images = [Path(tmp) / f"private-{n}.bin" for n in range(3)]
            proc = subprocess.run([sys.executable, SCRIPT, "--limit", "2", *images], capture_output=True)
        self.assertEqual((proc.returncode, proc.stdout, proc.stderr),
                         (2, b"buram.0x0000\tnot run\nburam.0x0000\tnot run\n"
                             b"pass\t0\nfail\t0\nnot run\t2\n", b""))

    def test_owner_local_report_is_reduced_to_fixed_labels(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "private-report"
            path.write_bytes(report(2, "0x6078", "0x81234"))
            proc = subprocess.run([sys.executable, SCRIPT, "--stop-report", path], capture_output=True)
        self.assertEqual((proc.returncode, proc.stdout, proc.stderr),
                         (0, b"stop\tmissed code\nstop_cpu\tSub 68000\ntarget_region\tPRG-RAM\n"
                             b"site_region\tword RAM\n", b""))

    def test_mode1_maps_the_main_cpu_and_rejects_unknown_fields(self):
        from mode1_probe import stop_lines
        self.assertEqual(stop_lines(report(0, "0x400100 annotation", "0xeffffc")),
                         ("stop\tmissed code", "stop_cpu\tMain 68000",
                          "target_region\tBIOS ROM", "site_region\twork RAM"))
        self.assertEqual(stop_lines(report(0, "0x100", "0x420000"))[-2:],
                         ("target_region\tcartridge", "site_region\tPRG-RAM"))
        self.assertEqual(stop_lines(report(2, "0x400100", "unknown"))[-2:],
                         ("target_region\tunmapped", "site_region\tunknown"))
        self.assertEqual(stop_lines(report(2, "0x6078", "unknown", "private-sentinel")),
                         ("stop\tother", "stop_cpu\tSub 68000", "target_region\tPRG-RAM", "site_region\tunknown"))
        self.assertEqual(stop_lines(report(2, "0x6078", "unknown").replace(b"end of report", b"")), ())
