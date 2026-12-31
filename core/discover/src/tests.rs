//! Compare-bounded jump tables on small programs of a CPU made of IR:
//! the compare sets a flag slot in one instruction and a conditional
//! branch reads it in another.

use std::collections::{BTreeSet, HashMap};
use std::rc::Rc;

use relift_ir::{
    BinOp, Builder, CmpOp, Endian, Flow, Next, Order, Reg, RegDecl, RegFile, Value, Width,
};

use crate::arch::{Arch, Insn, kind_of};
use crate::engine::{Engine, Limits};
use crate::val::Val;

const R0: Reg = Reg(0);
const R1: Reg = Reg(1);
const SP: Reg = Reg(2);
const F: Reg = Reg(3);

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

const TABLE: u64 = 0x1000;
const CELL: u64 = 0x8000;
const OUT: u64 = 0x200;
const CASES: [u16; 5] = [0x300, 0x310, 0x320, 0x330, 0x340];

fn regs() -> RegFile {
    RegFile::new("toy16", &DECLS)
}

/// A 16-bit little-endian CPU whose instructions are IR blocks: code and
/// ROM below `0x8000`, RAM above.
struct Toy {
    rom: Vec<u8>,
    code: HashMap<u64, Rc<Insn>>,
    addr: Width,
    isolated: bool,
}

impl Toy {
    fn new() -> Toy {
        let mut rom = vec![0u8; 0x8000];
        let mut entries: Vec<u16> = CASES.to_vec();
        entries.push(0x7FF0);
        for (i, e) in entries.iter().enumerate() {
            let a = TABLE as usize + 2 * i;
            rom[a..a + 2].copy_from_slice(&e.to_le_bytes());
        }
        let mut t = Toy {
            rom,
            code: HashMap::new(),
            addr: Width::W16,
            isolated: false,
        };
        for pc in CASES.iter().map(|c| u64::from(*c)).chain([OUT]) {
            t.put(pc, |b| (b, Next::Const(pc), Flow::Jump));
        }
        t
    }

    fn put(&mut self, pc: u64, f: impl FnOnce(Builder) -> (Builder, Next, Flow)) {
        let (b, next, flow) = f(Builder::new(regs(), self.addr, pc));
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

    fn set_flag(&mut self, pc: u64, f: impl Fn(&mut Builder) -> Value) {
        self.put(pc, |mut b| {
            let c = f(&mut b);
            b.set(F, c);
            (b, Next::Const(pc + 2), Flow::Jump)
        });
    }

    fn branch(&mut self, pc: u64, taken: u64, not_taken: u64) {
        self.put(pc, |mut b| {
            let cond = b.get(F);
            (
                b,
                Next::Select {
                    cond,
                    taken,
                    not_taken,
                },
                Flow::Jump,
            )
        });
    }

    fn jump_table(&mut self, pc: u64, index: impl Fn(&mut Builder) -> Value) {
        self.put(pc, |mut b| {
            let i = index(&mut b);
            let one = b.konst(Width::W16, 1);
            let off = b.bin(BinOp::Shl, i, one);
            let base = b.konst(Width::W16, u128::from(TABLE));
            let a = b.add(base, off);
            let t = b.load(a, Width::W16, Endian::Little, Order::Plain);
            (b, Next::Dynamic(t), Flow::Jump)
        });
    }

    fn targets(&self, site: u64) -> (BTreeSet<u32>, BTreeSet<u32>) {
        let mut e = Engine::new(self, Vec::new(), Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        let t = e.indirect.get(&site).map(|s| s.targets.clone());
        (t.unwrap_or_default(), e.found.keys().copied().collect())
    }
}

impl Arch for Toy {
    fn isolated_ram(&self) -> bool {
        self.isolated
    }
    fn aw(&self) -> u32 {
        self.addr.bits()
    }
    fn big(&self) -> bool {
        false
    }
    fn sp(&self) -> u16 {
        SP.0
    }
    fn arg_slots(&self) -> &'static [u16] {
        &[R0.0]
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
        a < 0x8000 || self.code.contains_key(&u64::from(a))
    }
    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let a = a as usize;
        let b = self.rom.get(a..a + usize::from(size))?;
        Some(b.iter().rev().fold(0, |v, x| (v << 8) | u32::from(*x)))
    }
    fn image_len(&self) -> usize {
        self.rom.len()
    }

