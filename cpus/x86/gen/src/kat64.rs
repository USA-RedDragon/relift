//! Known-answer vectors for the 64-bit mode templates, taken from this
//! machine's CPU as `kat` does for 32-bit code: every form of a class runs
//! natively in 64-bit mode (`kat/runner64.c`, an x86-64 Linux program) on
//! random registers, flags and memory, and the state after it is written
//! to `cpus/x86/tests/kat64/<class>.txt`, which `cpus/x86/tests/kat64.rs`
//! and `relift/tests/emit_x64.rs` check the lifted code against.
//!
//! A line is `code regs flags mem -> regs flags signal mem`: the
//! instruction bytes, the sixteen general-purpose registers, RFLAGS and the
//! first [`MEM`] bytes of the data page at [`MEM_BASE`], all hexadecimal.
//!
//! Each form of the 32-bit classes is taken with no REX prefix, with
//! REX.W, with REX.W R B (R9 to R15 and 64-bit operands), with REX.R B
//! (32-bit writes zero-extend) and with an empty REX (SPL to DIL for byte
//! operands). A memory operand is RIP-relative, `[r12 + r9 * 2]` (REX.X
//! and REX.B, with R12 and R9 set so it is the operand) or `[disp32]`
//! through a SIB byte.

use std::fmt::Write as _;
use std::io::Write as _;
use std::process::Stdio;

/// The data page the instructions address.
pub const MEM_BASE: u64 = 0x1000_0000;
/// The page the runner copies the instruction to.
pub const CODE: u64 = 0x2000_0000;
/// The bytes of it given and compared.
pub const MEM: usize = 32;
/// The runner's record size for memory.
const RUNNER_MEM: usize = 256;
/// RSP on entry: inside the data page, so pushes and pops are compared.
const RSP: u64 = MEM_BASE + 0x1C;
/// The address memory operands use.
const OPERAND: u64 = MEM_BASE + 0x8;
/// The RFLAGS bits given: CF, PF, AF, ZF, SF and OF.
const FLAGS_IN: u64 = 0x8D5;
/// Vectors per form.
const PER_FORM: usize = 3;

/// A small deterministic generator (xorshift64*).
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 >> 12;
        self.0 ^= self.0 << 25;
        self.0 ^= self.0 >> 27;
        self.0.wrapping_mul(0x2545_F491_4F6C_DD1D)
    }

    /// A register value biased toward the edges that flags depend on, in
    /// both halves.
    fn value(&mut self) -> u64 {
        match self.next() % 12 {
            0 => 0,
            1 => u64::MAX,
            2 => 1 << 63,
            3 => u64::MAX >> 1,
            4 => 0xFFFF_FFFF,
            5 => 0x8000_0000,
            6 => 0x7FFF_FFFF,
            7 => self.next() & 0xFF,
            8 => self.next() & 0x3F,
            9 => self.next() >> 32,
            _ => self.next(),
        }
    }
}

/// How a form addresses memory.
#[derive(Clone, Copy, PartialEq, Eq)]
enum Mem {
    /// No memory operand, or one through the given registers.
    None,
    /// A RIP-relative operand: the four displacement bytes start here.
    Rip(usize),
    /// `[r12 + r9 * 2]`: R12 and R9 are set to address the operand.
    Index,
}

/// One instruction form: its bytes, with `imm` immediate bytes to draw at
/// random after them.
pub struct Form {
    bytes: Vec<u8>,
    imm: usize,
    mem: Mem,
}

fn form(bytes: &[u8], imm: usize) -> Form {
    Form {
        bytes: bytes.to_vec(),
        imm,
        mem: Mem::None,
    }
}

/// The 64-bit forms of a ModR/M opcode `op` (with legacy prefixes `pre`)
/// with reg field `reg`; `imm` is the immediate length (`imm_w` with
/// REX.W).
fn rm(pre: &[u8], op: &[u8], reg: u8, imm: usize, out: &mut Vec<Form>) {
    let with = |rex: Option<u8>, tail: &[u8]| {
        let mut b = pre.to_vec();
        b.extend(rex);
        b.extend_from_slice(op);
        b.extend_from_slice(tail);
        b
    };
    for (rex, m) in [
        (None, 1u8),
        (Some(0x48), 6),
        (Some(0x4D), 1),
        (Some(0x45), 6),
        (Some(0x40), 6),
    ] {
        out.push(form(&with(rex, &[0xC0 | (reg << 3) | m]), imm));
    }
    for rex in [None, Some(0x48)] {
        let b = with(rex, &[(reg << 3) | 5, 0, 0, 0, 0]);
        let at = b.len() - 4;
        out.push(Form {
            bytes: b,
            imm,
            mem: Mem::Rip(at),
        });
    }
    out.push(Form {
        bytes: with(Some(0x4B), &[0x44 | (reg << 3), 0x4C, 0x00]),
        imm,
        mem: Mem::Index,
    });
    let mut b = with(Some(0x4C), &[(reg << 3) | 4, 0x25]);
    b.extend_from_slice(&(OPERAND as u32).to_le_bytes());
    out.push(form(&b, imm));
}

