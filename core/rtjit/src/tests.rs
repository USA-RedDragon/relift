//! Lowering: every integer operation at every width, and a trace of
//! several instructions, make code whose map names each instruction. The
//! code is run against the interpreter in `cpus/rtcode/tests/jit.rs`, where
//! generated code may be placed and called.

#[cfg(all(target_os = "linux", target_arch = "x86_64"))]
mod trace_fault;

use relift_ir::{
    BinOp, Block, Endian, Exit, Flow, Inst, Next, Op, Order, Reg, RegDecl, RegFile, UnOp, Value,
    Width,
};

use crate::Backend;
use crate::lower::compile;

static DECLS: [RegDecl; 2] = [
    RegDecl {
        name: "a",
        width: Width::W64,
    },
    RegDecl {
        name: "x",
        width: Width::W128,
    },
];

fn block(pc: u64, insts: Vec<Inst>) -> Block {
    Block {
        regs: RegFile::new("t", &DECLS),
        addr_width: Width::W64,
        pc,
        len: 4,
        insts,
        exit: Exit {
            next: Next::Const(pc + 4),
            flow: Flow::Jump,
        },
        bank: None,
    }
}

fn inst(op: Op, w: Option<Width>) -> Inst {
    Inst { op, width: w }
}

#[test]
fn every_width_of_every_integer_operation_lowers() {
    let be = Backend::host().expect("a backend");
    for wb in [1u32, 5, 8, 13, 16, 24, 32, 48, 64, 80, 128] {
        let w = Width::new(wb);
        let mut insts = vec![
            inst(Op::konst(w.mask() >> 1), Some(w)),
            inst(Op::konst(3 & w.mask()), Some(w)),
        ];
        for u in [
            UnOp::Not,
            UnOp::Neg,
            UnOp::Clz,
            UnOp::Ctz,
            UnOp::Popcount,
            UnOp::BitReverse,
        ] {
            insts.push(inst(Op::Un(u, Value(0)), Some(w)));
        }
        for b in [
            BinOp::Add,
            BinOp::Mul,
            BinOp::UDiv,
            BinOp::SRem,
            BinOp::Shl,
            BinOp::LShr,
            BinOp::AShr,
            BinOp::RotR,
        ] {
            insts.push(inst(Op::Bin(b, Value(0), Value(1)), Some(w)));
        }
        let last = Value((insts.len() - 1) as u32);
        if wb < 128 {
            insts.push(inst(
                Op::Ext(relift_ir::ExtKind::Sign, last),
                Some(Width::W128),
            ));
        }
        let wide = Value((insts.len() - 1) as u32);
        insts.push(inst(Op::Set(Reg(1), wide), None));
        let b = block(0x1000, insts);
        b.verify().unwrap_or_else(|e| panic!("{wb}: {e}"));
        compile(&be, &[b]).unwrap_or_else(|e| panic!("{wb}: {e}"));
    }
}

#[test]
fn overwritten_register_writes_are_not_materialized_between_instructions() {
    let be = Backend::host().expect("a backend");
    let blocks: Vec<_> = (0..3)
        .map(|i| {
            block(
                0x1000 + 4 * i,
                vec![
                    inst(Op::konst(12345 + u128::from(i)), Some(Width::W128)),
                    inst(Op::Set(Reg(1), Value(0)), None),
                ],
            )
        })
        .collect();
    let ir = crate::lower::lower(&be, &blocks)
        .unwrap()
        .display()
        .to_string();
    let writes = ir
        .lines()
        .filter(|l| l.contains("store") && l.ends_with("+16"))
        .count();
    assert_eq!(writes, 1, "{ir}");
    assert!(!ir.contains("0x3039") && !ir.contains("12345"), "{ir}");
}

#[test]
fn the_map_names_every_instruction_of_a_trace() {
    let be = Backend::host().expect("a backend");
    let blocks: Vec<Block> = (0..6u64)
        .map(|i| {
            block(
                0x1000 + 4 * i,
                vec![
                    inst(Op::konst(8 * u128::from(i)), Some(Width::W64)),
                    inst(
                        Op::Load {
                            addr: Value(0),
                            endian: Endian::Little,
                            order: Order::Plain,
                        },
                        Some(Width::W64),
                    ),
                    inst(Op::Set(Reg(0), Value(1)), None),
                ],
            )
        })
        .collect();
    let c = compile(&be, &blocks).expect("compiles");
    let named: std::collections::BTreeSet<u32> = c.map.iter().map(|m| m.2).collect();
    assert_eq!(named, (0..6).collect(), "{:?}", c.map);
    for &(s, _, n) in &c.map {
        assert_eq!(c.insn_at(s), Some(n));
    }
}
