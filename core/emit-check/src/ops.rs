//! Random blocks over every IR operation and width, the states they run
//! on, and what the IR interpreter leaves behind for each.
//!
//! Every block is one instruction at its own address over the register file
//! [`file`] (odd widths included). It reads some registers, runs a few
//! random operations (arithmetic, memory accesses of every size, order and
//! endian, exclusives, atomics, floating point, cipher steps, intrinsics),
//! sometimes holds a guard that leaves for slow path [`GUARD`], writes some
//! registers and leaves through a constant, conditional or computed exit.

use std::collections::BTreeSet;

use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, Monitor, State};
use relift_ir::{
    AtomicOp, BinOp, Block, Builder, CmpOp, CryptoOp, Endian, Exit, Flow, FpOp, FpRound, Next, Op,
    Order, Reg, RegDecl, RegFile, UnOp, Value, Width,
};

use crate::{Bytes, Rng, WINDOW, fill};

const fn w(bits: u32) -> Width {
    Width::new(bits)
}

static DECLS: [RegDecl; 16] = [
    RegDecl {
        name: "x0",
        width: w(64),
    },
    RegDecl {
        name: "x1",
        width: w(64),
    },
    RegDecl {
        name: "x2",
        width: w(64),
    },
    RegDecl {
        name: "w3",
        width: w(32),
    },
    RegDecl {
        name: "w4",
        width: w(32),
    },
    RegDecl {
        name: "b5",
        width: w(8),
    },
    RegDecl {
        name: "h6",
        width: w(16),
    },
    RegDecl {
        name: "f7",
        width: w(1),
    },
    RegDecl {
        name: "q8",
        width: w(128),
    },
    RegDecl {
        name: "q9",
        width: w(128),
    },
    RegDecl {
        name: "o10",
        width: w(100),
    },
    RegDecl {
        name: "o11",
        width: w(13),
    },
    RegDecl {
        name: "o12",
        width: w(65),
    },
    RegDecl {
        name: "o13",
        width: w(47),
    },
    RegDecl {
        name: "o14",
        width: w(24),
    },
    RegDecl {
        name: "f15",
        width: w(1),
    },
];

/// The register file of every block.
pub fn file() -> RegFile {
    RegFile::new("ops", &DECLS)
}

const WIDTHS: [u32; 15] = [1, 2, 8, 13, 16, 24, 32, 47, 63, 64, 65, 96, 100, 127, 128];
const BYTE_WIDTHS: [u32; 9] = [8, 16, 24, 32, 56, 64, 72, 96, 128];
/// The guest address of the data every access stays near.
pub const DATA: u64 = 0x8000;
/// The address of the first block of a batch; block `i` sits 16 bytes on.
pub const PC: u64 = 0x4000;
/// The slow-path code of the guards.
pub const GUARD: u32 = 7;

/// The intrinsics that are calls into the runtime: `t.hash1`, `t.hash2` and
/// `t.wide` give [`hash_intrinsic`] of their operands, `t.effect` has no
/// result.
pub const INTRINSICS: [&str; 4] = ["t.hash1", "t.hash2", "t.wide", "t.effect"];
/// The intrinsic that is a constant: `t.const` gives [`CONST`]; `t.nop` has
/// no result and no effect.
pub const CONST: u128 = 0x1234_5678_9abc_def0_0fed_cba9_8765_4321;

/// The result of the hashing intrinsics on `args`.
pub fn hash_intrinsic(args: &[u128]) -> u128 {
    args.iter()
        .fold(0x1234_5678_9abc_def0_1122_3344_5566_7788u128, |h, a| {
            (h ^ a).wrapping_mul(0x0000_0100_0000_0000_0000_0000_0000_013b)
        })
}

struct TestIntrinsics;

impl Intrinsics for TestIntrinsics {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        match name {
            "t.hash1" | "t.hash2" | "t.wide" => Ok(hash_intrinsic(args)),
            "t.const" => Ok(CONST),
            "t.nop" | "t.effect" => Ok(0),
            _ => Err(Error::UnknownIntrinsic(name)),
        }
    }
}