/// The forms of class `class`.
pub fn forms(class: &str) -> Option<Vec<Form>> {
    let mut f = Vec::new();
    match class {
        "alu" => {
            for op in 0..8u8 {
                let base = op * 8;
                rm(&[], &[base + 1], 2, 0, &mut f);
                rm(&[], &[base + 3], 3, 0, &mut f);
                rm(&[0x66], &[base + 1], 2, 0, &mut f);
                f.push(form(&[base + 5], 4));
                f.push(form(&[0x48, base + 5], 4));
                f.push(form(&[0x66, base + 5], 2));
                rm(&[], &[0x81], op, 4, &mut f);
                rm(&[], &[0x83], op, 1, &mut f);
                rm(&[], &[base], 7, 0, &mut f);
                rm(&[], &[base + 2], 4, 0, &mut f);
                f.push(form(&[base + 4], 1));
                rm(&[], &[0x80], op, 1, &mut f);
            }
            for reg in 0..4u8 {
                rm(&[], &[0xF7], reg, if reg < 2 { 4 } else { 0 }, &mut f);
                rm(&[], &[0xF6], reg, if reg < 2 { 1 } else { 0 }, &mut f);
                rm(&[], &[0xFF], reg & 1, 0, &mut f);
                rm(&[], &[0xFE], reg & 1, 0, &mut f);
            }
            rm(&[], &[0x85], 1, 0, &mut f);
            rm(&[], &[0x84], 5, 0, &mut f);
            f.push(form(&[0x48, 0xA9], 4));
            f.push(form(&[0xA8], 1));
            rm(&[], &[0x63], 2, 0, &mut f);
        }
        "shift" => {
            for reg in 0..8u8 {
                if reg == 6 {
                    continue;
                }
                for (op, imm) in [(0xC1, 1), (0xD1, 0), (0xD3, 0), (0xC0, 1)] {
                    rm(&[], &[op], reg, imm, &mut f);
                }
                rm(&[0x66], &[0xC1], reg, 1, &mut f);
            }
            for op in [0xA4u8, 0xAC] {
                rm(&[], &[0x0F, op], 2, 1, &mut f);
            }
            for op in [0xA5u8, 0xAD] {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
            }
        }
        "muldiv" => {
            for reg in 4..8u8 {
                rm(&[], &[0xF7], reg, 0, &mut f);
                rm(&[], &[0xF6], reg, 0, &mut f);
            }
            rm(&[], &[0x0F, 0xAF], 2, 0, &mut f);
            rm(&[], &[0x69], 3, 4, &mut f);
            rm(&[], &[0x6B], 3, 1, &mut f);
        }
        "div" => {
            for reg in 6..8u8 {
                for _ in 0..4 {
                    rm(&[], &[0xF7], reg, 0, &mut f);
                    rm(&[], &[0xF6], reg, 0, &mut f);
                }
            }
        }
        "bit" => {
            for op in [0xA3u8, 0xAB, 0xB3, 0xBB, 0xBC, 0xBD] {
                rm(&[], &[0x0F, op], 2, 0, &mut f);
            }
            for reg in 4..8u8 {
                rm(&[], &[0x0F, 0xBA], reg, 1, &mut f);
            }
            for r in 0..8u8 {
                f.push(form(&[0x0F, 0xC8 + r], 0));
                f.push(form(&[0x49, 0x0F, 0xC8 + r], 0));
            }
            for op in [0xB8u8, 0xBC, 0xBD] {
                rm(&[0xF3], &[0x0F, op], 2, 0, &mut f);
            }
        }
        "mov" => {
            for op in [0x88u8, 0x89, 0x8A, 0x8B, 0x8D] {
                rm(&[], &[op], 3, 0, &mut f);
            }
            rm(&[0x66], &[0x89], 3, 0, &mut f);
            for r in 0..8u8 {
                f.push(form(&[0xB8 + r], 4));
                f.push(form(&[0x48, 0xB8 + r], 8));
                f.push(form(&[0x41, 0xB8 + r], 4));
                f.push(form(&[0xB0 + r], 1));
                f.push(form(&[0x40, 0xB0 + r], 1));
                f.push(form(&[0x41, 0xB0 + r], 1));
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
                f.push(form(&[0x48, op], 0));
            }
            for r in 0..8u8 {
                if r != 4 {
                    f.push(form(&[0x50 + r], 0));
                    f.push(form(&[0x58 + r], 0));
                }
                f.push(form(&[0x41, 0x50 + r], 0));
                f.push(form(&[0x41, 0x58 + r], 0));
                f.push(form(&[0x66, 0x50 + r], 0));
                f.push(form(&[0x48, 0x90 + r], 0));
                f.push(form(&[0x49, 0x90 + r], 0));
            }
            f.push(form(&[0x68], 4));
            f.push(form(&[0x6A], 1));
            rm(&[], &[0xFF], 6, 0, &mut f);
            rm(&[], &[0x8F], 0, 0, &mut f);
        }
        _ => return None,
    }
    Some(f)
}

