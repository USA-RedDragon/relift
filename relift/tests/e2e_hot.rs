//! Verify profile flags and cache reuse as a hot list changes.

use std::path::{Path, PathBuf};

use relift_switch_formats::nso::{NsoSpec, build};

#[path = "tiny/seed.rs"]
mod seed;

const MSG: &[u8] = b"hot loop";
const CALLEE: u32 = 0x400;
const COLD: u32 = 0x800;
const WANT: &str = "hot loop\nhot loop\nhot loop\n";
/// The shard budget in KiB: windows of 256 guest bytes, so the caller and
/// the callee lie in different windows.
const SHARD_KIB: &str = "16";

fn adr(rd: u32, off: i32) -> u32 {
    let imm = off as u32;
    0x1000_0000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7ffff) << 5) | rd
}

fn movz(rd: u32, imm: u32) -> u32 {
    0xd280_0000 | (imm << 5) | rd
}

fn svc(imm: u32) -> u32 {
    0xd400_0001 | (imm << 5)
}

fn program() -> Vec<u8> {
    let bl = 0x9400_0000 | ((CALLEE - 0x08) >> 2);
    let code = [
        movz(19, 3),
        adr(0, 0x1000 - 0x04),
        bl,
        0x9400_0000 | ((COLD - 0x0c) >> 2),
        svc(0x27),
        0xf100_0673, // subs x19, x19, #1
        0x54ff_ff61, // b.ne 0x04
        svc(0x07),
        0x1400_0000,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(CALLEE as usize, 0);
    let mut callee = vec![movz(1, MSG.len() as u32)];
    callee.extend(std::iter::repeat_n(0x8b02_0042, 9)); // add x2, x2, x2
    callee.push(0xd65f_03c0); // ret
    text.extend(callee.iter().flat_map(|w| w.to_le_bytes()));
    text.resize(COLD as usize, 0);
    let mut cold = vec![0x8b03_0063u32; 10]; // add x3, x3, x3
    cold.push(0xd65f_03c0);
    text.extend(cold.iter().flat_map(|w| w.to_le_bytes()));
    text
}

fn scratch(name: &str) -> PathBuf {
    let d = Path::new(env!("CARGO_TARGET_TMPDIR")).join(format!("{name}-{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

fn relift(dir: &Path, args: &[&str]) -> std::process::Output {
    let bin = Path::new(env!("CARGO_BIN_EXE_relift"));
    seed::seeded(dir, args, bin, || {
        relift_proc::command(bin)
            .args(args)
            .env_remove("RELIFT_JOBS")
            .env("RELIFT_PACKAGE_APPIMAGE", "never")
            .env("RELIFT_LIBVPX_DIR", "off")
            .env("RELIFT_DAV1D_DIR", "off")
            .current_dir(dir)
            .output()
            .expect("the relift binary runs")
    })
}

fn ok(out: &std::process::Output) -> String {
    let stderr = String::from_utf8_lossy(&out.stderr).into_owned();
    assert!(out.status.success(), "{stderr}");
    stderr
}

/// The project of the program, imported; gives its folder and the cache.
fn project(root: &Path) -> (PathBuf, String) {
    let exefs = root.join("dump/exefs");
    std::fs::create_dir_all(&exefs).expect("the dump dir is creatable");
    let mut rodata = MSG.to_vec();
    rodata.resize(0x10, 0);
    let nso = build(&NsoSpec {
        text: program(),
        rodata,
        data: vec![0; 0x10],
        bss: 0x10,
        compress: true,
        ..NsoSpec::default()
    });
    relift_cache::write_if_changed(&exefs.join("main"), &nso).expect("main writes");
    let npdm = relift_switch_formats::npdm::build("hot", 0x0100_0000_0000_1237, 0x10000, &[]);
    relift_cache::write_if_changed(&exefs.join("main.npdm"), &npdm).expect("npdm writes");
    let project = root.join("hot");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    let cache = root.join("cache").display().to_string();
    ok(&relift(
        &project,
        &["--cache-dir", &cache, "import", "../dump"],
    ));
    (project, cache)
}

fn run(host: &Path, project: &Path) -> String {
    let out = relift_proc::command(host.join("hot"))
        .env_remove("LLVM_PROFILE_FILE")
        .current_dir(project)
        .output()
        .expect("the program runs");
    ok(&out);
    String::from_utf8_lossy(&out.stdout).into_owned()
}

#[test]
fn hot_profile_flags_follow_the_list_without_rebuilding_an_untouched_shard() {
    let Some(clang) = relift_build::find_tool("clang") else {
        relift_build::skip_test("needs clang for profile generation");
        return;
    };
    let clang = clang.to_str().expect("UTF-8 clang path");
    let root = scratch("e2e-hot-pgo");
    let (project, cache) = project(&root);
    let path = project.join("hot.txt");
    relift_cache::write_if_changed(&path, b"main+0x0\nmain+0x400\n").unwrap();
    let host = root.join("cache/projects/hot/build/host");
    let hot = path.display().to_string();
    let args = [
        "--cache-dir",
        &cache,
        "-j",
        "1",
        "--emit.shard-kib",
        SHARD_KIB,
        "--build.hot",
        &hot,
        "--build.profile-scope",
        "hot",
        "--toolchain.clang",
        clang,
        "build",
        "--profile-generate",
    ];
    let edge = |n: &str, src: &str| {
        n.lines()
            .skip_while(|l| !(l.starts_with("build ") && l.contains(src)))
            .take(2)
            .collect::<Vec<_>>()
            .join("\n")
    };
    ok(&relift(&project, &args));
    let ninja = || std::fs::read_to_string(host.join("build.ninja")).expect("build.ninja");
    let plan = ninja();
    let hot_edge = edge(&plan, "0_main/hot0000.c");
    assert!(
        hot_edge.contains("-fprofile-instr-generate") && hot_edge.contains("obj/lifted-profile/"),
        "{hot_edge}"
    );
    let cold_src = "0_main/shard0008.c";
    let cold_edge = edge(&plan, cold_src);
    assert!(
        cold_edge.contains("obj/lifted/") && !cold_edge.contains("-fprofile-instr"),
        "{cold_edge}"
    );
    let cold_object = host.join("obj/lifted/0_main/shard0008.o");
    let time = std::fs::metadata(&cold_object).unwrap().modified().unwrap();
    assert_eq!(run(&host, &project), WANT);
    relift_cache::write_if_changed(&path, b"main+0x400\n").unwrap();
    ok(&relift(&project, &args));
    let plan = ninja();
    assert!(edge(&plan, "0_main/shard0000.c").contains("obj/lifted/"));
    assert_eq!(edge(&plan, cold_src), cold_edge);
    assert_eq!(
        std::fs::metadata(&cold_object).unwrap().modified().unwrap(),
        time
    );
    assert_eq!(run(&host, &project), WANT);
}
