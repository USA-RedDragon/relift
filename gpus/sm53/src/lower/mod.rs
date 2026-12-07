//! Lowering Maxwell instructions onto the instructions of
//! `relift-gpu-nv`'s translator.
//!
//! Every Maxwell form has a row in [`table`]: lowered to exactly one SM86
//! form, a pseudo-instruction the translator handles from its decoded
//! operands, both by case, or a stop. [`lower`] does it for one
//! instruction and [`program`] for a whole program, after the control-flow
//! pass ([`flow`]) has resolved the reconvergence stack. A form is lowered
//! only with evidence that the two behave the same in every case (rounding
//! and denormal modes, saturation, flags, edge values); otherwise it is a
//! pseudo-instruction or a stop. `LOWERING.md` is the table as text.
//!
//! Instruction `k` of the Maxwell code (scheduling words skipped) becomes
//! instruction `k`, so branch targets keep their instruction.

mod build;
pub mod flow;
pub mod table;

pub use build::Lowered;
pub use flow::BANK_WINDOW;

use crate::bundle::slots;
use crate::form::{Op, Src};
use crate::inst::Inst;
use crate::program::{CODE_HEADER_LEN, CODE_MAGIC, Program};
use relift_gpu_nv::Inst as Inst86;
use relift_gpu_nv::program::{Program as Program86, Sph as Sph86};
use table::Row;

/// What `i` becomes on its own: the stop of its table row, or its
/// lowering. The push and pop forms stop here; they lower only in a
/// program (see [`program`]).
pub fn lower(i: &Inst) -> Lowered {
    lower_in(i, None)
}

/// What `i` becomes in a program whose control-flow pass found `f`.
pub fn lower_with(i: &Inst, f: &flow::Flow) -> Lowered {
    lower_in(i, Some(f))
}

fn lower_in(i: &Inst, f: Option<&flow::Flow>) -> Lowered {
    if let Row::Stop { reason } = table::row(i.op(), i.enc.src) {
        return Lowered::Stop(reason);
    }
    build::lower(i, f).unwrap_or(Lowered::Stop("no lowering for a checked row"))
}

/// A form a program uses that does not lower: where, which and why.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Stop {
    /// Code offset of the first instruction of the form.
    pub at: u64,
    pub op: Op,
    pub src: Src,
    pub reason: &'static str,
}

/// The SM86 header of a Maxwell SPH: its 20 words, version 4, the rest
/// zero. The two headers share the layout of those words (Ryujinx's
/// `ShaderHeader` and Mesa NAK's `sph.rs`, both MIT). A header SM86 would
/// read as a task program's has no SM86 counterpart.
fn sph86(p: &Program) -> Result<Option<Sph86>, &'static str> {
    let Some(s) = &p.sph else {
        return Ok(None);
    };
    let mut words = [0u32; 32];
    words[..20].copy_from_slice(&s.words);
    words[0] = (words[0] & !(0x1f << 5)) | (4 << 5);
    let sph = Sph86 { words };
    if sph.isbe_program() {
        return Err("an SPH SM86 reads as a task or mesh program");
    }
    Ok(Some(sph))
}

/// The program `p` lowered: one instruction or pseudo-instruction per
/// Maxwell instruction control reaches, a `NOP` for each it does not.
///
/// # Errors
///
/// Every form that stops, once per form and reason at its first use, or
/// the first construct the control-flow pass does not resolve.
pub fn program(p: &Program) -> Result<Program86, Vec<Stop>> {
    program_with_bank(p, None)
}

/// [`program`] with the window of the program's constant bank 1 (see [`flow::BANK_WINDOW`]), which a program with
/// a `BRX` needs.
///
/// # Errors
///
/// As [`program`].
pub fn program_with_bank(p: &Program, bank: Option<&[u8]>) -> Result<Program86, Vec<Stop>> {
    program_in(p, bank, None)
}

