use relift_ir::interp::{self, FlatMemory, Intrinsics, NoDevices, State};
use relift_ir::{
    BinOp, Block, CmpOp, Exit, ExtKind, Flow, Inst, Next, Op, Reg, RegDecl, RegFile, UnOp, Value,
    Width,
};

use super::{Mapping, Run, helper};
use relift_rtjit::Backend;
use relift_rtjit::lower::{Env, Stop, compile};
use relift_rtjit::slow::Slow;
#[derive(Clone, Copy, Debug)]
enum Opt {
    None,
    Quick,
    Speed,
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        let mut x = self.0;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        self.0 = x;
        x
    }

    fn wide(&mut self) -> u128 {
        u128::from(self.next()) << 64 | u128::from(self.next())
    }

    fn value(&mut self, w: Width) -> u128 {
        let m = w.mask();
        match self.next() % 8 {
            0 => 0,
            1 => 1 & m,
            2 => m,
            3 => (1u128 << (w.bits() - 1)) & m,
            4 => (self.next() as u128 % 160) & m,
            _ => self.wide() & m,
        }
    }
}

struct TestIntr;

impl Intrinsics for TestIntr {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, interp::Error> {
        match name {
            "t.add3" => Ok(args.iter().fold(0u128, |a, b| a.wrapping_add(*b))),
            _ => Err(interp::Error::UnknownIntrinsic(name)),
        }
    }
}

const BASE: u64 = 0x10_0000;
const SIZE: usize = 1 << 16;

fn run_compiled(
    blocks: &[Block],
    regs: &mut [u128],
    data: &mut [u8],
    opt: Opt,
) -> (Stop, u64, u32) {
    let mut store = vec![0u128; data.len().div_ceil(16)];
    let bytes =
        unsafe { std::slice::from_raw_parts_mut(store.as_mut_ptr().cast::<u8>(), data.len()) };
    bytes.copy_from_slice(data);
    let be = backend(opt).expect("a backend");
    let prepared;
    let blocks = if blocks[0].regs == file() {
        blocks
    } else {
        prepared = relift_rtjit::lower::prepare(blocks);
        &prepared[..]
    };
    let c = compile(&be, blocks).expect("compiles");
    let p = Mapping::place(&c.code, &Default::default()).expect("placed");
    let epoch = 7u64;
    let mut intr = TestIntr;
    let slow = Slow {
        blocks,
        intr: &mut intr,
    };
    let mut memory = FlatMemory {
        base: BASE,
        bytes: Vec::new(),
    };
    let mut run = Run {
        slow,
        mem: &mut memory,
        fault: None,
    };
    let mut env = Env {
        regs: regs.as_mut_ptr(),
        mem: (bytes.as_mut_ptr() as u64).wrapping_sub(BASE),
        epoch: &epoch,
        epoch0: epoch,
        next: 0,
        code: 0,
        pad: 0,
        call: (helper as *const ()).cast(),
        data: (&raw mut run).cast(),
    };
    let f: extern "C" fn(*mut Env) -> u64 = unsafe { std::mem::transmute(p.addr()) };
    let r = f(&mut env);

    data.copy_from_slice(bytes);
    (Stop::from_raw(r), env.next, env.code)
}

fn run_interp(blocks: &[Block], regs: &mut [u128], bytes: &mut [u8]) -> (Stop, u64, u32) {
    let mut st = State::new(regs.len());
    st.regs.copy_from_slice(regs);
    let mut m = FlatMemory {
        base: BASE,
        bytes: bytes.to_vec(),
    };
    let mut out = (Stop::End(0), 0, 0);
    for (i, b) in blocks.iter().enumerate() {
        let i = i as u32;
        match interp::run_verified(b, &mut st, &mut m, &mut TestIntr, &mut NoDevices) {
            Ok(o) => {
                if let Flow::Trap(code) = o.flow
                    && o.next == b.pc
                    && b.insts
                        .iter()
                        .any(|x| matches!(x.op, Op::Guard(_, c) if c == code))
                {
                    out = (Stop::Guard(i), 0, code);
                    break;
                }
                out = (Stop::End(i), o.next, 0);
                let on = blocks.get(i as usize + 1).is_some_and(|n| n.pc == o.next);
                if !on {
                    break;
                }
            }
            Err(interp::Error::UnknownIntrinsic(_)) => {
                out = (Stop::Error(i), 0, 0);
                break;
            }
            Err(e) => panic!("the interpreter failed: {e}"),
        }
    }
    regs.copy_from_slice(&st.regs);
    bytes.copy_from_slice(&m.bytes);
    out
}

