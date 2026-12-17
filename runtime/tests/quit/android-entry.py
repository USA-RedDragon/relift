"""Run the generated mobile entry with production Android init and finish on Linux."""
import os
import subprocess
import tempfile
from pathlib import Path

tests = Path(__file__).resolve().parent
core = tests.parents[1] / "core"
repo = core.parents[1]
source = (repo / "guests/nds/guest/src/program.rs").read_text()
start = source.index("    let mobile = ")
end = source.index("        relift_guest::Entry::Main =>", start)
# Compile the actual generator branch with only the unrelated program payload
# replaced. This keeps the Android/iOS selection and the C template in Rust.
render = """
use std::fmt::Write;
mod relift_guest { pub enum Entry { Android, Ios, Main } }
fn main() {
    let mut s = String::new();
    let program = "int prog = 0; (void)save;";
    let host = (match std::env::args().nth(1).as_deref() {
        Some("android") => relift_guest::Entry::Android,
        Some("ios") => relift_guest::Entry::Ios,
        _ => relift_guest::Entry::Main,
    }, "save");
    let c_string = |s: &str| format!("{s:?}");
""" + source[start:end].replace("host.entry", "host.0").replace("host.save", "host.1") + """
        relift_guest::Entry::Main => unreachable!(),
    }
    print!("{s}");
}
"""
ndk = Path(os.environ.get("ANDROID_NDK_HOME", "/opt/android-ndk"))
sysroot = ndk / "toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/include"
with tempfile.TemporaryDirectory() as directory:
    root = Path(directory)
    (root / "render.rs").write_text(render)
    subprocess.run(["rustc", "--edition=2024", root / "render.rs", "-o", root / "render"], check=True)
    android = subprocess.check_output([root / "render", "android"], text=True)
    ios = subprocess.check_output([root / "render", "ios"], text=True)
    assert ios.count("rl_ios_flush();") == 1 and ios.index("rl_ios_flush();") < ios.index("return rl_finish_main(status);")
    (root / "entry.h").write_text(android)
    # Use the real Android and JNI declarations, without mixing host and NDK libc headers.
    (root / "android").mkdir()
    (root / "jni.h").symlink_to(sysroot / "jni.h")
    (root / "android/log.h").symlink_to(sysroot / "android/log.h")
    exe = root / "entry"
    subprocess.run(["clang", "-std=c11", "-D_GNU_SOURCE", "-D__ANDROID__", "-DRL_BUILDING_RUNTIME",
                    "-DRL_STATIC_RUNTIME", "-Wall", "-Wextra", "-Werror", "-I.", "-Iinclude", "-I", root,
                    "-ffunction-sections", "-Wl,--gc-sections,--wrap=usleep,--wrap=nanosleep",
                    tests / "android-entry.c", "../host/android_sdl3.c", "finish.c", "-pthread", "-o", exe],
                   cwd=core, check=True, timeout=30)
    for case, expected in [("empty", b"status=42 drains=0 waits=0\n"),
                           ("android", b"status=42 drains=1 waits=0\n")]:
        result = subprocess.run([exe, case], capture_output=True, check=True, timeout=2)
        assert result.stderr == expected, (case, result.stderr, expected)
        print(case, result.stderr.decode().strip())