    fn immutable_byte(&self, a: u32) -> Option<u8> {
        self.rom.get(a as usize).copied()
    }
    fn ram(&self, a: u32) -> Option<u32> {
        ((0x8000..0x1_0000).contains(&a) || (0x0C00_8000..0x0C01_0000).contains(&a)).then_some(a)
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

fn cmp_k(b: &mut Builder, op: CmpOp, x: Value, k: u16) -> Value {
    let k = b.konst(Width::W16, u128::from(k));
    b.cmp(op, x, k)
}

fn as_flag(b: &mut Builder, c: Value) -> Value {
    let one = b.konst(Width::W1, 1);
    let zero = b.konst(Width::W1, 0);
    b.select(c, one, zero)
}

fn cases(n: usize) -> BTreeSet<u32> {
    CASES[..n].iter().map(|c| u32::from(*c)).collect()
}

#[test]
fn cached_lifts_keep_the_block_address_and_image_identity() {
    use crate::arch::LiftCache;
    let image = Toy::new();
    let cache = LiftCache::default();
    let insn = cache.get(OUT, || image.lift(OUT)).unwrap();
    let same = cache.get(OUT, || panic!("lifted twice")).unwrap();
    assert!(Rc::ptr_eq(&insn, &same));
    let continuation = OUT | (1 << 32);
    assert!(cache.get(continuation, || None).is_none());
    assert!(
        cache
            .get(continuation, || panic!("retried a miss"))
            .is_none()
    );
    let remapped = LiftCache::default();
    assert!(remapped.get(continuation, || Some(insn)).is_some());
}

#[test]
fn direct_arithmetic_keeps_only_the_expression_a_table_needs() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let mut v = b.konst(Width::W16, 0x4012);
        let one = b.konst(Width::W16, 1);
        for _ in 0..32 {
            v = b.add(v, one);
        }
        let base = b.konst(Width::W16, 0x4030);
        let count = b.bin(BinOp::Sub, v, base);
        b.set(R1, count);
        (b, Next::Const(0x102), Flow::Jump)
    });
    t.set_flag(0x102, |b| {
        let r = b.get(R0);
        let bound = b.get(R1);
        b.cmp(CmpOp::Ult, r, bound)
    });
    t.branch(0x104, 0x106, OUT);
    t.jump_table(0x106, |b| b.get(R0));
    let (targets, _) = t.targets(0x106);
    assert_eq!(targets, cases(2));
}

#[test]
fn byte_index_proof_distinguishes_surplus_discovery_seeds() {
    let mut t = Toy::new();
    for i in 0..257 {
        let a = TABLE as usize + 2 * i;
        let v = if i == 256 { CASES[2] } else { CASES[i % 2] };
        t.rom[a..a + 2].copy_from_slice(&v.to_le_bytes());
    }
    t.jump_table(0x100, |b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let byte = b.load(a, Width::W8, Endian::Little, Order::Plain);
        b.zext(byte, Width::W16)
    });
    let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
    e.root(0x100, "reset");
    e.run();
    let site = &e.indirect[&0x100];
    assert_eq!(site.targets, cases(3));
    assert_eq!(site.proven, cases(2));
    assert!(e.found.contains_key(&0x320));
    assert!(!site.unresolved());
}

#[test]
fn a_pushed_table_entry_needs_an_isolated_stack() {
    for (io, isolated) in [(false, false), (false, true), (true, true)] {
        let mut t = Toy::new();
        t.isolated = isolated;
        t.set_flag(0x100, |b| {
            let r = b.get(R0);
            cmp_k(b, CmpOp::Ult, r, 2)
        });
        t.branch(0x102, 0x104, OUT);
        t.put(0x104, |mut b| {
            let r = b.get(R0);
            let i = b.add(r, r);
            let base = b.konst(Width::W16, u128::from(TABLE));
            let addr = b.add(base, i);
            let v = b.load(addr, Width::W16, Endian::Little, Order::Plain);
            let sp = b.get(SP);
            b.store(sp, v, Endian::Little, Order::Plain);
            (b, Next::Const(0x106), Flow::Jump)
        });
        t.put(0x106, |mut b| {
            let sp = b.get(SP);
            let v = if io {
                b.io_load(sp, Width::W16, Endian::Little, relift_ir::IoKind::Any)
            } else {
                b.load(sp, Width::W16, Endian::Little, Order::Plain)
            };
            (b, Next::Dynamic(v), Flow::Return)
        });
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        let site = &e.indirect[&0x106];
        assert_eq!(site.unresolved(), io || !isolated);
        if !io && isolated {
            assert_eq!(site.proven, cases(2));
        }
    }
}

#[test]
fn an_unbounded_table_reads_every_plausible_entry() {
    let mut t = Toy::new();
    t.jump_table(0x100, |b| b.get(R0));
    let (got, _) = t.targets(0x100);
    assert_eq!(got, cases(5));
}

#[test]
fn an_unsigned_bound_in_a_register_reads_exactly_its_entries() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let r = b.get(R0);
        cmp_k(b, CmpOp::Ult, r, 3)
    });
    t.branch(0x102, 0x104, OUT);
    t.jump_table(0x104, |b| b.get(R0));
    let (got, found) = t.targets(0x104);
    assert_eq!(got, cases(3));
    assert!(
        !found.contains(&0x330) && !found.contains(&0x340),
        "{found:?}"
    );
}

#[test]
fn an_inverted_unsigned_bound_constrains_the_not_taken_edge() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let r = b.get(R0);
        let c = cmp_k(b, CmpOp::Ule, r, 1);
        let k = b.konst(Width::W1, 1);
        b.xor(c, k)
    });
    t.branch(0x102, OUT, 0x104);
    t.put(0x104, |mut b| {
        let r = b.get(R0);
        b.set(R1, r);
        (b, Next::Const(0x106), Flow::Jump)
    });
    t.jump_table(0x106, |b| b.get(R1));
    let (got, _) = t.targets(0x106);
    assert_eq!(got, cases(2));
}

