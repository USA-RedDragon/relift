//! Known-answer vectors for the IA-32 templates, taken from this machine's
//! CPU: every form of a class runs natively (`kat/runner.c`, an i386 Linux
//! program) on random registers, flags and memory, and the state after it
//! is written to `cpus/x86/tests/kat/<class>.txt`, which
//! `cpus/x86/tests/kat.rs` checks the lifted code against.
//!
//! A line is `code regs flags mem -> regs flags signal mem`: the
//! instruction bytes, the eight general-purpose registers, EFLAGS and the
//! first [`MEM`] bytes of the data page at [`MEM_BASE`], all hexadecimal.

use std::fmt::Write as _;
use std::io::Write as _;
use std::process::Stdio;

/// The data page the instructions address.
pub const MEM_BASE: u32 = 0x1000_0000;
/// The bytes of it given and compared.
pub const MEM: usize = 32;
/// The runner's record size for memory.
const RUNNER_MEM: usize = 256;
/// ESP on entry: inside the data page, so pushes and pops are compared.
const ESP: u32 = MEM_BASE + 0x1C;
/// The address memory operands use (`[disp32]`).
const OPERAND: u32 = MEM_BASE + 0x8;
/// The EFLAGS bits given: CF, PF, AF, ZF, SF and OF.
const FLAGS_IN: u32 = 0x8D5;
/// Vectors per form.
const PER_FORM: usize = 8;

/// A small deterministic generator (xorshift64*).
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }

    fn u32(&mut self) -> u32 {
        (self.next() >> 32) as u32
    }

    /// A register value biased toward the edges that flags depend on.
    fn value(&mut self) -> u32 {
        match self.next() % 8 {
            0 => 0,
            1 => 0xFFFF_FFFF,
            2 => 0x8000_0000,
            3 => 0x7FFF_FFFF,
            4 => self.u32() & 0xFF,
            5 => self.u32() & 0x1F,
            _ => self.u32(),
        }
    }
}

/// One instruction form: its bytes, with `imm` immediate bytes to draw at
/// random after them.
pub struct Form {
    bytes: Vec<u8>,
    imm: usize,
}

fn form(bytes: &[u8], imm: usize) -> Form {
    Form {
        bytes: bytes.to_vec(),
        imm,
    }
}

/// The ModR/M forms of an opcode: register to register, and memory at
/// [`OPERAND`].
fn rm(pre: &[u8], op: &[u8], reg: u8, imm: usize, out: &mut Vec<Form>) {
    for (r, m) in [(reg, 1u8), (reg, 6)] {
        let mut b = pre.to_vec();
        b.extend_from_slice(op);
        b.push(0xC0 | (r << 3) | m);
        out.push(form(&b, imm));
    }
    let mut b = pre.to_vec();
    b.extend_from_slice(op);
    b.push((reg << 3) | 5);
    b.extend_from_slice(&OPERAND.to_le_bytes());
    out.push(form(&b, imm));
}

/// The memory form (at [`OPERAND`]) of an opcode.
fn mem(pre: &[u8], op: &[u8], reg: u8, imm: usize, out: &mut Vec<Form>) {
    let mut b = pre.to_vec();
    b.extend_from_slice(op);
    b.push((reg << 3) | 5);
    b.extend_from_slice(&OPERAND.to_le_bytes());
    out.push(form(&b, imm));
}

/// A three-byte VEX prefix of IA-32 code (VEX.R, X and B clear) for map
/// `map`, VEX.W `w`, the register `v` in VEX.vvvv and mandatory prefix
/// `pp`, with VEX.L clear.
fn vex(map: u8, w: bool, v: u8, pp: u8) -> [u8; 2] {
    [0xE0 | map, (u8::from(w) << 7) | ((!v & 15) << 3) | pp]
}

/// The VEX general-purpose forms of opcode `op` in map `map`: W0 and W1
/// (W1 is ignored outside 64-bit mode), vvvv naming EBX.
fn vex_rm(map: u8, pp: u8, op: u8, reg: u8, imm: usize, out: &mut Vec<Form>) {
    for w in [false, true] {
        let p = vex(map, w, 3, pp);
        rm(&[0xC4, p[0], p[1]], &[op], reg, imm, out);
    }
}