/// What a printer can express, so the generator makes only blocks it can
/// run. Each field off is a gap of that printer, named here so it stays
/// visible.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Profile {
    /// Floating point of 32 and 64 bits.
    pub fp: bool,
    /// Floating point with a binary16 operand or result.
    pub fp16: bool,
    /// Cipher steps.
    pub crypto: bool,
    /// Memory accesses of other than 1, 2, 4, 8 and 16 bytes.
    pub odd_sizes: bool,
    /// Big-endian exclusive and atomic accesses.
    pub big_endian_atomics: bool,
    /// Acquire and release accesses of 16 bytes.
    pub ordered_wide: bool,
    /// Ordered, exclusive and atomic accesses at addresses not aligned to
    /// their size, which a host's atomic instructions may fault on.
    pub unaligned_atomics: bool,
    /// Signed and unsigned maximum and minimum atomic updates of 16 bytes.
    pub wide_min_max: bool,
    /// An atomic update or compare-and-swap of the bytes an exclusive load
    /// reserved, before the exclusive store: the IR's monitor lets that
    /// store succeed, a runtime that compares the reserved value (as a
    /// compare-and-swap) fails it.
    pub write_in_reservation: bool,
}

impl Profile {
    /// Every operation.
    pub const ALL: Profile = Profile {
        fp: true,
        fp16: true,
        crypto: true,
        odd_sizes: true,
        big_endian_atomics: true,
        ordered_wide: true,
        unaligned_atomics: true,
        wide_min_max: true,
        write_in_reservation: true,
    };

    /// The shapes both emitters run: aligned atomics in little endian, with
    /// the operations the native runtime implements at each width.
    pub const COMMON: Profile = Profile {
        odd_sizes: false,
        big_endian_atomics: false,
        ordered_wide: false,
        unaligned_atomics: false,
        wide_min_max: false,
        write_in_reservation: false,
        ..Self::ALL
    };
}

/// Which operations a block draws from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Mix {
    /// Every operation.
    All,
    /// The atomic, cipher and binary16 operations only.
    Newer,
}

struct Gen<'a> {
    b: Builder,
    r: &'a mut Rng,
    pool: Vec<Value>,
    p: Profile,
}