#[test]
fn a_signed_bound_needs_both_checks() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let r = b.get(R0);
        let c = cmp_k(b, CmpOp::Slt, r, 0);
        as_flag(b, c)
    });
    t.branch(0x102, OUT, 0x104);
    t.set_flag(0x104, |b| {
        let r = b.get(R0);
        let c = cmp_k(b, CmpOp::Sle, r, 3);
        as_flag(b, c)
    });
    t.branch(0x106, 0x108, OUT);
    t.jump_table(0x108, |b| b.get(R0));
    let (got, _) = t.targets(0x108);
    assert_eq!(got, cases(4));

    let mut half = Toy::new();
    half.set_flag(0x100, |b| {
        let r = b.get(R0);
        let c = cmp_k(b, CmpOp::Sle, r, 1);
        as_flag(b, c)
    });
    half.branch(0x102, 0x104, OUT);
    half.jump_table(0x104, |b| b.get(R0));
    let (got, _) = half.targets(0x104);
    assert_eq!(got, cases(5), "a negative index is not excluded");
}

#[test]
fn a_bound_on_a_memory_slot_requires_isolation() {
    for isolated in [false, true] {
        let mut t = Toy::new();
        t.isolated = isolated;
        t.set_flag(0x100, |b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            let v = b.load(a, Width::W16, Endian::Little, Order::Plain);
            cmp_k(b, CmpOp::Ult, v, 2)
        });
        t.branch(0x102, 0x104, OUT);
        t.jump_table(0x104, |b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            b.load(a, Width::W16, Endian::Little, Order::Plain)
        });
        let (got, _) = t.targets(0x104);
        assert_eq!(got, cases(2));
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        assert_eq!(e.indirect[&0x104].unresolved(), !isolated);
    }
}

#[test]
fn a_store_to_the_slot_after_the_check_drops_the_bound() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let v = b.load(a, Width::W16, Endian::Little, Order::Plain);
        cmp_k(b, CmpOp::Ult, v, 2)
    });
    t.branch(0x102, 0x104, OUT);
    t.put(0x104, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let r = b.get(R1);
        b.store(a, r, Endian::Little, Order::Plain);
        (b, Next::Const(0x106), Flow::Jump)
    });
    t.jump_table(0x106, |b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        b.load(a, Width::W16, Endian::Little, Order::Plain)
    });
    let (got, _) = t.targets(0x106);
    assert_eq!(got, cases(5));
}

#[test]
fn a_register_written_after_the_check_drops_the_bound() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let r = b.get(R0);
        cmp_k(b, CmpOp::Ult, r, 2)
    });
    t.branch(0x102, 0x104, OUT);
    t.put(0x104, |mut b| {
        let r = b.get(R1);
        b.set(R0, r);
        (b, Next::Const(0x106), Flow::Jump)
    });
    t.jump_table(0x106, |b| b.get(R0));
    let (got, _) = t.targets(0x106);
    assert_eq!(got, cases(5));
}

#[test]
fn paths_that_meet_with_different_bounds_read_the_whole_table() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let r = b.get(R0);
        cmp_k(b, CmpOp::Ult, r, 2)
    });
    t.branch(0x102, 0x10A, 0x104);
    t.set_flag(0x104, |b| {
        let r = b.get(R0);
        cmp_k(b, CmpOp::Ult, r, 4)
    });
    t.branch(0x106, 0x10A, OUT);
    t.jump_table(0x10A, |b| b.get(R0));
    let (got, _) = t.targets(0x10A);
    assert_eq!(got, cases(5));
}

fn reload(io: Option<bool>, endian: Endian) -> Val {
    let mut t = Toy::new();
    t.isolated = true;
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
        facts: Default::default(),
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

#[test]
fn or_of_ranges_selects_only_matching_entries() {
    let mut t = Toy::new();
    t.set_flag(0x100, |b| {
        let x = b.get(R0);
        let a = cmp_k(b, CmpOp::Ult, x, 2);
        let b1 = cmp_k(b, CmpOp::Ule, x, 4);
        let b2 = cmp_k(b, CmpOp::Ule, x, 2);
        let d = b.xor(b1, b2);
        b.bin(BinOp::Or, a, d)
    });
    t.branch(0x102, 0x104, OUT);
    t.jump_table(0x104, |b| b.get(R0));
    let mut want = cases(5);
    want.remove(&0x320);
    assert_eq!(t.targets(0x104).0, want);
}

#[test]
fn a_different_endian_or_an_aliasing_write_invalidates_a_memory_guard() {
    for write in [None, Some(false), Some(true)] {
        let mut t = Toy::new();
        t.isolated = true;
        t.set_flag(0x100, |b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            let x = b.load(a, Width::W16, Endian::Little, Order::Plain);
            cmp_k(b, CmpOp::Ult, x, 2)
        });
        t.branch(0x102, 0x104, OUT);
        t.put(0x104, |mut b| {
            if let Some(io) = write {
                let alias = b.get(R1);
                let v = b.get(R0);
                if io {
                    b.io_store(alias, v, Endian::Little, relift_ir::IoKind::Any);
                } else {
                    b.store(alias, v, Endian::Little, Order::Plain);
                }
            }
            (b, Next::Const(0x106), Flow::Jump)
        });
        t.jump_table(0x106, |b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            let order = if write.is_some() {
                Endian::Little
            } else {
                Endian::Big
            };
            b.load(a, Width::W16, order, Order::Plain)
        });
        let mut e = Engine::new(&t, Vec::new(), Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        let site = &e.indirect[&0x106];
        assert!(site.unresolved(), "{write:?} {site:?}");
        assert!(!site.how.contains("bounded"));
        assert_eq!(site.targets, cases(5));
    }
}

