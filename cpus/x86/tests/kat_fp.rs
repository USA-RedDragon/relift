//! Checks the lifted MMX, SSE and x87 templates against the known answers
//! of this machine's CPU in `tests/kat-fp/<class>.txt` (made by
//! `relift-cpu-x86-gen kat-fp`; the line format is in
//! `cpus/x86/gen/src/kat_fp.rs`): each vector's instruction is lifted and run
//! in the reference interpreter, and the general-purpose registers, the
//! status flags, the x87 control, status and abridged tag words, MXCSR, the
//! x87 and XMM registers, the memory and the signal must equal the native
//! run's; for the x87 classes the last-instruction opcode and pointers too.
//!
//! Instructions whose templates call the runtime's floating-point
//! intrinsics are checked through the emitted C (relift's
//! `tests/emit_x86_fp.rs`) and counted here as not interpreted.

use relift_cpu_x86::lift::{FAULT_BASE, TRAP_FP_UNMASKED, lift_bytes};
use relift_cpu_x86::regs;
use relift_ir::Flow;
use relift_ir::interp::{Error, FlatMemory, Intrinsics, State, run};

/// The intrinsics a block calls: only the EIP record.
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
    ("sse-int", 2928),
    ("sse-move", 1016),
    ("mmx", 2072),
    ("sse-state", 48),
    ("sse-fp", 432),
    ("cmpxchg", 48),
    ("x87-arith", 281),
    ("x87-ldst", 1061),
    ("x87-cmp", 24),
    ("x87-trans", 0),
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
fn signal(code: u32) -> u32 {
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
    match lift_bytes(&code, CODE) {
        Ok(_) => "an intrinsic of the runtime".into(),
        Err(e) => e.to_string(),
    }
}

/// Runs one vector; `None` when the instruction does not lift or calls a
/// runtime intrinsic, else the mismatch.
fn check(line: &str, x87: bool) -> Option<Result<(), String>> {
    let (input, output) = line.split_once(" -> ")?;
    let i: Vec<&str> = input.split(' ').collect();
    let o: Vec<&str> = output.split(' ').collect();
    let code = hex(i[0]);
    let lifted = lift_bytes(&code, CODE).ok()?;
    let mut st = State::new(regs::regs().len());
    for k in 0..8 {
        st.regs[regs::gpr(k).index()] = num(i[1 + k as usize]);
    }
    let fl = num(i[9]) as u32;
    for (bit, r) in FLAG_SLOTS {
        st.regs[r.index()] = u128::from((fl >> bit) & 1);
    }
    let fsw = num(i[11]);
    let top = (fsw >> 11) as usize & 7;
    let ftw = num(i[12]);
    let mut tw = 0u128;
    for p in 0..8 {
        if ftw >> p & 1 == 0 {
            tw |= 3 << (2 * p);
        }
    }
    st.regs[regs::FCW.index()] = num(i[10]);
    // FXRSTOR loads the status word with ES and B recomputed from the
    // flags the control word unmasks.
    let pending = fsw & !num(i[10]) & 0x3F != 0;
    let fsw = if pending { fsw | 0x8080 } else { fsw & !0x8080 };
    st.regs[regs::FSW.index()] = fsw;
    st.regs[regs::FTW.index()] = tw;
    st.regs[regs::MXCSR.index()] = num(i[13]);
    for (k, v) in list(i[14]).into_iter().enumerate() {
        st.regs[regs::st(((top + k) & 7) as u32).index()] = v;
    }
    for (k, v) in list(i[15]).into_iter().enumerate() {
        st.regs[regs::xmm(k as u32).index()] = v;
    }
    st.regs[regs::seg(1).index()] = 0x23;
    let mut bytes = hex(i[16]);
    let n = bytes.len();
    bytes.resize(0x1000, 0);
    let mut mem = FlatMemory {
        base: MEM_BASE,
        bytes,
    };
    let want_sig = num(o[9]) as u32;
    let out = match run(&lifted.block, &mut st, &mut mem, &mut Traps) {
        Ok(out) => out,
        Err(Error::UnknownIntrinsic(_)) => return None,
        Err(e) => return Some(Err(format!("{}: {e}", i[0]))),
    };
    let sig = match out.flow {
        Flow::Trap(TRAP_FP_UNMASKED) => return None,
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
    let get = |r: relift_ir::Reg| st.regs[r.index()];
    for k in 0..8u32 {
        let got = get(regs::gpr(k));
        if got != num(o[k as usize]) {
            errs.push(format!("r{k} {got:x} native {}", o[k as usize]));
        }
    }
    let mut got_fl = 0u32;
    for (bit, r) in FLAG_SLOTS {
        got_fl |= (get(r) as u32 & 1) << bit;
    }
    let want_fl = num(o[8]) as u32 & FLAGS;
    if got_fl != want_fl {
        errs.push(format!("flags {got_fl:03x} native {want_fl:03x}"));
    }
    let gsw = get(regs::FSW);
    let gtop = (gsw >> 11) as usize & 7;
    let gtw = get(regs::FTW);
    let mut abr = 0u128;
    for p in 0..8 {
        if gtw >> (2 * p) & 3 != 3 {
            abr |= 1 << p;
        }
    }
    let mut cmp = |what: &str, got: u128, want: u128| {
        if got != want {
            errs.push(format!("{what} {got:x} native {want:x}"));
        }
    };
    cmp("fcw", get(regs::FCW), num(o[10]));
    cmp("fsw", gsw, num(o[11]));
    cmp("ftw", abr, num(o[12]));
    cmp("mxcsr", get(regs::MXCSR), num(o[13]));
    if x87 {
        cmp("fop", get(regs::FOP), num(o[14]));
        cmp(
            "fip",
            get(regs::FIP).wrapping_sub(u128::from(CODE)) & 0xFFFF_FFFF,
            num(o[15]),
        );
        cmp("fdp", get(regs::FDP), num(o[16]));
    }
    let o17 = if o[17] == "=" {
        list(i[14])
    } else {
        list(o[17])
    };
    let o18 = if o[18] == "=" {
        list(i[15])
    } else {
        list(o[18])
    };
    for (k, v) in o17.into_iter().enumerate() {
        cmp(&format!("st{k}"), get(regs::st(((gtop + k) & 7) as u32)), v);
    }
    for (k, v) in o18.into_iter().enumerate() {
        cmp(&format!("xmm{k}"), get(regs::xmm(k as u32)), v);
    }
    let want_mem = if o[19] == "=" { hex(i[16]) } else { hex(o[19]) };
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
fn lifted_simd_and_fp_code_matches_the_native_cpu() {
    let dir = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/kat-fp");
    let mut failures = Vec::new();
    let mut report = Vec::new();
    let mut whys: std::collections::BTreeMap<String, usize> = Default::default();
    for (class, floor) in FLOORS {
        let text = std::fs::read_to_string(dir.join(format!("{class}.txt"))).expect("vectors");
        let (mut total, mut ran, mut bad) = (0, 0, 0);
        for line in text.lines().filter(|l| !l.starts_with('#')) {
            total += 1;
            match check(line, class.starts_with("x87")) {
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
