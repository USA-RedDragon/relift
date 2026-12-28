//! The hand-assembled tiny program the end-to-end tests build.

#![allow(dead_code, reason = "each test binary uses part of the fixture")]

use std::path::{Path, PathBuf};

use relift_switch_formats::nso::{NsoSpec, build};

pub(crate) mod deadline;
pub mod seed;

/// Where picasso (devkitPro's shader assembler) is looked for, in order:
/// `$RELIFT_PICASSO`, `$DEVKITPRO/tools/bin/picasso`, then
/// `/opt/devkitpro/tools/bin/picasso`, each with what it came from.
pub fn picasso_candidates() -> Vec<(String, Option<PathBuf>)> {
    vec![
        (
            "$RELIFT_PICASSO".into(),
            std::env::var_os("RELIFT_PICASSO").map(PathBuf::from),
        ),
        (
            "$DEVKITPRO/tools/bin/picasso".into(),
            std::env::var_os("DEVKITPRO").map(|d| PathBuf::from(d).join("tools/bin/picasso")),
        ),
        (
            "the default".into(),
            Some(PathBuf::from("/opt/devkitpro/tools/bin/picasso")),
        ),
    ]
}

/// The first candidate that is a file, or an error naming every one.
pub fn find_picasso(cands: &[(String, Option<PathBuf>)]) -> Result<PathBuf, String> {
    if let Some(p) = cands
        .iter()
        .filter_map(|(_, p)| p.as_ref())
        .find(|p| p.is_file())
    {
        return Ok(p.clone());
    }
    let tried: Vec<String> = cands
        .iter()
        .map(|(what, p)| match p {
            Some(p) => format!("{what} = {}", p.display()),
            None => format!("{what} (unset)"),
        })
        .collect();
    Err(format!(
        "picasso not found (devkitPro's shader assembler; set RELIFT_PICASSO or DEVKITPRO); searched: {}",
        tried.join(", ")
    ))
}

/// picasso, or a panic naming every path searched: the tests that need it
/// fail rather than pass without checking.
pub fn picasso() -> PathBuf {
    find_picasso(&picasso_candidates()).unwrap_or_else(|e| panic!("{e}"))
}

pub const MSG: &[u8] = b"hello from relift";

fn adr(rd: u32, off: i32) -> u32 {
    let imm = off as u32;
    0x1000_0000 | ((imm & 3) << 29) | (((imm >> 2) & 0x7ffff) << 5) | rd
}

fn bl(off: i32) -> u32 {
    0x9400_0000 | ((off as u32 >> 2) & 0x3ff_ffff)
}

fn movz(rd: u32, imm: u32) -> u32 {
    0xd280_0000 | (imm << 5) | rd
}

fn svc(imm: u32) -> u32 {
    0xd400_0001 | (imm << 5)
}

fn subs_imm(rd: u32, rn: u32, imm: u32) -> u32 {
    0xf100_0000 | (imm << 10) | (rn << 5) | rd
}

fn bne(off: i32) -> u32 {
    0x5400_0001 | (((off as u32 >> 2) & 0x7ffff) << 5)
}

const RET: u32 = 0xd65f_03c0;

fn mul(rd: u32, rn: u32, rm: u32) -> u32 {
    0x9b00_7c00 | (rm << 16) | (rn << 5) | rd
}

fn add(rd: u32, rn: u32, rm: u32) -> u32 {
    0x8b00_0000 | (rm << 16) | (rn << 5) | rd
}

fn blr(rn: u32) -> u32 {
    0xd63f_0000 | (rn << 5)
}

/// The guest offset of the function only [`hidden_call`] reaches.
pub const HIDDEN: u64 = 0x40;

/// The tiny program with a call that discovery cannot follow: the loop
/// computes the address of the function that sets the message length with
/// a multiply, which constant propagation does not evaluate, and calls it
/// with `blr`. Nothing else names that function, so a build misses it.
fn hidden_call() -> Vec<u8> {
    hidden(blr(8))
}

/// The guest offset of the computed transfer of [`hidden_call`] and
/// [`hidden_jump`].
pub const HIDDEN_SITE: u64 = 0x1c;

/// As [`hidden_call`], with a computed jump (`br x8`) instead of the call:
/// a transfer that leaves no host frame behind.
fn hidden_jump() -> Vec<u8> {
    hidden(0xd61f_0000 | (8 << 5))
}