#[test]
fn a_table_larger_than_a_probe_window_includes_its_last_target() {
    let mut t = Toy::new();
    let n = 5000;
    for i in 0..n {
        let addr = TABLE as usize + 2 * i;
        let v = if i + 1 == n { CASES[1] } else { CASES[0] };
        t.rom[addr..addr + 2].copy_from_slice(&v.to_le_bytes());
    }
    t.set_flag(0x100, |b| {
        let x = b.get(R0);
        cmp_k(b, CmpOp::Ult, x, n as u16)
    });
    t.branch(0x102, 0x104, OUT);
    t.jump_table(0x104, |b| b.get(R0));
    let (got, _) = t.targets(0x104);
    assert_eq!(got, cases(2));
}

#[test]
fn a_watched_slot_has_seeds_but_no_complete_write_set() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let x = b.load(a, Width::W16, Endian::Little, Order::Plain);
        (b, Next::Dynamic(x), Flow::Jump)
    });
    let mut e = Engine::new(&t, Vec::new(), Limits { steps: 100_000 });
    e.stores
        .entry(crate::engine::Key::Ram(CELL as u32, 2))
        .or_default()
        .insert(0x300);
    e.root(0x100, "reset");
    e.run();
    let site = &e.indirect[&0x100];
    assert_eq!(site.targets, BTreeSet::from([0x300]));
    assert!(e.found.contains_key(&0x300));
    assert!(site.unresolved());
}

#[test]
fn little_endian_straddled_callbacks_use_the_full_ram_key() {
    for base in [0x9000_u32, 0x0C00_9000] {
        for longs in [false, true] {
            let mut t = Toy::new();
            t.addr = Width::W32;
            t.put(0x0300_0000, |b| (b, Next::Const(0x0300_0000), Flow::Jump));
            t.put(0x100, |mut b| {
                let cell = b.konst(Width::W32, u128::from(CELL));
                let record = b.load(cell, Width::W32, Endian::Little, Order::Plain);
                let off = b.konst(Width::W32, 6);
                let field = b.bin(BinOp::Add, record, off);
                let target = b.load(field, Width::W32, Endian::Little, Order::Plain);
                (b, Next::Dynamic(target), Flow::Jump)
            });
            t.put(0x180, |mut b| {
                let mut write = |addr: u32, width, v| {
                    let a = b.konst(Width::W32, u128::from(addr));
                    let value = b.konst(width, v);
                    b.store(a, value, Endian::Little, Order::Plain);
                };
                write(CELL as u32, Width::W32, u128::from(base));
                if longs {
                    write(base + 4, Width::W32, 0x0300_0120);
                    write(base + 8, Width::W32, 0x0456_0000);
                } else {
                    write(base + 6, Width::W16, 0x300);
                    write(base + 8, Width::W16, 0);
                }
                (b, Next::Const(0x180), Flow::Jump)
            });
            let mut e = Engine::new(&t, Vec::new(), Limits { steps: 1000 });
            e.root(0x100, "reader");
            e.root(0x180, "writer");
            e.run();
            assert!(!e.truncated);
            assert_eq!(e.indirect[&0x100].targets, BTreeSet::from([0x300]));
            assert!(e.indirect[&0x100].unresolved());
            assert!(e.found.contains_key(&0x300));
            assert!(!e.found.contains_key(&0x0300_0000));
        }
    }
}