fn same(blocks: &[Block], regs: &[u128], bytes: &[u8], what: &str) {
    let (mut r1, mut m1) = (regs.to_vec(), bytes.to_vec());
    let a = run_interp(blocks, &mut r1, &mut m1);
    for opt in [Opt::None, Opt::Quick, Opt::Speed] {
        let (mut r2, mut m2) = (regs.to_vec(), bytes.to_vec());
        let b = run_compiled(blocks, &mut r2, &mut m2, opt);
        let b = match b {
            (Stop::Guard(i), _, c) => (Stop::Guard(i), 0, c),
            (Stop::Error(i), _, _) => (Stop::Error(i), 0, 0),
            x => x,
        };
        assert_eq!(a, b, "{what} ({opt:?}): stop");
        for (k, (x, y)) in r1.iter().zip(&r2).enumerate() {
            assert_eq!(x, y, "{what} ({opt:?}): register slot {k}");
        }
        assert!(m1 == m2, "{what} ({opt:?}): memory");
    }
}

static DECLS: [RegDecl; 6] = [
    RegDecl {
        name: "a",
        width: Width::W64,
    },
    RegDecl {
        name: "b",
        width: Width::W64,
    },
    RegDecl {
        name: "f",
        width: Width::W1,
    },
    RegDecl {
        name: "x",
        width: Width::W128,
    },
    RegDecl {
        name: "y",
        width: Width::new(80),
    },
    RegDecl {
        name: "s",
        width: Width::W16,
    },
];

fn file() -> RegFile {
    RegFile::new("t", &DECLS)
}

fn inst(op: Op, w: Option<Width>) -> Inst {
    Inst { op, width: w }
}

fn block(insts: Vec<Inst>, next: Next) -> Block {
    Block {
        regs: file(),
        addr_width: Width::W64,
        pc: 0x4000,
        len: 4,
        insts,
        exit: Exit {
            next,
            flow: Flow::Jump,
        },
        bank: None,
    }
}

const WIDTHS: [u32; 13] = [1, 5, 8, 13, 16, 24, 31, 32, 48, 63, 64, 80, 128];

