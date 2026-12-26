//! Memory operations on a little-endian test CPU.

use std::collections::HashMap;
use std::rc::Rc;

use relift_ir::{Builder, Endian, Flow, Next, Order, Reg, RegDecl, RegFile, Width};

use crate::arch::{Arch, Insn, kind_of};
use crate::engine::{Engine, Limits};
use crate::val::Val;

const R0: Reg = Reg(0);
const R1: Reg = Reg(1);
const SP: Reg = Reg(2);

static DECLS: [RegDecl; 4] = [
    RegDecl {
        name: "r0",
        width: Width::W16,
    },
    RegDecl {
        name: "r1",
        width: Width::W16,
    },
    RegDecl {
        name: "sp",
        width: Width::W16,
    },
    RegDecl {
        name: "f",
        width: Width::W1,
    },
];

const CELL: u64 = 0x8000;
const OUT: u64 = 0x200;
fn regs() -> RegFile {
    RegFile::new("toy16", &DECLS)
}

/// A 16-bit little-endian CPU whose instructions are IR blocks: code and
/// ROM below `0x8000`, RAM above.
struct Toy {
    rom: Vec<u8>,
    code: HashMap<u64, Rc<Insn>>,
}

impl Toy {
    fn new() -> Toy {
        Toy {
            rom: Vec::new(),
            code: HashMap::new(),
        }
    }
    fn put(&mut self, pc: u64, f: impl FnOnce(Builder) -> (Builder, Next, Flow)) {
        let (b, next, flow) = f(Builder::new(regs(), Width::W16, pc));
        let block = b.finish(2, relift_ir::Exit { next, flow });
        let kind = kind_of(&block, pc, 2, false);
        self.code.insert(
            pc,
            Rc::new(Insn {
                block,
                len: 2,
                kind,
            }),
        );
    }
}

impl Arch for Toy {
    fn aw(&self) -> u32 {
        16
    }
    fn big(&self) -> bool {
        false
    }
    fn sp(&self) -> u16 {
        SP.0
    }
    fn arg_slots(&self) -> &'static [u16] {
        &[]
    }
    fn aligned(&self, _slot: u8) -> bool {
        false
    }
    fn lift(&self, pc: u64) -> Option<Rc<Insn>> {
        self.code.get(&pc).cloned()
    }
    fn insn_addr(&self, pc: u64) -> Option<u32> {
        u32::try_from(pc).ok()
    }
    fn code(&self, a: u32) -> bool {
        a < 0x8000
    }
    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let a = a as usize;
        let b = self.rom.get(a..a + usize::from(size))?;
        Some(b.iter().rev().fold(0, |v, x| (v << 8) | u32::from(*x)))
    }
    fn ram(&self, a: u32) -> Option<u32> {
        (0x8000..0x1_0000).contains(&a).then_some(a)
    }
    fn entry(&self) -> Vec<Val> {
        vec![Val::Top, Val::Top, Val::Sp(0), Val::Top]
    }
    fn fixup(&self, _regs: &mut [Val]) {}
    fn halts(&self, _name: &str, _args: &[Val]) -> bool {
        false
    }
    fn halt(&self) -> Option<u64> {
        None
    }
    fn low(&self) -> u32 {
        0
    }
}

fn reload(io: Option<bool>, endian: Endian) -> Val {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let addr = b.konst(Width::W16, u128::from(CELL));
        let v = b.konst(Width::W16, 0x1234);
        b.store(addr, v, Endian::Little, Order::Plain);
        if let Some(io) = io {
            let alias = b.get(R1);
            let x = b.konst(Width::W16, 0);
            if io {
                b.io_store(alias, x, Endian::Little, relift_ir::IoKind::Any);
            } else {
                b.store(alias, x, Endian::Little, Order::Plain);
            }
        }
        let read = b.load(addr, Width::W16, endian, Order::Plain);
        b.set(R0, read);
        (b, Next::Const(OUT), Flow::Jump)
    });
    let mut e = Engine::new(&t, Vec::new(), Limits { steps: 100 });
    let mut st = crate::eval::State {
        regs: t.entry(),
        mem: Default::default(),
    };
    st.regs[1] = Val::In(1, 0);
    crate::eval::run(&t, &t.code[&0x100].block, &st, &mut e)
        .state
        .regs[0]
        .clone()
}

#[test]
fn opposite_endian_load_reverses_the_saved_bytes() {
    assert_eq!(reload(None, Endian::Big), Val::K(0x3412));
}

#[test]
fn indirect_store_may_alias_saved_bytes() {
    assert_ne!(reload(Some(false), Endian::Little), Val::K(0x1234));
}

#[test]
fn indirect_io_store_may_alias_saved_bytes() {
    assert_ne!(reload(Some(true), Endian::Little), Val::K(0x1234));
}