#[test]
fn wide_pointer_checks_do_not_enumerate_the_address_space() {
    for (op, k) in [(CmpOp::Ne, 0), (CmpOp::Ult, 0xF000_0000)] {
        let mut t = Toy::new();
        t.addr = Width::W32;
        let ptr = |b: &mut Builder| {
            let a = b.konst(Width::W32, u128::from(CELL));
            let x = b.load(a, Width::W32, Endian::Little, Order::Plain);
            let zero = b.konst(Width::W32, 0);
            b.bin(BinOp::Xor, x, zero)
        };
        t.set_flag(0x100, |b| {
            let x = ptr(b);
            let bound = b.konst(Width::W32, k);
            b.cmp(op, x, bound)
        });
        t.branch(0x102, 0x104, OUT);
        t.put(0x104, |mut b| {
            let x = ptr(&mut b);
            (b, Next::Dynamic(x), Flow::Jump)
        });
        let mut e = Engine::new(&t, Vec::new(), Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        assert!(e.indirect[&0x104].unresolved());
    }
}

#[test]
fn table_requires_a_proven_complete_extent_and_code() {
    for (n, bound, invalid, known) in [
        (3, 3, false, true),
        (2, 3, false, false),
        (3, 3, true, false),
        (3, 0, false, false),
    ] {
        let mut t = Toy::new();
        t.rom.truncate(TABLE as usize + 2 * n);
        if invalid {
            t.code.remove(&0x310);
        }
        if bound != 0 {
            t.set_flag(0x100, |b| {
                let x = b.get(R0);
                cmp_k(b, CmpOp::Ult, x, bound)
            });
            t.branch(0x102, 0x104, OUT);
        } else {
            t.put(0x100, |b| (b, Next::Const(0x104), Flow::Jump));
        }
        t.jump_table(0x104, |b| b.get(R0));
        let mut e = Engine::new(&t, Vec::new(), Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        let site = &e.indirect[&0x104];
        assert_eq!(site.how.contains("unproven-table"), !known, "{site:?}");
        assert_eq!(site.how.contains("bounded"), known);
        if known {
            assert_eq!(site.targets, cases(3));
        }
    }
}
#[test]
fn volatile_constants_are_only_seeds() {
    for stack in [false, true] {
        for (indirect, call) in [(false, false), (true, false), (true, true)] {
            let mut t = Toy::new();
            let address = |b: &mut Builder| {
                if stack {
                    b.get(SP)
                } else {
                    b.konst(Width::W16, u128::from(CELL))
                }
            };
            t.put(0x100, |mut b| {
                let a = address(&mut b);
                let v = b.konst(Width::W16, 0x300);
                b.store(a, v, Endian::Little, Order::Plain);
                (b, Next::Const(0x102), Flow::Jump)
            });
            t.put(0x102, |mut b| {
                let a = address(&mut b);
                let v = b.load(a, Width::W16, Endian::Little, Order::Plain);
                if indirect {
                    b.set(R0, v);
                    (
                        b,
                        Next::Const(0x104),
                        if call {
                            Flow::Call { ret: OUT }
                        } else {
                            Flow::Jump
                        },
                    )
                } else {
                    (b, Next::Dynamic(v), Flow::Jump)
                }
            });
            t.put(0x104, |mut b| {
                let r = b.get(R0);
                let k = b.konst(Width::W16, 0x10);
                let x = b.add(r, k);
                (b, Next::Dynamic(x), Flow::Jump)
            });
            let mut e = Engine::new(&t, Vec::new(), Limits { steps: 100_000 });
            e.root(0x100, "reset");
            e.run();
            let (pc, dst) = if indirect {
                (0x104, 0x310)
            } else {
                (0x102, 0x300)
            };
            assert!(e.found.contains_key(&dst));
            let site = e
                .indirect
                .get(&pc)
                .expect("a volatile jump must be reported");
            assert!(site.unresolved());
            assert!(site.proven.is_empty());
            assert_eq!(site.targets, BTreeSet::from([dst]));
        }
    }
}
#[test]
fn a_folded_seed_does_not_change_the_walk_or_prove_a_target() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let v = b.konst(Width::W16, 0);
        b.store(a, v, Endian::Little, Order::Plain);
        (b, Next::Const(0x102), Flow::Jump)
    });
    t.put(0x102, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let v = b.load(a, Width::W16, Endian::Little, Order::Plain);
        b.set(R0, v);
        (b, Next::Const(0x104), Flow::Jump)
    });
    t.set_flag(0x104, |b| {
        let r = b.get(R0);
        cmp_k(b, CmpOp::Ult, r, 2)
    });
    t.branch(0x106, 0x108, OUT);
    t.jump_table(0x108, |b| b.get(R0));
    let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
    e.root(0x100, "reset");
    e.run();
    let site = &e.indirect[&0x108];
    assert!(site.proven.is_empty());
    assert!(site.unresolved());
    assert!(e.found.contains_key(&0x300));
    assert!(!e.found.contains_key(&0x310));
    assert!(!e.found.contains_key(&(OUT as u32)));
}

#[test]
fn two_hardware_reads_in_one_block_have_distinct_symbols() {
    for reload in [false, true] {
        let mut t = Toy::new();
        t.put(0x100, |mut b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            let x = b.load(a, Width::W16, Endian::Little, Order::Plain);
            let y = if reload {
                b.load(a, Width::W16, Endian::Little, Order::Plain)
            } else {
                x
            };
            let c = cmp_k(&mut b, CmpOp::Ult, x, 2);
            b.set(F, c);
            b.set(R0, y);
            (b, Next::Const(0x102), Flow::Jump)
        });
        t.branch(0x102, 0x104, OUT);
        t.jump_table(0x104, |b| b.get(R0));
        let (got, _) = t.targets(0x104);
        assert_eq!(got, cases(2));
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        assert_eq!(e.indirect[&0x104].unresolved(), reload);
    }
}
#[test]
fn an_open_site_survives_an_equal_constant_merge_and_another_round() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let v = b.konst(Width::W16, 0x300);
        b.set(R0, v);
        (b, Next::Const(0x108), Flow::Jump)
    });
    t.put(0x102, |mut b| {
        let a = b.get(SP);
        let v = b.konst(Width::W16, 0x300);
        b.store(a, v, Endian::Little, Order::Plain);
        let x = b.load(a, Width::W16, Endian::Little, Order::Plain);
        b.set(R0, x);
        (b, Next::Const(0x108), Flow::Jump)
    });
    t.put(0x108, |mut b| {
        let v = b.get(R0);
        (b, Next::Dynamic(v), Flow::Jump)
    });

    let mut prior = Default::default();
    for (i, roots) in [&[0x100, 0x102][..], &[0x100][..]].into_iter().enumerate() {
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        for &root in roots {
            e.root(root, "reset");
        }
        e.run_round(&mut prior);
        let site = e
            .indirect
            .get(&0x108)
            .unwrap_or_else(|| panic!("lost open site in round {i}"));
        assert!(site.unresolved());
        assert_eq!(site.targets, BTreeSet::from([0x300]));
    }
}

