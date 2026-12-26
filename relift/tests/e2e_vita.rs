//! End to end for the PS Vita guest: synthetic modules written in C
//! (`tests/vita/*.c`), compiled to Thumb-2 assembly with devkitARM's GCC by
//! `tests/vita/gen.sh` (the `.s` files are committed), assembled and linked
//! at test time and wrapped as an SCE ELF with import stubs carrying the
//! firmware's real library and function NIDs, go through `relift import`,
//! `relift build` (discovery, lifting, the C emitter, clang and the
//! runtime's Vita layer) and run headless. The threads module hands a
//! counter in a memory block around three threads with an event flag, a
//! mutex and a lightweight mutex, waits for them on a semaphore and for
//! their ends, prints with `sceClibPrintf` and exits; the other calls an
//! import the runtime does not implement and must stop with a report
//! naming it. Skipped with a note when clang or devkitARM is missing.
//!
//! The VitaSDK samples: programs of vitasdk/samples (CC0 1.0), compiled at
//! test time with the official VitaSDK toolchain (`arm-vita-eabi-gcc` and
//! `vita-elf-create`; nothing it builds is committed) and run the same way:
//! `basic_program` (a module_start that prints with `sceClibPrintf` and reads
//! the process time) and `newlib_heapsize_ctrl` (newlib's start-up: its
//! reent, heap memory block and `tty0:` standard streams, then `malloc` from
//! an 8 MiB heap). `RELIFT_VITASDK` names the toolchain and
//! `RELIFT_VITASDK_SAMPLES` the samples checkout at the commit the toolchain
//! names; `scripts/ci/vita-sdk-samples.sh` fetches both, pinned by sha256.
//! Skipped with a note when either is unset.

#[path = "../../guests/vita/analyze/tests/common/mod.rs"]
mod common;
mod tiny;

use std::path::PathBuf;

const KERNEL: u32 = 0xCAE9_ACE6;
const THREADMGR: u32 = 0x859A_24B1;
const SYSMEM: u32 = 0x37FE_725A;
const CTRL: u32 = 0xD197_E3C7;

const LIBKERNEL_FNS: &[(u32, &str)] = &[
    (0xC5C1_1EE7, "sceKernelCreateThread"),
    (0xF08D_E149, "sceKernelStartThread"),
    (0xDDB3_95A9, "sceKernelWaitThreadEnd"),
    (0x0FB9_72F9, "sceKernelGetThreadId"),
    (0x1BD6_7366, "sceKernelCreateSema"),
    (0x0C7B_834B, "sceKernelWaitSema"),
    (0xED53_334A, "sceKernelCreateMutex"),
    (0x1D8D_7945, "sceKernelLockMutex"),
    (0x8516_D040, "sceKernelCreateEventFlag"),
    (0x83C0_E2AF, "sceKernelWaitEventFlag"),
    (0xDA6E_C8EF, "sceKernelCreateLwMutex"),
    (0x46E7_BE7B, "sceKernelLockLwMutex"),
    (0x91FA_6614, "sceKernelUnlockLwMutex"),
    (0x7595_D9AA, "sceKernelExitProcess"),
    (0xFA26_BC62, "sceClibPrintf"),
];

const THREADMGR_FNS: &[(u32, &str)] = &[
    (0x4B67_5D05, "sceKernelDelayThread"),
    (0xE6B7_61D1, "sceKernelSignalSema"),
    (0x1A37_2EC8, "sceKernelUnlockMutex"),
    (0xEC94_DFF7, "sceKernelSetEventFlag"),
];

const SYSMEM_FNS: &[(u32, &str)] = &[
    (0xB9D5_EBDE, "sceKernelAllocMemBlock"),
    (0xB8EF_5818, "sceKernelGetMemBlockBase"),
    (0xA91E_15EE, "sceKernelFreeMemBlock"),
];

const MISSING_KERNEL: &[(u32, &str)] = &[
    (0x7595_D9AA, "sceKernelExitProcess"),
    (0xFA26_BC62, "sceClibPrintf"),
];

const MISSING_CTRL: &[(u32, &str)] = &[(0xA9C3_CED6, "sceCtrlPeekBufferPositive")];

struct Run {
    code: Option<i32>,
    stdout: String,
    stderr: String,
    reports: Vec<String>,
}

fn run(name: &str, src: &str, imports: &[common::Import<'_>]) -> Option<Run> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let Some(bin) = common::toolchain() else {
        relift_build::skip_test("devkitARM not found");
        return None;
    };
    let built = common::build(&bin, name, src, &[], imports);
    assert_eq!(
        built.sym("module_start") & 1,
        1,
        "module_start is Thumb code"
    );
    Some(run_module(name, "eboot.bin", &built.elf))
}