#[test]
fn every_integer_operation_matches_the_interpreter_at_every_width() {
    let mut rng = Rng(0x1234_5678_9abc_def1);
    let regs = [0u128; 6];
    let bytes = vec![0u8; 16];
    for &wb in &WIDTHS {
        let w = Width::new(wb);
        for _ in 0..24 {
            let x = rng.value(w);
            let y = rng.value(w);
            let amt = rng.value(Width::new(wb.max(8)));
            let mut tests: Vec<(String, Vec<Inst>, Option<Width>)> = Vec::new();
            let c = |v: u128| inst(Op::konst(v), Some(w));
            for u in [
                UnOp::Not,
                UnOp::Neg,
                UnOp::Clz,
                UnOp::Ctz,
                UnOp::Popcount,
                UnOp::BitReverse,
            ] {
                tests.push((
                    format!("{u:?}"),
                    vec![c(x), inst(Op::Un(u, Value(0)), Some(w))],
                    Some(w),
                ));
            }
            if wb % 8 == 0 {
                tests.push((
                    "ByteSwap".into(),
                    vec![c(x), inst(Op::Un(UnOp::ByteSwap, Value(0)), Some(w))],
                    Some(w),
                ));
            }
            for bop in [
                BinOp::Add,
                BinOp::Sub,
                BinOp::Mul,
                BinOp::UDiv,
                BinOp::SDiv,
                BinOp::URem,
                BinOp::SRem,
                BinOp::And,
                BinOp::Or,
                BinOp::Xor,
            ] {
                tests.push((
                    format!("{bop:?}"),
                    vec![c(x), c(y), inst(Op::Bin(bop, Value(0), Value(1)), Some(w))],
                    Some(w),
                ));
            }
            for bop in [BinOp::Shl, BinOp::LShr, BinOp::AShr, BinOp::RotR] {
                let aw = Width::new(wb.max(8));
                tests.push((
                    format!("{bop:?}"),
                    vec![
                        c(x),
                        inst(Op::konst(amt), Some(aw)),
                        inst(Op::Bin(bop, Value(0), Value(1)), Some(w)),
                    ],
                    Some(w),
                ));
                tests.push((
                    format!("{bop:?} by a byte"),
                    vec![
                        c(x),
                        inst(Op::konst(amt & 0xff), Some(Width::W8)),
                        inst(Op::Bin(bop, Value(0), Value(1)), Some(w)),
                    ],
                    Some(w),
                ));
            }
            for cop in [
                CmpOp::Eq,
                CmpOp::Ne,
                CmpOp::Ult,
                CmpOp::Ule,
                CmpOp::Slt,
                CmpOp::Sle,
            ] {
                tests.push((
                    format!("{cop:?}"),
                    vec![
                        c(x),
                        c(y),
                        inst(Op::Cmp(cop, Value(0), Value(1)), Some(Width::W1)),
                    ],
                    Some(Width::W1),
                ));
            }
            for to in WIDTHS.iter().filter(|t| **t >= wb) {
                let tw = Width::new(*to);
                for k in [ExtKind::Zero, ExtKind::Sign] {
                    tests.push((
                        format!("{k:?} to {to}"),
                        vec![c(x), inst(Op::Ext(k, Value(0)), Some(tw))],
                        Some(tw),
                    ));
                }
            }
            for lo in [0u32, 1, 7, wb / 2] {
                if lo < wb {
                    let rw = Width::new(wb - lo);
                    tests.push((
                        format!("Extract {lo}"),
                        vec![c(x), inst(Op::Extract(Value(0), lo as u8), Some(rw))],
                        Some(rw),
                    ));
                }
            }
            if wb <= 64 {
                let hw = Width::new(64);
                tests.push((
                    "Concat".into(),
                    vec![
                        inst(Op::konst(rng.wide() as u64 as u128), Some(hw)),
                        c(x),
                        inst(Op::Concat(Value(0), Value(1)), Some(Width::new(64 + wb))),
                    ],
                    Some(Width::new(64 + wb)),
                ));
            }
            tests.push((
                "Select".into(),
                vec![
                    inst(Op::konst(u128::from(rng.next() & 1)), Some(Width::W1)),
                    c(x),
                    c(y),
                    inst(Op::Select(Value(0), Value(1), Value(2)), Some(w)),
                ],
                Some(w),
            ));
            for (name, mut insts, rw) in tests {
                let r = Value((insts.len() - 1) as u32);
                let rw = rw.expect("a result");
                let wide = if rw.bits() < 128 {
                    insts.push(inst(Op::Ext(ExtKind::Zero, r), Some(Width::W128)));
                    Value((insts.len() - 1) as u32)
                } else {
                    r
                };
                insts.push(inst(Op::Set(Reg(3), wide), None));
                insts.push(inst(Op::Extract(wide, 0), Some(Width::W1)));
                let cond = Value((insts.len() - 1) as u32);
                let b = block(
                    insts,
                    Next::Select {
                        cond,
                        taken: 0x5000,
                        not_taken: 0x6000,
                    },
                );
                b.verify().unwrap_or_else(|e| panic!("{name} at {wb}: {e}"));
                same(
                    &[b],
                    &regs,
                    &bytes,
                    &format!("{name} at width {wb}, {x:#x} {y:#x} {amt:#x}"),
                );
            }
        }
    }
}