#[test]
fn a_merged_unknown_keeps_the_concrete_arm_as_a_seed() {
    let mut t = Toy::new();
    t.put(0x110, |b| (b, Next::Const(0x130), Flow::Jump));
    t.put(0x120, |mut b| {
        let v = b.konst(Width::W16, 0x300);
        b.set(R0, v);
        (b, Next::Const(0x130), Flow::Jump)
    });
    t.put(0x130, |mut b| {
        let x = b.get(R0);
        (b, Next::Dynamic(x), Flow::Jump)
    });
    t.put(0x300, |mut b| {
        let x = b.get(R1);
        (b, Next::Dynamic(x), Flow::Jump)
    });
    for (taken, other) in [(0x110, 0x120), (0x120, 0x110)] {
        t.branch(0x100, taken, other);
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        assert!(!e.truncated);
        let site = &e.indirect[&0x130];
        assert!(site.unresolved());
        assert!(site.proven.is_empty());
        assert_eq!(site.targets, BTreeSet::from([0x300]));
        assert!(e.found.contains_key(&0x300));
        assert!(e.indirect[&0x300].unresolved());
    }
}

#[test]
fn stored_target_join() {
    let mut t = Toy::new();

    t.put(0x110, |b| (b, Next::Const(0x130), Flow::Jump));
    t.put(0x120, |mut b| {
        let v = b.konst(Width::W16, 0x300);
        b.set(R0, v);
        (b, Next::Const(0x130), Flow::Jump)
    });
    t.put(0x130, |mut b| {
        let v = b.get(R0);
        let a = b.konst(Width::W16, u128::from(CELL));
        b.store(a, v, Endian::Little, Order::Plain);
        (b, Next::Const(0x132), Flow::Jump)
    });
    t.put(0x132, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let v = b.load(a, Width::W16, Endian::Little, Order::Plain);
        (b, Next::Dynamic(v), Flow::Jump)
    });
    for (taken, other) in [(0x110, 0x120), (0x120, 0x110)] {
        t.branch(0x100, taken, other);
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        assert!(!e.truncated);
        let site = &e.indirect[&0x132];
        assert!(site.unresolved());
        assert!(site.proven.is_empty());
        assert_eq!(site.targets, BTreeSet::from([0x300]));
        assert_eq!(
            e.found.keys().copied().collect::<BTreeSet<_>>(),
            BTreeSet::from([0x100, 0x110, 0x120, 0x130, 0x132, 0x300])
        );
    }
}

use crate::engine::mapped::{self, Fetch, Map, Mapping, Site};

impl Map for Toy {
    fn source(&self, pc: u64, bank: Option<u32>) -> Option<u32> {
        if self.window(pc) { bank } else { Some(2) }
    }
    fn window(&self, pc: u64) -> bool {
        pc == OUT
    }
    fn banks(&self) -> u32 {
        2
    }
    fn fetch(&self, pc: u64, bank: Option<u32>) -> Option<Fetch> {
        Some(Fetch {
            block: self.lift(pc)?.block.clone(),
            bytes: vec![self.source(pc, bank)? as u8],
            interrupt_return: false,
            resume: None,
        })
    }
    fn byte(&self, a: u32, _: Option<u32>) -> Option<u8> {
        self.rom(a, 1).map(|v| v as u8)
    }
    fn write(&self, m: &mut Mapping, range: std::ops::RangeInclusive<u32>, value: Option<u32>) {
        if range.contains(&0x7000) {
            m.bank = value.map(|x| x & 1);
        }
    }
    fn masked(&self, m: Mapping, _: &[Val]) -> u32 {
        m.masked
    }
}

#[test]
fn a_banked_root_does_not_limit_an_independent_unknown_jump() {
    let mut t = Toy::new();
    t.put(0x100, |b| (b, Next::Const(0x100), Flow::Jump));
    t.put(0x110, |b| (b, Next::Const(OUT), Flow::Jump));
    t.put(OUT, |b| (b, Next::Const(OUT), Flow::Jump));
    let walk = |extra: &[(u64, Option<u32>)]| {
        mapped::discover_banked(
            &t,
            (0x100, Mapping::default()),
            &[],
            extra,
            Limits { steps: u64::MAX },
            mapped::Lifts::Stream,
        )
    };
    let root = (OUT, Some(1));
    assert_eq!(walk(&[root]).banks, BTreeSet::from([1]));
    let both = walk(&[root, (0x110, None)]);
    assert_eq!(both.banks, BTreeSet::from([0, 1]));
    assert!(both.fanout.contains(&(OUT as u32)));
}

