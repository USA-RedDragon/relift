import concurrent.futures
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import patch

import gbcross


class CrossBuildTest(unittest.TestCase):
    def test_windows_closed_mapper_is_dev_only(self):
        cpu = Path(gbcross.ROOT, "runtime/cpus/x64")
        tool = gbcross.tool_for("windows-x64")
        cc = tool.cc + ["-std=c11", "-O2", "-I", str(cpu / "include"), "-c", str(cpu / "windows/closed_windows.c")]
        dev = ["-DRL_X64_CLOSED_DEV", "-DRL_X64_SCALAR_DEV"]
        player = ["-DRL_NO_NATIVE_EXEC", "-DRL_NO_DEBUG_STUB"]
        with tempfile.TemporaryDirectory() as work:
            obj = Path(work, "closed_windows.o")
            for flags, enabled in ((player, False), (dev + ["-DRL_NO_NATIVE_EXEC"], False), (dev, True)):
                with self.subTest(flags=flags):
                    result = gbcross.run(cc + flags + ["-o", str(obj)])
                    self.assertEqual(result.returncode, 0, result.stderr)
                    data = obj.read_bytes()
                    for symbol in (b"rl_x64_closed_enter", b"__imp_VirtualProtect"):
                        self.assertEqual(symbol in data, enabled, symbol)

    @unittest.skipUnless(shutil.which("zig"), "requires zig")
    def test_concurrent_windows_headers_use_private_sources(self):
        with tempfile.TemporaryDirectory() as root:
            headers = Path(root, "runtime/core/include/relift")
            headers.mkdir(parents=True)
            (headers / "probe.h").write_text("int probe;\n")
            cache = str(Path(root, "cache"))
            run = gbcross.subprocess.run

            def compile_header(cmd, **kwargs):
                self.assertNotIn("-", cmd)
                result = run(cmd, **kwargs)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertGreater(Path(cmd[cmd.index("-o") + 1]).stat().st_size, 0)
                return result

            tools = [gbcross.Tool(name, target, ["zig", "cc", "-target", target["zig"]], [], [], [], [], "")
                     for name, target in gbcross.TARGETS.items() if target["kind"] == "windows"]
            with patch.object(gbcross, "ROOT", root), patch.dict(os.environ, ZIG_LOCAL_CACHE_DIR=cache, ZIG_GLOBAL_CACHE_DIR=cache), \
                    patch.object(gbcross.subprocess, "run", compile_header), concurrent.futures.ThreadPoolExecutor(4) as pool:
                list(pool.map(gbcross.check_headers, tools * 2))


    @unittest.skipUnless(os.environ.get("RELIFT_CROSS_BIN"), "set RELIFT_CROSS_BIN to run Android links")
    def test_android_guest_links(self):
        for guest in ("n64", "nds"):
            with self.subTest(guest=guest), tempfile.TemporaryDirectory() as work:
                cmd = [gbcross.sys.executable, "-I", gbcross.__file__, "--target", "android-arm64",
                       "--relift", os.environ["RELIFT_CROSS_BIN"], "--work", work, "--guest", guest]
                result = gbcross.run(cmd)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue(Path(work, "out/android-arm64/program").is_file())
                self.assertFalse(Path(work, "rt-android-arm64/obj/guests/macos").exists())

    def test_cartridge_library_selection(self):
        from types import SimpleNamespace
        library = os.path.abspath("librelift_gb_devices.a")
        for guest in ("gb", "gba", "n64", "nds", "sms"):
            with self.subTest(guest=guest):
                args = SimpleNamespace(guest=guest, device_library=library)
                expected = library if guest in ("gb", "n64") else None
                self.assertEqual(gbcross.device_library(args, None, {}), expected)

    def test_make_builds_only_the_selected_guest(self):
        from types import SimpleNamespace
        for guest in ("gb", "gba", "n64", "nds", "sms"):
            with self.subTest(guest=guest), tempfile.TemporaryDirectory() as work:
                args = SimpleNamespace(target="android-arm64", jobs=2, guest=guest, work=work)
                tool = gbcross.Tool(args.target, gbcross.TARGETS[args.target], ["cc"], ["ar"], [], [], [], "")
                run = gbcross.run
                def dry_run(cmd):
                    result = run(cmd + ["-n"])
                    self.assertEqual(result.returncode, 0, result.stderr)
                    sources = {part for part in result.stdout.split() if part.startswith("guests/") and part.endswith(".c")}
                    self.assertTrue(any(path.startswith(f"guests/{guest}/") for path in sources))
                    shared = {path for path in sources if not path.startswith(f"guests/{guest}/")}
                    self.assertEqual(shared, {"guests/genesis/run/ports_gen.c"} if guest == "sms" else set())
                    return result
                with patch.object(gbcross, "run", dry_run):
                    gbcross.runtime_libs(args, tool)


class ReplayFlagsTest(unittest.TestCase):
    def test_android_links_the_runtime_presentation_libraries(self):
        with patch.object(gbcross, "find_ndk", return_value=("ndk", "bin")), \
                patch.object(gbcross, "ndk_revision", return_value="28"), patch.object(os.path, "isfile", return_value=True):
            for name in ("android-x64", "android-arm64"):
                libs = gbcross.tool_for(name).libs
                flags = [flag for arg in libs for flag in (Path(arg[1:]).read_text().split() if arg.startswith("@") else [arg])]
                self.assertTrue({"-landroid", "-lnativewindow", "-lEGL", "-lGLESv3"}.issubset(flags))

    def test_host_large_code_model_does_not_reach_cross_builds(self):
        for name, target in gbcross.TARGETS.items():
            tool = gbcross.Tool(name, target, [], [], [], [], [], "")
            self.assertNotIn("-mcmodel=large", gbcross.adjust(["-mcmodel=large"], tool))

    def test_windows_replay_preserves_size_optimization_without_forcing_outlining(self):
        flags = ["-Os", "-mllvm", "-enable-machine-outliner=always", "-g0", "-mllvm", "-verify-machineinstrs", "-mcx16"]
        for name in ("windows-x64", "windows-arm64"):
            with self.subTest(target=name):
                tool = gbcross.Tool(name, gbcross.TARGETS[name], [], [], [], [], [], "")
                expected = ["-Os", "-g0", "-mllvm", "-verify-machineinstrs"]
                if name == "windows-x64":
                    expected.append("-mcx16")
                self.assertEqual(gbcross.adjust(flags, tool), expected)

    def test_non_windows_replay_retains_outlining(self):
        name = "android-x64"
        tool = gbcross.Tool(name, gbcross.TARGETS[name], [], [], [], [], [], "")
        flags = ["-Os", "-mllvm", "-enable-machine-outliner=always", "-mcx16"]
        self.assertEqual(gbcross.adjust(flags, tool), flags)


if __name__ == "__main__":
    unittest.main()