impl Gen<'_> {
    fn width(&self, v: Value) -> Width {
        self.b.width(v)
    }

    fn fit(&mut self, v: Value, to: Width) -> Value {
        let have = self.width(v);
        if have == to {
            v
        } else if have.bits() > to.bits() {
            let lo = self.r.below(u64::from(have.bits() - to.bits()) + 1) as u32;
            self.b.extract(v, lo, to)
        } else if self.r.chance(0.5) {
            self.b.zext(v, to)
        } else {
            self.b.sext(v, to)
        }
    }

    fn of(&mut self, to: Width) -> Value {
        if self.pool.is_empty() || self.r.chance(0.15) {
            let v = self.r.value(to);
            return self.b.konst(to, v);
        }
        let v = self.r.pick(&self.pool);
        self.fit(v, to)
    }

    fn keep(&mut self, v: Value) -> Value {
        self.pool.push(v);
        v
    }

    fn any_width(&mut self) -> Width {
        w(self.r.pick(&WIDTHS))
    }

    /// The access size `n` in bytes, or the next natural size when the
    /// printer has only those.
    fn size(&self, n: u32) -> u32 {
        if self.p.odd_sizes {
            n
        } else {
            n.next_power_of_two()
        }
    }

    /// An endian for an exclusive or atomic access.
    fn atomic_endian(&mut self) -> Endian {
        let e = self.r.pick(&[Endian::Little, Endian::Big]);
        if self.p.big_endian_atomics {
            e
        } else {
            Endian::Little
        }
    }

    /// An ordering from `of` for an access of `n` bytes.
    fn order(&mut self, n: u32, of: &[Order]) -> Order {
        let o = self.r.pick(of);
        if n == 16 && !self.p.ordered_wide {
            Order::Plain
        } else {
            o
        }
    }

    fn addr(&mut self) -> Value {
        let v = self.of(w(64));
        let m = self.b.konst(w(64), 0x3fef);
        let off = self.b.and(v, m);
        let base = self.b.konst(w(64), u128::from(DATA));
        self.b.add(off, base)
    }

    /// An address for an ordered, exclusive or atomic access of `n` bytes:
    /// aligned to `n` when the printer needs that, drawing the same random
    /// values either way.
    fn atomic_addr(&mut self, n: u32) -> Value {
        let a = self.addr();
        self.align(a, n)
    }

    /// `a` aligned down to `n` bytes when the printer needs ordered
    /// accesses aligned.
    fn align(&mut self, a: Value, n: u32) -> Value {
        if self.p.unaligned_atomics {
            return a;
        }
        let m = self
            .b
            .konst(w(64), !u128::from(n.next_power_of_two() - 1) & w(64).mask());
        self.b.and(a, m)
    }

    fn float(&mut self, fw: Width) -> Value {
        if self.r.chance(0.5) {
            return self.of(fw);
        }
        let specials32: [u128; 10] = [
            0,
            0x8000_0000,
            0x3f80_0000,
            0xbf80_0000,
            0x7f80_0000,
            0x7fc0_0000,
            0x3f00_0000,
            0x4b80_0000,
            0x0000_0001,
            0x4f00_0000,
        ];
        let specials64: [u128; 10] = [
            0,
            0x8000_0000_0000_0000,
            0x3ff0_0000_0000_0000,
            0xbff0_0000_0000_0000,
            0x7ff0_0000_0000_0000,
            0x7ff8_0000_0000_0000,
            0x3fe0_0000_0000_0000,
            0x4330_0000_0000_0000,
            0x0000_0000_0000_0001,
            0x43e0_0000_0000_0000,
        ];
        let v = if fw.bits() == 32 {
            self.r.pick(&specials32)
        } else {
            self.r.pick(&specials64)
        };
        let v = if self.r.chance(0.3) {
            v ^ (self.r.below(8) as u128)
        } else {
            v
        };
        self.b.konst(fw, v & fw.mask())
    }

    /// `v` with any NaN replaced by one quiet NaN, since a NaN result may
    /// be any NaN.
    fn canon(&mut self, v: Value, fw: Width) -> Value {
        let (abs, inf, qnan) = if fw.bits() == 16 {
            (0x7fffu128, 0x7c00u128, 0x7e00u128)
        } else if fw.bits() == 32 {
            (0x7fff_ffffu128, 0x7f80_0000u128, 0x7fc0_0000u128)
        } else {
            (
                0x7fff_ffff_ffff_ffffu128,
                0x7ff0_0000_0000_0000u128,
                0x7ff8_0000_0000_0000u128,
            )
        };
        let m = self.b.konst(fw, abs);
        let a = self.b.and(v, m);
        let i = self.b.konst(fw, inf);
        let nan = self.b.cmp(CmpOp::Ult, i, a);
        let q = self.b.konst(fw, qnan);
        self.b.select(nan, q, v)
    }

    /// A float of width `fw` biased to the edges of binary16: specials,
    /// subnormals, the largest finite values, the overflow threshold and
    /// halfway cases of the narrowing conversions.
    fn half_float(&mut self, fw: Width) -> Value {
        let specials16: [u128; 20] = [
            0x0000, 0x8000, 0x3c00, 0xbc00, 0x7c00, 0xfc00, 0x7e00, 0x7d01, 0xfe00, 0x0001, 0x8001,
            0x03ff, 0x0400, 0x7bff, 0xfbff, 0x3800, 0x3e00, 0x4100, 0x7800, 0x77ff,
        ];
        let specials32: [u128; 10] = [
            0x477f_f000,
            0x477f_efff,
            0x477f_f001,
            0x3300_0000,
            0x3300_0001,
            0x33c0_0000,
            0x3880_0000,
            0x387f_ffff,
            0xc77f_f000,
            0x4700_0000,
        ];
        let specials64: [u128; 10] = [
            0x40ef_fe00_0000_0000,
            0x40ef_fdff_ffff_ffff,
            0x40ef_fe00_0000_0001,
            0x3e60_0000_0000_0000,
            0x3e60_0000_0000_0001,
            0x3e78_0000_0000_0000,
            0x3f10_0000_0000_0000,
            0x3f0f_ffff_ffff_ffff,
            0xc0ef_fe00_0000_0000,
            0x40e0_0000_0000_0000,
        ];
        if self.r.chance(0.3) {
            return self.float(fw);
        }
        let v = match fw.bits() {
            16 => self.r.pick(&specials16),
            32 => self.r.pick(&specials32),
            _ => self.r.pick(&specials64),
        };
        let v = if self.r.chance(0.25) {
            v ^ (self.r.below(4) as u128)
        } else {
            v
        };
        self.b.konst(fw, v & fw.mask())
    }

    fn rounding(&mut self) -> FpRound {
        self.r.pick(&[
            FpRound::TiesEven,
            FpRound::TiesAway,
            FpRound::Floor,
            FpRound::Ceil,
            FpRound::Zero,
        ])
    }

    /// A floating-point operation where an operand or the result is
    /// binary16 (or a 16-bit integer).
    fn fp16(&mut self) {
        let h = w(16);
        let rnd = self.rounding();
        let op = self.r.pick(&[
            FpOp::Add,
            FpOp::Sub,
            FpOp::Mul,
            FpOp::Div,
            FpOp::Sqrt,
            FpOp::MulAdd,
            FpOp::Neg,
            FpOp::Abs,
            FpOp::RoundInt(rnd),
            FpOp::ToSInt(rnd),
            FpOp::ToUInt(rnd),
            FpOp::FromSInt,
            FpOp::FromUInt,
            FpOp::Convert,
        ]);
        let other = w(self.r.pick(&[16, 32, 64]));
        let v = match op {
            FpOp::ToSInt(_) | FpOp::ToUInt(_) => {
                let (from, to) = if self.r.chance(0.6) {
                    (h, other)
                } else {
                    (w(self.r.pick(&[32, 64])), h)
                };
                let a = self.half_float(from);
                let v = self.b.fp(op, &[a], to);
                self.keep(v)
            }
            FpOp::FromSInt | FpOp::FromUInt => {
                let (from, to) = if self.r.chance(0.6) {
                    (other, h)
                } else {
                    (h, w(self.r.pick(&[32, 64])))
                };
                let a = self.of(from);
                let v = self.b.fp(op, &[a], to);
                self.canon(v, to)
            }
            FpOp::Convert => {
                let wide = w(self.r.pick(&[32, 64]));
                let (from, to) = match self.r.below(5) {
                    0 | 1 => (h, wide),
                    2 | 3 => (wide, h),
                    _ => (h, h),
                };
                let a = self.half_float(from);
                let v = self.b.fp(op, &[a], to);
                self.canon(v, to)
            }
            _ => {
                let args: Vec<Value> = (0..op.arity()).map(|_| self.half_float(h)).collect();
                let v = self.b.fp(op, &args, h);
                self.canon(v, h)
            }
        };
        self.keep(v);
    }

    /// An atomic read-modify-write or compare-and-swap, sometimes between
    /// an exclusive load and store: on the reserved address, or 32 bytes
    /// away when the printer lacks [`Profile::write_in_reservation`].
    fn atomic(&mut self) {
        let n = self.r.pick(&[1u32, 2, 3, 4, 8, 12, 16]);
        let n = self.size(n);
        let ww = w(8 * n);
        let a = self.atomic_addr(n);
        let e = self.atomic_endian();
        let o = self.r.pick(&[
            Order::Plain,
            Order::Acquire,
            Order::Release,
            Order::AcqRel,
            Order::SeqCst,
        ]);
        let exclusive = self.r.chance(0.25);
        if exclusive {
            let v = self.b.load_exclusive(a, ww, e, Order::Acquire);
            self.keep(v);
        }
        let at = if exclusive && !self.p.write_in_reservation {
            let k = self.b.konst(w(64), 0x20);
            self.b.xor(a, k)
        } else {
            a
        };
        let v = if self.r.chance(0.6) {
            let op = self.r.pick(&[
                AtomicOp::Add,
                AtomicOp::Clear,
                AtomicOp::Xor,
                AtomicOp::Or,
                AtomicOp::SMax,
                AtomicOp::SMin,
                AtomicOp::UMax,
                AtomicOp::UMin,
                AtomicOp::Swap,
            ]);
            let op = if n == 16 && !self.p.wide_min_max && min_max(op) {
                AtomicOp::Add
            } else {
                op
            };
            let x = self.of(ww);
            self.b.atomic_rmw(op, at, x, e, o)
        } else {
            let expected = if self.r.chance(0.5) {
                self.b.load(at, ww, e, Order::Plain)
            } else {
                self.of(ww)
            };
            let x = self.of(ww);
            self.b.compare_swap(at, expected, x, e, o)
        };
        self.keep(v);
        if exclusive {
            let x = self.of(ww);
            let ok = self.b.store_exclusive(a, x, e, Order::Release);
            self.keep(ok);
        }
    }

    fn crypto(&mut self) {
        let op = self.r.pick(&[
            CryptoOp::AesSubBytes,
            CryptoOp::AesInvSubBytes,
            CryptoOp::AesMixColumns,
            CryptoOp::AesInvMixColumns,
        ]);
        let x = self.of(Width::W128);
        let v = self.b.crypto(op, x);
        self.keep(v);
    }

    fn fp(&mut self) {
        let fw = w(self.r.pick(&[32, 64]));
        let other = w(self.r.pick(&[32, 64]));
        let rnd = self.r.pick(&[
            FpRound::TiesEven,
            FpRound::TiesAway,
            FpRound::Floor,
            FpRound::Ceil,
            FpRound::Zero,
        ]);
        let op = self.r.pick(&[
            FpOp::Add,
            FpOp::Sub,
            FpOp::Mul,
            FpOp::Div,
            FpOp::Sqrt,
            FpOp::MulAdd,
            FpOp::Neg,
            FpOp::Abs,
            FpOp::RoundInt(rnd),
            FpOp::ToSInt(rnd),
            FpOp::ToUInt(rnd),
            FpOp::FromSInt,
            FpOp::FromUInt,
            FpOp::Convert,
        ]);
        let v = match op {
            FpOp::ToSInt(_) | FpOp::ToUInt(_) => {
                let a = self.float(other);
                let v = self.b.fp(op, &[a], fw);
                self.keep(v)
            }
            FpOp::FromSInt | FpOp::FromUInt => {
                let a = self.of(other);
                let v = self.b.fp(op, &[a], fw);
                self.canon(v, fw)
            }
            FpOp::Convert => {
                let a = self.float(other);
                let v = self.b.fp(op, &[a], fw);
                self.canon(v, fw)
            }
            _ => {
                let args: Vec<Value> = (0..op.arity()).map(|_| self.float(fw)).collect();
                let v = self.b.fp(op, &args, fw);
                self.canon(v, fw)
            }
        };
        self.keep(v);
    }

    /// A step of the atomic, cipher and binary16 operations only.
    fn newer_step(&mut self) {
        match self.r.below(10) {
            4..=5 if self.p.crypto => self.crypto(),
            6.. if self.p.fp16 => self.fp16(),
            _ => self.atomic(),
        }
    }

    fn step(&mut self) {
        let k = self.r.below(28);
        if k >= 24 {
            match k {
                26 if self.p.crypto => self.crypto(),
                27 if self.p.fp16 => self.fp16(),
                _ => self.atomic(),
            }
            return;
        }
        match self.r.below(24) {
            0..=2 => {
                let op = self.r.pick(&[
                    UnOp::Not,
                    UnOp::Neg,
                    UnOp::Clz,
                    UnOp::Ctz,
                    UnOp::Popcount,
                    UnOp::BitReverse,
                    UnOp::ByteSwap,
                ]);
                let ww = if op == UnOp::ByteSwap {
                    w(self.r.pick(&BYTE_WIDTHS))
                } else {
                    self.any_width()
                };
                let x = self.of(ww);
                let v = self.b.un(op, x);
                self.keep(v);
            }
            3..=8 => {
                let op = self.r.pick(&[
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
                    BinOp::Shl,
                    BinOp::LShr,
                    BinOp::AShr,
                    BinOp::RotR,
                ]);
                let ww = self.any_width();
                let x = self.of(ww);
                let y = if matches!(op, BinOp::Shl | BinOp::LShr | BinOp::AShr | BinOp::RotR) {
                    let aw = self.any_width();
                    if self.r.chance(0.5) {
                        let k = self.r.below(u64::from(ww.bits()) + 3) as u128 & aw.mask();
                        self.b.konst(aw, k)
                    } else {
                        self.of(aw)
                    }
                } else {
                    self.of(ww)
                };
                let v = self.b.bin(op, x, y);
                self.keep(v);
            }
            9..=10 => {
                let op = self.r.pick(&[
                    CmpOp::Eq,
                    CmpOp::Ne,
                    CmpOp::Ult,
                    CmpOp::Ule,
                    CmpOp::Slt,
                    CmpOp::Sle,
                ]);
                let ww = self.any_width();
                let x = self.of(ww);
                let y = if self.r.chance(0.2) { x } else { self.of(ww) };
                let v = self.b.cmp(op, x, y);
                self.keep(v);
            }
            11 => {
                let c = self.of(w(1));
                let ww = self.any_width();
                let (x, y) = (self.of(ww), self.of(ww));
                let v = self.b.select(c, x, y);
                self.keep(v);
            }
            12 => {
                let hw = self.r.below(127) as u32 + 1;
                let lw = self.r.below(u64::from(128 - hw)) as u32 + 1;
                let (h, l) = (self.of(w(hw)), self.of(w(lw)));
                let v = self.b.concat(h, l);
                self.keep(v);
            }
            13..=14 => {
                let n = self.r.below(16) as u32 + 1;
                let n = self.size(n);
                let a = self.addr();
                let e = self.r.pick(&[Endian::Little, Endian::Big]);
                let o = self.order(n, &[Order::Plain, Order::Acquire, Order::SeqCst]);
                let a = if o == Order::Plain {
                    a
                } else {
                    self.align(a, n)
                };
                let v = self.b.load(a, w(8 * n), e, o);
                self.keep(v);
            }
            15..=16 => {
                let n = self.r.below(16) as u32 + 1;
                let n = self.size(n);
                let a = self.addr();
                let e = self.r.pick(&[Endian::Little, Endian::Big]);
                let o = self.order(n, &[Order::Plain, Order::Release, Order::SeqCst]);
                let a = if o == Order::Plain {
                    a
                } else {
                    self.align(a, n)
                };
                let v = self.of(w(8 * n));
                self.b.store(a, v, e, o);
            }
            17 => {
                let n = self.r.pick(&[1u32, 2, 4, 8, 16]);
                let a = self.atomic_addr(16);
                let e = self.atomic_endian();
                let v = self.b.load_exclusive(a, w(8 * n), e, Order::Acquire);
                self.keep(v);
                if self.r.chance(0.2) {
                    self.b.clear_exclusive();
                }
                let (a2, n2) = match self.r.below(4) {
                    0 => (self.atomic_addr(n), n),
                    1 => (a, self.r.pick(&[1u32, 2, 4, 8, 16])),
                    _ => (a, n),
                };
                let x = self.of(w(8 * n2));
                let ok = self.b.store_exclusive(a2, x, e, Order::Release);
                self.keep(ok);
            }
            18 => {
                if self.r.chance(0.5) {
                    self.b.clear_exclusive();
                } else {
                    let o = self
                        .r
                        .pick(&[Order::Acquire, Order::Release, Order::SeqCst]);
                    self.b.fence(o);
                }
            }
            19..=21 if self.p.fp => self.fp(),
            _ => {
                let v = match self.r.below(6) {
                    0 => {
                        let a = self.of(w(64));
                        let rw = w(self.r.pick(&[64, 32, 13]));
                        self.b.intrinsic("t.hash1", &[a], Some(rw))
                    }
                    1 => {
                        let (a, c) = (self.of(w(64)), self.of(w(32)));
                        self.b.intrinsic("t.hash2", &[a, c], Some(w(64)))
                    }
                    2 => {
                        let a = self.of(w(128));
                        let rw = w(self.r.pick(&[128, 100]));
                        self.b.intrinsic("t.wide", &[a], Some(rw))
                    }
                    3 => {
                        let rw = self.any_width();
                        self.b.intrinsic("t.const", &[], Some(rw))
                    }
                    4 => {
                        self.b.intrinsic("t.nop", &[], None);
                        return;
                    }
                    _ => {
                        self.b.intrinsic("t.effect", &[], None);
                        return;
                    }
                };
                self.keep(v);
            }
        }
    }
}