#[test]
fn mapped_irq_replays_fanout_only_when_unmasked() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let zero = b.konst(Width::W8, 0);
        b.store(a, zero, Endian::Little, Order::Plain);
        b.sync();
        (b, Next::Const(0x102), Flow::Jump)
    });
    t.put(0x102, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let zero = b.konst(Width::W8, 0);
        let v = b.load(a, Width::W8, Endian::Little, Order::Plain);
        let cond = b.cmp(CmpOp::Eq, v, zero);
        (
            b,
            Next::Select {
                cond,
                taken: 0x110,
                not_taken: OUT,
            },
            Flow::Jump,
        )
    });
    t.put(0x120, |mut b| {
        let a = b.konst(Width::W16, u128::from(CELL));
        let one = b.konst(Width::W8, 1);
        b.store(a, one, Endian::Little, Order::Plain);
        (b, Next::Const(0x120), Flow::Jump)
    });
    for pc in [0x110, OUT, 0x130, 0x140, 0x150] {
        t.put(pc, |b| (b, Next::Const(pc), Flow::Jump));
    }
    for masked in [0, 1] {
        let m = Mapping {
            masked,
            ..Mapping::default()
        };
        let mut prior = None;
        for roots in [
            [0x130, 0x140, 0x150],
            [0x150, 0x130, 0x140],
            [0x140, 0x130, 0x150],
        ] {
            for lifts in [mapped::Lifts::default(), mapped::Lifts::Stream] {
                let r = mapped::discover(
                    &t,
                    (0x100, m),
                    &[0x120],
                    &roots,
                    Limits { steps: u64::MAX },
                    lifts,
                );
                assert!(!r.truncated && r.misses.is_empty());
                assert_eq!(r.fanout.contains(&(OUT as u32)), masked == 0);
                for source in 0..2 {
                    let k = Site {
                        source,
                        addr: OUT as u32,
                    };
                    assert_eq!(
                        r.code.get(&k),
                        (masked == 0).then_some(vec![source as u8]).as_ref()
                    );
                }
                if let Some(p) = &prior {
                    assert_eq!(&r, p)
                } else {
                    prior = Some(r);
                }
            }
        }
    }
}

#[test]
fn only_mapped_stores_query_selector_bounds() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let r = b.get(R0);
        let x = b.extract(r, 0, Width::W8);
        let index = b.zext(x, Width::W16);
        let base = b.konst(Width::W16, 0x4000);
        let addr = b.add(base, index);
        b.store(addr, x, Endian::Little, Order::Plain);
        (b, Next::Const(OUT), Flow::Jump)
    });
    t.put(OUT, |b| (b, Next::Const(OUT), Flow::Jump));
    mapped::RANGE_QUERIES.set(0);
    let (_, found) = t.targets(0x100);
    assert!(found.contains(&(OUT as u32)));
    assert_eq!(mapped::RANGE_QUERIES.get(), 0);
    let reset = Mapping {
        bank: Some(1),
        ..Mapping::default()
    };
    let r = mapped::discover(
        &t,
        (0x100, reset),
        &[],
        &[],
        Limits { steps: u64::MAX },
        mapped::Lifts::Stream,
    );
    assert!(mapped::RANGE_QUERIES.get() > 0);
    assert_eq!(r.banks, BTreeSet::from([1]));
}

fn mapped_write(base: u16, indexed: bool, width: Width) -> BTreeSet<u32> {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let base = b.konst(Width::W16, u128::from(base));
        let addr = if indexed {
            let r = b.get(R0);
            let byte = b.extract(r, 0, Width::W8);
            let index = b.zext(byte, Width::W16);
            b.add(base, index)
        } else {
            base
        };
        let data = b.konst(width, 0);
        b.store(addr, data, Endian::Little, Order::Plain);
        (b, Next::Const(OUT), Flow::Jump)
    });
    t.put(OUT, |b| (b, Next::Const(OUT), Flow::Jump));
    let m = Mapping {
        bank: Some(1),
        ..Mapping::default()
    };
    mapped::discover(
        &t,
        (0x100, m),
        &[],
        &[],
        Limits { steps: u64::MAX },
        mapped::Lifts::default(),
    )
    .banks
}

#[test]
fn mapped_write_word_ends_on_selector() {
    assert_eq!(
        mapped_write(0x6fff, false, Width::W16),
        BTreeSet::from([0, 1])
    );
}

#[test]
fn mapped_write_indexed_word_can_end_on_selector() {
    assert_eq!(mapped_write(0x6eff, true, Width::W16), BTreeSet::from([1]));
    assert_eq!(
        mapped_write(0x6f00, true, Width::W16),
        BTreeSet::from([0, 1])
    );
}