#[test]
fn loads_stores_guards_and_intrinsics_match_the_interpreter() {
    let mut rng = Rng(0xfeed_beef_1234_0001);
    for _ in 0..64 {
        let mut bytes = vec![0u8; SIZE];
        for b in &mut bytes {
            *b = rng.next() as u8;
        }
        let mut regs = [0u128; 6];
        regs[0] = u128::from(BASE + 0x100 + rng.next() % 0x800);
        regs[1] = u128::from(rng.next());
        regs[2] = u128::from(rng.next() & 1);
        regs[3] = rng.wide();
        regs[4] = rng.wide() & Width::new(80).mask();
        regs[5] = u128::from(rng.next() as u16);
        for n in [1u32, 2, 3, 4, 6, 8, 10, 16] {
            let w = Width::new(n * 8);
            let slot = match n {
                10 => 4,
                16 => 3,
                _ => 1,
            };
            let sw = DECLS[slot].width;
            let v = |i: u32| Value(i);
            let guard = rng.next().is_multiple_of(4);
            let mut insts = vec![inst(Op::Get(Reg(2)), Some(Width::W1))];
            if guard {
                insts.push(inst(Op::Guard(v(0), 0x77), None));
            }
            let o = insts.len() as u32;
            let at = |i: u32| v(o + i);
            insts.extend([
                inst(Op::Get(Reg(0)), Some(Width::W64)),
                inst(Op::konst(8), Some(Width::W64)),
                inst(Op::Bin(BinOp::Add, at(0), at(1)), Some(Width::W64)),
                inst(
                    Op::Load {
                        addr: at(2),
                        endian: relift_ir::Endian::Little,
                        order: relift_ir::Order::Plain,
                    },
                    Some(w),
                ),
                inst(Op::konst(40), Some(Width::W64)),
                inst(Op::Bin(BinOp::Add, at(0), at(4)), Some(Width::W64)),
                inst(
                    Op::Store {
                        addr: at(5),
                        value: at(3),
                        endian: relift_ir::Endian::Little,
                        order: relift_ir::Order::Plain,
                    },
                    None,
                ),
                inst(Op::Get(Reg(slot as u16)), Some(sw)),
                inst(
                    Op::Store {
                        addr: at(2),
                        value: at(7),
                        endian: relift_ir::Endian::Little,
                        order: relift_ir::Order::SeqCst,
                    },
                    None,
                ),
            ]);
            insts.push(inst(Op::Get(Reg(1)), Some(Width::W64)));
            let g = Value((insts.len() - 1) as u32);
            insts.push(inst(
                Op::intrinsic("t.add3", vec![at(0), g, g]),
                Some(Width::W64),
            ));
            let s = Value((insts.len() - 1) as u32);
            insts.push(inst(Op::Set(Reg(1), s), None));
            insts.push(inst(Op::Set(Reg(0), at(2)), None));
            let b = block(insts, Next::Dynamic(s));
            b.verify().unwrap_or_else(|e| panic!("{n}: {e}"));
            same(
                &[b],
                &regs,
                &bytes,
                &format!("memory of {n} bytes, guard {guard}"),
            );
        }
    }
}

#[test]
fn an_unknown_intrinsic_stops_before_the_instruction_writes() {
    let insts = vec![
        inst(Op::konst(5), Some(Width::W64)),
        inst(Op::intrinsic("t.none", vec![Value(0)]), Some(Width::W64)),
        inst(Op::Set(Reg(0), Value(1)), None),
    ];
    let b = block(insts, Next::Const(0x4004));
    same(&[b], &[1, 2, 0, 3, 4, 5], &[0u8; 16], "unknown intrinsic");
}

#[test]
fn a_trace_falls_through_its_instructions_and_names_each_in_the_map() {
    let mut blocks = Vec::new();
    for i in 0..5u64 {
        let mut b = block(
            vec![
                inst(Op::Get(Reg(1)), Some(Width::W64)),
                inst(Op::konst(u128::from(i + 3)), Some(Width::W64)),
                inst(Op::Bin(BinOp::Mul, Value(0), Value(1)), Some(Width::W64)),
                inst(Op::konst(u128::from(BASE + 8 * i)), Some(Width::W64)),
                inst(
                    Op::Load {
                        addr: Value(3),
                        endian: relift_ir::Endian::Little,
                        order: relift_ir::Order::Plain,
                    },
                    Some(Width::W64),
                ),
                inst(Op::Bin(BinOp::Add, Value(2), Value(4)), Some(Width::W64)),
                inst(Op::Set(Reg(1), Value(5)), None),
            ],
            Next::Const(0x4000 + 4 * (i + 1)),
        );
        b.pc = 0x4000 + 4 * i;
        blocks.push(b);
    }
    let mem: Vec<u8> = (0..64u8).collect();
    same(
        &blocks,
        &[0, 7, 0, 0, 0, 0],
        &mem,
        "five multiplies and loads",
    );
    let be = backend(Opt::Speed).expect("a backend");
    let c = compile(&be, &blocks).expect("compiles");
    let named: std::collections::BTreeSet<u32> = c.map.iter().map(|m| m.2).collect();
    assert_eq!(
        named.len(),
        5,
        "every instruction that may fault has code in the map: {:?}",
        c.map
    );
    for &(s, _, n) in &c.map {
        assert_eq!(c.insn_at(s), Some(n));
    }
}