/// Whether `op` is a maximum or a minimum.
fn min_max(op: AtomicOp) -> bool {
    matches!(
        op,
        AtomicOp::SMax | AtomicOp::SMin | AtomicOp::UMax | AtomicOp::UMin
    )
}

/// A random block at `pc` over the operations of `mix` that `p` allows.
pub fn block(r: &mut Rng, pc: u64, mix: Mix, p: Profile) -> Block {
    let regs = file();
    let mut g = Gen {
        b: Builder::new(regs, w(64), pc),
        r,
        pool: Vec::new(),
        p,
    };
    for i in 0..regs.len() {
        if g.r.chance(0.5) {
            let v = g.b.get(Reg(i as u16));
            g.keep(v);
        }
    }
    if g.r.chance(0.08) {
        let x = g.of(w(8));
        let k = g.b.konst(w(8), 0x80);
        let c = g.b.cmp(CmpOp::Ult, k, x);
        g.b.guard(c, GUARD);
    }
    let n = 2 + g.r.below(14);
    for _ in 0..n {
        if mix == Mix::Newer {
            g.newer_step();
        } else {
            g.step();
        }
    }
    for i in 0..regs.len() {
        if g.r.chance(0.6) {
            let reg = Reg(i as u16);
            let v = g.of(regs.width(reg));
            g.b.set(reg, v);
        }
    }
    let next = match g.r.below(3) {
        0 => Next::Const(g.r.word()),
        1 => {
            let cond = g.of(w(1));
            Next::Select {
                cond,
                taken: g.r.word(),
                not_taken: g.r.word(),
            }
        }
        _ => Next::Dynamic(g.of(w(64))),
    };
    g.b.finish(
        4,
        Exit {
            next,
            flow: Flow::Jump,
        },
    )
}

