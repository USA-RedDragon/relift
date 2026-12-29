use relift_ir::{BinOp, Block, ExtKind, Next, Op, Value};

use super::Map;

pub(super) fn check<M: Map>(
    map: &M,
    block: &Block,
    known: &mut [bool],
    partial: &mut [u128],
) -> bool {
    let mut masks = Vec::<u128>::with_capacity(block.insts.len());
    let width = |v| block.width_of(v).unwrap();
    let constant = |v: Value| match block.insts[v.index()].op {
        Op::Const(k) => Some(k.get()),
        _ => None,
    };
    for inst in &block.insts {
        let mask = inst.width.map_or(0, |w| w.mask());
        let bits = |v: Value| masks[v.index()];
        let full = |v| bits(v) == width(v).mask();
        let defined = match inst.op {
            Op::Get(r) if !known[r.index()] => {
                if !map.startup_partial_register(r.index()) {
                    return false;
                }
                partial[r.index()]
            }
            Op::Extract(v, lo) => bits(v) >> lo,
            Op::Concat(hi, lo) => (bits(hi) << width(lo).bits()) | bits(lo),
            Op::Ext(kind, v) => {
                let sign = 1u128 << (width(v).bits() - 1);
                if kind == ExtKind::Zero || bits(v) & sign != 0 {
                    bits(v) | !width(v).mask()
                } else {
                    bits(v)
                }
            }
            Op::Bin(BinOp::And, a, b) => {
                (bits(a) & bits(b))
                    | !constant(a).unwrap_or(u128::MAX)
                    | !constant(b).unwrap_or(u128::MAX)
            }
            Op::Bin(BinOp::Or, a, b) => {
                (bits(a) & bits(b)) | constant(a).unwrap_or(0) | constant(b).unwrap_or(0)
            }
            Op::Bin(op @ (BinOp::Shl | BinOp::LShr), v, amount) => match constant(amount) {
                Some(n) if n >= 128 => mask,
                Some(n) if op == BinOp::Shl => !(!bits(v) << n),
                Some(n) => !((!bits(v) & mask) >> n),
                None if full(v) && full(amount) => mask,
                None => return false,
            },
            Op::Set(r, v) if map.startup_partial_register(r.index()) && bits(v) != 0 => 0,
            _ if inst.op.operands().into_iter().all(full) => mask,
            _ => return false,
        };
        masks.push(defined & mask);
    }
    if let Next::Select { cond: v, .. } | Next::Dynamic(v) = block.exit.next
        && masks[v.index()] != width(v).mask()
    {
        return false;
    }
    for inst in &block.insts {
        if let Op::Set(r, v) = inst.op {
            partial[r.index()] = masks[v.index()];
            known[r.index()] = partial[r.index()] == width(v).mask();
        }
    }
    true
}