#[test]
fn x86_64_instructions_match_the_interpreter() {
    use relift_cpu_x86::regs64 as r;
    let fe = relift_cpu_x86::X64;
    let mut rng = Rng(0x0dd0_ba11_5eed_0003);
    let insns: &[&[u8]] = &[
        &[0x48, 0x01, 0xd8],
        &[0x48, 0x29, 0xd8],
        &[0x48, 0x11, 0xd8],
        &[0x48, 0x19, 0xd8],
        &[0x01, 0xd8],
        &[0x66, 0x01, 0xd8],
        &[0x00, 0xd8],
        &[0x48, 0x0f, 0xaf, 0xc3],
        &[0x48, 0xf7, 0xe3],
        &[0x48, 0xf7, 0xeb],
        &[0x48, 0xf7, 0xf3],
        &[0x48, 0xf7, 0xfb],
        &[0xf7, 0xf3],
        &[0x48, 0xd3, 0xe0],
        &[0x48, 0xd3, 0xe8],
        &[0x48, 0xd3, 0xf8],
        &[0x48, 0xd3, 0xc0],
        &[0x48, 0xd3, 0xc8],
        &[0x48, 0xd3, 0xd0],
        &[0x48, 0xd3, 0xd8],
        &[0xd3, 0xe0],
        &[0x66, 0xd3, 0xf8],
        &[0x48, 0x0f, 0xa5, 0xd8],
        &[0x48, 0x0f, 0xad, 0xd8],
        &[0x48, 0x0f, 0xbc, 0xc3],
        &[0x48, 0x0f, 0xbd, 0xc3],
        &[0xf3, 0x48, 0x0f, 0xb8, 0xc3],
        &[0xf3, 0x48, 0x0f, 0xbd, 0xc3],
        &[0xf3, 0x48, 0x0f, 0xbc, 0xc3],
        &[0x48, 0x0f, 0xa3, 0xd8],
        &[0x48, 0x0f, 0xab, 0xd8],
        &[0x48, 0x0f, 0xc8],
        &[0x48, 0x0f, 0x44, 0xc3],
        &[0x0f, 0x9c, 0xc0],
        &[0x48, 0x0f, 0xbe, 0xc3],
        &[0x48, 0x63, 0xc3],
        &[0x0f, 0xb7, 0xc3],
        &[0x48, 0x99],
        &[0x48, 0x8d, 0x44, 0x98, 0x10],
        &[0x48, 0x85, 0xc3],
        &[0x48, 0x39, 0xd8],
        &[0x74, 0x10],
        &[0x7f, 0xf0],
        &[0x48, 0xf7, 0xd8],
        &[0x48, 0xff, 0xc0],
        &[0x0f, 0xa2],
        &[0x48, 0x8b, 0x46, 0x08],
        &[0x48, 0x89, 0x46, 0x10],
        &[0x48, 0x03, 0x46, 0x08],
        &[0x48, 0x01, 0x46, 0x08],
        &[0xf0, 0x48, 0x0f, 0xb1, 0x5e, 0x08],
        &[0xf0, 0x48, 0x0f, 0xc1, 0x5e, 0x08],
        &[0x48, 0x87, 0x5e, 0x08],
        &[0xf0, 0x48, 0x0f, 0xc7, 0x4e, 0x10],
        &[0x53],
        &[0x5b],
        &[0xc3],
        &[0xe8, 0x10, 0x00, 0x00, 0x00],
        &[0xff, 0xd0],
        &[0xff, 0x56, 0x08],
        &[0xc9],
        &[0x0f, 0x10, 0x46, 0x10],
        &[0x0f, 0x11, 0x46, 0x20],
        &[0xf2, 0x0f, 0x58, 0xc1],
        &[0xf3, 0x0f, 0x59, 0xc1],
        &[0xf2, 0x0f, 0x5e, 0xc1],
        &[0xf2, 0x48, 0x0f, 0x2a, 0xc3],
        &[0xf2, 0x48, 0x0f, 0x2c, 0xc1],
        &[0x66, 0x0f, 0x2e, 0xc1],
        &[0x66, 0x0f, 0xfe, 0xc1],
        &[0x66, 0x0f, 0x38, 0x00, 0xc1],
        &[0x0f, 0xc6, 0xc1, 0x1b],
        &[0x66, 0x0f, 0xef, 0xc0],
        &[0x66, 0x48, 0x0f, 0x6e, 0xc3],
        &[0xdd, 0x46, 0x08],
        &[0xd9, 0xee],
        &[0xde, 0xc1],
        &[0xf3, 0xa4],
        &[0xf3, 0xab],
        &[0x0f, 0x0b],
        &[0xcc],
        &[0x0f, 0xae, 0xf0],
        &[0x64, 0x48, 0x8b, 0x04, 0x25, 0x30, 0x00, 0x00, 0x00],
    ];
    let mut tried = 0;
    let mut compiled_none = Vec::new();
    for bytes in insns {
        let Ok(b) = relift_guest::Frontend::lift(&fe, bytes, 0x4000) else {
            panic!("{bytes:02x?} does not lift");
        };
        if let Err(e) = relift_rtjit::lower::check(std::slice::from_ref(&b)) {
            compiled_none.push(format!("{bytes:02x?}: {}", e.0));
            continue;
        }
        let uses_mem = b.insts.iter().any(|i| {
            matches!(
                i.op,
                Op::Load { .. } | Op::Store { .. } | Op::AtomicRmw { .. } | Op::CompareSwap { .. }
            ) || matches!(&i.op, Op::Intrinsic(c) if c.name.contains("str"))
        });
        let n = fe_slots();
        for round in 0..40 {
            let mut regs = vec![0u128; n];
            for (k, d) in relift_guest::Frontend::regs(&fe).decls().iter().enumerate() {
                regs[k] = rng.value(d.width);
            }
            if uses_mem || round % 2 == 0 {
                for g in [r::RSI, r::RDI, r::RSP, r::RBP] {
                    regs[g.index()] = u128::from(BASE + 0x1000 + (rng.next() % 0x100) * 8);
                }
                regs[r::RCX.index()] %= 64;
                regs[r::DF.index()] = 0;
            }
            for g in [r::FS_BASE, r::GS_BASE] {
                regs[g.index()] = u128::from(BASE + 0x8000);
            }
            if uses_mem {
                regs[r::RAX.index()] &= 0xffff_ffff;
            }
            let mut mem = vec![0u8; SIZE];
            for x in &mut mem {
                *x = rng.next() as u8;
            }
            same(
                std::slice::from_ref(&b),
                &regs,
                &mem,
                &format!("{bytes:02x?} round {round}"),
            );
            tried += 1;
        }
    }
    assert!(tried > 2000, "{tried}");
    assert!(compiled_none.is_empty(), "{compiled_none:#?}");
}