/// What one step left behind. On the slow path the exit target is 0.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Snap {
    /// Whether the block left for the guard's slow path.
    pub slow: bool,
    /// The exit target.
    pub pc: u64,
    /// Every register.
    pub regs: Vec<u128>,
    /// The guest memory window.
    pub mem: Bytes,
    /// The exclusive monitor.
    pub monitor: Option<Monitor>,
}

/// A state a block starts from.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Input {
    /// Every register.
    pub regs: Vec<u128>,
    /// The seed of the guest memory window ([`fill`]).
    pub seed: u64,
    /// The exclusive monitor.
    pub monitor: Option<Monitor>,
}

impl Input {
    /// The guest memory window.
    pub fn mem(&self) -> Vec<u8> {
        fill(self.seed)
    }
}

/// A random state.
pub fn input(r: &mut Rng) -> Input {
    let regs = file().decls().iter().map(|d| r.value(d.width)).collect();
    let seed = r.word();
    let monitor = r.chance(0.3).then(|| Monitor {
        addr: DATA + (r.word() & 0x3fef),
        size: r.pick(&[1, 2, 4, 8, 16]),
    });
    Input {
        regs,
        seed,
        monitor,
    }
}

/// What the interpreter leaves after running `b` on `i`; `None` when it
/// stops with an error.
pub fn interpret(b: &Block, i: &Input) -> Option<Snap> {
    let mut st = State::new(file().len());
    st.regs.clone_from(&i.regs);
    st.monitor = i.monitor;
    let mut m = FlatMemory {
        base: 0,
        bytes: i.mem(),
    };
    debug_assert_eq!(m.bytes.len(), WINDOW);
    let o = interp::run(b, &mut st, &mut m, &mut TestIntrinsics).ok()?;
    let slow = matches!(o.flow, Flow::Trap(GUARD)) && o.next == b.pc;
    Some(Snap {
        slow,
        pc: if slow { 0 } else { o.next },
        regs: st.regs,
        mem: Bytes(m.bytes),
        monitor: st.monitor,
    })
}