/// The forms of class `class`.
pub fn forms(class: &str) -> Option<Vec<Form>> {
    let mut f = Vec::new();
    match class {
        "alu" => {
            for op in 0..8u8 {
                let base = op * 8;
                for pre in [&[][..], &[0x66][..]] {
                    rm(pre, &[base + 1], 2, 0, &mut f);
                    rm(pre, &[base + 3], 3, 0, &mut f);
                    f.push(form(
                        &[pre, &[base + 5]].concat(),
                        if pre.is_empty() { 4 } else { 2 },
                    ));
                    rm(pre, &[0x81], op, if pre.is_empty() { 4 } else { 2 }, &mut f);
                    rm(pre, &[0x83], op, 1, &mut f);
                }
                rm(&[], &[base], 7, 0, &mut f);
                rm(&[], &[base + 2], 4, 0, &mut f);
                f.push(form(&[base + 4], 1));
                rm(&[], &[0x80], op, 1, &mut f);
            }
            for r in 0..8u8 {
                f.push(form(&[0x40 + r], 0));
                f.push(form(&[0x48 + r], 0));
            }
            for reg in 0..4u8 {
                rm(&[], &[0xF7], reg, if reg < 2 { 4 } else { 0 }, &mut f);
                rm(&[], &[0xF6], reg, if reg < 2 { 1 } else { 0 }, &mut f);
                rm(&[], &[0xFF], reg & 1, 0, &mut f);
                rm(&[], &[0xFE], reg & 1, 0, &mut f);
            }
            rm(&[], &[0x85], 1, 0, &mut f);
            rm(&[], &[0x84], 5, 0, &mut f);
            f.push(form(&[0xA9], 4));
            f.push(form(&[0xA8], 1));
        }
        "shift" => {
            for reg in 0..8u8 {
                if reg == 6 {
                    continue;
                }
                for (op, imm) in [(0xC1, 1), (0xD1, 0), (0xD3, 0), (0xC0, 1), (0xD3, 0)] {
                    rm(&[], &[op], reg, imm, &mut f);
                }
                rm(&[0x66], &[0xC1], reg, 1, &mut f);
                rm(&[0x66], &[0xD3], reg, 0, &mut f);
            }
            for op in [0xA4u8, 0xAC] {
                rm(&[], &[0x0F, op], 2, 1, &mut f);
                rm(&[0x66], &[0x0F, op], 2, 1, &mut f);
            }
            for op in [0xA5u8, 0xAD] {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
            }
        }
        "muldiv" => {
            for reg in 4..8u8 {
                rm(&[], &[0xF7], reg, 0, &mut f);
                rm(&[], &[0xF6], reg, 0, &mut f);
                rm(&[0x66], &[0xF7], reg, 0, &mut f);
            }
            rm(&[], &[0x0F, 0xAF], 2, 0, &mut f);
            rm(&[], &[0x69], 3, 4, &mut f);
            rm(&[], &[0x6B], 3, 1, &mut f);
            rm(&[0x66], &[0x0F, 0xAF], 2, 0, &mut f);
        }
        "div" => {
            for reg in 6..8u8 {
                for _ in 0..6 {
                    rm(&[], &[0xF7], reg, 0, &mut f);
                    rm(&[], &[0xF6], reg, 0, &mut f);
                    rm(&[0x66], &[0xF7], reg, 0, &mut f);
                }
            }
        }
        "bit" => {
            for op in [0xA3u8, 0xAB, 0xB3, 0xBB, 0xBC, 0xBD] {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
                rm(&[0x66], &[0x0F, op], 2, 0, &mut f);
            }
            for reg in 4..8u8 {
                rm(&[], &[0x0F, 0xBA], reg, 1, &mut f);
            }
            for r in 0..8u8 {
                f.push(form(&[0x0F, 0xC8 + r], 0));
            }
            for op in [0xB8u8, 0xBC, 0xBD] {
                rm(&[0xF3], &[0x0F, op], 2, 0, &mut f);
            }
            for pre in [&[0xF2][..], &[0x66, 0xF2]] {
                for op in [0xF0u8, 0xF1] {
                    rm(pre, &[0x0F, 0x38, op], 2, 0, &mut f);
                }
            }
        }
        "mov" => {
            for op in [0x88u8, 0x89, 0x8A, 0x8B, 0x8D] {
                rm(&[], &[op], 3, 0, &mut f);
            }
            rm(&[0x66], &[0x89], 3, 0, &mut f);
            for r in 0..8u8 {
                f.push(form(&[0xB8 + r], 4));
                f.push(form(&[0xB0 + r], 1));
            }
            rm(&[], &[0xC7], 0, 4, &mut f);
            rm(&[], &[0xC6], 0, 1, &mut f);
            for op in [0xB6u8, 0xB7, 0xBE, 0xBF] {
                rm(&[], &[0x0F, op], 1, 0, &mut f);
            }
            for cc in 0..16u8 {
                rm(&[], &[0x0F, 0x40 + cc], 1, 0, &mut f);
                rm(&[], &[0x0F, 0x90 + cc], 0, 0, &mut f);
            }
            for op in [0x86u8, 0x87] {
                rm(&[], &[op], 2, 0, &mut f);
            }
            for op in [0xC0u8, 0xC1, 0xB0, 0xB1] {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
            }
            for op in [0x98u8, 0x99, 0x9E, 0x9F, 0xF5, 0xF8, 0xF9] {
                f.push(form(&[op], 0));
            }
            for r in 0..8u8 {
                if r != 4 {
                    f.push(form(&[0x50 + r], 0));
                    f.push(form(&[0x58 + r], 0));
                }
            }
            f.push(form(&[0x68], 4));
            f.push(form(&[0x6A], 1));
        }
        "lock" => {
            const L: u8 = 0xF0;
            for op in 0..7u8 {
                mem(&[L], &[op * 8 + 1], 2, 0, &mut f);
                mem(&[L], &[op * 8], 3, 0, &mut f);
                mem(&[L, 0x66], &[op * 8 + 1], 1, 0, &mut f);
                mem(&[L], &[0x81], op, 4, &mut f);
                mem(&[L], &[0x83], op, 1, &mut f);
                mem(&[L], &[0x80], op, 1, &mut f);
            }
            for reg in 0..2u8 {
                mem(&[L], &[0xFF], reg, 0, &mut f);
                mem(&[L], &[0xFE], reg, 0, &mut f);
            }
            for reg in 2..4u8 {
                mem(&[L], &[0xF7], reg, 0, &mut f);
                mem(&[L], &[0xF6], reg, 0, &mut f);
            }
            for op in [0xC0u8, 0xC1, 0xB0, 0xB1, 0xAB, 0xB3, 0xBB] {
                mem(&[L], &[0x0F, op], 2, 0, &mut f);
            }
            for reg in 5..8u8 {
                mem(&[L], &[0x0F, 0xBA], reg, 1, &mut f);
            }
            mem(&[L], &[0x0F, 0xC7], 1, 0, &mut f);
            for op in [0x86u8, 0x87] {
                mem(&[], &[op], 2, 0, &mut f);
                mem(&[L], &[op], 3, 0, &mut f);
            }
            rm(&[L], &[0x01], 2, 0, &mut f);
        }
        "bmi" => {
            vex_rm(2, 0, 0xF2, 2, 0, &mut f);
            for digit in 1..4u8 {
                for w in [false, true] {
                    let p = vex(2, w, 2, 0);
                    rm(&[0xC4, p[0], p[1]], &[0xF3], digit, 0, &mut f);
                }
            }
            for pp in [0u8, 2, 3] {
                vex_rm(2, pp, 0xF5, 2, 0, &mut f);
            }
            vex_rm(2, 3, 0xF6, 2, 0, &mut f);
            for pp in 0..4u8 {
                vex_rm(2, pp, 0xF7, 2, 0, &mut f);
            }
            vex_rm(3, 3, 0xF0, 2, 1, &mut f);
        }
        _ => return None,
    }
    Some(f)
}

