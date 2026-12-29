//! End to end for the Linux guest: a statically linked aarch64 ELF goes
//! through `relift import` and `relift build`, and the program runs with the
//! output and exit status the kernel would give it. The first test builds
//! its program from machine code written here; the second builds programs of
//! the guest's corpus (`guests/linux/guest/corpus`) with zig and compares
//! them with the answers recorded on a real arm64 Linux. Both skip with a
//! note when clang is not on `PATH`, and the second when zig is not, unless
//! `RELIFT_LINUX_REQUIRE` is set. `setjmp` and `coroutines` are built a second
//! time with trampoline mode forced; the corpus check script runs every
//! program in both modes. Only `hello` builds with the cold copy (the Go and
//! signal programs of the corpus check use it); the rest build without it,
//! which keeps the test short. The dynamic program builds as a dev build
//! (`relift build --dev`), so its libraries' lifted C compiles at -O0:
//! libc's 34 shards took 131 CPU seconds there against 1119 at the release
//! build's -O2. The static programs keep the release build, so the corpus
//! still runs code the optimizer compiled. The dynamic program is not run on
//! macOS: it needs a glibc arm64 Linux cross toolchain and sysroot. The
//! same program's lift and emit also have a peak memory bound
//! ([`LIFT_PEAK_MIB`]).

mod tiny;

#[path = "e2e_linux/library_fixture.rs"]
mod library_fixture;

#[path = "e2e_linux/library_native.rs"]
mod library_native;

#[cfg(target_os = "linux")]
#[path = "e2e_linux/riscv.rs"]
mod riscv;

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[path = "e2e_linux/futex_args.rs"]
mod futex_args;

#[cfg(target_os = "linux")]
#[path = "e2e_linux/mips.rs"]
mod mips;
#[cfg(target_os = "linux")]
#[path = "e2e_linux/mips_wide.rs"]
mod mips_wide;
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[path = "e2e_linux/mremap_zero.rs"]
mod mremap_zero;

use std::path::Path;

use relift_objfile::synth::{Builder, SegmentSpec};

#[cfg(target_os = "linux")]
fn aio_oracle_lock(name: &str) -> std::fs::File {
    let dir = std::env::var_os("RUNNER_TEMP")
        .or_else(|| std::env::var_os("CI_WORK"))
        .or_else(|| std::env::var_os("RELIFT_TEST_TMP"))
        .map_or_else(std::env::temp_dir, std::path::PathBuf::from);
    let lock = std::fs::File::open(&dir)
        .unwrap_or_else(|e| panic!("{name}: AIO oracle directory {dir:?}: {e}"));
    let start = std::time::Instant::now();
    lock.lock()
        .unwrap_or_else(|e| panic!("{name}: AIO oracle lock: {e}"));
    let waited = start.elapsed().as_micros();
    let (used, max) = aio_usage(name);
    eprintln!("{name}: AIO oracle wait_us={waited} aio-nr={used} aio-max-nr={max}");
    assert!(
        name != "aio-quota" || ((14..0x400000).contains(&max) && max.saturating_sub(used) >= 12),
        "{name}: insufficient or unsupported kernel quota: aio-nr={used} aio-max-nr={max}"
    );
    lock
}

#[cfg(target_os = "linux")]
fn aio_usage(name: &str) -> (u64, u64) {
    let read = |path| {
        std::fs::read_to_string(path)
            .unwrap_or_else(|e| panic!("{name}: AIO oracle {path}: {e}"))
            .trim()
            .parse::<u64>()
            .unwrap_or_else(|e| panic!("{name}: AIO oracle {path}: {e}"))
    };
    let used = read("/proc/sys/fs/aio-nr");
    let max = read("/proc/sys/fs/aio-max-nr");
    (used, max)
}

const BASE: u64 = 0x40_0000;