#[test]
fn a_region_across_a_branch_and_a_jump_matches_the_interpreter() {
    use relift_cpu_x86::regs64 as r;
    let fe = relift_cpu_x86::X64;
    let code: &[(u64, &[u8])] = &[
        (0x4000, &[0x48, 0x39, 0xd8]),
        (0x4003, &[0x74, 0x03]),
        (0x4005, &[0x48, 0xff, 0xc0]),
        (0x4008, &[0x48, 0xff, 0xc3]),
        (0x400b, &[0xeb, 0x10]),
        (0x401d, &[0x48, 0x01, 0xd8]),
    ];
    let blocks: Vec<Block> = code
        .iter()
        .map(|(pc, b)| relift_guest::Frontend::lift(&fe, b, *pc).expect("lifts"))
        .collect();
    let mut rng = Rng(0x0dd0_ba11_5eed_0004);
    for round in 0..40 {
        let mut regs = vec![0u128; fe_slots()];
        for (k, d) in relift_guest::Frontend::regs(&fe).decls().iter().enumerate() {
            regs[k] = rng.value(d.width);
        }
        if round % 2 == 0 {
            regs[r::RBX.index()] = regs[r::RAX.index()];
        }
        same(&blocks, &regs, &[0u8; 64], &format!("region round {round}"));
    }
}