/// The classes.
pub const CLASSES: &[&str] = &["alu", "shift", "muldiv", "div", "bit", "mov", "lock", "bmi"];

/// Runs class `class` through `runner` and gives the vector file.
///
/// # Errors
///
/// The runner fails or answers short, or the class is unknown.
pub fn run(
    runner: &str,
    class: &str,
    len_of: &dyn Fn(&[u8]) -> Option<usize>,
) -> Result<String, String> {
    let forms = forms(class).ok_or_else(|| format!("no class {class}"))?;
    let mut rng = Rng(0x9E37_79B9_7F4A_7C15
        ^ class
            .bytes()
            .fold(0u64, |a, b| a.rotate_left(5) ^ u64::from(b)));
    let mut recs = Vec::new();
    let mut input = Vec::new();
    for fm in &forms {
        for _ in 0..PER_FORM {
            let mut code = fm.bytes.clone();
            for _ in 0..fm.imm {
                code.push(rng.u32() as u8);
            }
            if let Some(len) = len_of(&code)
                && len != code.len()
            {
                return Err(format!("{code:02x?}: the lifter says {len} bytes"));
            }
            let mut regs = [0u32; 8];
            for r in &mut regs {
                *r = rng.value();
            }
            regs[4] = ESP;
            if class == "bit" || class == "lock" {
                regs[2] &= 0x7F;
            }
            if class == "bmi" && rng.u32() & 1 == 0 {
                // EBX in VEX.vvvv as BEXTR's start and length, BZHI's
                // index and SARX's count: mostly within the operand.
                regs[3] = if rng.u32().is_multiple_of(4) {
                    0x2000
                } else {
                    (rng.u32() % 36) | ((rng.u32() % 36) << 8)
                };
            }
            if class == "div" {
                // A dividend whose quotient fits: EDX (AH, DX) holds the
                // sign or zero extension of a small value.
                regs[0] = rng.u32() >> (rng.u32() % 32);
                regs[2] = if rng.u32() & 1 == 0 { 0 } else { u32::MAX };
                regs[1] |= 1;
                regs[6] |= 1;
                if regs[2] == u32::MAX {
                    regs[0] |= 0x8000_0000;
                }
            }
            let flags = (rng.u32() & FLAGS_IN) | 0x202;
            let mut mem = [0u8; MEM];
            for b in &mut mem {
                *b = rng.u32() as u8;
            }
            let mut c16 = [0u8; 16];
            c16[..code.len()].copy_from_slice(&code);
            input.extend_from_slice(&c16);
            input.extend_from_slice(&(code.len() as u32).to_le_bytes());
            for r in regs {
                input.extend_from_slice(&r.to_le_bytes());
            }
            input.extend_from_slice(&flags.to_le_bytes());
            input.extend_from_slice(&mem);
            input.extend_from_slice(&[0u8; RUNNER_MEM - MEM]);
            recs.push((code, regs, flags, mem));
        }
    }
    let mut child = relift_proc::command(runner)
        .stdin(Stdio::piped())
        .stdout(Stdio::piped())
        .spawn()
        .map_err(|e| format!("{runner}: {e}"))?;
    let mut stdin = child.stdin.take().ok_or("no stdin")?;
    let writer = std::thread::spawn(move || stdin.write_all(&input));
    let out = child.wait_with_output().map_err(|e| e.to_string())?;
    let _ = writer.join();
    let rec = 40 + RUNNER_MEM;
    if out.stdout.len() != recs.len() * rec {
        let n = out.stdout.len() / rec;
        let at = recs
            .get(n)
            .map(|r| format!("{:02x?}", r.0))
            .unwrap_or_default();
        return Err(format!(
            "{n} answers for {} records ({}); the runner stopped at {at}",
            recs.len(),
            out.status
        ));
    }
    let cpu = std::fs::read_to_string("/proc/cpuinfo")
        .ok()
        .and_then(|t| {
            t.lines()
                .find(|l| l.starts_with("model name"))
                .and_then(|l| l.split_once(':'))
                .map(|(_, v)| v.trim().to_string())
        })
        .unwrap_or_else(|| "an unknown CPU".into());
    let mut text = format!(
        "# {class}: {} vectors from {cpu} (relift-cpu-x86-gen kat)\n",
        recs.len()
    );
    for (i, (code, regs, flags, mem)) in recs.iter().enumerate() {
        let o = &out.stdout[i * rec..(i + 1) * rec];
        let w = |k: usize| u32::from_le_bytes([o[4 * k], o[4 * k + 1], o[4 * k + 2], o[4 * k + 3]]);
        if o[40 + MEM..].iter().any(|b| *b != 0) {
            return Err(format!("{code:02x?} wrote past the compared memory"));
        }
        let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
        let _ = write!(text, "{} ", hex(code));
        for r in regs {
            let _ = write!(text, "{r:08x} ");
        }
        let _ = write!(text, "{flags:08x} {} ->", hex(mem));
        for k in 0..8 {
            let _ = write!(text, " {:08x}", w(k));
        }
        let after = &o[40..40 + MEM];
        let m = if after == &mem[..] {
            "=".to_string()
        } else {
            hex(after)
        };
        let _ = writeln!(text, " {:08x} {} {m}", w(8), w(9));
    }
    Ok(text)
}