/// Imports, builds and runs the module bytes `elf` (written as `file`)
/// headless, with the debug output on stdout.
fn run_module(name: &str, file: &str, elf: &[u8]) -> Run {
    let root = tiny::scratch(&format!("e2e-vita-{name}"));
    let project = root.join("sample");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let image = root.join(file);
    relift_cache::write_if_changed(&image, elf).expect("the module is writable");
    let cache = root.join("cache").display().to_string();
    let image = image.display().to_string();
    let out = tiny::relift(&project, &["--cache-dir", &cache, "import", &image]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains("PlayStation Vita"), "{err}");
    let out = tiny::relift(&project, &["--cache-dir", &cache, "-j", "4", "build"]);
    let err = String::from_utf8_lossy(&out.stderr);
    assert!(out.status.success(), "{err}");
    assert!(err.contains(", 0 not lifted"), "{err}");
    let host = root.join("cache/projects/sample/build/host");
    let reports = root.join("reports");
    let out = relift_proc::command(host.join(format!("sample{}", std::env::consts::EXE_SUFFIX)))
        .args(["--headless", "--debug-out", "-"])
        .env("RELIFT_REPORT_DIR", &reports)
        .env("RELIFT_AUDIO", "null")
        .env("RELIFT_VIDEO", "headless")
        .output()
        .expect("the program runs");
    let mut texts = Vec::new();
    for e in std::fs::read_dir(&reports).into_iter().flatten().flatten() {
        if let Ok(t) = std::fs::read_to_string(e.path()) {
            texts.push(t);
        }
    }
    Run {
        code: out.status.code(),
        stdout: String::from_utf8_lossy(&out.stdout).into_owned(),
        stderr: String::from_utf8_lossy(&out.stderr).into_owned(),
        reports: texts,
    }
}

/// The VitaSDK root and the samples checkout, or `None` (skipped) when a
/// tool or either variable is missing.
fn vitasdk() -> Option<(PathBuf, PathBuf)> {
    if relift_build::find_tool("clang").is_none() {
        relift_build::skip_test("no clang on PATH");
        return None;
    }
    let sdk = std::env::var_os("RELIFT_VITASDK").map(PathBuf::from);
    let samples = std::env::var_os("RELIFT_VITASDK_SAMPLES").map(PathBuf::from);
    match (sdk, samples) {
        (Some(sdk), Some(samples)) if sdk.join("bin/arm-vita-eabi-gcc").exists() => {
            Some((sdk, samples))
        }
        _ => {
            relift_build::skip_test(
                "RELIFT_VITASDK (a VitaSDK) and RELIFT_VITASDK_SAMPLES (vitasdk/samples) are not both set; \
                 scripts/ci/vita-sdk-samples.sh fetches them",
            );
            None
        }
    }
}

