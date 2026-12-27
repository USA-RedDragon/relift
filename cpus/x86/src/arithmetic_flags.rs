use relift_ir::{BinOp, Block, Flow, Inst, Next, Op, UnOp, Value, Width};

use crate::decode::{Map, Mode, head_in, word};
use crate::regs64::{AF, PF};

fn arithmetic(bytes: &[u8]) -> Option<BinOp> {
    let head = head_in(bytes, Mode::Long).ok()?;
    if head.map() != Map::Base || head.word & (word::LOCK | word::VEX) != 0 {
        return None;
    }
    match head.opcode() {
        0x00..=0x05 => Some(BinOp::Add),
        0x28..=0x2d | 0x38..=0x3d => Some(BinOp::Sub),
        0x80 | 0x81 | 0x83 => match (head.modrm() >> 3) & 7 {
            0 => Some(BinOp::Add),
            5 | 7 => Some(BinOp::Sub),
            _ => None,
        },
        _ => None,
    }
}

fn inst(block: &Block, value: Value) -> &Inst {
    &block.insts[value.index()]
}

fn extract(block: &Block, value: Value, lo: u8, bits: u32) -> Option<Value> {
    match inst(block, value) {
        Inst {
            op: Op::Extract(src, off),
            width: Some(w),
        } if *off == lo && w.bits() == bits => Some(*src),
        _ => None,
    }
}

fn fold(block: &Block, value: Value, bits: u8) -> Option<Value> {
    let Op::Bin(BinOp::Xor, a, b) = inst(block, value).op else {
        return None;
    };
    let high = extract(block, a, bits, u32::from(bits))?;
    (extract(block, b, 0, u32::from(bits))? == high).then_some(high)
}

fn nibble(block: &Block, n: Value, src: Value) -> bool {
    if inst(block, n).width != Some(Width::new(5)) {
        return false;
    }
    match inst(block, n).op {
        Op::Const(a) => matches!(inst(block, src).op, Op::Const(b) if a.get() == b.get() & 15),
        Op::Concat(hi, lo) => {
            matches!(inst(block, hi).op, Op::Const(c) if c.get() == 0)
                && extract(block, lo, 0, 4) == Some(src)
        }
        _ => false,
    }
}

fn operands(
    block: &Block,
    op: BinOp,
    pf: Value,
    af: Value,
) -> Option<(Value, Value, Value, Value, Width)> {
    let Op::Un(UnOp::Not, folded) = inst(block, pf).op else {
        return None;
    };
    let byte = fold(block, fold(block, fold(block, folded, 1)?, 2)?, 4)?;
    if inst(block, byte).width != Some(Width::W8) {
        return None;
    }
    let result = extract(block, byte, 0, 8).unwrap_or(byte);
    let width = inst(block, result).width?;
    if !matches!(width, Width::W8 | Width::W16 | Width::W32 | Width::W64) {
        return None;
    }
    let Op::Bin(bin, lhs, rhs) = inst(block, result).op else {
        return None;
    };
    let Op::Bin(half, left, right) = inst(block, extract(block, af, 4, 1)?).op else {
        return None;
    };
    (op == bin && op == half && nibble(block, left, lhs) && nibble(block, right, rhs))
        .then_some((byte, result, lhs, rhs, width))
}

fn push(insts: &mut Vec<Inst>, op: Op, width: Width) -> Value {
    let value = Value(u32::try_from(insts.len()).expect("one instruction's SSA indices fit u32"));
    insts.push(Inst {
        op,
        width: Some(width),
    });
    value
}

pub(super) fn compact(mut block: Block, bytes: &[u8]) -> Block {
    if block.exit.flow != Flow::Jump || !matches!(block.exit.next, Next::Const(_)) {
        return block;
    }
    let Some(op) = arithmetic(bytes) else {
        return block;
    };
    let mut pf = None;
    let mut af = None;
    for (index, inst) in block.insts.iter().enumerate() {
        match inst.op {
            Op::Set(PF, value) if pf.is_none() => pf = Some(value),
            Op::Set(AF, value) if af.is_none() => af = Some((index, value)),
            Op::Set(PF | AF, _) => return block,
            _ => {}
        }
    }
    let Some((byte, result, lhs, rhs, width)) = pf.zip(af).and_then(|(p, (index, a))| {
        operands(&block, op, p, a).filter(|(_, result, _, _, _)| result.index() < index)
    }) else {
        return block;
    };
    let original = std::mem::take(&mut block.insts);
    let mut map = Vec::with_capacity(original.len());
    block.insts.reserve(original.len() + 6);
    for inst in original {
        let remap = |v: &Value| map[v.index()];
        let op = match inst.op {
            Op::Set(PF, _) => {
                let n = push(
                    &mut block.insts,
                    Op::Un(UnOp::Popcount, remap(&byte)),
                    Width::W8,
                );
                let odd = push(&mut block.insts, Op::Extract(n, 0), Width::W1);
                Op::Set(
                    PF,
                    push(&mut block.insts, Op::Un(UnOp::Not, odd), Width::W1),
                )
            }
            Op::Set(AF, _) => {
                let x = push(
                    &mut block.insts,
                    Op::Bin(BinOp::Xor, remap(&lhs), remap(&rhs)),
                    width,
                );
                let bits = push(
                    &mut block.insts,
                    Op::Bin(BinOp::Xor, x, remap(&result)),
                    width,
                );
                Op::Set(AF, push(&mut block.insts, Op::Extract(bits, 4), Width::W1))
            }
            op => op.map_values(&remap),
        };
        map.push(Value(
            u32::try_from(block.insts.len()).expect("one instruction's SSA indices fit u32"),
        ));
        block.insts.push(Inst {
            op,
            width: inst.width,
        });
    }
    block
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::regs64::{RAX, RBX, regs};
    use relift_ir::{Builder, Exit};

    #[test]
    fn keeps_stock_when_result_does_not_dominate_af_write() {
        let mut b = Builder::new(regs(), Width::W64, 0x100);
        let lhs = b.get(RAX);
        let rhs = b.get(RBX);
        let lo = Width::new(4);
        let down = b.extract(lhs, 0, lo);
        let up = b.extract(rhs, 0, lo);
        let zero = b.konst(Width::W1, 0);
        let a = b.concat(zero, down);
        let c = b.concat(zero, up);
        let nibble = b.bin(BinOp::Add, a, c);
        let af = b.extract(nibble, 4, Width::W1);
        b.set(AF, af);
        let sum = b.bin(BinOp::Add, lhs, rhs);
        let mut value = b.extract(sum, 0, Width::W8);
        for bits in [4, 2, 1] {
            let w = Width::new(bits);
            let high = b.extract(value, bits, w);
            let low = b.extract(value, 0, w);
            value = b.bin(BinOp::Xor, high, low);
        }
        let pf = b.un(UnOp::Not, value);
        b.set(PF, pf);
        let block = b.finish(
            3,
            Exit {
                next: Next::Const(0x103),
                flow: Flow::Jump,
            },
        );
        block.verify().expect("valid SSA with independent AF");
        assert_eq!(compact(block.clone(), &[0x48, 0x01, 0xd8]), block);
    }
}
