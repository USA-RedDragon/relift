import importlib.util
import io
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch


SOURCE = Path(__file__).resolve().parents[2] / "runtime/tools/cross/ios_deps.py"
SPEC = importlib.util.spec_from_file_location("ios_deps", SOURCE)
ios_deps = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(ios_deps)


class IosLoaderTest(unittest.TestCase):
    def test_ninja_only_sets_flags_used_by_both_c_builds(self):
        with patch.object(ios_deps.subprocess, "run", return_value=SimpleNamespace(returncode=0)) as run:
            ios_deps.cmake("src", "build", "stage", "iphoneos", [])
        command = run.call_args_list[0].args[0]
        self.assertIn("-DCMAKE_C_FLAGS=-mcpu=generic", command)
        for flag in ("CMAKE_CXX_FLAGS", "CMAKE_ASM_FLAGS", "CMAKE_XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED"):
            self.assertFalse(any(arg.startswith(f"-D{flag}=") for arg in command), flag)

    @unittest.skipUnless(sys.platform == "darwin", "needs the iPhone SDK")
    def test_ios_runtime_does_not_import_dlopen(self):
        runtime = SOURCE.parents[2]
        with tempfile.TemporaryDirectory() as tmp:
            obj = Path(tmp) / "hostlib.o"
            subprocess.run(["xcrun", "--sdk", "iphoneos", "clang", "-target", "arm64-apple-ios15.0",
                            "-I", runtime / "core/include", "-I", runtime / "core", "-c",
                            runtime / "core/hostlib.c", "-o", obj], check=True)
            imports = subprocess.check_output(["nm", "-u", obj], text=True).split()
            self.assertNotIn("_dlopen", imports)


class MoltenVkTest(unittest.TestCase):
    def test_main_installs_the_pinned_archive_for_each_target(self):
        for target, sdk_dir, archive_name, digest, slice_name in (
            ("ios-arm64", "arm64-ios", "MoltenVK-ios.tar",
             "b5d947b1660e6e9fed40b9cd2387e160aaab9e80b775c0cef7e14059405178c1", "ios-arm64"),
            ("ios-sim-arm64", "arm64-ios-sim", "MoltenVK-all.tar",
             "562a15a29bc358446a56a4091c5f7e08f604184187c1d34f712148b61ef17276", "ios-arm64_x86_64-simulator"),
        ):
            with self.subTest(target=target), tempfile.TemporaryDirectory() as tmp:
                root = Path(tmp)
                archive = root / archive_name
                with tarfile.open(archive, "w") as tar:
                    for name, data in (
                        (f"MoltenVK/MoltenVK/static/MoltenVK.xcframework/{slice_name}/libMoltenVK.a", slice_name.encode()),
                        ("MoltenVK/LICENSE", b"license"),
                    ):
                        item = tarfile.TarInfo(name)
                        item.size = len(data)
                        tar.addfile(item, io.BytesIO(data))

                def fetch(url, pin, _dl):
                    if url in ("sdl", "opus"):
                        return "placeholder"
                    self.assertTrue(url.endswith(f"/v1.4.2/{archive_name}"), url)
                    self.assertEqual(pin, digest)
                    return archive

                def cmake(_src, _build, prefix, _sdk, _extra):
                    prefix = Path(prefix)
                    if prefix.name == "sdl3":
                        for feature in ("DLOPEN_IN_LIBC", "DLOPEN_IN_LIBDL", "PTHREAD_SETNAME_NP"):
                            self.assertIn(f"-DHAVE_{feature}=OFF", _extra)
                    (prefix / "include").mkdir(parents=True)
                    (prefix / "lib").mkdir()
                    (prefix / "lib" / ("libSDL3.a" if prefix.name == "sdl3" else "libopus.a")).touch()

                pins = SimpleNamespace(fetch=fetch, SDL_URL="sdl", SDL_SHA256="", SDL_VERSION="fixture",
                                       OPUS_URL="opus", OPUS_SHA256="", OPUS_VERSION="fixture")
                with (
                    patch.object(sys, "platform", "darwin"),
                    patch.object(sys, "argv", ["ios_deps.py", "--cache", tmp, "--target", target]),
                    patch.object(ios_deps.shutil, "which", return_value="fixture"),
                    patch.object(ios_deps, "pins", return_value=pins),
                    patch.object(ios_deps, "unpack", return_value="fixture"),
                    patch.object(ios_deps, "cmake", cmake),
                    patch.object(sys, "stdout", io.StringIO()),
                ):
                    ios_deps.main()
                dest = root / "sdk" / "moltenvk" / sdk_dir
                self.assertTrue((dest / "lib/libMoltenVK.a").is_file(), f"missing {target} library")
                self.assertEqual((dest / "lib/libMoltenVK.a").read_bytes(), slice_name.encode())
                self.assertEqual((dest / "share/licenses/LICENSE").read_bytes(), b"license")

    @unittest.skipUnless(all(shutil.which(tool) for tool in ("clang", "llvm-ar", "llvm-objdump", "ld64.lld")),
                         "requires Clang and LLVM's Apple object tools")
    def test_staged_simulator_archive_has_simulator_metadata_and_links(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            src = root / "fixture.c"
            src.write_text("int fixture_vk(void) { return 42; }\n")
            sim = "arm64-apple-ios15.0-simulator"
            archives = {}
            for tag, triple in (("ios-arm64", "arm64-apple-ios15.0"),
                                ("ios-arm64_x86_64-simulator", sim)):
                obj = root / f"{tag}.o"
                archive = root / f"{tag}.a"
                subprocess.run(["clang", "-target", triple, "-c", src, "-o", obj], check=True)
                subprocess.run(["llvm-ar", "rcs", archive, obj], check=True)
                archives[tag] = archive
            bundle = root / "MoltenVK-all.tar"
            with tarfile.open(bundle, "w") as tar:
                base = "MoltenVK/MoltenVK/static/MoltenVK.xcframework"
                for tag, archive in archives.items():
                    tar.add(archive, arcname=f"{base}/{tag}/libMoltenVK.a")
                license_path = root / "LICENSE"
                license_path.write_text("fixture license\n")
                tar.add(license_path, arcname="MoltenVK/LICENSE")
            sdk = root / "destination"
            ios_deps.moltenvk(SimpleNamespace(fetch=lambda *_: bundle), root, sdk, "iphonesimulator")
            driver = root / "main.c"
            driver.write_text("int fixture_vk(void); int main(void) { return fixture_vk(); }\n")
            main = root / "main.o"
            subprocess.run(["clang", "-target", sim, "-c", driver, "-o", main], check=True)
            link = ["ld64.lld", "-fatal_warnings", "-arch", "arm64", "-platform_version",
                    "ios-simulator", "15.0", "15.0", "-o", root / "out", main]
            staged = sdk / "lib/libMoltenVK.a"
            details = subprocess.check_output(["llvm-objdump", "--macho", "--private-headers", staged], text=True)
            platforms = [line.split()[-1].lower() for line in details.splitlines() if "platform " in line]
            self.assertEqual(platforms, ["iossimulator"])
            subprocess.run([*link, staged], check=True, capture_output=True)


if __name__ == "__main__":
    unittest.main()