fn x86_region(code: &[&[u8]]) -> Vec<Block> {
    let fe = relift_cpu_x86::X64;
    let mut pc = 0x4000u64;
    code.iter()
        .map(|b| {
            let blk = relift_guest::Frontend::lift(&fe, b, pc).expect("lifts");
            pc += b.len() as u64;
            blk
        })
        .collect()
}

fn x86_regs(rng: &mut Rng) -> Vec<u128> {
    use relift_cpu_x86::regs64 as r;
    let fe = relift_cpu_x86::X64;
    let mut regs = vec![0u128; fe_slots()];
    for (k, d) in relift_guest::Frontend::regs(&fe).decls().iter().enumerate() {
        regs[k] = rng.value(d.width);
    }
    for g in [r::RSI, r::RDI, r::RSP, r::RBP] {
        regs[g.index()] = u128::from(BASE + 0x1000 + (rng.next() % 0x100) * 8);
    }
    regs[r::DF.index()] = 0;
    regs
}

#[test]
fn flags_read_after_several_flag_setting_instructions_match_the_interpreter() {
    let blocks = x86_region(&[
        &[0x48, 0x01, 0xd8],
        &[0x48, 0xff, 0xc1],
        &[0x48, 0x8b, 0x56, 0x08],
        &[0x48, 0x29, 0xd3],
        &[0x48, 0x11, 0xc8],
        &[0x48, 0x89, 0x46, 0x10],
        &[0x48, 0xd3, 0xe3],
        &[0x0f, 0x92, 0xc2],
        &[0x48, 0x0f, 0x4c, 0xc3],
        &[0x48, 0xf7, 0xd9],
        &[0x72, 0x02],
        &[0x48, 0x19, 0xd0],
    ]);
    let mut rng = Rng(0x0dd0_ba11_5eed_0005);
    for round in 0..200 {
        let mut regs = x86_regs(&mut rng);
        if round % 4 == 0 {
            regs[relift_cpu_x86::regs64::RCX.index()] &= !0x3f;
        }
        let mut mem = vec![0u8; SIZE];
        for x in &mut mem {
            *x = rng.next() as u8;
        }
        same(&blocks, &regs, &mem, &format!("flags round {round}"));
    }
}

#[test]
fn a_region_stopped_mid_way_sees_exact_flags_and_registers() {
    let head: [&[u8]; 4] = [
        &[0x48, 0xc7, 0xc0, 0xff, 0xff, 0xff, 0xff],
        &[0x48, 0x83, 0xc0, 0x01],
        &[0xba, 0x7f, 0x00, 0x00, 0x00],
        &[0xfe, 0xc2],
    ];
    let mut rng = Rng(0x0dd0_ba11_5eed_0006);
    for (stop, what) in [
        (&[0x0f, 0xa2][..], "cpuid"),
        (&[0x48, 0xf7, 0xf3][..], "div"),
    ] {
        let mut code = head.to_vec();
        code.push(stop);
        code.push(&[0x48, 0xff, 0xc0]);
        let blocks = x86_region(&code);
        for round in 0..20 {
            let mut regs = x86_regs(&mut rng);
            regs[relift_cpu_x86::regs64::RBX.index()] = 0;
            let (mut r1, mut m1) = (regs.clone(), vec![0u8; 64]);
            let a = run_interp(&blocks, &mut r1, &mut m1);
            assert!(
                matches!(a.0, Stop::Error(4) | Stop::Guard(4)),
                "{what}: {a:?}"
            );
            same(&blocks, &regs, &[0u8; 64], &format!("{what} round {round}"));
        }
    }
}

fn fe_slots() -> usize {
    relift_guest::Frontend::regs(&relift_cpu_x86::X64).len()
}

fn backend(opt: Opt) -> Result<Backend, relift_rtjit::Error> {
    let be = Backend::host_with(true)?;
    match opt {
        Opt::None => be.unoptimized(),
        Opt::Quick => Backend::quick(true),
        Opt::Speed => Ok(be),
    }
}
