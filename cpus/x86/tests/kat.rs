//! Checks the lifted IA-32 templates against the known answers of this
//! machine's CPU in `tests/kat/<class>.txt` (made by
//! `relift-cpu-x86-gen kat`): each vector's instruction is lifted, run in
//! the reference interpreter on the vector's registers, flags and memory,
//! and the general-purpose registers, the status flags and DF, the memory
//! and the exception must equal the native run's.
//!
//! An instruction that does not lift is counted, not failed; each class's
//! count of lifted vectors may only rise (`FLOORS`).

use relift_cpu_x86::lift::{FAULT_BASE, lift_bytes};
use relift_cpu_x86::regs;
use relift_ir::Flow;
use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};

/// The intrinsics a trap block calls: only the EIP record.
struct Traps;

impl Intrinsics for Traps {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            relift_cpu_x86::lift::EIP => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

const MEM_BASE: u64 = 0x1000_0000;
const CODE: u32 = 0x2000_0000;

/// The EFLAGS bits compared: CF, PF, AF, ZF, SF, DF and OF.
const FLAGS: u32 = 0xCD5;

/// Each class's lifted-vector count at the last change.
const FLOORS: &[(&str, usize)] = &[
    ("alu", 2848),
    ("shift", 1272),
    ("muldiv", 384),
    ("div", 864),
    ("bit", 520),
    ("mov", 1512),
    ("lock", 536),
    ("bmi", 624),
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

fn word(s: &str) -> u32 {
    u32::from_str_radix(s, 16).expect("hex word")
}

/// The signal a trap code raises on Linux.
fn signal(code: u32) -> u32 {
    match code.checked_sub(FAULT_BASE) {
        Some(0) => 8,
        Some(6) => 4,
        Some(12..=14) => 11,
        _ => 0xFFFF,
    }
}

/// Why the instruction of a vector line does not lift.
fn lift_error(line: &str) -> String {
    let code = hex(line.split(' ').next().unwrap_or(""));
    match lift_bytes(&code, CODE) {
        Ok(_) => String::new(),
        Err(e) => e.to_string(),
    }
}

/// Runs one vector; `None` when the instruction does not lift, else the
/// mismatch.
fn check(line: &str) -> Option<Result<(), String>> {
    let (input, output) = line.split_once(" -> ")?;
    let i: Vec<&str> = input.split(' ').collect();
    let o: Vec<&str> = output.split(' ').collect();
    let code = hex(i[0]);
    let lifted = lift_bytes(&code, CODE).ok()?;
    let file = regs::regs();
    let mut st = State::new(file.len());
    for k in 0..8 {
        st.regs[regs::gpr(k).index()] = u128::from(word(i[1 + k as usize]));
    }
    let fl = word(i[9]);
    for (bit, r) in FLAG_SLOTS {
        st.regs[r.index()] = u128::from((fl >> bit) & 1);
    }
    let mut bytes = hex(i[10]);
    let n = bytes.len();
    bytes.resize(0x1000, 0);
    let mut mem = FlatMemory {
        base: MEM_BASE,
        bytes,
    };
    let want_sig = word(o[9]);
    let out = match run(&lifted.block, &mut st, &mut mem, &mut Traps) {
        Ok(out) => out,
        Err(e) => return Some(Err(format!("{}: {e}", i[0]))),
    };
    let sig = match out.flow {
        Flow::Trap(c) => signal(c),
        _ => 0,
    };
    if sig != want_sig {
        return Some(Err(format!("{line}\n  signal {sig}, native {want_sig}")));
    }
    if sig != 0 {
        return Some(Ok(()));
    }
    let mut errs = Vec::new();
    for k in 0..8u32 {
        let got = st.regs[regs::gpr(k).index()] as u32;
        let want = word(o[k as usize]);
        if got != want {
            errs.push(format!("r{k} {got:08x} native {want:08x}"));
        }
    }
    let mut got_fl = 0u32;
    for (bit, r) in FLAG_SLOTS {
        got_fl |= (st.regs[r.index()] as u32 & 1) << bit;
    }
    let want_fl = word(o[8]) & FLAGS;
    if got_fl != want_fl {
        errs.push(format!("flags {got_fl:03x} native {want_fl:03x}"));
    }
    let want_mem = if o[10] == "=" { hex(i[10]) } else { hex(o[10]) };
    if mem.bytes[..n] != want_mem[..] {
        errs.push("memory differs".to_string());
    }
    let next = u64::from(CODE) + u64::from(lifted.len);
    if out.next != next {
        errs.push(format!("next {:#x}, expected {next:#x}", out.next));
    }
    Some(if errs.is_empty() {
        Ok(())
    } else {
        Err(format!("{line}\n  {}", errs.join(", ")))
    })
}

#[test]
fn lifted_code_matches_the_native_cpu() {
    let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/kat");
    let mut failures = Vec::new();
    let mut report = Vec::new();
    let mut why: std::collections::BTreeMap<String, usize> = Default::default();
    for (class, floor) in FLOORS {
        let text = std::fs::read_to_string(dir.join(format!("{class}.txt"))).expect("vectors");
        let (mut total, mut lifted, mut bad) = (0, 0, 0);
        for line in text.lines().filter(|l| !l.starts_with('#')) {
            total += 1;
            match check(line) {
                None => *why.entry(lift_error(line)).or_default() += 1,
                Some(Ok(())) => lifted += 1,
                Some(Err(e)) => {
                    lifted += 1;
                    bad += 1;
                    if failures.len() < 40 {
                        failures.push(e);
                    }
                }
            }
        }
        report.push(format!("{class}: {lifted} of {total} lift, {bad} differ"));
        assert!(lifted >= *floor, "{class}: {lifted} lifted, floor {floor}");
    }
    eprintln!("{}", report.join("\n"));
    for (w, n) in &why {
        eprintln!("{n:6} {w}");
    }
    assert!(
        failures.is_empty(),
        "{}\n{}",
        report.join("\n"),
        failures.join("\n")
    );
}
