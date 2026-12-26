//! Checks the lifted AVX and AVX2 templates in 64-bit mode against the
//! known answers of this machine's CPU in `tests/kat64-avx/<class>.txt`
//! (made by `relift-cpu-x86-gen kat-avx64`; the line format is in
//! `cpus/x86/gen/src/kat_avx64.rs`): each vector's instruction is lifted
//! and run in the reference interpreter, and the sixteen general-purpose
//! registers, the status flags, MXCSR, the sixteen XMM registers and their
//! upper halves, the memory, the next address and the signal must equal
//! the native run's.

use relift_cpu_x86::lift::{EIP, FAULT_BASE, LOAD_IF, STORE_IF, lift_bytes64};
use relift_cpu_x86::regs64 as regs;
use relift_ir::Flow;
use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};

/// The intrinsics the lifted blocks call: the RIP record, and the loads
/// and stores under a run-time condition (a masked access's elements).
#[derive(Default)]
struct Traps {
    /// The address, value and size of each store whose condition is 1,
    /// written after the block.
    stores: Vec<(u64, u128, usize)>,
    /// The memory the guarded loads read (the block's entry memory).
    mem: Vec<u8>,
    /// A guarded load left the memory.
    faulted: bool,
}

impl Intrinsics for Traps {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        match name {
            EIP => Ok(0),
            LOAD_IF => {
                if args[0] & 1 == 0 {
                    return Ok(0);
                }
                let n = args[2] as usize;
                match (args[1] as u64).checked_sub(MEM_BASE).map(|o| o as usize) {
                    Some(o) if o + n <= self.mem.len() => {
                        let mut b = [0u8; 16];
                        b[..n].copy_from_slice(&self.mem[o..o + n]);
                        Ok(u128::from_le_bytes(b))
                    }
                    _ => {
                        self.faulted = true;
                        Ok(0)
                    }
                }
            }
            STORE_IF => {
                if args[0] & 1 == 1 {
                    self.stores
                        .push((args[1] as u64, args[2], args[3] as usize));
                }
                Ok(0)
            }
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// The compared window: the last 64 bytes of the runner's one data page.
const MEM_BASE: u64 = 0x1000_0FC0;
const CODE: u64 = 0x2000_0000;

/// The RFLAGS bits compared: CF, PF, AF, ZF, SF, DF and OF.
const FLAGS: u64 = 0xCD5;

/// Each class's lifted-vector count at the last change.
const FLOORS: &[(&str, usize)] = &[
    ("avx-int", 6088),
    ("avx-move", 2672),
    ("avx-mask", 640),
    ("avx-fma", 0),
    ("sse42-str", 3072),
    ("x87-env", 16),
];

const FLAG_SLOTS: [(u32, relift_ir::Reg); 7] = [
    (0, regs::CF),
    (2, regs::PF),
    (4, regs::AF),
    (6, regs::ZF),
    (7, regs::SF),
    (10, regs::DF),
    (11, regs::OF),
];

fn hex(s: &str) -> Vec<u8> {
    (0..s.len() / 2)
        .map(|i| u8::from_str_radix(&s[2 * i..2 * i + 2], 16).expect("hex"))
        .collect()
}

fn num(s: &str) -> u128 {
    u128::from_str_radix(s, 16).expect("hex number")
}

fn list(s: &str) -> Vec<u128> {
    s.split(',').map(num).collect()
}

/// The signal a trap code raises on Linux.
fn signal(code: u32) -> u128 {
    match code.checked_sub(FAULT_BASE) {
        Some(0 | 16 | 19) => 8,
        Some(6) => 4,
        Some(12..=14) => 11,
        _ => 0xFFFF,
    }
}

/// Why the instruction of a vector line does not run.
fn why(line: &str) -> String {
    let code = hex(line.split(' ').next().unwrap_or(""));
    match lift_bytes64(&code, CODE) {
        Ok(_) => "an intrinsic of the runtime".into(),
        Err(e) => e.to_string(),
    }
}

/// Runs one vector; `None` when the instruction does not lift or calls a
/// runtime intrinsic, else the mismatch.
fn check(line: &str) -> Option<Result<(), String>> {
    let (input, output) = line.split_once(" -> ")?;
    let i: Vec<&str> = input.split(' ').collect();
    let o: Vec<&str> = output.split(' ').collect();
    let code = hex(i[0]);
    let lifted = match std::panic::catch_unwind(|| lift_bytes64(&code, CODE)) {
        Ok(r) => r.ok()?,
        Err(_) => return Some(Err(format!("{}: the lifter panics", i[0]))),
    };
    let mut st = State::new(regs::regs().len());
    for k in 0..16 {
        st.regs[regs::gpr(k).index()] = num(i[1 + k as usize]);
    }
    let fl = num(i[17]) as u64;
    for (bit, r) in FLAG_SLOTS {
        st.regs[r.index()] = u128::from((fl >> bit) & 1);
    }
    st.regs[regs::MXCSR.index()] = num(i[18]);
    st.regs[regs::FCW.index()] = 0x037F;
    st.regs[regs::FTW.index()] = 0xFFFF;
    for (k, v) in list(i[19]).into_iter().enumerate() {
        st.regs[regs::xmm(k as u32).index()] = v;
    }
    for (k, v) in list(i[20]).into_iter().enumerate() {
        st.regs[regs::ymmh(k as u32).index()] = v;
    }
    let mut mem = FlatMemory {
        base: MEM_BASE,
        bytes: hex(i[21]),
    };
    let mut traps = Traps {
        mem: mem.bytes.clone(),
        ..Traps::default()
    };
    let (next, mut sig) = match run(&lifted.block, &mut st, &mut mem, &mut traps) {
        Ok(out) => (
            out.next,
            match out.flow {
                Flow::Trap(c) => signal(c),
                _ => 0,
            },
        ),
        Err(Error::Fault(_)) => (0, 11),
        Err(Error::UnknownIntrinsic(_)) => return None,
        Err(e) => return Some(Err(format!("{}: {e}", i[0]))),
    };
    if traps.faulted {
        sig = 11;
    }
    if sig == 0 {
        let mut staged = mem.bytes.clone();
        for &(a, v, n) in &traps.stores {
            match a.checked_sub(MEM_BASE).map(|o| o as usize) {
                Some(o) if o + n <= staged.len() => {
                    staged[o..o + n].copy_from_slice(&v.to_le_bytes()[..n]);
                }
                _ => sig = 11,
            }
        }
        if sig == 0 {
            mem.bytes = staged;
        }
    }
    let want_sig = num(o[17]);
    if sig != want_sig {
        return Some(Err(format!("{line}\n  signal {sig}, native {want_sig}")));
    }
    if sig != 0 {
        return Some(Ok(()));
    }
    let mut errs = Vec::new();
    let get = |r: relift_ir::Reg| st.regs[r.index()];
    for k in 0..16u32 {
        let got = get(regs::gpr(k)) as u64;
        if u128::from(got) != num(o[k as usize]) {
            errs.push(format!("r{k} {got:x} native {}", o[k as usize]));
        }
    }
    let mut got_fl = 0u64;
    for (bit, r) in FLAG_SLOTS {
        got_fl |= (get(r) as u64 & 1) << bit;
    }
    let want_fl = num(o[16]) as u64 & FLAGS;
    if got_fl != want_fl {
        errs.push(format!("flags {got_fl:03x} native {want_fl:03x}"));
    }
    if get(regs::MXCSR) != num(o[18]) {
        errs.push(format!("mxcsr {:x} native {}", get(regs::MXCSR), o[18]));
    }
    for (k, from, name, f) in [
        (19, 19, "xmm", regs::xmm as fn(u32) -> relift_ir::Reg),
        (20, 20, "ymmh", regs::ymmh as fn(u32) -> relift_ir::Reg),
    ] {
        let want = if o[k] == "=" {
            list(i[from])
        } else {
            list(o[k])
        };
        for (n, v) in want.into_iter().enumerate() {
            let got = get(f(n as u32));
            if got != v {
                errs.push(format!("{name}{n} {got:x} native {v:x}"));
            }
        }
    }
    let want_mem = if o[21] == "=" { hex(i[21]) } else { hex(o[21]) };
    if mem.bytes != want_mem {
        errs.push("memory differs".to_string());
    }
    let want_next = CODE + u64::from(lifted.len);
    if next != want_next {
        errs.push(format!("next {next:#x}, expected {want_next:#x}"));
    }
    Some(if errs.is_empty() {
        Ok(())
    } else {
        Err(format!("{line}\n  {}", errs.join(", ")))
    })
}

#[test]
fn lifted_64_bit_avx_code_matches_the_native_cpu() {
    let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/kat64-avx");
    let mut failures = Vec::new();
    let mut report = Vec::new();
    let mut whys: std::collections::BTreeMap<String, usize> = Default::default();
    for (class, floor) in FLOORS {
        let text = std::fs::read_to_string(dir.join(format!("{class}.txt"))).expect("vectors");
        let (mut total, mut ran, mut bad) = (0, 0, 0);
        for line in text.lines().filter(|l| !l.starts_with('#')) {
            total += 1;
            match check(line) {
                None => *whys.entry(why(line)).or_default() += 1,
                Some(Ok(())) => ran += 1,
                Some(Err(e)) => {
                    ran += 1;
                    bad += 1;
                    if failures.len() < 40 {
                        failures.push(e);
                    }
                }
            }
        }
        report.push(format!("{class}: {ran} of {total} run, {bad} differ"));
        assert!(ran >= *floor, "{class}: {ran} run, floor {floor}");
    }
    eprintln!("{}", report.join("\n"));
    for (w, n) in &whys {
        eprintln!("{n:6} {w}");
    }
    assert!(
        failures.is_empty(),
        "{}\n{}",
        report.join("\n"),
        failures.join("\n")
    );
}
