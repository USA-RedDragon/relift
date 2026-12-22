//! Exercise the Windows static-library entry, not a separately assembled Engine.

use std::ffi::{c_char, c_void};

use relift_guest::Frontend;
use relift_rtcode_ffi::{rl_rtcode_compiled_insns, rl_rtcode_run};

const START: u64 = 0x1000;
const STOP: u64 = 0x2000;
const CODE: [u8; 24] = [
    0xb8, 37, 0, 0, 0, 0xe9, 0xf6, 0x0f, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
];

struct Ctx(Vec<u128>);

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_load(c: *mut c_void, r: *mut u128) {
    // SAFETY: the context and destination are valid for the frontend's slots.
    let regs = unsafe { &(*c.cast::<Ctx>()).0 };
    unsafe { std::ptr::copy_nonoverlapping(regs.as_ptr(), r, regs.len()) };
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_store(c: *mut c_void, r: *const u128) {
    // SAFETY: the context and source are valid for the frontend's slots.
    let regs = unsafe { &mut (*c.cast::<Ctx>()).0 };
    unsafe { std::ptr::copy_nonoverlapping(r, regs.as_mut_ptr(), regs.len()) };
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_intrinsic(
    _: *mut c_void,
    _: *mut u8,
    _: u32,
    _: *const u128,
    _: *mut u128,
) -> i32 {
    -1
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_mem_read(addr: u64, buf: *mut u8, n: usize, at: *mut u64) -> i32 {
    let off = addr.wrapping_sub(START) as usize;
    if let Some(code) = CODE.get(off..off.saturating_add(n)) {
        // SAFETY: the C ABI provides writable storage for n bytes.
        unsafe { std::ptr::copy_nonoverlapping(code.as_ptr(), buf, n) };
        0
    } else {
        // SAFETY: at is the ABI's fault-address out parameter.
        unsafe { *at = addr };
        -1
    }
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_mem_write(addr: u64, _: *const u8, _: usize, at: *mut u64) -> i32 {
    // SAFETY: at is the ABI's fault-address out parameter.
    unsafe { *at = addr };
    -1
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_page(addr: u64, generation: *mut u32) -> u32 {
    // SAFETY: generation is the ABI's out pointer.
    unsafe { *generation = 0 };
    if addr == START { 2 | 8 } else { 0 }
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_page_size() -> u64 {
    4096
}

#[unsafe(no_mangle)]
extern "C" fn rl_cw_watch(_: u64) -> i32 {
    0
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_leaves(_: *mut c_void, pc: u64) -> i32 {
    i32::from(pc == STOP)
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_trap(_: *mut c_void, _: *mut u8, _: u32, _: u64, _: u64) -> i32 {
    1
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_slow(_: *mut c_void, _: *mut u8, _: u32, _: u64, _: u64) -> i32 {
    1
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_due(_: *mut c_void) -> i32 {
    0
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_direct() -> i32 {
    0
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_call(_: *mut c_void, _: *mut u8, _: u64, _: *mut u64) -> i32 {
    1
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_poll(_: *mut c_void, _: *mut u8, _: u64) -> i32 {
    1
}

#[unsafe(no_mangle)]
extern "C" fn rl_rtcode_stop(
    _: *mut c_void,
    _: u64,
    _: u32,
    _: u64,
    _: u64,
    _: i32,
    _: *const c_char,
) {
}

#[test]
fn profile_records_trace_and_both_compile_tiers() {
    let path = std::env::temp_dir().join(format!("jit-profile-{}.txt", std::process::id()));
    let _ = std::fs::remove_file(&path);
    let status = relift_proc::command(std::env::current_exe().unwrap())
        .args([
            "--exact",
            "windows_ffi::flat_windows_ffi_dispatch_runs_compiled_guest_instructions",
        ])
        .env("RELIFT_JIT_PROFILE", &path)
        .env("RELIFT_STATS", "0")
        .status()
        .unwrap();
    assert!(status.success());
    let text = std::fs::read_to_string(&path).expect("missing JIT profile");
    std::fs::remove_file(path).unwrap();
    let mut lines = text.lines();
    let trace: Vec<_> = lines.next().unwrap().split_whitespace().collect();
    assert_eq!(&trace[..5], &["trace", "0x1000", "2", "2", "2"]);
    assert_eq!(&trace[6..], &["1", "0", "b825000000e9f60f0000"]);
    let compile = lines
        .next()
        .unwrap()
        .strip_prefix("compile 0x1000 2 ")
        .unwrap();
    let costs: Vec<u64> = compile
        .split_whitespace()
        .map(|v| v.parse().unwrap())
        .collect();
    assert_eq!(costs.len(), 8);
    assert!(costs.iter().all(|&cost| cost > 0), "{costs:?}");
    assert!(lines.next().is_none());
}

#[test]
fn flat_windows_ffi_dispatch_runs_compiled_guest_instructions() {
    let mut ctx = Ctx(vec![0; relift_cpu_x86::X86.regs().len()]);
    let mut at = 0;
    // SAFETY: the fixture supplies the runtime hooks and a context with all slots.
    let rc = unsafe { rl_rtcode_run((&raw mut ctx).cast(), std::ptr::null_mut(), START, &mut at) };
    assert_eq!((rc, at, ctx.0[0]), (0, STOP, 37));
    assert_eq!(rl_rtcode_compiled_insns(), 2);

    // A guest arena on the same host must not take the compiled path,
    // including when the entry has already been cached as compiled code.
    ctx.0[0] = 0;
    let mut arena = 0u8;
    let rc = unsafe { rl_rtcode_run((&raw mut ctx).cast(), &mut arena, START, &mut at) };
    assert_eq!((rc, at, ctx.0[0]), (0, STOP, 37));
    assert_eq!(rl_rtcode_compiled_insns(), 2);
    relift_rtcode_ffi::rl_rtcode_profile_dump();
}
