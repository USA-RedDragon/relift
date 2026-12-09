//! Lifting templates generated from the sail-arm model, one per encoding id,
//! and the hand-written runtime they call. The files under `generated/` are
//! the generator's output (`cpus/arm64/gen`), one per instruction class; the
//! build needs neither the generator nor Sail.

#[allow(dead_code)]
mod align;
mod generated;
#[allow(dead_code)]
mod half;
#[allow(dead_code)]
mod rt;
mod tab;

use relift_ir::{Block, Builder, CmpOp, Width};

use super::LiftError;
use crate::cpu::Cpu;
use crate::decode::{Encoding, Insn};
use crate::regs;
use rt::St;
pub(crate) use rt::exact_host;

/// A generated template: emits the instruction's operations.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), LiftError>;

/// Whether `enc` has a generated template.
pub fn has_template(enc: Encoding) -> bool {
    generated::template(enc).is_some()
}

/// One line of `cpus/arm64/gen/forms.txt`: an encoding, or the part of it
/// whose words have the bits `fix` set to `val` (`NAME@FIX=VAL`, hex),
/// which may name the feature the part needs (`+DIT`) when the Sail model
/// does not test it there (a system register a CPU has only with an
/// extension).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FormLine {
    /// The encoding.
    pub encoding: Encoding,
    /// The bits the part fixes, 0 for the whole encoding.
    pub fix: u32,
    /// Their values.
    pub val: u32,
    /// The feature the part needs beyond what the template tests.
    pub feature: Option<crate::decode::Feature>,
}

impl FormLine {
    /// Parses `line`; `None` when it is not `NAME`, `NAME@FIX=VAL` or
    /// `NAME@FIX=VAL+FEATURE` with a known encoding and feature.
    pub fn parse(line: &str) -> Option<FormLine> {
        let (rest, feature) = match line.split_once('+') {
            Some((a, f)) => (
                a,
                Some(crate::decode::Feature::from_name(&format!("FEAT_{f}"))?),
            ),
            None => (line, None),
        };
        let hex = |s: &str| u32::from_str_radix(s.trim_start_matches("0x"), 16).ok();
        let (name, fix, val) = match rest.split_once('@') {
            Some((n, p)) => {
                let (f, v) = p.split_once('=')?;
                let (f, v) = (hex(f)?, hex(v)?);
                (n, f, v & f)
            }
            None => (rest, 0, 0),
        };
        if feature.is_some() && fix == 0 {
            return None;
        }
        let encoding = Encoding::all().find(|e| e.name() == name)?;
        Some(FormLine {
            encoding,
            fix,
            val,
            feature,
        })
    }

    /// Every word bit the form fixes.
    pub fn mask(&self) -> u32 {
        self.encoding.mask() | self.fix
    }

    /// Their values.
    pub fn value(&self) -> u32 {
        self.encoding.value() | self.val
    }

    /// The lines of a `forms.txt` text, skipping blank lines and comments.
    ///
    /// # Panics
    ///
    /// On a line [`FormLine::parse`] refuses.
    pub fn all(text: &str) -> Vec<FormLine> {
        text.lines()
            .map(str::trim)
            .filter(|l| !l.is_empty() && !l.starts_with('#'))
            .map(|l| FormLine::parse(l).unwrap_or_else(|| panic!("forms.txt line {l}")))
            .collect()
    }
}

/// Whether `insn` is in a form part (an encoding restricted to some fixed
/// bits, `forms.txt`) with a generated template whose feature, if it names
/// one, the CPU `cpu` has.
pub fn has_part(insn: &Insn, cpu: &Cpu) -> bool {
    part_of(insn, cpu).is_some()
}

fn part_of(insn: &Insn, cpu: &Cpu) -> Option<GenFn> {
    let (f, feature) = generated::part(insn.encoding, insn.word)?;
    feature.is_none_or(|x| cpu.features.has(x)).then_some(f)
}

/// The slow-path code of an ordered, exclusive or atomic access that faults
/// for alignment (see `align.rs`): there is no slow path, the guest takes
/// an alignment fault, which the runtime reports like an undefined
/// instruction.
pub const SLOW_ALIGN: u32 = 0x414c_4e47;

/// The slow-path code of a pointer authentication that failed on a CPU with `FEAT_FPAC`: the guest takes the
/// pointer authentication fault (an `ILL_ILLOPN` SIGILL on Linux), which the runtime reports as a stop.
pub const SLOW_PAC: u32 = 0x5041_4346;

