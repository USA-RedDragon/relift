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
    let f = generated::template(insn.encoding).ok_or(LiftError::Unsupported(insn.encoding))?;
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
            let (r, fz_exact) = rt::fz_scope(flush, || f(insn.word, &mut b, &mut st));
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