#[test]
fn mapped_write_wrapping_word_covers_the_bus() {
    assert_eq!(
        mapped_write(0xffff, false, Width::W16),
        BTreeSet::from([0, 1])
    );
    assert_eq!(
        mapped_write(0xff00, true, Width::W16),
        BTreeSet::from([0, 1])
    );
}

#[test]
fn mapped_write_only_exact_bytes_assign_latches() {
    assert_eq!(mapped_write(0x7000, false, Width::W8), BTreeSet::from([0]));
    assert_eq!(
        mapped_write(0x7000, false, Width::W16),
        BTreeSet::from([0, 1])
    );
    assert_eq!(
        mapped_write(0x7000, true, Width::W8),
        BTreeSet::from([0, 1])
    );
}
#[test]
fn mapped_return_to_a_seen_address_still_needs_the_other_source() {
    let mut t = Toy::new();
    t.put(0x100, |mut b| {
        let cond = b.get(F);
        (
            b,
            Next::Select {
                cond,
                taken: OUT,
                not_taken: 0x102,
            },
            Flow::Jump,
        )
    });
    t.put(0x102, |b| (b, Next::Const(0x104), Flow::Call { ret: OUT }));
    t.put(0x104, |mut b| {
        let a = b.konst(Width::W16, 0x7000);
        let x = b.konst(Width::W8, 1);
        b.store(a, x, Endian::Little, Order::Plain);
        let r = b.get(R0);
        (b, Next::Dynamic(r), Flow::Return)
    });
    let m = Mapping {
        bank: Some(0),
        ..Mapping::default()
    };
    let r = mapped::discover(
        &t,
        (0x100, m),
        &[],
        &[],
        Limits { steps: u64::MAX },
        mapped::Lifts::Stream,
    );
    assert_eq!(
        r.code
            .keys()
            .filter(|s| s.addr == OUT as u32)
            .map(|s| s.source)
            .collect::<Vec<_>>(),
        [0, 1]
    );
    assert!(r.fanout.is_empty());
}
#[test]
fn mapped_irq_call_keeps_writes_in_and_after_a_subroutine() {
    for inside in [true, false] {
        let mut t = Toy::new();
        t.put(0x100, |mut b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            let v = b.konst(Width::W8, 0);
            b.store(a, v, Endian::Little, Order::Plain);
            b.sync();
            (b, Next::Const(0x102), Flow::Jump)
        });
        t.put(0x102, |mut b| {
            let a = b.konst(Width::W16, u128::from(CELL));
            let v = b.load(a, Width::W8, Endian::Little, Order::Plain);
            let addr = b.konst(Width::W16, 0x7000);
            b.store(addr, v, Endian::Little, Order::Plain);
            (b, Next::Const(OUT), Flow::Jump)
        });
        t.put(0x120, |b| {
            (b, Next::Const(0x130), Flow::Call { ret: 0x122 })
        });
        for pc in [0x122, 0x130] {
            t.put(pc, |mut b| {
                if inside == (pc == 0x130) {
                    let a = b.konst(Width::W16, u128::from(CELL));
                    let one = b.konst(Width::W8, 1);
                    b.store(a, one, Endian::Little, Order::Plain);
                }
                if pc == 0x130 {
                    let dest = b.get(R0);
                    (b, Next::Dynamic(dest), Flow::Return)
                } else {
                    (b, Next::Const(pc), Flow::Jump)
                }
            });
        }
        for masked in [1, 0] {
            let r = mapped::discover(
                &t,
                (
                    0x100,
                    Mapping {
                        bank: Some(0),
                        masked,
                        ..Mapping::default()
                    },
                ),
                &[0x120],
                &[0x122],
                Limits { steps: u64::MAX },
                mapped::Lifts::Stream,
            );
            assert!(r.misses.is_empty());
            assert_eq!(
                r.banks.contains(&1),
                masked == 0,
                "inside={inside} masked={masked}"
            );
        }
    }
}

#[test]
fn joined_jump_keeps_the_known_path_through_a_shared_predecessor() {
    for (left, right) in [(0x110, 0x120), (0x120, 0x110)] {
        let mut t = Toy::new();
        t.branch(0x100, left, right);
        t.put(0x110, |b| (b, Next::Const(0x130), Flow::Jump));
        t.put(0x120, |mut b| {
            let v = b.konst(Width::W16, 0x300);
            b.set(R0, v);
            (b, Next::Const(0x130), Flow::Jump)
        });
        t.put(0x130, |b| (b, Next::Const(0x140), Flow::Jump));
        t.put(0x140, |mut b| {
            let x = b.get(R0);
            (b, Next::Dynamic(x), Flow::Jump)
        });
        let mut e = Engine::new(&t, vec![], Limits { steps: 100_000 });
        e.root(0x100, "reset");
        e.run();
        assert!(!e.truncated);
        assert!(e.indirect[&0x140].unresolved());
        assert!(e.indirect[&0x140].proven.is_empty());
        assert_eq!(e.indirect[&0x140].targets, BTreeSet::from([0x300]));
        assert!(e.found.contains_key(&0x300));
    }
}