/// The slow-path code of an indirect branch whose target is a guarded page's instruction that does not accept the
/// branch (FEAT_BTI): the guest takes the branch target exception (a SIGILL with ILL_ILLOPC on Linux), which the
/// runtime reports as a stop.
pub const SLOW_BTI: u32 = 0x4254_4946;

/// The slow-path code of a block that needs a non-default FPCR.
pub const SLOW_FPCR: u32 = 0x4650_4352;

/// The slow-path code of a block whose floating-point semantics hold for FPCR zero or FPCR with only FZ set: every
/// operation its template builds is exact under FZ ([`rt::fz_scope`]): single and double arithmetic, fused
/// multiply-adds and square roots (abi.h, `rl_fp_fast`, as the differential tests of
/// `runtime/cpus/arm64/tests/test_fp_fz_host.c` show), compares and min/max (they flush denormal operands), conversions
/// and roundings to an integral value.
pub const SLOW_FPCR_FZ: u32 = 0x4650_465a;

/// The slow-path code of a block whose FPSR flags the host cannot give, in a
/// program that produces them (`regs::FP_FLAGS` is 1).
pub const SLOW_FLAGS: u32 = 0x4650_5352;

/// Lifts `insn` at `pc` with its generated template, for the CPU `cpu` (a
/// template whose Arm semantics test a feature or the address layout asks
/// it).
///
/// The templates' floating-point semantics hold for FPCR zero only (see
/// `relift_ir::FpOp`). A block whose template uses the floating-point cut
/// (it calls `St::assume_default_fpcr`) starts with a guard
/// that leaves it for slow path [`SLOW_FPCR`] when FPCR is not zero, or, when
/// every operation of the template is exact under FPCR.FZ, for
/// [`SLOW_FPCR_FZ`] when FPCR has a bit other than FZ set.
pub fn lift_insn(insn: Insn, pc: u64, cpu: &Cpu) -> Result<Block, LiftError> {
    let f = generated::layout(insn.encoding, insn.word, cpu.va)
        .filter(|_| cpu.va != crate::cpu::Va::BITS39)
        .or_else(|| part_of(&insn, cpu))
        .or_else(|| generated::template(insn.encoding))
        .ok_or(LiftError::Unsupported(insn.encoding))?;
    let run =
        |guard: bool, flags: bool, fz: bool| -> Result<(Block, bool, bool, bool), LiftError> {
            let mut b = Builder::new(regs::regs(), Width::W64, pc);
            let mut flush = None;
            if guard {
                let fpcr = b.get(regs::FPCR);
                let zero = b.konst(b.width(fpcr), 0);
                if fz {
                    let rest = b.konst(b.width(fpcr), u128::from(!(1u32 << 24)));
                    let masked = b.and(fpcr, rest);
                    let ne = b.cmp(CmpOp::Ne, masked, zero);
                    b.guard(ne, SLOW_FPCR_FZ);
                    flush = Some(fpcr);
                } else {
                    let ne = b.cmp(CmpOp::Ne, fpcr, zero);
                    b.guard(ne, SLOW_FPCR);
                }
            }
            if flags {
                let on = b.get(regs::FP_FLAGS);
                b.guard(on, SLOW_FLAGS);
            }
            let mut st = St::new(*cpu);
            let (r, fz_exact) = match (guard, crate::lift::native::vfp_intrinsic(&insn)) {
                // A whole-register vector FADD, FSUB or FMUL, once the template has shown which guards it needs: one
                // intrinsic whose lanes are the template's per-lane operations (abi.h rl_vf*), under the same guards.
                (true, Some(name)) => {
                    crate::lift::native::lift_vfp(&insn, name, &mut b);
                    (Ok(()), fz)
                }
                _ => rt::fz_scope(flush, || f(insn.word, &mut b, &mut st)),
            };
            r?;
            st.bti_check(&mut b, insn.word);
            let fp = st.assumes_default_fpcr();
            let slow_flags = st.flags_need_slow();
            let exit = st.finish(&mut b);
            Ok((b.finish(4, exit), fp, slow_flags, fz_exact))
        };
    let (block, fp, flags, fz) = run(false, false, false)?;
    if fp || flags {
        return Ok(run(fp, flags, fp && fz)?.0);
    }
    Ok(block)
}