/// The names of the atomic, cipher and binary16 shapes `b` uses, for the
/// coverage check: each atomic update and compare-and-swap by width, each
/// cipher step, and each binary16 operation by operand and result width.
pub fn shapes(b: &Block, out: &mut BTreeSet<String>) {
    let wid = |v: Value| b.insts[v.index()].width.map_or(1, |w| w.bits());
    for inst in &b.insts {
        let n = inst.width.map_or(1, |w| w.bits());
        match &inst.op {
            Op::AtomicRmw { op, .. } => {
                out.insert(format!("{op:?} {n}"));
            }
            Op::CompareSwap { .. } => {
                out.insert(format!("cas {n}"));
            }
            Op::Crypto(c, _) => {
                out.insert(format!("{c:?}"));
            }
            Op::Fp(f, args) => {
                let aw = wid(args[0]);
                if aw == 16 || n == 16 {
                    out.insert(format!("{f:?} {aw}->{n}"));
                }
            }
            _ => {}
        }
    }
}

/// Every shape a check of [`Mix::Newer`] under `p` must reach.
pub fn wanted_shapes(p: Profile) -> Vec<String> {
    let mut want = Vec::new();
    let atomics = [
        AtomicOp::Add,
        AtomicOp::Clear,
        AtomicOp::Xor,
        AtomicOp::Or,
        AtomicOp::SMax,
        AtomicOp::SMin,
        AtomicOp::UMax,
        AtomicOp::UMin,
        AtomicOp::Swap,
    ];
    for n in [8, 16, 32, 64, 128] {
        for op in atomics {
            if n < 128 || p.wide_min_max || !min_max(op) {
                want.push(format!("{op:?} {n}"));
            }
        }
        want.push(format!("cas {n}"));
    }
    let ciphers = [
        CryptoOp::AesSubBytes,
        CryptoOp::AesInvSubBytes,
        CryptoOp::AesMixColumns,
        CryptoOp::AesInvMixColumns,
    ];
    if p.crypto {
        want.extend(ciphers.iter().map(|c| format!("{c:?}")));
    }
    if p.fp16 {
        want.extend(half_shapes());
    }
    want
}