/// `write(1, "hello\n", 6); exit_group(7)`.
fn program() -> Vec<u8> {
    let code: [u32; 8] = [
        0xd280_0808,
        0xd280_0020,
        0x1000_7fc1,
        0xd280_00c2,
        0xd400_0001,
        0xd280_0ba8,
        0xd280_00e0,
        0xd400_0001,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.extend_from_slice(&0xd503_201fu32.to_le_bytes());
    let size = text.len() as u64;
    let msg = b"hello\n".to_vec();
    Builder {
        entry: BASE,
        segments: vec![
            SegmentSpec {
                addr: BASE,
                data: text,
                mem_size: size,
                flags: 5,
            },
            SegmentSpec {
                addr: BASE + 0x1000,
                mem_size: msg.len() as u64,
                data: msg,
                flags: 4,
            },
        ],
        ..Builder::default()
    }
    .build()
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn native_raw_write_and_exit() {
    let root = tiny::scratch("linux-native");
    let cache = root.join("cache");
    let image = root.join("raw");
    let text = vec![
        0x48, 0x8d, 0x35, 0xf9, 0x0f, 0, 0, 0xbf, 1, 0, 0, 0, 0xe8, 28, 0, 0, 0, 0xb8, 1, 0, 0, 0,
        0x0f, 5, 0x31, 0xff, 0x48, 0x83, 0xf8, 10, 0x40, 0x0f, 0x95, 0xc7, 0xb8, 60, 0, 0, 0, 0x31,
        0xf6, 0x31, 0xd2, 0x0f, 5, 0x48, 0x8b, 0x0c, 0x24, 0xba, 10, 0, 0, 0, 0xc3,
    ];
    let elf = Builder {
        machine: 62,
        entry: BASE,
        segments: vec![
            SegmentSpec {
                addr: BASE,
                mem_size: text.len() as u64,
                data: text,
                flags: 5,
            },
            SegmentSpec {
                addr: BASE + 0x1000,
                mem_size: 10,
                data: b"raw write\n".to_vec(),
                flags: 4,
            },
        ],
        ..Builder::default()
    }
    .build();
    relift_cache::write_if_changed(&image, &elf).unwrap();
    for mode in ["lifted", "native", "both"] {
        let name = format!("raw-{mode}");
        let project = root.join(&name);
        std::fs::create_dir_all(&project).unwrap();
        for args in [
            vec!["import", image.to_str().unwrap()],
            vec!["build", "--emit.exec", mode],
        ] {
            let mut cmd = vec!["--cache-dir", cache.to_str().unwrap(), "-j", "4"];
            cmd.extend(args);
            let out = tiny::relift_env(&project, &cmd, &[("RELIFT_TEST_SEED", "off")]);
            assert!(out.status.success(), "{mode}: {out:?}");
        }
        let dir = cache.join("projects").join(&name).join("build/host");
        if mode == "native" {
            assert!(!dir.join("c/unit").exists());
        }
        for engine in ["lifted", "native"] {
            if mode != "both" && mode != engine {
                continue;
            }
            let out = relift_proc::command(dir.join(&name))
                .current_dir(&project)
                .env("RELIFT_CPU_EXEC", engine)
                .env("RELIFT_X64_NATIVE_TRACE", "1")
                .output()
                .unwrap();
            assert_eq!(out.status.code(), Some(0), "{mode}/{engine}: {out:?}");
            assert_eq!(out.stdout, b"raw write\n");
            assert_eq!(
                String::from_utf8_lossy(&out.stderr)
                    .matches("native-x64: boundary")
                    .count(),
                if engine == "native" { 2 } else { 0 }
            );
        }
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn io_uring_unavailable_leaves_synchronous_io_usable() {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = tiny::scratch("linux-unavailable-ring");
    let source = root.join("ring.c");
    relift_cache::write_if_changed(&source, include_bytes!("e2e_linux/io_uring_unavailable.c"))
        .unwrap();
    let native = root.join("native");
    let guest = root.join("guest");
    for (output, definitions) in [
        (&native, ["-DNATIVE_MISSING_RING"].as_slice()),
        (&guest, [].as_slice()),
    ] {
        link_freestanding(&clang, &lld, &source, output, definitions, &[]);
    }
    let oracle = relift_proc::command(native).output().unwrap();
    assert_eq!(oracle.status.code(), Some(0), "native: {oracle:?}");
    assert_eq!(oracle.stdout, b"ring unavailable; synchronous fallback\n");
    let (exe, _) = built(
        &root.join("project"),
        &guest,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let lifted = relift_proc::command(exe)
        .env("RELIFT_CPU_EXEC", "lifted")
        .output()
        .unwrap();
    assert_eq!(lifted.status.code(), oracle.status.code(), "{lifted:?}");
    assert_eq!(lifted.stdout, oracle.stdout);
    std::fs::remove_dir_all(root).unwrap();
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn detached_mount_target_symlinks_match_native_linux() {
    compare_mount_fixture(
        "linux-detached-mount",
        include_bytes!("e2e_linux/mount-detached.c"),
        b"detached move through target symlink: ok\n",
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ramfs_contexts_match_native_linux() {
    compare_mount_fixture(
        "linux-ramfs-context",
        include_bytes!("e2e_linux/mount-ramfs.c"),
        b"ramfs contexts: ok\n",
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn detached_mount_attributes_match_native_linux() {
    compare_mount_fixture(
        "linux-detached-mount-attrs",
        include_bytes!("e2e_linux/mount-setattr-detached.c"),
        b"detached read-only attribute: ok\n",
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn current_mount_namespace_queries_match_native_linux() {
    compare_mount_fixture(
        "linux-mount-queries",
        include_bytes!("e2e_linux/mount-query.c"),
        b"own mount namespace metadata: ok\n",
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn attached_mount_descriptor_attributes_match_native_linux() {
    compare_mount_fixture(
        "linux-attached-mount-attrs",
        include_bytes!("e2e_linux/mount-setattr-attached.c"),
        b"attached mount descriptor: ok\n",
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn detached_tree_paths_and_nested_mounts_match_native_linux() {
    compare_mount_fixture(
        "linux-detached-tree",
        include_bytes!("e2e_linux/mount-detached-tree.c"),
        b"detached tree paths and child mounts: ok\n",
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn setns_validates_own_namespace_install_and_rejects_old_guest_descriptors() {
    compare_private_namespace_fixture(
        "linux-setns-install",
        include_bytes!("e2e_linux/setns-install.c"),
        b"setns install checks: ok\nnative old descriptors rejoined: ok\n",
        Some(b"setns install checks: ok\nguest old descriptors refused: ok\n"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn io_uring_ring_uapi_x86_64() {
    compare_io_uring_fixture("x86_64", false);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn io_uring_ring_uapi_aarch64() {
    compare_io_uring_fixture("aarch64", false);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn io_uring_fork_consumes_once() {
    compare_io_uring_fixture("x86_64", true);
    compare_io_uring_fixture("aarch64", true);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
fn compare_io_uring_fixture(arch: &str, fork: bool) {
    let Some(clang) = relift_build::find_tool("clang") else {
        relift_build::skip_test("io_uring fixture needs clang");
        return;
    };
    let root = tiny::scratch(&format!("linux-io-uring-{arch}-{fork}"));
    let source = root.join("ring.c");
    relift_cache::write_if_changed(&source, include_bytes!("e2e_linux/io-uring-ring.c")).unwrap();
    let compile = |target: &str| {
        let program = root.join(target);
        let mut cc = relift_proc::command(&clang);
        if target == "aarch64" {
            cc.args(["--target=aarch64-linux-gnu", "-fuse-ld=lld"]);
        }
        let out = cc
            .args([
                "-O2",
                "-nostdlib",
                "-static",
                "-fno-builtin",
                "-fno-stack-protector",
            ])
            .arg(&source)
            .arg("-o")
            .arg(&program)
            .output()
            .unwrap();
        assert!(out.status.success(), "compile {target}: {out:?}");
        program
    };
    let native_program = compile("x86_64");
    let mut native = relift_proc::command(&native_program);
    if fork {
        native.arg("fork");
    }
    let native = native
        .env_remove("RELIFT_TEST_LINUX_IO_URING")
        .output()
        .unwrap();
    assert_eq!(native.status.code(), Some(0), "native x86-64: {native:?}");
    if !native.stderr.is_empty() {
        eprint!("{arch}: {}", String::from_utf8_lossy(&native.stderr));
    }
    let expected: &[u8] = if fork {
        b"io_uring shared fork: ok\n"
    } else {
        b"io_uring ring lifecycle: ok\n"
    };
    assert_eq!(native.stdout, expected);
    let program = if arch == "x86_64" {
        native_program
    } else {
        compile(arch)
    };
    let compiler = root.join("ring-test-clang");
    relift_cache::write_if_changed(
        &compiler,
        b"#!/bin/sh\nfor arg; do\n  if [ \"$arg\" = -c ]; then\n    exec \"$RELIFT_TEST_RING_CC\" -DRELIFT_LINUX_IO_URING_TEST_BUILD=1 \"$@\"\n  fi\ndone\nexec \"$RELIFT_TEST_RING_CC\" \"$@\"\n",
    )
    .unwrap();
    use std::os::unix::fs::PermissionsExt;
    std::fs::set_permissions(&compiler, std::fs::Permissions::from_mode(0o700)).unwrap();
    let (exe, _) = built_with_env(
        &root.join("project"),
        &program,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
        &[
            ("RELIFT_TOOLCHAIN_CLANG", compiler.to_str().unwrap()),
            ("RELIFT_TEST_RING_CC", clang.to_str().unwrap()),
        ],
    );
    if fork {
        let lifted = relift_proc::command(&exe)
            .arg("fork")
            .env("RELIFT_CPU_EXEC", "lifted")
            .env("RELIFT_TEST_LINUX_IO_URING", "1")
            .output()
            .unwrap();
        assert_eq!(
            lifted.status.code(),
            Some(0),
            "lifted fork {arch}: {lifted:?}"
        );
        assert_eq!(lifted.stdout, native.stdout);
        std::fs::remove_dir_all(root).unwrap();
        return;
    }
    let check_disabled = |exe: &Path, value: Option<&str>| {
        let mut cmd = relift_proc::command(exe);
        cmd.arg("disabled").env("RELIFT_CPU_EXEC", "lifted");
        if let Some(v) = value {
            cmd.env("RELIFT_TEST_LINUX_IO_URING", v);
        } else {
            cmd.env_remove("RELIFT_TEST_LINUX_IO_URING");
        }
        let disabled = cmd.output().unwrap();
        assert_eq!(disabled.status.code(), Some(0), "disabled: {disabled:?}");
        assert_eq!(disabled.stdout, b"io_uring unavailable by default: ok\n");
    };
    check_disabled(&exe, None);
    check_disabled(&exe, Some("01"));
    let lifted = relift_proc::command(&exe)
        .arg("emitted")
        .env("RELIFT_CPU_EXEC", "lifted")
        .env("RELIFT_TEST_LINUX_IO_URING", "1")
        .output()
        .unwrap();
    assert_eq!(lifted.status.code(), Some(0), "lifted {arch}: {lifted:?}");
    assert_eq!(lifted.stdout, native.stdout);
    if arch == "x86_64" {
        let (ordinary, _) = built(
            &root.join("ordinary"),
            &program,
            root.join("ordinary-cache").to_str().unwrap(),
            (false, false, true),
            None,
        );
        check_disabled(&ordinary, Some("1"));
    }
    std::fs::remove_dir_all(root).unwrap();
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
fn compare_mount_fixture(name: &str, source_bytes: &[u8], expected: &[u8]) {
    compare_private_namespace_fixture(name, source_bytes, expected, None);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
fn compare_private_namespace_fixture(
    name: &str,
    source_bytes: &[u8],
    expected_native: &[u8],
    expected_lifted: Option<&[u8]>,
) {
    compare_namespace_arch(name, source_bytes, expected_native, expected_lifted, None);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn aarch64_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-aarch64-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("aarch64-linux-gnu"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn riscv64_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-riscv64-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("riscv64-linux-gnu"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn i386_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-i386-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("i386-linux-gnu"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn arm32_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-arm32-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("armv5te-linux-gnueabi"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-ppc32-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("powerpc-linux-gnu"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn mips_o32_be_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-mips-o32-be-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("mips-linux-gnu"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn mips_o32_le_mount_tree_uses_the_native_linux_contract() {
    compare_mount_arch(
        "linux-mips-o32-le-mount-tree",
        include_bytes!("e2e_linux/mount-abi.c"),
        b"guest mount ABI: ok\n",
        Some("mipsel-linux-gnu"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
macro_rules! mips_mount_abi {
    ($test:ident, $target:literal) => {
        #[test]
        fn $test() {
            compare_mount_arch(
                stringify!($test),
                include_bytes!("e2e_linux/mount-abi.c"),
                b"guest mount ABI: ok\n",
                Some($target),
            );
        }
    };
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mips_mount_abi!(mips_n32_be_mount_abi, "mips64-linux-gnuabin32");
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mips_mount_abi!(mips_n32_le_mount_abi, "mips64el-linux-gnuabin32");
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mips_mount_abi!(mips_n64_be_mount_abi, "mips64-linux-gnuabi64");
#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mips_mount_abi!(mips_n64_le_mount_abi, "mips64el-linux-gnuabi64");

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
fn compare_mount_arch(name: &str, source_bytes: &[u8], expected: &[u8], target: Option<&str>) {
    compare_namespace_arch(name, source_bytes, expected, None, target);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
fn compare_namespace_arch(
    name: &str,
    source_bytes: &[u8],
    expected_native: &[u8],
    expected_lifted: Option<&[u8]>,
    target: Option<&str>,
) {
    let (Some(clang), Some(unshare)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("unshare"),
    ) else {
        relift_build::skip_test("no clang or unshare on PATH");
        return;
    };
    let uid = relift_proc::command("id").arg("-u").output().unwrap();
    assert!(uid.status.success(), "{uid:?}");
    assert_ne!(
        uid.stdout, b"0\n",
        "mount oracle requires a non-root launcher"
    );
    let mut private = vec![
        "--user",
        "--map-root-user",
        "--mount",
        "--propagation",
        "private",
    ];
    if expected_lifted.is_some() {
        private.extend(["--uts", "--time", "--fork"]);
    }
    let probe = relift_proc::command(&unshare)
        .args(&private)
        .arg("true")
        .output()
        .unwrap();
    if !probe.status.success() {
        relift_build::skip_test(&format!("no private user and mount namespaces: {probe:?}"));
        return;
    }
    let root = tiny::scratch(name);
    let source = root.join("mount.c");
    relift_cache::write_if_changed(&source, source_bytes).unwrap();
    let guest = root.join("guest");
    let compiled = relift_proc::command(&clang)
        .args([
            "-O2",
            "-nostdlib",
            "-static",
            "-fno-stack-protector",
            "-fno-builtin",
        ])
        .arg(&source)
        .arg("-o")
        .arg(&guest)
        .output()
        .unwrap();
    assert!(compiled.status.success(), "{compiled:?}");
    let native_dir = root.join("native");
    std::fs::create_dir(&native_dir).unwrap();
    let oracle = relift_proc::command(&unshare)
        .args(&private)
        .arg(&guest)
        .current_dir(native_dir)
        .output()
        .unwrap();
    assert_eq!(oracle.status.code(), Some(0), "native: {oracle:?}");
    assert_eq!(oracle.stdout, expected_native, "native namespace result");
    let guest = if let Some(target) = target {
        let Some(lld) = relift_build::find_tool("ld.lld") else {
            relift_build::skip_test("no ld.lld for cross-ABI mount fixture");
            return;
        };
        let object = root.join("guest.o");
        let mut cross = relift_proc::command(&clang);
        cross.args(match target {
            "riscv64-linux-gnu" => &["-march=rv64im", "-mabi=lp64"][..],
            "armv5te-linux-gnueabi" => &["-marm", "-mfloat-abi=soft"],
            "powerpc-linux-gnu" => &["-mcpu=powerpc"],
            "mips-linux-gnu" | "mipsel-linux-gnu" => &[
                "-march=mips32r2",
                "-mabi=32",
                "-msoft-float",
                "-mno-abicalls",
                "-G0",
            ],
            "mips64-linux-gnuabin32" | "mips64el-linux-gnuabin32" => &[
                "-march=mips64r2",
                "-mabi=n32",
                "-msoft-float",
                "-mno-abicalls",
                "-G0",
                "-DMOUNT_BASE=6000",
            ],
            "mips64-linux-gnuabi64" | "mips64el-linux-gnuabi64" => &[
                "-march=mips64r2",
                "-mabi=64",
                "-msoft-float",
                "-mno-abicalls",
                "-G0",
                "-DMOUNT_BASE=5000",
            ],
            _ => &[],
        });
        let compiled = cross
            .args([
                "-target",
                target,
                "-O2",
                "-c",
                "-fno-pic",
                "-fno-pie",
                "-fno-builtin",
                "-fomit-frame-pointer",
                "-fno-stack-protector",
            ])
            .arg(&source)
            .arg("-o")
            .arg(&object)
            .output()
            .unwrap();
        assert!(compiled.status.success(), "{target}: {compiled:?}");
        let image = root.join("cross-guest");
        let mut link = relift_proc::command(&lld);
        link.args(["-static", "-e", "_start"]);
        if target == "riscv64-linux-gnu" {
            link.arg("--no-relax");
        }
        if target.ends_with("gnuabi64") {
            link.arg("--image-base=0x120000000");
        }
        let linked = link.arg(object).arg("-o").arg(&image).output().unwrap();
        assert!(linked.status.success(), "{target}: {linked:?}");
        image
    } else {
        guest
    };

    let (exe, _) = built(
        &root.join("project"),
        &guest,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let lifted_dir = root.join("lifted");
    std::fs::create_dir(&lifted_dir).unwrap();
    let mut command = relift_proc::command(&unshare);
    command.args(&private).arg(exe);
    if expected_lifted.is_some() {
        command.arg("lifted");
    }
    let lifted = command
        .current_dir(&lifted_dir)
        .env("RELIFT_CPU_EXEC", "lifted")
        .env("RELIFT_LINUX_ROOT", &lifted_dir)
        .output()
        .unwrap();
    assert_eq!(
        lifted.status.code(),
        oracle.status.code(),
        "lifted: {lifted:?}"
    );
    assert_eq!(
        lifted.stdout,
        expected_lifted.unwrap_or(expected_native),
        "lifted namespace result"
    );
    std::fs::remove_dir_all(root).unwrap();
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_basic_file_mutations_match_the_native_kernel() {
    check_ppc32_c_fixture(
        "linux-ppc-basic-fd",
        include_bytes!("e2e_linux/ppc_basic_fd.c"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_scheduler_priority_bounds() {
    check_ppc32_c_fixture(
        "linux-ppc-sched-priority",
        include_bytes!("e2e_linux/sched_priority.c"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_numa_policy() {
    check_ppc32_c_fixture(
        "linux-ppc-numa-policy",
        include_bytes!("e2e_linux/numa_policy.c"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_socket_calls() {
    check_ppc32_c_fixture(
        "linux-ppc-socket-calls",
        include_bytes!("e2e_linux/riscv_socket.c"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_process_ids() {
    check_ppc32_c_fixture(
        "linux-ppc-process-ids",
        include_bytes!("e2e_linux/process_ids.c"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_legacy_and_time64_clock_records() {
    check_ppc32_c_fixture("linux-ppc-clocks", include_bytes!("e2e_linux/ppc_clocks.c"));
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_path_modes() {
    let fixture = include_bytes!("e2e_linux/path_modes.c");
    check_ppc32_c_fixture("linux-ppc-path-modes", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_fd_events() {
    let fixture = include_bytes!("e2e_linux/fd_events.c");
    check_ppc32_c_fixture("linux-ppc-fd-events", fixture);
}

#[cfg(target_os = "linux")]
fn link_freestanding(
    clang: &Path,
    lld: &Path,
    source: &Path,
    output: &Path,
    compile_args: &[&str],
    link_args: &[&str],
) {
    let object = output.with_extension("o");
    let out = relift_proc::command(clang)
        .args([
            "-O2",
            "-fno-stack-protector",
            "-fno-builtin",
            "-fno-pic",
            "-fno-pie",
            "-c",
        ])
        .args(compile_args)
        .arg(source)
        .arg("-o")
        .arg(&object)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
    let out = relift_proc::command(lld)
        .args(["-static", "-e", "_start"])
        .args(link_args)
        .arg(&object)
        .arg("-o")
        .arg(output)
        .output()
        .unwrap();
    assert!(out.status.success(), "{out:?}");
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_unmaps_rounded_ranges_and_preserves_positioned_io() {
    check_ppc32_c_fixture(
        "linux-ppc-unmap-and-positioned-io",
        include_bytes!("e2e_linux/munmap_ranges.c"),
    );
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_fs_records() {
    let fixture = include_bytes!("e2e_linux/fs_records.c");
    check_ppc32_c_fixture("linux-ppc-fs-records", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_file_io() {
    let fixture = include_bytes!("e2e_linux/file_io.c");
    check_ppc32_c_fixture("linux-ppc-file-io", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_process_settings() {
    let fixture = include_bytes!("e2e_linux/process_settings.c");
    check_ppc32_c_fixture("linux-ppc-process-settings", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_process_lifecycle() {
    let fixture = include_bytes!("e2e_linux/process_lifecycle.c");
    check_ppc32_c_fixture("linux-ppc-process-lifecycle", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_signal_queue() {
    let fixture = include_bytes!("e2e_linux/signal_queue.c");
    check_ppc32_c_fixture("linux-ppc-signal-queue", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
#[test]
fn ppc32_uses_shared_memory_maps() {
    let fixture = include_bytes!("e2e_linux/memory_maps.c");
    check_ppc32_c_fixture("linux-ppc-memory-maps", fixture);
}

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
fn check_ppc32_c_fixture(name: &str, fixture: &[u8]) {
    let (Some(clang), Some(lld)) = (
        relift_build::find_tool("clang"),
        relift_build::find_tool("ld.lld"),
    ) else {
        relift_build::skip_test("no clang with ld.lld on PATH");
        return;
    };
    let root = tiny::scratch(name);
    let source = root.join("start.c");
    relift_cache::write_if_changed(&source, fixture).unwrap();
    let native = root.join("native");
    let guest = root.join("guest");
    let cross = ["--target=powerpc-linux-gnu", "-mcpu=powerpc"];
    link_freestanding(&clang, &lld, &source, &native, &[], &[]);
    link_freestanding(&clang, &lld, &source, &guest, &cross, &[]);
    let oracle_dir = root.join("oracle");
    std::fs::create_dir(&oracle_dir).unwrap();
    let aio = (name == "linux-ppc-basic-fd").then(|| aio_oracle_lock(name));
    let oracle = relift_proc::command(native)
        .current_dir(&oracle_dir)
        .output()
        .unwrap();
    drop(aio);
    if name == "linux-ppc-numa-policy" && oracle.status.code() == Some(169) {
        eprintln!("native NUMA calls unavailable");
    } else {
        assert_eq!(oracle.status.code(), Some(0), "native: {oracle:?}");
    }
    let (exe, _) = built(
        &root.join("project"),
        &guest,
        root.join("cache").to_str().unwrap(),
        (false, false, true),
        None,
    );
    let lifted = relift_proc::command(exe)
        .current_dir(&root)
        .output()
        .unwrap();
    assert_eq!(lifted.status.code(), Some(0), "{lifted:?}");
    assert_eq!(lifted.stdout, oracle.stdout);
    std::fs::remove_dir_all(root).unwrap();
}

fn built(
    project: &Path,
    program: &Path,
    cache: &str,
    (trampoline, cold, dev): (bool, bool, bool),
    sysroot: Option<&str>,
) -> (std::path::PathBuf, String) {
    let shared = std::env::var("RELIFT_TEST_LINUX_CACHE").ok();
    let slot;
    let (project, cache) = if let Some(dir) = shared.as_deref() {
        use std::sync::atomic::{AtomicUsize, Ordering};
        static NEXT: AtomicUsize = AtomicUsize::new(0);
        let id = NEXT.fetch_add(1, Ordering::Relaxed);
        slot = project.join(format!("fixture-{id}"));
        (slot.as_path(), dir)
    } else {
        (project, cache)
    };
    built_with_env(
        project,
        program,
        cache,
        (trampoline, cold, dev),
        sysroot,
        &[],
    )
}

fn built_with_env(
    project: &Path,
    program: &Path,
    cache: &str,
    (trampoline, cold, dev): (bool, bool, bool),
    sysroot: Option<&str>,
    extra_env: &[(&str, &str)],
) -> (std::path::PathBuf, String) {
    std::fs::create_dir_all(project).expect("the project dir is creatable");
    let image = program.display().to_string();
    let mut args = vec!["--cache-dir", cache, "import"];
    if let Some(s) = sysroot {
        args.extend(["--sysroot", s]);
    }
    args.push(&image);
    let out = tiny::relift(project, &args);
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let toml = std::fs::read_to_string(project.join("relift.toml")).expect("relift.toml");
    assert!(toml.contains("guest = \"linux\""), "{toml}");
    let forced = if trampoline { "true" } else { "false" };
    let mut args = vec!["--cache-dir", cache, "-j", "4", "build"];
    if dev {
        args.push("--dev");
    }
    let mut env = vec![
        ("RELIFT_EMIT_TRAMPOLINE", forced),
        ("RELIFT_EMIT_COLD", if cold { "true" } else { "false" }),
        ("RELIFT_TEST_SEED", "off"),
    ];
    env.extend_from_slice(extra_env);
    let out = tiny::relift_env(project, &args, &env);
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{stderr}");
    assert!(!stderr.contains("missed"), "{stderr}");
    assert!(
        !trampoline || stderr.contains("returns: trampoline mode"),
        "{stderr}"
    );
    let exe = stderr
        .lines()
        .rev()
        .find_map(|line| line.strip_prefix("  output: "))
        .map(std::path::PathBuf::from)
        .unwrap_or_else(|| panic!("the build reports its executable: {stderr}"));
    (exe, stderr.into_owned())
}

/// Leave room for overlapping host compiles without exceeding four corpus workers.
fn corpus_workers(available: Option<u64>) -> usize {
    const MAX: usize = 4;
    const BYTES_PER_BUILD: u64 = 3 << 30;
    available.map_or(MAX, |room| {
        (room / BYTES_PER_BUILD).clamp(1, MAX as u64) as usize
    })
}

/// Builds the corpus program `name` in a directory of its own under `root`,
/// in trampoline mode or not, runs it, and checks its output and status
/// against the files of its corpus directory.
fn check_program(
    root: &Path,
    corpus: &Path,
    programs: &Path,
    cache: &str,
    name: &str,
    trampoline: bool,
) {
    let mode = if trampoline { "trampoline" } else { "direct" };
    let root = root.join(format!("{name}-{mode}"));
    std::fs::create_dir_all(&root).expect("the program dir is creatable");
    let (exe, note) = built(
        &root,
        &programs.join(name),
        cache,
        (trampoline, name == "hello.static" && !trampoline, false),
        None,
    );
    let wants = match name {
        "coroutines.static" | "setjmp.static" => Some("returns: trampoline mode ("),
        "hello.static" => Some("returns: direct"),
        _ => None,
    };
    if let Some(wants) = wants.filter(|_| !trampoline) {
        assert!(note.contains(wants), "{name}: {note}");
    }
    let dir = corpus.join(name.split('.').next().expect("a name"));
    let mut cmd = relift_proc::command(&exe);
    cmd.env("RELIFT_REPORT_DIR", &root).env("TMPDIR", &root);
    if let Ok(args) = std::fs::read_to_string(dir.join("args")) {
        cmd.args(args.lines());
    }
    let out = cmd.output().expect("the program runs");
    let want = std::fs::read(dir.join("expected.stdout")).expect("expected.stdout");
    assert_eq!(
        String::from_utf8_lossy(&out.stdout),
        String::from_utf8_lossy(&want),
        "{name} (trampoline: {trampoline})"
    );
    let code: i32 = std::fs::read_to_string(dir.join("expected.exit"))
        .expect("expected.exit")
        .trim()
        .parse()
        .expect("a status");
    assert_eq!(
        out.status.code(),
        Some(code),
        "{name} (trampoline: {trampoline})"
    );
    let _ = std::fs::remove_dir_all(&root);
}

#[test]
fn a_hand_assembled_program_builds_and_exits_with_its_status() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-linux");
    let elf = root.join("hello");
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(&elf, &program()).expect("the program is writable");
    let cache = root.join("cache").display().to_string();
    let (exe, _) = built(
        &root.join("sample"),
        &elf,
        &cache,
        (false, false, false),
        None,
    );
    let out = relift_proc::command(&exe)
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    assert_eq!(String::from_utf8_lossy(&out.stdout), "hello\n");
    assert_eq!(out.status.code(), Some(7));
    let _ = std::fs::remove_dir_all(&root);
}

/// A program whose code is `code` and whose page at `BASE + 0x4000` is writable (a 16 KB page
/// boundary, so the data never shares a page with the code on macOS).
fn program_with_data(code: &[u32]) -> Vec<u8> {
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.extend_from_slice(&0xd503_201fu32.to_le_bytes());
    let size = text.len() as u64;
    Builder {
        entry: BASE,
        segments: vec![
            SegmentSpec {
                addr: BASE,
                data: text,
                mem_size: size,
                flags: 5,
            },
            SegmentSpec {
                addr: BASE + 0x4000,
                data: vec![0; 8],
                mem_size: 0x1000,
                flags: 6,
            },
        ],
        ..Builder::default()
    }
    .build()
}

/// Builds and runs `code`; `None` when clang is missing (the test skips).
fn run_raw(name: &str, code: &[u32]) -> Option<std::process::Output> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let root = tiny::scratch(name);
    let elf = root.join("prog");
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(&elf, &program_with_data(code))
        .expect("the program is writable");
    let cache = root.join("cache").display().to_string();
    let (exe, _) = built(
        &root.join("sample"),
        &elf,
        &cache,
        (false, false, false),
        None,
    );
    let out = relift_proc::command(&exe)
        .env("RELIFT_REPORT_DIR", &root)
        .output()
        .expect("the program runs");
    let _ = std::fs::remove_dir_all(&root);
    Some(out)
}

/// Top-byte ignore (`TBI0`) as arm64 Linux sets it: a store and a load through
/// a pointer with 0x5a in its top byte reach the untagged address.
#[test]
fn a_tagged_pointer_loads_and_stores_as_on_hardware() {
    let Some(out) = run_raw(
        "e2e-linux-tbi-data",
        &[
            0xd288_0001, // movz x1, #0x4000
            0xf2a0_0801, // movk x1, #0x40, lsl 16
            0xf2eb_4001, // movk x1, #0x5a00, lsl 48: x1 = 0x5a00_0000_0040_4000
            0xd280_0f62, // movz x2, #0x7b
            0xf900_0022, // str x2, [x1]
            0xd288_0003, // movz x3, #0x4000
            0xf2a0_0803, // movk x3, #0x40, lsl 16: x3 = 0x40_4000
            0xf940_0060, // ldr x0, [x3]: the untagged load sees the tagged store
            0xf940_0024, // ldr x4, [x1]: the tagged load sees it too
            0x8b04_0000, // add x0, x0, x4
            0xd280_0ba8, // mov x8, #93
            0xd400_0001, // svc #0
        ],
    ) else {
        return;
    };
    assert_eq!(
        out.status.code(),
        Some(0x7b * 2),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
}

/// `TBID0` is set on arm64 Linux's layout: an instruction fetch keeps the top
/// byte, so a branch to a tagged address faults, as it does on the device.
#[test]
fn a_branch_through_a_tagged_pointer_still_faults() {
    let Some(out) = run_raw(
        "e2e-linux-tbi-fetch",
        &[
            0xd280_0001, // movz x1, #0
            0xf2a0_0801, // movk x1, #0x40, lsl 16
            0xf2eb_4001, // movk x1, #0x5a00, lsl 48: x1 = 0x5a00_0000_0040_0000
            0xd61f_0020, // br x1
        ],
    ) else {
        return;
    };
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert_ne!(out.status.code(), Some(0), "{stderr}");
    assert!(stderr.contains("instruction abort"), "{stderr}");
}

#[test]
fn the_program_is_named_after_the_project() {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return;
    }
    let root = tiny::scratch("e2e-linux-name");
    let elf = root.join("hello");
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    relift_cache::write_if_changed(&elf, &program()).expect("the program is writable");
    let cache = root.join("cache").display().to_string();
    let project = root.join("Nameless Folder");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = elf.display().to_string();
    let exe = |dir: &str| {
        root.join("cache/projects")
            .join(dir)
            .join("build/host")
            .join(format!("{}{}", dir_slug(dir), std::env::consts::EXE_SUFFIX))
    };
    let run = |args: &[&str]| {
        let out = tiny::relift(&project, args);
        assert!(
            out.status.success(),
            "{}",
            String::from_utf8_lossy(&out.stderr)
        );
    };
    run(&["--cache-dir", &cache, "import", &image]);
    run(&["--cache-dir", &cache, "-j", "4", "build"]);
    assert!(
        exe("Nameless Folder").is_file(),
        "a nameless project takes its folder's name"
    );
    let manifest = project.join("relift.toml");
    let text = std::fs::read_to_string(&manifest).expect("relift.toml reads");
    let text = text.replacen("[game]\n", "[game]\nname = \"Example Project 2\"\n", 1);
    relift_cache::write_if_changed(&manifest, text.as_bytes()).expect("relift.toml writes");
    run(&["--cache-dir", &cache, "-j", "4", "build"]);
    let named = root
        .join("cache/projects/Nameless Folder/build/host")
        .join(format!("example-project-2{}", std::env::consts::EXE_SUFFIX));
    assert!(named.is_file(), "the manifest's name names the program");
    let out = relift_proc::command(&named)
        .output()
        .expect("the program runs");
    assert_eq!(String::from_utf8_lossy(&out.stdout), "hello\n");
    let _ = std::fs::remove_dir_all(&root);
}

fn dir_slug(dir: &str) -> String {
    dir.to_lowercase().replace(' ', "-")
}

/// `RELIFT_E2E_CORPUS_PART=I/N` runs the programs whose index in the list is I-1 modulo N (CI cuts the
/// corpus into parts, each a job of its own: on four cores the whole passes 15 minutes); unset, every
/// program runs.
#[test]
fn corpus_programs_print_what_they_printed_on_arm64_linux() {
    let (part, of) = std::env::var("RELIFT_E2E_CORPUS_PART")
        .ok()
        .and_then(|v| {
            let (i, n) = v.split_once('/')?;
            Some((i.parse::<usize>().ok()?, n.parse::<usize>().ok()?))
        })
        .unwrap_or((1, 1));
    assert!(
        of >= 1 && (1..=of).contains(&part),
        "RELIFT_E2E_CORPUS_PART is I/N with 1 <= I <= N"
    );
    corpus_part(part - 1, of);
}

/// The corpus programs whose index in the list is `part` modulo `of`.
fn corpus_part(part: usize, of: usize) {
    let have = |t: &str| relift_build::find_tool(t).is_some();
    if !have("clang") || !have("zig") {
        assert!(
            std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
            "RELIFT_LINUX_REQUIRE is set and clang or zig is missing"
        );
        relift_build::skip_test("no clang or zig on PATH");
        return;
    }
    let corpus = Path::new(env!("CARGO_MANIFEST_DIR")).join("../guests/linux/guest/corpus");
    let root = tiny::scratch(&format!("e2e-linux-corpus-{part}"));
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    let programs = root.join("programs");
    let status = relift_proc::command("sh")
        .arg(corpus.join("build.sh"))
        .arg(&programs)
        .env("ZIG_GLOBAL_CACHE_DIR", root.join("zig"))
        .env("ZIG_LOCAL_CACHE_DIR", root.join("zig"))
        .status()
        .expect("build.sh runs");
    assert!(status.success());
    let work: Vec<(&str, bool)> = [
        "hello.static",
        "setjmp.static",
        "setjmp.pie",
        "jmp_ptr.static",
        "threads.static",
        "sig_interrupt.static",
        "signals.static",
        "cxx_exceptions.static",
        "fileio.static",
        "coroutines.static",
    ]
    .into_iter()
    .flat_map(|name| {
        let both = ["setjmp.static", "coroutines.static"].contains(&name);
        [(name, false)]
            .into_iter()
            .chain(both.then_some((name, true)))
    })
    .enumerate()
    .filter(|(i, _)| i % of == part)
    .map(|(_, w)| w)
    .collect();
    let cache = root.join("cache").display().to_string();
    let next = std::sync::atomic::AtomicUsize::new(0);
    std::thread::scope(|scope| {
        let workers: Vec<_> = (0..corpus_workers(relift_build::available_memory()).min(work.len()))
            .map(|_| {
                scope.spawn(|| {
                    loop {
                        let i = next.fetch_add(1, std::sync::atomic::Ordering::SeqCst);
                        let Some(&(name, trampoline)) = work.get(i) else {
                            return;
                        };
                        check_program(&root, &corpus, &programs, &cache, name, trampoline);
                    }
                })
            })
            .collect();
        for w in workers {
            if let Err(e) = w.join() {
                std::panic::resume_unwind(e);
            }
        }
    });
    let _ = std::fs::remove_dir_all(&root);
}

/// Removes the compiled libraries of the kept cache `kept` that the last
/// build did not link: each change of the lifted C keys new ones, and CI
/// saves the folder whole, so without this it would grow by every version.
fn prune_lifted(kept: &Path, exe: &Path) {
    let ninja = std::fs::read_to_string(exe.with_file_name("build.ninja"))
        .expect("the build wrote build.ninja");
    let Ok(entries) = std::fs::read_dir(kept.join("linux-runtime-lifted")) else {
        return;
    };
    for e in entries.flatten() {
        let name = e.file_name().to_string_lossy().into_owned();
        if !ninja.contains(&format!("linux-runtime-lifted/{name}/")) {
            let _ = std::fs::remove_dir_all(e.path());
        }
    }
}

/// The sysroot of the arm64 cross compiler: the directory above the `lib`
/// that holds its loader. `-print-sysroot` is no help, since Debian and
/// Ubuntu print `/` for a compiler whose libraries sit in
/// `/usr/aarch64-linux-gnu/lib`, while Arch prints that directory.
fn cross_sysroot() -> String {
    let out = relift_proc::command("aarch64-linux-gnu-gcc")
        .arg("-print-file-name=ld-linux-aarch64.so.1")
        .output()
        .expect("the compiler runs");
    let loader = String::from_utf8_lossy(&out.stdout).trim().to_string();
    let lib = Path::new(&loader)
        .parent()
        .and_then(|d| d.canonicalize().ok())
        .unwrap_or_else(|| panic!("the compiler does not find its loader: {loader}"));
    lib.parent()
        .expect("the loader's directory has a parent")
        .display()
        .to_string()
}

#[cfg(target_os = "linux")]
#[test]
fn wasm_library_emits_the_typed_bridge_and_lifted_units() {
    if relift_build::find_tool("aarch64-linux-gnu-gcc").is_none() {
        relift_build::skip_test("needs the Linux AArch64 cross compiler");
        return;
    }
    let root = tiny::scratch("e2e-wasm-library");
    let project = root.join("sample");
    std::fs::create_dir_all(&project).unwrap();
    for (name, text) in [
        (
            "demo.c",
            "unsigned long add(unsigned long x, unsigned long y) { return x + y; }",
        ),
        (
            "api.toml",
            "namespace='demo'\n[exports]\nadd='u64(u64,u64)'",
        ),
        (
            "relift.toml",
            "[library]\nguest='linux'\nnamespace='demo'\nroot='demo.so'\nabi='api.toml'",
        ),
    ] {
        relift_cache::write_if_changed(&project.join(name), text.as_bytes()).unwrap();
    }
    assert!(
        relift_proc::command("aarch64-linux-gnu-gcc")
            .current_dir(&project)
            .args([
                "-O2",
                "-shared",
                "-nostdlib",
                "-fPIC",
                "demo.c",
                "-o",
                "demo.so"
            ])
            .status()
            .unwrap()
            .success()
    );
    let run = |extra: &[&str]| {
        relift_proc::command(env!("CARGO_BIN_EXE_relift"))
            .current_dir(&project)
            .arg("--cache-dir")
            .arg(root.join("cache"))
            .args(["build", "--target", "wasm32-wasip1"])
            .args(extra)
            .output()
            .unwrap()
    };
    for args in [
        &["--dev"][..],
        &["--crate-type", "static"],
        &["--target", "wasm32-wasip1"],
    ] {
        assert!(!run(args).status.success());
    }
    let out = run(&[]);
    assert!(out.status.success(), "{out:?}");
    let c = root.join("cache/projects/sample/build/wasm32-wasip1/c");
    for file in [
        "demo.h",
        "bridge.c",
        "image.c",
        "0/unit.c",
        "0/relift_prelude.h",
    ] {
        assert!(c.join(file).is_file(), "missing {file}");
    }
    assert!(
        std::fs::read_to_string(c.join("bridge.c"))
            .unwrap()
            .contains("demo_call_add")
    );
    assert!(!project.join("build/library").exists());
}

#[cfg(target_os = "linux")]
#[test]
fn a_library_builds_with_only_zig_on_path() {
    use std::collections::BTreeSet;

    for tool in [
        "clang",
        "zig",
        "aarch64-linux-gnu-gcc",
        "ar",
        "objcopy",
        "nm",
        "readelf",
    ] {
        if relift_build::find_tool(tool).is_none() {
            assert!(
                std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
                "missing {tool}"
            );
            relift_build::skip_test(&format!("no {tool}"));
            return;
        }
    }
    let clang = relift_build::find_tool("clang").unwrap();
    let zig = relift_build::find_tool("zig").unwrap();
    let root = tiny::scratch("e2e-library-zig-only");
    let zig_path = root.join("bin");
    std::fs::create_dir(&zig_path).unwrap();
    let managed_zig = zig_path.join("zig");
    relift_cache::write_if_changed(
        &managed_zig,
        br#"#!/bin/sh
case "$1" in
    cc) [ "$2:$3" = "-target:$RELIFT_TEST_TRIPLE" ] || exit 78 ;;
    ar) [ "$#" = 4 ] && [ "$2" = qcs ] && [ "$3" = "$RELIFT_TEST_OBJ/librelift_rt.a" ] && [ "$4" = "@$RELIFT_TEST_OBJ/runtime.rsp" ] || exit 78 ;;
    *) exit 78 ;;
esac
exec "$RELIFT_TEST_ZIG" "$@"
"#,
    )
    .unwrap();
    use std::os::unix::fs::PermissionsExt;
    std::fs::set_permissions(&managed_zig, std::fs::Permissions::from_mode(0o700)).unwrap();
    let fixture = Path::new(env!("CARGO_MANIFEST_DIR")).join("../guests/linux/guest/library");
    let checked = |cmd: &mut std::process::Command| {
        let out = cmd.output().unwrap();
        assert!(
            out.status.success(),
            "{cmd:?}: {}",
            String::from_utf8_lossy(&out.stderr)
        );
        String::from_utf8(out.stdout).unwrap()
    };
    let run = |name: &str, zig_only: bool| {
        let project = root.join(name);
        std::fs::create_dir(&project).unwrap();
        checked(
            relift_proc::command("aarch64-linux-gnu-gcc")
                .current_dir(&project)
                .args([
                    "-shared",
                    "-nostdlib",
                    "-O2",
                    "-fPIC",
                    "-Wl,-z,now",
                    "-o",
                    "counter.so",
                ])
                .arg(fixture.join("counter.c")),
        );
        let bin = std::env::var_os("RELIFT_TEST_BIN")
            .unwrap_or_else(|| env!("CARGO_BIN_EXE_relift").into());
        let cli = || {
            let mut cmd = relift_proc::command(&bin);
            cmd.current_dir(&project)
                .env_remove("RELIFT_TOOLCHAIN_CLANG")
                .env_remove("RELIFT_TOOLCHAIN_ZIG")
                .env_remove("RELIFT_TOOLCHAIN_NINJA")
                .env_remove("RELIFT_NINJA")
                .env("RELIFT_ZIG", &managed_zig)
                .env("RELIFT_TEST_ZIG", &zig)
                .env(
                    "RELIFT_TEST_OBJ",
                    project
                        .canonicalize()
                        .unwrap()
                        .join("build/library/demo/obj"),
                )
                .env(
                    "RELIFT_TEST_TRIPLE",
                    format!("{}-linux-gnu", std::env::consts::ARCH),
                )
                .arg("--cache-dir")
                .arg(project.join("cache"));
            if zig_only {
                cmd.env("PATH", &zig_path);
            } else {
                cmd.arg("--toolchain.clang").arg(&clang);
            }
            cmd
        };
        checked(
            cli()
                .args(["import", "--as", "library", "--abi"])
                .arg(fixture.join("api.toml"))
                .arg("counter.so"),
        );
        checked(cli().args(["build", "--crate-type", "shared,static"]));
        project.join("build/library/demo")
    };
    let reference = run("clang", false);
    let candidate = run("zig", true);
    let symbols = |path: &Path, flags: &str| {
        let mut rows: Vec<_> = checked(relift_proc::command("nm").arg(flags).arg(path))
            .lines()
            .filter(|line| !line.is_empty() && !line.ends_with(':'))
            .map(str::to_owned)
            .collect();
        rows.sort_unstable();
        rows
    };
    let sections = |path: &Path| {
        checked(relift_proc::command("readelf").args(["-WS"]).arg(path))
            .lines()
            .filter_map(|line| {
                let f: Vec<_> = line.split_once(']')?.1.split_ascii_whitespace().collect();
                let (name, kind, size, entsize, align) =
                    (*f.first()?, *f.get(1)?, *f.get(4)?, *f.get(5)?, *f.last()?);
                if matches!(name, ".strtab" | ".shstrtab") || f.len() < 9 {
                    return None;
                }
                let flags = if f.len() == 10 { f[6] } else { "" };
                Some((
                    name.to_owned(),
                    (
                        kind.to_owned(),
                        size.to_owned(),
                        entsize.to_owned(),
                        flags.to_owned(),
                        align.to_owned(),
                    ),
                ))
            })
            .collect::<std::collections::BTreeMap<_, _>>()
    };
    let exported = |path: &Path| {
        symbols(path, "-DgP")
            .iter()
            .filter_map(|line| {
                let mut f = line.split_ascii_whitespace();
                let name = f.next()?;
                let binding = f.next()?;
                f.next()?;
                Some((name.to_owned(), binding.to_owned()))
            })
            .collect::<BTreeSet<_>>()
    };
    for dir in [&reference, &candidate] {
        let obj = dir.join("obj");
        let gnu = obj.join("oracle.o");
        checked(relift_proc::command("objcopy").current_dir(&obj).args([
            "--keep-global-symbols=symbols",
            "joined.o",
            "oracle.o",
        ]));
        let extracted = relift_proc::command("ar")
            .arg("p")
            .arg(dir.join("libdemo.a"))
            .arg("product.o")
            .output()
            .unwrap();
        assert!(extracted.status.success());
        let member = obj.join("archive-member.o");
        relift_cache::write_if_changed(&member, &extracted.stdout).unwrap();
        assert_eq!(symbols(&member, "-aP"), symbols(&gnu, "-aP"));
        assert_eq!(sections(&member), sections(&gnu));
        let mut index = checked(
            relift_proc::command("nm")
                .arg("--print-armap")
                .arg(dir.join("libdemo.a")),
        )
        .lines()
        .filter_map(|line| line.strip_suffix(" in product.o").map(str::to_owned))
        .collect::<Vec<_>>();
        index.sort_unstable();
        let allowlist = std::fs::read_to_string(obj.join("symbols")).unwrap();
        let mut public: Vec<_> = allowlist.lines().collect();
        public.sort_unstable();
        assert_eq!(index, public);
    }
    let work = reference.join("obj");
    let oracle = work.join("oracle.so");
    checked(relift_proc::command(&clang).current_dir(&work).args([
        "-shared",
        "-Wl,-z,defs,-z,now,-z,relro,--version-script=exports.map,-soname,libdemo.so",
        "oracle.o",
        "-pthread",
        "-lm",
        "-o",
        "oracle.so",
    ]));
    let native = reference.join("libdemo.so");
    let managed = candidate.join("libdemo.so");
    let expected = exported(&oracle);
    assert!(expected.contains(&("demo_call_add".to_owned(), "T".to_owned())));
    assert!(expected.iter().all(|(name, _)| name.starts_with("demo_")));
    assert_eq!(exported(&native), expected);
    assert_eq!(exported(&managed), expected);
    assert_eq!(sections(&native), sections(&oracle));
    let runtime_sections = |path: &Path| {
        sections(path)
            .into_iter()
            .filter(|(name, _)| {
                matches!(
                    name.as_str(),
                    ".text" | ".rodata" | ".bss" | ".tbss" | ".data.rel.ro"
                )
            })
            .map(|(name, (kind, _, _, flags, _))| (name, kind, flags.replace(['M', 'S'], "")))
            .collect::<BTreeSet<_>>()
    };
    let runtime = runtime_sections(&oracle);
    assert_eq!(runtime.len(), 5);
    assert_eq!(runtime_sections(&managed), runtime);
}

#[test]
fn a_library_runs_inside_a_native_host() {
    if !cfg!(target_os = "linux") {
        return;
    }
    for tool in ["clang", "aarch64-linux-gnu-gcc", "objcopy", "ar"] {
        if relift_build::find_tool(tool).is_none() {
            assert!(
                std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
                "missing {tool}"
            );
            relift_build::skip_test(&format!("no {tool}"));
            return;
        }
    }
    let bin =
        std::env::var_os("RELIFT_TEST_BIN").unwrap_or_else(|| env!("CARGO_BIN_EXE_relift").into());
    let root = tiny::scratch("e2e-linux-library");
    let script = library_fixture::script("check.sh");
    let output = relift_proc::command("sh")
        .arg(&script)
        .arg(&root)
        .env_remove(library_fixture::FIXTURE_DIR_ENV)
        .env("RELIFT", bin)
        .env("RELIFT_CACHE_DIR", root.join("cache"))
        .output()
        .expect("run the library fixture");
    library_fixture::assert_success(&script, &output);
}

#[test]
fn pe_libraries_run_inside_a_native_host() {
    if !cfg!(all(target_os = "linux", target_arch = "x86_64")) {
        return;
    }
    for tool in ["clang", "lld-link", "llvm-dlltool"] {
        if relift_build::find_tool(tool).is_none() {
            assert!(
                std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
                "missing {tool}"
            );
            relift_build::skip_test(&format!("no {tool}"));
            return;
        }
    }
    let bin =
        std::env::var_os("RELIFT_TEST_BIN").unwrap_or_else(|| env!("CARGO_BIN_EXE_relift").into());
    let mut fixtures = vec!["check", "tls", "services", "collide"];
    let vulkan_headers = relift_proc::command("clang")
        .args(["-fsyntax-only", "-x", "c", "-"])
        .stdin(std::process::Stdio::piped())
        .spawn()
        .and_then(|mut cc| {
            use std::io::Write;
            cc.stdin
                .take()
                .expect("piped stdin")
                .write_all(b"#include <vulkan/vulkan.h>\n")?;
            cc.wait()
        })
        .is_ok_and(|s| s.success());
    if relift_build::find_tool("glslc").is_some() && vulkan_headers {
        fixtures.push("vulkan");
    } else {
        relift_build::skip_test("no glslc or Vulkan headers: the Vulkan DLL fixture");
    }
    for fixture in fixtures {
        let root = tiny::scratch(&format!("e2e-pe-library-{fixture}"));
        let device = std::env::var("RELIFT_VK_DEVICE").unwrap_or_else(|_| "llvmpipe".into());
        let status = relift_proc::command("sh")
            .arg(format!("../guests/windows/guest/library/{fixture}.sh"))
            .arg(&root)
            .env("RELIFT", &bin)
            .env("RELIFT_CACHE_DIR", root.join("cache"))
            .env("RELIFT_VK_DEVICE", device)
            .status()
            .expect("run the PE library fixture");
        assert!(status.success(), "{fixture}");
    }
}

#[test]
fn dynamic_corpus_programs_print_what_they_printed_on_arm64_linux() {
    if cfg!(target_os = "macos") {
        relift_build::skip_optional_test(
            "the dynamic program needs a glibc arm64 Linux cross toolchain and sysroot, which a Linux host has",
        );
        return;
    }
    let have = |t: &str| relift_build::find_tool(t).is_some();
    if !have("clang") || !have("aarch64-linux-gnu-gcc") {
        assert!(
            std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
            "RELIFT_LINUX_REQUIRE is set and clang or aarch64-linux-gnu-gcc is missing"
        );
        relift_build::skip_test("no clang or aarch64-linux-gnu-gcc on PATH");
        return;
    }
    let sysroot = cross_sysroot();
    let corpus = Path::new(env!("CARGO_MANIFEST_DIR")).join("../guests/linux/guest/corpus");
    let root = tiny::scratch("e2e-linux-dynamic");
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    let programs = root.join("programs");
    let status = relift_proc::command("sh")
        .arg(corpus.join("build.sh"))
        .arg(&programs)
        .env("ONLY_DYNAMIC", "1")
        .env("AARCH64_GCC", "aarch64-linux-gnu-gcc")
        .status()
        .expect("build.sh runs");
    assert!(status.success());
    let kept = Path::new(env!("CARGO_TARGET_TMPDIR")).join("e2e-linux-dynamic-cache");
    let cache = kept.display().to_string();
    {
        let (name, modes) = ("shared_lib.dyn", (false, false, true));
        let _ = std::fs::remove_dir_all(root.join("sample"));
        let _ = std::fs::remove_dir_all(kept.join("projects"));
        let (exe, _) = built(
            &root.join("sample"),
            &programs.join(name),
            &cache,
            modes,
            Some(&sysroot),
        );
        prune_lifted(&kept, &exe);
        let dir = corpus.join(name.split('.').next().expect("a name"));
        let out = relift_proc::command(&exe)
            .env("RELIFT_REPORT_DIR", &root)
            .env("TMPDIR", &root)
            .output()
            .expect("the program runs");
        let want = std::fs::read(dir.join("expected.stdout")).expect("expected.stdout");
        assert_eq!(
            String::from_utf8_lossy(&out.stdout),
            String::from_utf8_lossy(&want),
            "{name}"
        );
        let code: i32 = std::fs::read_to_string(dir.join("expected.exit"))
            .expect("expected.exit")
            .trim()
            .parse()
            .expect("a status");
        assert_eq!(out.status.code(), Some(code), "{name}");
    }
    let _ = std::fs::remove_dir_all(&root);
}

/// The most resident memory, in MiB, that lifting and emitting the dynamic
/// corpus program `shared_lib.dyn` with its glibc libraries (11 modules,
/// 2.6 MiB of executable code) may take at `-j 4`, hot and cold copies
/// included. Measured at 160 to 175 MiB with the test profile's relift (125
/// MiB with the release one), cold and warm cache alike: about 45 MiB is the
/// relift binary and the loaded images, about 60 MiB the emit store's
/// bounded queue of compressed frames and its encoders, and the rest the
/// outlines and the per-worker emit state. The bound is the highest
/// measurement plus 40% (250 MiB) for host and allocator differences; a
/// change that holds a module's lifted code or a shard's C again goes well
/// past it.
const LIFT_PEAK_MIB: u64 = 250;

#[test]
fn lifting_glibc_stays_under_its_memory_bound() {
    if !cfg!(target_os = "linux") {
        relift_build::skip_optional_test("the peak is read from /proc, which only Linux has");
        return;
    }
    if relift_build::find_tool("aarch64-linux-gnu-gcc").is_none() {
        assert!(
            std::env::var_os("RELIFT_LINUX_REQUIRE").is_none(),
            "RELIFT_LINUX_REQUIRE is set and aarch64-linux-gnu-gcc is missing"
        );
        relift_build::skip_test("no aarch64-linux-gnu-gcc on PATH");
        return;
    }
    let sysroot = cross_sysroot();
    let corpus = Path::new(env!("CARGO_MANIFEST_DIR")).join("../guests/linux/guest/corpus");
    let root = tiny::scratch("e2e-linux-mem");
    std::fs::create_dir_all(&root).expect("the scratch dir is creatable");
    let programs = root.join("programs");
    let status = relift_proc::command("sh")
        .arg(corpus.join("build.sh"))
        .arg(&programs)
        .env("ONLY_DYNAMIC", "1")
        .env("AARCH64_GCC", "aarch64-linux-gnu-gcc")
        .status()
        .expect("build.sh runs");
    assert!(status.success());
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let cache = root.join("cache").display().to_string();
    let image = programs.join("shared_lib.dyn").display().to_string();
    let out = tiny::relift(
        &project,
        &[
            "--cache-dir",
            &cache,
            "import",
            "--sysroot",
            &sysroot,
            &image,
        ],
    );
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    // RELIFT_MEM_LOG=stop logs each phase's peak and ends the build after
    // the cold emit, before any compile.
    let out = tiny::relift_env(
        &project,
        &["--cache-dir", &cache, "-j", "4", "build"],
        &[
            ("RELIFT_MEM_LOG", "stop"),
            ("RELIFT_EMIT_COLD", "true"),
            ("RELIFT_TEST_SEED", "off"),
        ],
    );
    let stderr = String::from_utf8_lossy(&out.stderr);
    assert!(stderr.contains("stopped after the lift"), "{stderr}");
    let peaks: Vec<(String, u64)> = stderr
        .lines()
        .filter_map(|l| {
            let (phase, rest) = l.strip_prefix("mem: ")?.split_once(": peak ")?;
            Some((phase.to_string(), rest.split(' ').next()?.parse().ok()?))
        })
        .collect();
    let phases: Vec<&str> = peaks.iter().map(|(p, _)| p.as_str()).collect();
    assert_eq!(
        phases,
        [
            "load",
            "discover",
            "escapes",
            "supersets and mode",
            "emit",
            "cold emit"
        ],
        "{stderr}"
    );
    let (phase, peak) = peaks.iter().max_by_key(|p| p.1).expect("phases");
    eprintln!("lift peak {peak} MiB in {phase} (bound {LIFT_PEAK_MIB} MiB)");
    assert!(
        *peak <= LIFT_PEAK_MIB,
        "the lift took {peak} MiB in {phase}, over its bound of {LIFT_PEAK_MIB} MiB:\n{stderr}"
    );
    let _ = std::fs::remove_dir_all(&root);
}