/// Builds the sample `name` (its `src/main.c`) with the VitaSDK as its
/// CMakeLists.txt does, with `flags` and `libs` from it, and runs it.
fn run_sample(name: &str, flags: &[&str], libs: &[&str]) -> Option<Run> {
    let (sdk, samples) = vitasdk()?;
    let dir = PathBuf::from(env!("CARGO_TARGET_TMPDIR")).join(format!("vitasdk-{name}"));
    std::fs::create_dir_all(&dir).expect("makes the dir");
    let elf = dir.join(format!("{name}.elf"));
    let velf = dir.join(format!("{name}.velf"));
    let tool = |t: &str| relift_proc::command(sdk.join("bin").join(t));
    let out = tool("arm-vita-eabi-gcc")
        .args(["-Wl,-q", "-O2", "-std=gnu11", "-Wl,-z,nocopyreloc"])
        .args(flags)
        .arg(samples.join(name).join("src/main.c"))
        .arg("-o")
        .arg(&elf)
        .args(libs)
        .env("VITASDK", &sdk)
        .output()
        .expect("arm-vita-eabi-gcc runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let out = tool("vita-elf-create")
        .arg(&elf)
        .arg(&velf)
        .env("VITASDK", &sdk)
        .output()
        .expect("vita-elf-create runs");
    assert!(
        out.status.success(),
        "{}",
        String::from_utf8_lossy(&out.stderr)
    );
    let bytes = std::fs::read(&velf).expect("reads the module");
    Some(run_module(
        &format!("sample-{name}"),
        &format!("{name}.velf"),
        &bytes,
    ))
}

#[test]
fn the_discovery_fixtures_import_as_vita_modules() {
    let Some(bin) = common::toolchain() else {
        relift_build::skip_test("devkitARM not found");
        return;
    };
    for (name, src, stub) in [
        ("thumb", common::THUMB, "stub_a"),
        ("arm", common::ARM, "stub_c"),
    ] {
        let funcs = [(0x2000_0003, stub)];
        let built = common::build(
            &bin,
            &format!("import-{name}"),
            src,
            &[],
            &[("SceFixtureA", 0x1000_00A1, &funcs)],
        );
        let root = tiny::scratch(&format!("e2e-vita-import-{name}"));
        let project = root.join("sample");
        std::fs::create_dir_all(&project).expect("the project dir is creatable");
        let image = root.join("module.elf");
        relift_cache::write_if_changed(&image, &built.elf).expect("the module is writable");
        let cache = root.join("cache").display().to_string();
        let out = tiny::relift(
            &project,
            &[
                "--cache-dir",
                &cache,
                "import",
                &image.display().to_string(),
            ],
        );
        let err = String::from_utf8_lossy(&out.stderr);
        assert!(out.status.success(), "{name}: {err}");
        assert!(err.contains("1 import, PlayStation Vita"), "{name}: {err}");
    }
}

#[test]
fn three_threads_hand_a_counter_around_and_the_module_exits() {
    let Some(r) = run(
        "threads",
        include_str!("vita/threads.s"),
        &[
            ("SceLibKernel", KERNEL, LIBKERNEL_FNS),
            ("SceThreadmgr", THREADMGR, THREADMGR_FNS),
            ("SceSysmem", SYSMEM, SYSMEM_FNS),
        ],
    ) else {
        return;
    };
    assert_eq!(r.code, Some(0), "{}{}", r.stdout, r.stderr);
    assert_eq!(
        r.stdout,
        "main runs: sema overflow 0x80028103\n\
         worker 0 round 0: counter 1 (len 4)\n\
         worker 1 round 0: counter 12 (len 4)\n\
         worker 2 round 0: counter 123 (len 4)\n\
         worker 0 round 1: counter 1231 (len 4)\n\
         worker 1 round 1: counter 12312 (len 4)\n\
         worker 2 round 1: counter 123123 (len 4)\n\
         order 0 1 2 0 1 2\n\
         counter 123123, exit sum 303, free 0x00000000\n",
        "{}",
        r.stderr
    );
    assert!(r.reports.is_empty(), "{:?}", r.reports);
}

#[test]
fn an_unimplemented_import_stops_with_its_names() {
    let Some(r) = run(
        "missing",
        include_str!("vita/missing.s"),
        &[
            ("SceLibKernel", KERNEL, MISSING_KERNEL),
            ("SceCtrl", CTRL, MISSING_CTRL),
        ],
    ) else {
        return;
    };
    assert_eq!(r.code, Some(70), "{}{}", r.stdout, r.stderr);
    assert_eq!(r.stdout, "before the missing import\n", "{}", r.stderr);
    let all = format!("{}{}", r.stderr, r.reports.join(""));
    assert!(
        all.contains(
            "import sceCtrlPeekBufferPositive of SceCtrl (library NID 0xD197E3C7, function NID 0xA9C3CED6)"
        ),
        "{all}"
    );
}
#[test]
fn the_basic_program_sample_prints_and_starts() {
    let Some(r) = run_sample("basic_program", &["-nostdlib"], &["-lSceLibKernel_stub"]) else {
        return;
    };
    assert_eq!(r.code, Some(0), "{}{}", r.stdout, r.stderr);
    assert_eq!(r.stdout, "Starting basic_program\n", "{}", r.stderr);
    assert!(r.reports.is_empty(), "{:?}", r.reports);
}

#[test]
fn the_newlib_heap_sample_allocates_within_its_heap() {
    let Some(r) = run_sample("newlib_heapsize_ctrl", &[], &["-lSceLibKernel_stub"]) else {
        return;
    };
    assert_eq!(r.code, Some(0), "{}{}", r.stdout, r.stderr);
    let lines: Vec<&str> = r.stdout.lines().collect();
    assert_eq!(lines.len(), 2, "{}{}", r.stdout, r.stderr);
    let first = lines[0]
        .strip_prefix("ptr : 0x")
        .and_then(|h| u32::from_str_radix(h, 16).ok())
        .unwrap_or_else(|| panic!("{}", r.stdout));
    assert!(
        (0x8200_0000..0xA000_0000).contains(&first),
        "the 7 MiB block is in the arena: {}",
        r.stdout
    );
    assert_eq!(
        lines[1], "ptr : 0x0",
        "the 9 MiB one does not fit: {}",
        r.stdout
    );
    assert!(r.reports.is_empty(), "{:?}", r.reports);
}