/// [`program_with_bank`]; with `every`, each instruction that stops is pushed there with its reason and
/// lowered as a `NOP` instead (see [`carved_program_lenient`]).
fn program_in(
    p: &Program,
    bank: Option<&[u8]>,
    mut every: Option<&mut Vec<(Inst, &'static str)>>,
) -> Result<Program86, Vec<Stop>> {
    let mut f = flow::flow_with(&p.code, bank).map_err(|s| vec![s])?;
    f.cc = Some(relift_gpu_nv::translate::pseudo::CC_C);
    (f.cc_tests, f.cc_znv) = flow::cc_reads(&p.code, &f.reached);
    if !f.selected.is_empty() {
        let top = f.selected.values().map(|(d, _)| *d).max();
        let base = flow::highest_register(&p.code) + 8;
        if base + top.unwrap_or(0) >= 255 {
            return Err(vec![Stop {
                at: 0,
                op: Op::Nop,
                src: Src::None,
                reason: "no registers left for the reconvergence selectors",
            }]);
        }
        f.sel_base = Some(base as u8);
        for (k, (_, targets)) in &f.selected {
            f.brx.insert(*k, targets.clone());
        }
    }
    let sph = sph86(p).map_err(|reason| {
        vec![Stop {
            at: 0,
            op: Op::Nop,
            src: Src::None,
            reason,
        }]
    })?;
    let mut n = f.reached.len().max(f.kil_exits.last().map_or(0, |k| k + 1));
    if guarded_cc_exit(&p.code, &f.reached) {
        f.tail_exit = Some(n);
        n += 1;
    }
    let mut code = vec![Inst86::new("NOP"); n];
    if let Some(t) = f.tail_exit {
        code[t] = Inst86::new("EXIT");
    }
    let mut out: Vec<Stop> = Vec::new();
    for s in slots(&p.code) {
        let k = flow::index(s.at);
        if !f.reached[k] {
            continue;
        }
        let Some(i) = Inst::decode(s.word, s.at) else {
            continue;
        };
        if i.guard() == Some((7, true)) {
            continue;
        }
        match lower_in(&i, Some(&f)) {
            Lowered::Exact(x) | Lowered::Pseudo(x) => code[k] = x,
            Lowered::Stop(reason) if every.is_some() => {
                if let Some(v) = every.as_deref_mut() {
                    v.push((i, reason));
                }
            }
            Lowered::Stop(reason) => {
                let (op, src) = (i.op(), i.enc.src);
                if !out
                    .iter()
                    .any(|x| (x.op, x.src, x.reason) == (op, src, reason))
                {
                    out.push(Stop {
                        at: s.at,
                        op,
                        src,
                        reason,
                    });
                }
            }
        }
    }
    for &k in &f.kil_exits {
        code[k] = Inst86::new("EXIT");
    }
    if !out.is_empty() {
        return Err(out);
    }
    Ok(Program86 {
        sph,
        code: code.into_iter().map(Ok).collect(),
        brx: f.brx.clone(),
    })
}

/// Whether a reached `EXIT` has both a guard and a condition code test other than `T` and `FCSM_TR`.
fn guarded_cc_exit(code: &[u8], reached: &[bool]) -> bool {
    slots(code).any(|s| {
        reached.get(flow::index(s.at)).copied().unwrap_or(false)
            && Inst::decode(s.word, s.at).is_some_and(|i| {
                i.op() == Op::Exit
                    && i.guard().is_some_and(|g| g.0 != 7)
                    && i.get("Ccc")
                        .is_some_and(|c| c != 15 && c != flow::CC_FCSM_TR)
            })
    })
}

/// The end of a carved program that carries its constant bank window: the window, its length (u32) and this tag.
pub const BANK_TAG: &[u8; 8] = b"RLBANK01";

/// `code` (a carved program) with the constant bank `window` (see [`flow::BANK_WINDOW`]) appended as
/// [`split_bank`] reads it. The program's key, the hash of these bytes, then names the bank too.
#[must_use]
pub fn with_bank(code: &[u8], window: &[u8]) -> Vec<u8> {
    let mut v = code.to_vec();
    v.extend_from_slice(window);
    v.extend_from_slice(&(window.len() as u32).to_le_bytes());
    v.extend_from_slice(BANK_TAG);
    v
}

/// A carved program and the bank window [`with_bank`] appended to it, if it did.
#[must_use]
pub fn split_bank(b: &[u8]) -> (&[u8], Option<&[u8]>) {
    let n = b.len();
    if n < 12 || &b[n - 8..] != BANK_TAG {
        return (b, None);
    }
    let len = u32::from_le_bytes(b[n - 12..n - 8].try_into().expect("four")) as usize;
    match n.checked_sub(12 + len) {
        Some(at) => (&b[..at], Some(&b[at..n - 12])),
        None => (b, None),
    }
}

/// The translator's input for a carved program: its SPH (graphics) and its
/// code, as the build's scan keeps them (no code header), read and lowered.
/// A program that does not parse or does not lower comes back as a program
/// whose code is one error that names why, which the translator refuses
/// with that reason, so a table run lists it as refused and goes on.
#[must_use]
pub fn carved_program(b: &[u8]) -> Program86 {
    let (b, bank) = split_bank(b);
    let refused = |why: String| Program86 {
        sph: None,
        code: vec![Err(why)],
        brx: Default::default(),
    };
    let mut whole = CODE_MAGIC.to_le_bytes().to_vec();
    whole.resize(CODE_HEADER_LEN, 0);
    whole.extend_from_slice(b);
    let parsed = match Program::parse(&whole) {
        Ok(p) => p,
        Err(e) => return refused(format!("maxwell program: {e}")),
    };
    match program_with_bank(&parsed, bank) {
        Ok(p) => p,
        Err(stops) => refused(
            stops
                .iter()
                .map(|s| format!("{:?} {:?} at {:#x}: {}", s.op, s.src, s.at, s.reason))
                .collect::<Vec<_>>()
                .join("; "),
        ),
    }
}

/// [`carved_program`] with each instruction that stops lowered as a `NOP`
/// instead: a census tool's view of the refusals the translator would give
/// once every lowering stop is gone. Its translations are not programs to
/// run.
#[must_use]
pub fn carved_program_lenient(b: &[u8]) -> Program86 {
    census(b).0
}

/// A carved program's census: [`carved_program_lenient`] and every
/// instruction that stops, with its reason.
#[must_use]
pub fn census(b: &[u8]) -> (Program86, Vec<(Inst, &'static str)>) {
    let (b, bank) = split_bank(b);
    let refused = |why: String| Program86 {
        sph: None,
        code: vec![Err(why)],
        brx: Default::default(),
    };
    let mut whole = CODE_MAGIC.to_le_bytes().to_vec();
    whole.resize(CODE_HEADER_LEN, 0);
    whole.extend_from_slice(b);
    let mut every = Vec::new();
    let p = match Program::parse(&whole) {
        Ok(p) => program_in(&p, bank, Some(&mut every))
            .unwrap_or_else(|s| refused(s[0].reason.to_string())),
        Err(e) => refused(format!("maxwell program: {e}")),
    };
    (p, every)
}

/// The forms of `p` that stop (see [`program`]); empty when the whole
/// program lowers.
pub fn stops(p: &Program) -> Vec<Stop> {
    program(p).err().unwrap_or_default()
}
