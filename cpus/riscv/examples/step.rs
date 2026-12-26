//! Lifts and runs one instruction per input line on the IR interpreter,
//! for checking the templates against a reference model
//! (`tests/qemu/rv.py`).
//!
//! The argument is the profile (`rv64i_m` or `rv32i_m`). Input lines are
//! hex fields separated by spaces: the instruction word, its address, the
//! scratch base, the 32 registers `x0` to `x31`, then the scratch bytes as
//! one hex string. Scratch is read-write; any other access faults.
//!
//! Output lines: `ok NEXT X0..X31 SCRATCH` (hex), `trap CAUSE` for a block
//! that always raises an exception, or `err WHY`.

use std::io::{BufRead, Write};

use relift_cpu_riscv::{Profile, lift};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct Env;

impl Intrinsics for Env {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        match name {
            lift::FENCE_I => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

fn step(profile: Profile, line: &str) -> Result<String, String> {
    let f: Vec<&str> = line.split_whitespace().collect();
    if f.len() != 36 {
        return Err(format!("{} fields", f.len()));
    }
    let hex = |s: &str| u128::from_str_radix(s, 16).map_err(|e| format!("{s}: {e}"));
    let word = hex(f[0])? as u32;
    let pc = hex(f[1])? as u64;
    let base = hex(f[2])? as u64;
    let mut regs: Vec<u128> = f[3..35].iter().map(|s| hex(s)).collect::<Result<_, _>>()?;
    regs[0] = 0;
    let bytes: Vec<u8> = (0..f[35].len() / 2)
        .map(|i| u8::from_str_radix(&f[35][2 * i..2 * i + 2], 16).map_err(|e| e.to_string()))
        .collect::<Result<_, _>>()?;
    let l = lift::lift(profile, pc, word).map_err(|e| e.to_string())?;
    if let Some(c) = l.trap {
        return Ok(format!("trap {c:x}"));
    }
    let mut st = State::new(32);
    st.regs = regs;
    let mut mem = FlatMemory { base, bytes };
    let o = interp::run(&l.block, &mut st, &mut mem, &mut Env).map_err(|e| e.to_string())?;
    let mut out = format!("ok {:x}", o.next);
    for r in &st.regs {
        out.push_str(&format!(" {r:x}"));
    }
    out.push(' ');
    for b in &mem.bytes {
        out.push_str(&format!("{b:02x}"));
    }
    Ok(out)
}

fn main() {
    let arg = std::env::args().nth(1).unwrap_or_default();
    let Some(profile) = Profile::ALL.into_iter().find(|p| p.name() == arg) else {
        eprintln!("usage: step rv64i_m|rv32i_m < cases");
        std::process::exit(2);
    };
    let stdin = std::io::stdin();
    let mut out = std::io::BufWriter::new(std::io::stdout());
    for line in stdin.lock().lines() {
        let line = line.expect("reads stdin");
        let r = step(profile, &line).unwrap_or_else(|e| format!("err {e}"));
        writeln!(out, "{r}").expect("writes stdout");
    }
}
