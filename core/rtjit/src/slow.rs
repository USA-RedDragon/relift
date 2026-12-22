//! The operations a compiled trace does not lower, evaluated by the
//! reference functions of `relift_ir::interp` (the same the interpreter
//! calls), so their meaning cannot differ: division and remainder, rotates
//! of odd widths, floating point, lane operations, permutes, cipher steps,
//! pointer authentication and intrinsics.

use relift_ir::interp::{self, Intrinsics};
use relift_ir::{Block, Op, Width};

/// What the helper of a compiled trace (`Env::call`) needs besides its
/// operands: the trace's blocks (as compiled) and the host's intrinsics.
/// `Env::data` points at one for the length of a run.
pub struct Slow<'a> {
    /// The trace's blocks, as given to [`crate::lower::compile`].
    pub blocks: &'a [Block],
    /// The intrinsics of the host.
    pub intr: &'a mut dyn Intrinsics,
}

/// The result of operation `op` of `block` on `args` (its operands in
/// [`Op::operands`] order, each fitting its width), or `None` when it has
/// no evaluation here (an intrinsic the host does not know).
pub fn eval(block: &Block, op: usize, args: &[u128], intr: &mut dyn Intrinsics) -> Option<u128> {
    let inst = block.insts.get(op)?;
    let w = inst.width.unwrap_or(Width::W1);
    let wid = |v: relift_ir::Value| block.width_of(v).unwrap_or(Width::W1);
    let a = |i: usize| args.get(i).copied().unwrap_or(0);
    Some(match &inst.op {
        Op::Bin(b, _, _) => interp::eval_bin(*b, a(0), a(1), w),
        Op::Fp(f, xs) => {
            let aw = xs.first().map_or(w, |v| wid(*v));
            interp::eval_fp(*f, args, aw, w)
        }
        Op::Lane(l, _) => relift_ir::lane::eval(*l, args),
        Op::Permute(p) => relift_ir::lane::eval_permute(&p.pattern, a(0), p.b.map(|_| a(1))),
        Op::Crypto(c, _) => interp::eval_crypto(*c, a(0)),
        Op::Pac { .. } => u128::from(interp::eval_pac(
            a(0) as u64,
            a(1) as u64,
            a(2) as u64,
            a(3) as u64,
        )),
        Op::Intrinsic(call) => intr.call(call.name, args).ok()? & w.mask(),
        _ => return None,
    })
}