fn hidden(transfer: u32) -> Vec<u8> {
    let code = [
        movz(19, 3),
        adr(0, 0x1000 - 0x04),
        movz(8, (HIDDEN / 4) as u32),
        movz(9, 4),
        mul(8, 8, 9),
        adr(10, -0x14),
        add(8, 10, 8),
        transfer,
        svc(0x27),
        subs_imm(19, 19, 1),
        bne(-0x24),
        svc(0x07),
        0x1400_0000,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(HIDDEN as usize, 0);
    for w in [movz(1, MSG.len() as u32), RET] {
        text.extend_from_slice(&w.to_le_bytes());
    }
    text
}

/// `ldr x8, [x0]`.
const LDR_X8_X0: u32 = 0xf940_0008;

/// `blr x8`.
const BLR_X8: u32 = 0xd63f_0100;

fn add_imm(rd: u32, rn: u32, imm: u32) -> u32 {
    0x9100_0000 | (imm << 10) | (rn << 5) | rd
}

fn str_x(rt: u32, rn: u32) -> u32 {
    0xf900_0000 | (rn << 5) | rt
}

/// The guest offset of the function [`diff_program`] calls.
pub const DIFF_FN: u64 = 0x30;

/// The tiny program with a function, called through `blr` so the C
/// compiler does not inline it, that adds, then stores the sum
/// into `.data`, which `relift diff` compares: x1 becomes the message length
/// through two adds.
fn diff_program() -> Vec<u8> {
    let code = [
        movz(19, 3),
        adr(0, 0x1000 - 0x04),
        adr(8, DIFF_FN as i32 - 0x08),
        blr(8),
        svc(0x27),
        subs_imm(19, 19, 1),
        bne(-0x14),
        svc(0x07),
        0x1400_0000,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(DIFF_FN as usize, 0);
    let body = [
        movz(1, MSG.len() as u32 / 2),
        add(1, 1, 1),
        add_imm(1, 1, 1),
        adr(2, 0x2000 - 0x3c),
        str_x(1, 2),
        RET,
    ];
    for w in body {
        text.extend_from_slice(&w.to_le_bytes());
    }
    text
}

/// `ldp x0, x1, [x1, #0]!`: CONSTRAINED UNPREDICTABLE (the written-back
/// base is a destination), which the lifter refuses.
const LDP_UNPREDICTABLE: u32 = 0xa9c0_0420;

fn program(undefined: bool, pointer: bool) -> Vec<u8> {
    let code = [
        movz(19, 3),
        adr(0, 0x1000 - 0x04),
        bl(0x30 - 0x08),
        svc(0x27),
        subs_imm(19, 19, 1),
        bne(-0x10),
        svc(0x07),
        0x1400_0000,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(0x30, 0);
    let tail = [
        Some(movz(1, MSG.len() as u32)),
        undefined.then_some(LDP_UNPREDICTABLE),
        pointer.then_some(LDR_X8_X0),
        pointer.then_some(BLR_X8),
        Some(RET),
    ];
    for w in tail.into_iter().flatten() {
        text.extend_from_slice(&w.to_le_bytes());
    }
    text
}

/// The guest offset of the function [`slots_program`] calls.
pub const SLOTS_FN: u64 = 0x100;

/// The guest offset of the first of the sixteen `nop` slots of
/// [`slots_program`]'s function.
pub const SLOTS: u64 = SLOTS_FN + 0x10;

/// `nop`.
pub const NOP: u32 = 0xd503_201f;

/// `add xd, xn, #imm`.
pub fn add_x(rd: u32, rn: u32, imm: u32) -> u32 {
    add_imm(rd, rn, imm)
}

/// `subs xd, xn, #imm`.
pub fn subs_x(rd: u32, rn: u32, imm: u32) -> u32 {
    subs_imm(rd, rn, imm)
}

/// `b.ne` by `off` bytes.
pub fn b_ne(off: i32) -> u32 {
    bne(off)
}

/// `b` by `off` bytes.
pub fn b(off: i32) -> u32 {
    0x1400_0000 | ((off as u32 >> 2) & 0x3ff_ffff)
}

/// The tiny program calling a function made for code mods: it sets x1 to
/// 15 and x9, x10 to 0 and x11 to 3, runs sixteen `nop` slots, then prints
/// the message from x0 + x10 for x1 - x9 bytes. Mods turn slots into adds
/// of x9 or x10, branches and a loop.
fn slots_program() -> Vec<u8> {
    let code = [
        movz(19, 3),
        adr(0, 0x1000 - 0x04),
        bl(SLOTS_FN as i32 - 0x08),
        svc(0x27),
        subs_imm(19, 19, 1),
        bne(-0x10),
        svc(0x07),
        0x1400_0000,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(SLOTS_FN as usize, 0);
    let mut body = vec![movz(1, 15), movz(9, 0), movz(10, 0), movz(11, 3)];
    body.extend([NOP; 16]);
    body.extend([0xcb00_0000 | (9 << 16) | (1 << 5) | 1, add(0, 0, 10), RET]);
    for w in body {
        text.extend_from_slice(&w.to_le_bytes());
    }
    text
}

/// The tiny program calling a function that runs a loop of 2^29 turns
/// whose body is sixteen `nop` slots and a chain of an add and an
/// exclusive or that no compiler folds, then returns the message length
/// in x1: a measure of what mods' alternatives inside a hot loop cost.
fn bench_program() -> Vec<u8> {
    let code = [
        movz(19, 3),
        adr(0, 0x1000 - 0x04),
        bl(SLOTS_FN as i32 - 0x08),
        svc(0x27),
        subs_imm(19, 19, 1),
        bne(-0x10),
        svc(0x07),
        0x1400_0000,
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(SLOTS_FN as usize, 0);
    let mut body = vec![
        0xd2a0_0000 | (0x2000 << 5) | 11,
        movz(9, 1),
        movz(10, 0),
        movz(1, MSG.len() as u32),
    ];
    body.extend([NOP; 16]);
    body.extend([
        add(9, 9, 11),
        0xca40_0000 | (9 << 16) | (3 << 10) | (9 << 5) | 9,
        subs_imm(11, 11, 1),
        bne(-0x4c),
        RET,
    ]);
    for w in body {
        text.extend_from_slice(&w.to_le_bytes());
    }
    text
}

/// As [`dump`], with the function of [`bench_program`]; its slots start at
/// [`SLOTS`].
pub fn dump_bench(root: &Path) -> PathBuf {
    dump_text(root, bench_program())
}

/// As [`dump`], with the function of [`slots_program`].
pub fn dump_slots(root: &Path) -> PathBuf {
    dump_text(root, slots_program())
}

/// The scratch directory `name`, private to this process: tests run in
/// several processes at once on one target directory (the workspace tests
/// and a job that runs one of them), and a shared path would let one wipe
/// the other's files. Directories of other processes older than an hour
/// are removed. `RELIFT_TEST_TMP` replaces the build's target directory,
/// for a test built on one host and run on another.
pub fn scratch(name: &str) -> PathBuf {
    let base = std::env::var_os("RELIFT_TEST_TMP")
        .map_or_else(|| PathBuf::from(env!("CARGO_TARGET_TMPDIR")), PathBuf::from);
    let prefix = format!("{name}-");
    let hour = std::time::Duration::from_secs(3600);
    for e in std::fs::read_dir(&base).into_iter().flatten().flatten() {
        let old = e
            .metadata()
            .and_then(|m| m.modified())
            .ok()
            .and_then(|t| t.elapsed().ok())
            .is_some_and(|age| age > hour);
        let ours = e
            .file_name()
            .to_string_lossy()
            .strip_prefix(&prefix)
            .is_some_and(|rest| !rest.is_empty() && rest.bytes().all(|b| b.is_ascii_digit()));
        if old && ours {
            let _ = std::fs::remove_dir_all(e.path());
        }
    }
    let d = base.join(format!("{prefix}{}", std::process::id()));
    let _ = std::fs::remove_dir_all(&d);
    std::fs::create_dir_all(&d).expect("the scratch dir is creatable");
    d
}

/// Runs relift in `dir`. `RELIFT_TEST_BIN` replaces the binary cargo built,
/// for a test built on one host and run on another.
pub fn relift(dir: &Path, args: &[&str]) -> std::process::Output {
    relift_env(dir, args, &[])
}

/// As [`relift`], with `env` set for the run.
pub fn relift_env(dir: &Path, args: &[&str], env: &[(&str, &str)]) -> std::process::Output {
    relift_with_cap(dir, args, env, false)
}

pub fn relift_capped(dir: &Path, args: &[&str]) -> std::process::Output {
    relift_with_cap(dir, args, &[], true)
}

fn relift_with_cap(
    dir: &Path,
    args: &[&str],
    env: &[(&str, &str)],
    cap: bool,
) -> std::process::Output {
    let bin = std::env::var_os("RELIFT_TEST_BIN").map_or_else(
        || PathBuf::from(env!("CARGO_BIN_EXE_relift")),
        PathBuf::from,
    );
    let unseeded = env.contains(&("RELIFT_TEST_SEED", "off"));
    let run = || {
        let mut command = if cap && cfg!(unix) {
            let mut shell = relift_proc::command("sh");
            shell
                .args(["-c", r#"ulimit -n 256 && exec "$@""#, "sh"])
                .arg(&bin);
            shell
        } else {
            relift_proc::command(&bin)
        };
        command
            .args(args)
            .env_remove("RELIFT_JOBS")
            .env("RELIFT_PACKAGE_APPIMAGE", "never")
            .env("RELIFT_LIBVPX_DIR", "off")
            .env("RELIFT_DAV1D_DIR", "off")
            .envs(env.iter().copied())
            .current_dir(dir)
            .stdin(std::process::Stdio::null());
        deadline::child_output(&mut command, std::time::Duration::from_secs(300))
            .expect("the relift binary runs within five minutes")
    };
    if unseeded {
        run()
    } else {
        seed::seeded(dir, args, &bin, run)
    }
}

/// Writes the decrypted dump of the tiny program under `root/dump` and
/// returns the project directory `root/tiny`.
pub fn dump(root: &Path) -> PathBuf {
    dump_with(root, false)
}

/// As [`dump`]; with `undefined`, the called function holds one word that
/// does not lift.
pub fn dump_with(root: &Path, undefined: bool) -> PathBuf {
    dump_text(root, program(undefined, false))
}

/// As [`dump`], with the call to a hidden function of [`hidden_call`].
pub fn dump_hidden(root: &Path) -> PathBuf {
    dump_text(root, hidden_call())
}

/// As [`dump`], with the computed jump of [`hidden_jump`].
pub fn dump_hidden_jump(root: &Path) -> PathBuf {
    dump_text(root, hidden_jump())
}

/// As [`dump`]; the called function also calls through a pointer it
/// loads from memory (`ldr x8, [x0]; blr x8`), a transfer analysis cannot
/// resolve. It is for analysis only: the program does not run.
pub fn dump_with_pointer(root: &Path) -> PathBuf {
    dump_text(root, program(false, true))
}

/// As [`dump`], with the function of [`diff_program`].
pub fn dump_diff(root: &Path) -> PathBuf {
    dump_text(root, diff_program())
}

pub fn dump_resume(root: &Path) -> PathBuf {
    let code = [
        adr(0, 0x1000),
        bl(0x3c - 0x04),
        svc(0x27),
        adr(0, 0x1000 - 0x0c),
        movz(8, 16),
        movz(9, 4),
        mul(8, 8, 9),
        adr(10, -0x1c),
        add(8, 10, 8),
        blr(8),
        svc(0x27),
        svc(0x07),
        b(0),
    ];
    let mut text: Vec<u8> = code.iter().flat_map(|w| w.to_le_bytes()).collect();
    text.resize(0x3c, 0);
    for w in [movz(1, 0), movz(1, MSG.len() as u32), RET] {
        text.extend_from_slice(&w.to_le_bytes());
    }
    dump_text(root, text)
}

pub fn dump_live_pair(root: &Path) -> PathBuf {
    let mut text = program(false, false);
    text.truncate(0x30);
    for word in [movz(8, 10), movz(9, 7), add(1, 8, 9), RET] {
        text.extend_from_slice(&word.to_le_bytes());
    }
    dump_text(root, text)
}

fn dump_text(root: &Path, text: Vec<u8>) -> PathBuf {
    dump_nso(
        root,
        &NsoSpec {
            text,
            rodata: MSG.to_vec(),
            data: vec![0; 0x10],
            bss: 0x10,
            compress: true,
            ..NsoSpec::default()
        },
    )
}

const EH: &[u8] = include_bytes!("eh.bin");

/// As [`dump`], with the program of `eh.s`: it throws through two frames
/// into a catch, runs a cleanup pad that resumes, and rethrows. `llvm`
/// picks the register installer its unwinder ends in: the LLVM libunwind
/// shape (`ret` to the pc it loaded into x30) or the libgcc one (`br`).
pub fn dump_eh(root: &Path, llvm: bool) -> PathBuf {
    let mut data = vec![0u8; 0x1000];
    data[0x10] = u8::from(llvm);
    dump_nso(
        root,
        &NsoSpec {
            text: EH[..0x1000].to_vec(),
            rodata: EH[0x1000..].to_vec(),
            data,
            bss: 0x1000,
            compress: true,
            ..NsoSpec::default()
        },
    )
}

/// The bytes of `eh.bin` and whether `eh.s` still assembles to them.
pub fn eh_matches_source() -> Option<bool> {
    matches_source("eh", EH)
}

const FIBER: &[u8] = include_bytes!("fiber.bin");

/// As [`dump_eh`], with the program of `fiber.s`: a fiber on a guest stack
/// of its own yields to main and is resumed by stack switches in lifted
/// code, then throws to a landing pad in its start function, whose host
/// frame the switches dropped.
pub fn dump_fiber(root: &Path, llvm: bool) -> PathBuf {
    let mut data = vec![0u8; 0x1000];
    data[0x10] = u8::from(llvm);
    dump_nso(
        root,
        &NsoSpec {
            text: FIBER[..0x1000].to_vec(),
            rodata: FIBER[0x1000..].to_vec(),
            data,
            bss: 0x1000,
            compress: true,
            ..NsoSpec::default()
        },
    )
}

/// Whether `fiber.bin` is what `fiber.s` assembles to; `None` without
/// llvm-mc or llvm-objcopy.
pub fn fiber_matches_source() -> Option<bool> {
    matches_source("fiber", FIBER)
}

const SPIN: &[u8] = include_bytes!("spin.bin");

/// As [`dump`], with the program of `spin.s`: the main thread spins on a
/// word a higher-priority thread of its core stores after a sleep.
pub fn dump_spin(root: &Path) -> PathBuf {
    dump_nso(
        root,
        &NsoSpec {
            text: SPIN[..0x1000].to_vec(),
            rodata: SPIN[0x1000..].to_vec(),
            data: vec![0u8; 0x1000],
            bss: 0x1000,
            compress: true,
            ..NsoSpec::default()
        },
    )
}

/// Whether `spin.bin` is what `spin.s` assembles to; `None` without llvm-mc
/// or llvm-objcopy.
pub fn spin_matches_source() -> Option<bool> {
    matches_source("spin", SPIN)
}

/// Whether `<name>.bin` here is `bin`, the text of `<name>.s` assembled.
pub(crate) fn matches_source(name: &str, bin_want: &[u8]) -> Option<bool> {
    let tool = relift_build::find_tool("llvm-mc")?;
    let here = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/tiny");
    let out = scratch(&format!("{name}-source")).join(format!("{name}.o"));
    let ok = relift_proc::command(tool)
        .args(["-triple=aarch64", "-filetype=obj", "-o"])
        .arg(&out)
        .arg(here.join(format!("{name}.s")))
        .status()
        .ok()?
        .success();
    let objcopy = relift_build::find_tool("llvm-objcopy")?;
    let bin = out.with_extension("bin");
    let copied = relift_proc::command(objcopy)
        .args(["-O", "binary", "--only-section=.text"])
        .arg(&out)
        .arg(&bin)
        .status()
        .ok()?
        .success();
    Some(ok && copied && std::fs::read(bin).ok()? == bin_want)
}

const PAC: &[u8] = include_bytes!("pac.bin");
const PAC_LEAF: &[u8] = include_bytes!("pac_leaf.bin");

/// As [`dump`], with the program of `pac.c` built with return-address
/// signing (`pac_leaf.bin`, leaf functions too, with `leaf`). With
/// `corrupt` it overwrites a signed return address. The NPDM grants the
/// SVCs `syscalls`, which decide the console it is built for.
pub fn dump_pac(root: &Path, leaf: bool, corrupt: bool, syscalls: &[u32]) -> PathBuf {
    let bin = if leaf { PAC_LEAF } else { PAC };
    let mut data = vec![0u8; 0x1000];
    data[0x10] = u8::from(corrupt);
    dump_nso_with(
        root,
        &NsoSpec {
            text: bin[..0x1000].to_vec(),
            rodata: bin[0x1000..].to_vec(),
            data,
            bss: 0x1000,
            compress: true,
            ..NsoSpec::default()
        },
        syscalls,
    )
}

/// The bin folder of the first LLVM toolchain on PATH: the first folder
/// holding both clang and llvm-objcopy. The first clang alone may be another
/// vendor's (Apple's on a Mac, ahead of Homebrew's LLVM), which compiles the
/// same source to other bytes.
fn llvm_bin() -> Option<PathBuf> {
    let exe = std::env::consts::EXE_SUFFIX;
    std::env::split_paths(&std::env::var_os("PATH")?).find(|d| {
        d.join(format!("clang{exe}")).is_file() && d.join(format!("llvm-objcopy{exe}")).is_file()
    })
}

/// Whether `pac.bin` and `pac_leaf.bin` are what `pac.sh` builds from
/// `pac.c` with the LLVM toolchain of [`llvm_bin`]; `None` without one, or
/// without ld.lld.
pub fn pac_matches_source() -> Option<bool> {
    relift_build::find_tool("ld.lld")?;
    let bin = llvm_bin()?;
    let here = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/tiny");
    let out = scratch("pac-source");
    let ok = relift_proc::command("sh")
        .arg(here.join("pac.sh"))
        .arg(&out)
        .env("TMPDIR", &out)
        .env("LLVM_BIN", &bin)
        .status()
        .ok()?
        .success();
    Some(
        ok && std::fs::read(out.join("pac.bin")).ok()? == PAC
            && std::fs::read(out.join("pac_leaf.bin")).ok()? == PAC_LEAF,
    )
}

const CPUEXACT: &[u8] = include_bytes!("cpuexact.bin");

/// As [`dump`], with the program of `cpuexact.c`: FP, SIMD, crypto and
/// integer instructions over special and random operands under eight FPCR
/// modes, printing a hash of the results and FPSR flags per mode and
/// operation.
pub fn dump_cpuexact(root: &Path) -> PathBuf {
    let mut rodata = CPUEXACT[0x8000..].to_vec();
    rodata.resize(0x2000, 0);
    dump_nso(
        root,
        &NsoSpec {
            text: CPUEXACT[..0x8000].to_vec(),
            rodata,
            data: vec![0u8; 0x1000],
            bss: 0x8000,
            compress: true,
            ..NsoSpec::default()
        },
    )
}

/// Whether `cpuexact.bin` is what `cpuexact.sh` builds from `cpuexact.c`;
/// `None` without zig. `zig cc` is the compiler of the committed file, so CI
/// installs the same version (`ZIG_VERSION` in `scripts/ci/lib.sh`).
pub fn cpuexact_matches_source() -> Option<bool> {
    relift_build::find_tool("zig")?;
    let here = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/tiny");
    let out = scratch("cpuexact-source");
    let ok = relift_proc::command("sh")
        .arg(here.join("cpuexact.sh"))
        .arg(&out)
        .env("TMPDIR", &out)
        .status()
        .ok()?
        .success();
    Some(ok && std::fs::read(out.join("cpuexact.bin")).ok()? == CPUEXACT)
}

fn dump_nso(root: &Path, spec: &NsoSpec) -> PathBuf {
    dump_nso_with(root, spec, &[])
}

fn dump_nso_with(root: &Path, spec: &NsoSpec, syscalls: &[u32]) -> PathBuf {
    let exefs = root.join("dump/exefs");
    std::fs::create_dir_all(&exefs).expect("the dump dir is creatable");
    let nso = build(spec);
    relift_cache::write_if_changed(&exefs.join("main"), &nso).expect("main writes");
    let npdm = relift_switch_formats::npdm::build_with(
        "tiny",
        0x0100_0000_0000_1234,
        0x10000,
        &[],
        (!syscalls.is_empty()).then_some((syscalls, syscalls)),
    );
    relift_cache::write_if_changed(&exefs.join("main.npdm"), &npdm).expect("npdm writes");
    let project = root.join("tiny");
    std::fs::create_dir_all(&project).expect("the project dir is creatable");
    project
}

const RET_BIN: &[u8] = include_bytes!("ret.bin");

/// As [`dump`], with the program of `ret.s`: with `wild`, a return whose
/// address lost its canonical form; else a return to a rewritten address.
pub fn dump_ret(root: &Path, wild: bool) -> PathBuf {
    let mut data = vec![0u8; 0x1000];
    data[0x10] = u8::from(wild);
    dump_nso(
        root,
        &NsoSpec {
            text: RET_BIN[..0x1000].to_vec(),
            rodata: RET_BIN[0x1000..].to_vec(),
            data,
            bss: 0x1000,
            compress: true,
            ..NsoSpec::default()
        },
    )
}

/// Whether `ret.bin` is what `ret.s` assembles to; `None` without llvm-mc
/// or llvm-objcopy.
pub fn ret_matches_source() -> Option<bool> {
    matches_source("ret", RET_BIN)
}