/// The classes.
pub const CLASSES: &[&str] = &["alu", "shift", "muldiv", "div", "bit", "mov"];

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
    let mut rng = Rng(0x6A09_E667_F3BC_C908
        ^ class
            .bytes()
            .fold(0u64, |a, b| a.rotate_left(5) ^ u64::from(b)));
    let mut recs = Vec::new();
    let mut input = Vec::new();
    for fm in &forms {
        for _ in 0..PER_FORM {
            let mut code = fm.bytes.clone();
            for _ in 0..fm.imm {
                code.push(rng.next() as u8);
            }
            if let Mem::Rip(at) = fm.mem {
                let next = CODE + code.len() as u64;
                let d = OPERAND.wrapping_sub(next) as u32;
                code[at..at + 4].copy_from_slice(&d.to_le_bytes());
            }
            if let Some(len) = len_of(&code)
                && len != code.len()
            {
                return Err(format!("{code:02x?}: the lifter says {len} bytes"));
            }
            let mut regs = [0u64; 16];
            for r in &mut regs {
                *r = rng.value();
            }
            regs[4] = RSP;
            if fm.mem == Mem::Index {
                regs[12] = MEM_BASE;
                regs[9] = 4;
            }
            if class == "bit" {
                regs[2] &= 0x7F;
                regs[10] &= 0x7F;
            }
            if class == "div" {
                // A dividend whose quotient fits more often than not:
                // RDX (EDX, DX, AH) holds the sign or zero extension.
                let neg = rng.next() & 1 == 1;
                regs[0] = rng.next() >> (rng.next() % 64);
                regs[2] = if neg { u64::MAX } else { 0 };
                if neg {
                    regs[0] |= 0x8000_0000_8000_8080;
                }
                regs[1] |= 1;
                regs[6] |= 1;
                regs[14] |= 1;
                regs[9] |= 1;
            }
            let flags = (rng.next() & FLAGS_IN) | 0x202;
            let mut mem = [0u8; MEM];
            for b in &mut mem {
                *b = rng.next() as u8;
            }
            let mut c16 = [0u8; 16];
            c16[..code.len()].copy_from_slice(&code);
            input.extend_from_slice(&c16);
            input.extend_from_slice(&(code.len() as u64).to_le_bytes());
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
    let rec = 8 * 18 + RUNNER_MEM;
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
        "# {class}: {} vectors from {cpu} (relift-cpu-x86-gen kat64)\n",
        recs.len()
    );
    for (i, (code, regs, flags, mem)) in recs.iter().enumerate() {
        let o = &out.stdout[i * rec..(i + 1) * rec];
        let w = |k: usize| {
            let mut b = [0u8; 8];
            b.copy_from_slice(&o[8 * k..8 * k + 8]);
            u64::from_le_bytes(b)
        };
        let m0 = 8 * 18;
        if o[m0 + MEM..].iter().any(|b| *b != 0) {
            return Err(format!("{code:02x?} wrote past the compared memory"));
        }
        let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
        let _ = write!(text, "{} ", hex(code));
        for r in regs {
            let _ = write!(text, "{r:016x} ");
        }
        let _ = write!(text, "{flags:08x} {} ->", hex(mem));
        for k in 0..16 {
            let _ = write!(text, " {:016x}", w(k));
        }
        let after = &o[m0..m0 + MEM];
        let m = if after == &mem[..] {
            "=".to_string()
        } else {
            hex(after)
        };
        let _ = writeln!(text, " {:08x} {} {m}", w(16), w(17));
    }
    Ok(text)
}