/// The binary16 shapes.
fn half_shapes() -> Vec<String> {
    let mut want = Vec::new();
    let rounds = [
        FpRound::TiesEven,
        FpRound::TiesAway,
        FpRound::Floor,
        FpRound::Ceil,
        FpRound::Zero,
    ];
    let mut same: Vec<FpOp> = vec![
        FpOp::Add,
        FpOp::Sub,
        FpOp::Mul,
        FpOp::Div,
        FpOp::Sqrt,
        FpOp::MulAdd,
        FpOp::Neg,
        FpOp::Abs,
        FpOp::Convert,
    ];
    same.extend(rounds.iter().map(|r| FpOp::RoundInt(*r)));
    for f in same {
        want.push(format!("{f:?} 16->16"));
    }
    for r in rounds {
        for f in [FpOp::ToSInt(r), FpOp::ToUInt(r)] {
            for n in [16, 32, 64] {
                want.push(format!("{f:?} 16->{n}"));
            }
            for a in [32, 64] {
                want.push(format!("{f:?} {a}->16"));
            }
        }
    }
    for f in [FpOp::FromSInt, FpOp::FromUInt] {
        for a in [16, 32, 64] {
            want.push(format!("{f:?} {a}->16"));
        }
        for n in [32, 64] {
            want.push(format!("{f:?} 16->{n}"));
        }
    }
    for n in [32, 64] {
        want.push(format!("Convert 16->{n}"));
        want.push(format!("Convert {n}->16"));
    }
    want
}
