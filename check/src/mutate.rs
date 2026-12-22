//! The negative control: a deliberately broken lifted block, which the
//! differential run must catch.

use relift_ir::{BinOp, Block, CmpOp, Inst, Next, Op, Value};

fn swap_bin(op: BinOp) -> BinOp {
    match op {
        BinOp::Add => BinOp::Sub,
        BinOp::Sub => BinOp::Add,
        BinOp::Mul => BinOp::Add,
        BinOp::UDiv => BinOp::URem,
        BinOp::SDiv => BinOp::SRem,
        BinOp::URem => BinOp::SRem,
        BinOp::SRem => BinOp::URem,
        BinOp::And => BinOp::Or,
        BinOp::Or => BinOp::Xor,
        BinOp::Xor => BinOp::And,
        BinOp::Shl => BinOp::LShr,
        BinOp::LShr => BinOp::Shl,
        BinOp::AShr => BinOp::Shl,
        BinOp::RotR => BinOp::LShr,
    }
}

/// Which instructions reach an effect or the exit; a mutation of any other
/// one cannot change the result.
fn live(block: &Block) -> Vec<bool> {
    let mut live = vec![false; block.insts.len()];
    let mark = |v: Value, live: &mut Vec<bool>| live[v.0 as usize] = true;
    match block.exit.next {
        Next::Const(_) => {}
        Next::Select { cond, .. } => mark(cond, &mut live),
        Next::Dynamic(t) => mark(t, &mut live),
    }
    for i in (0..block.insts.len()).rev() {
        let op = &block.insts[i].op;
        let effect = matches!(
            op,
            Op::Set(..)
                | Op::Store { .. }
                | Op::StoreExclusive { .. }
                | Op::LoadExclusive { .. }
                | Op::CompareSwap { .. }
                | Op::ClearExclusive
                | Op::Fence(_)
                | Op::Intrinsic(..)
        );
        if effect || live[i] {
            live[i] = true;
            for v in op.operands() {
                mark(v, &mut live);
            }
        }
    }
    live
}

/// Breaks `block`: its first live two-operand op without a zero constant
/// operand becomes another, else its first live comparison changes (`Eq` and
/// `Ne` swap, an ordered comparison swaps its operands), else its exit moves
/// by 4 bytes (or swaps its two targets). Returns what it changed.
pub fn mutate(block: &mut Block) -> String {
    let live = live(block);
    let zeros: Vec<bool> = block.insts.iter().map(|i| i.op == Op::konst(0)).collect();
    for (i, inst) in block.insts.iter_mut().enumerate() {
        if !live[i] {
            continue;
        }
        if let Op::Bin(op, a, b) = inst.op
            && !zeros[a.0 as usize]
            && !zeros[b.0 as usize]
        {
            let to = swap_bin(op);
            inst.op = Op::Bin(to, a, b);
            return format!("{op:?} -> {to:?}");
        }
    }
    for (i, inst) in block.insts.iter_mut().enumerate() {
        if !live[i] {
            continue;
        }
        if let Op::Cmp(op, a, b) = inst.op {
            let to = match op {
                CmpOp::Eq => CmpOp::Ne,
                CmpOp::Ne => CmpOp::Eq,
                _ => {
                    inst.op = Op::Cmp(op, b, a);
                    return format!("{op:?} operands swapped");
                }
            };
            inst.op = Op::Cmp(to, a, b);
            return format!("{op:?} -> {to:?}");
        }
    }
    match block.exit.next {
        Next::Const(t) => {
            block.exit.next = Next::Const(t.wrapping_add(4));
            "exit + 4".to_string()
        }
        Next::Select {
            cond,
            taken,
            not_taken,
        } => {
            block.exit.next = Next::Select {
                cond,
                taken: not_taken,
                not_taken: taken,
            };
            "exit targets swapped".to_string()
        }
        Next::Dynamic(t) => {
            let w = block.addr_width;
            let k = Value(block.insts.len() as u32);
            block.insts.push(Inst {
                op: Op::konst(4),
                width: Some(w),
            });
            let moved = Value(block.insts.len() as u32);
            block.insts.push(Inst {
                op: Op::Bin(BinOp::Add, t, k),
                width: Some(w),
            });
            block.exit.next = Next::Dynamic(moved);
            "dynamic exit + 4".to_string()
        }
    }
}

/// Breaks `block` in one register only: every read and write of `from`
/// goes to `to` instead (registers of the same width), so the run can only
/// catch it by comparing `from`. `None` when the block never touches `from`.
pub fn swap_reg(block: &mut Block, from: relift_ir::Reg, to: relift_ir::Reg) -> Option<String> {
    let mut n = 0;
    for inst in &mut block.insts {
        match &mut inst.op {
            Op::Get(r) | Op::Set(r, _) if *r == from => {
                *r = to;
                n += 1;
            }
            _ => {}
        }
    }
    (n > 0).then(|| {
        format!(
            "{n} accesses of reg {} moved to reg {}",
            from.index(),
            to.index()
        )
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_ir::{Builder, Endian, Exit, Flow, Order, RegFile, Width};

    #[test]
    fn mutates_value_written_by_compare_swap_even_with_unused_result() {
        let mut builder = Builder::new(RegFile::new("test", &[]), Width::W64, 0);
        let addr = builder.konst(Width::W64, 32);
        let a = builder.konst(Width::W32, 9);
        let b = builder.konst(Width::W32, 2);
        let value = builder.bin(BinOp::Add, a, b);
        builder.compare_swap(addr, b, value, Endian::Little, Order::AcqRel);
        let mut block = builder.finish(
            4,
            Exit {
                next: Next::Const(4),
                flow: Flow::Jump,
            },
        );

        assert_eq!(mutate(&mut block), "Add -> Sub");
        assert_eq!(block.insts[value.0 as usize].op, Op::Bin(BinOp::Sub, a, b));
        assert_eq!(block.exit.next, Next::Const(4));
    }
}
