//! Global addresses affine in the thread and workgroup ids.
//!
//! A compute program that writes one element per invocation often builds
//! the address as a 64-bit c\[0\] base plus a 32-bit offset made from its
//! ids: `g = ctaid.x * 32 + tid.x`, `[c[0][0x310] + g * 16 + 8]`. The
//! offset is `sum(stride * id) + k` modulo 2^32 for constants `stride`
//! and `k`; with each id below its count (the workgroup size, or the
//! workgroup count of the dispatch) a runtime that knows the counts gets
//! the exact bytes every invocation can write, so the dispatch need not be
//! taken as writing anywhere (see [`super::super::Interface::store_affine`]).
//!
//! [`Prep::affine_addr`] proves that shape from the instructions that
//! reach the access: every register named has exactly one unguarded
//! writer on every path from the entry, and each writer is an id read
//! (`S2R`), a constant, a copy, or an add, shift or multiply by a
//! constant of such values. Anything else (a value loaded from memory or
//! a constant bank, a product of two registers, a value written on some
//! paths only) gives no shape.

use super::{Prep, c0_word, imm_of};
use crate::Operand;

/// The ids an affine offset is made of, in this order: `SR_CTAID.X`,
/// `.Y`, `.Z`, then `SR_TID.X`, `.Y`, `.Z`.
pub const AFFINE_IDS: [&str; 6] = [
    "SR_CTAID.X",
    "SR_CTAID.Y",
    "SR_CTAID.Z",
    "SR_TID.X",
    "SR_TID.Y",
    "SR_TID.Z",
];

/// Largest stride or constant kept; larger ones give no shape (the
/// interface records them as signed 32-bit words).
const LIMIT: i64 = 1 << 31;

/// A 32-bit value `sum(ids[i] * id_i) + k` modulo 2^32 (the ids in
/// [`AFFINE_IDS`] order).
#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
pub struct Affine {
    pub ids: [i64; 6],
    pub k: i64,
}

impl Affine {
    fn konst(k: i64) -> Affine {
        Affine { ids: [0; 6], k }
    }

    fn add(self, o: Affine) -> Option<Affine> {
        let mut r = self;
        for (a, b) in r.ids.iter_mut().zip(o.ids) {
            *a += b;
        }
        r.k += o.k;
        r.checked()
    }

    fn scale(self, m: i64) -> Option<Affine> {
        let mut r = self;
        for a in &mut r.ids {
            *a = a.checked_mul(m)?;
        }
        r.k = r.k.checked_mul(m)?;
        r.checked()
    }

    fn checked(self) -> Option<Affine> {
        let ok = |v: i64| (-LIMIT..LIMIT).contains(&v);
        (self.ids.iter().all(|&v| ok(v)) && ok(self.k)).then_some(self)
    }
}

/// The address of a global access: the 64-bit c\[0\] doubleword at byte
/// `c0` plus the zero-extended 32-bit [`Affine`] `off`.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct AffineAddr {
    pub c0: u32,
    pub off: Affine,
}

/// The key of an [`super::super::Interface::store_affine`] entry: the c\[0\]
/// byte of the base and the stride of each id ([`AFFINE_IDS`] order).
#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord, Debug)]
pub struct AffineStore {
    pub c0: u32,
    pub ids: [i32; 6],
}

/// What the writes of an [`AffineStore`] reach: the offset's constant `k`
/// is in `k_lo..=k_hi`, and each write's bytes lie in `lo..=hi` past the
/// base plus `sum(stride * id)` (so `k` and the access's own constant and
/// width are both in `lo` and `hi`). The offset is taken modulo 2^32: a
/// runtime uses these only where `sum(stride * id) + k` lies in `0..2^32`
/// for every id in bounds and every `k` in `k_lo..=k_hi`, where it is the
/// offset exactly.
#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub struct AffineSpan {
    pub k_lo: i32,
    pub k_hi: i32,
    pub lo: i32,
    pub hi: i32,
}

impl AffineSpan {
    /// The span of one write whose bytes are `lo..=hi` past its address
    /// `a`, or `None` when a number does not fit.
    pub fn of(a: &AffineAddr, lo: i64, hi: i64) -> Option<(AffineStore, AffineSpan)> {
        let mut ids = [0i32; 6];
        for (d, &s) in ids.iter_mut().zip(&a.off.ids) {
            *d = i32::try_from(s).ok()?;
        }
        let k = i32::try_from(a.off.k).ok()?;
        Some((
            AffineStore { c0: a.c0, ids },
            AffineSpan {
                k_lo: k,
                k_hi: k,
                lo: i32::try_from(a.off.k + lo).ok()?,
                hi: i32::try_from(a.off.k + hi).ok()?,
            },
        ))
    }

    /// The span holding both.
    pub fn union(self, o: AffineSpan) -> AffineSpan {
        AffineSpan {
            k_lo: self.k_lo.min(o.k_lo),
            k_hi: self.k_hi.max(o.k_hi),
            lo: self.lo.min(o.lo),
            hi: self.hi.max(o.hi),
        }
    }
}

/// The flag predicates Maxwell's `.CC` forms are lowered to (see
/// [`crate::translate::pseudo::CC_Z`] to `CC_V`).
const FLAGS: std::ops::RangeInclusive<u8> = 8..=11;

/// A 32-bit immediate as the signed value it is modulo 2^32.
fn imm(o: &Operand) -> Option<i64> {
    imm_of(o).map(|v| i64::from(v as i32))
}

fn is_rz(o: &Operand) -> bool {
    matches!(o, Operand::Reg(255, m) if !m.neg && !m.not && !m.abs)
}

impl Prep {
    /// The bytes a global write of instruction `k` reaches from its address,
    /// inclusive: the store's own width for an `STG`, the word holding a
    /// sub-word store (written as a whole word), and for any other write
    /// (an atomic) the 16 bytes from the word below the address.
    pub(crate) fn write_bytes(&self, k: usize) -> (i64, i64) {
        let Some(i) = self.insts.get(k) else {
            return (-3, 15);
        };
        if i.mnemonic != "STG" {
            return (-3, 15);
        }
        if i.has("128") {
            (0, 15)
        } else if i.has("64") {
            (0, 7)
        } else if ["U8", "S8", "U16", "S16"].iter().any(|m| i.has(m)) {
            (-3, 3)
        } else {
            (0, 3)
        }
    }

    /// The only writer of a location that reaches instruction `k` on every
    /// path from the entry (`names` says which instructions may write it),
    /// when it is unguarded; `None` when a path reaches the entry with no
    /// write, two writers reach `k`, or the control flow is not followed.
    fn sole_writer(&self, k: usize, names: impl Fn(usize) -> bool) -> Option<usize> {
        let preds = self.preds.as_ref()?;
        let mut seen = vec![false; preds.len()];
        let mut todo = vec![k];
        let mut found = None;
        while let Some(at) = todo.pop() {
            if preds[at].is_empty() {
                return None;
            }
            for &j in &preds[at] {
                if std::mem::replace(&mut seen[j], true) {
                    continue;
                }
                if !names(j) {
                    todo.push(j);
                    continue;
                }
                if found.is_some_and(|f| f != j) || self.insts[j].guard.is_some() {
                    return None;
                }
                found = Some(j);
            }
        }
        found
    }

    /// Whether instruction `j` writes or may write predicate `p`: also the
    /// flag predicates of the lowered `.CC` pseudo-instructions, which
    /// write them without naming them.
    fn writes_pred(&self, j: usize, p: u8) -> bool {
        let i = &self.insts[j];
        self.pwrites[j].contains(&p)
            || (FLAGS.contains(&p)
                && i.mods.iter().any(|m| {
                    *m == crate::translate::pseudo::IADD_FLAGS
                        || *m == crate::translate::pseudo::CC_ZERO
                }))
    }

    /// The [`Affine`] value of register `r` before instruction `k`.
    fn affine_reg(&self, k: usize, r: u8, depth: u32) -> Option<Affine> {
        if r == 255 {
            return Some(Affine::konst(0));
        }
        if depth > 16 {
            return None;
        }
        let j = self.sole_writer(k, |j| self.writes[j].contains(&r))?;
        let i = &self.insts[j];
        match i.ops.first() {
            Some(Operand::Reg(d, _)) if *d == r => {}
            _ => return None,
        }
        // A writer that writes more than `r` (a pair, a carry out) is not
        // one of the forms below.
        if self.writes[j].len() != 1 || !self.pwrites[j].is_empty() {
            return None;
        }
        let src = |o: &Operand| self.affine_operand(j, o, depth + 1);
        let srcs = &i.ops[1..];
        let mods = i.mods.as_slice();
        match (i.mnemonic, mods, srcs) {
            ("S2R", [], [Operand::Sym(name)]) => {
                let at = AFFINE_IDS.iter().position(|n| n == name)?;
                let mut a = Affine::default();
                a.ids[at] = 1;
                Some(a)
            }
            ("MOV", [], [v]) => src(v),
            ("MOV", [], [v, m]) if imm_of(m) == Some(0xf) => src(v),
            ("IADD3", [], [a, b, c]) => src(a)?.add(src(b)?)?.add(src(c)?),
            ("LEA", [], [a, b, s]) => {
                let s = imm_of(s).filter(|&s| s < 32)?;
                src(a)?.scale(1 << s)?.add(src(b)?)
            }
            ("SHF", _, [a, s, z])
                if is_rz(z) && i.has("L") && mods.iter().all(|m| matches!(*m, "L" | "U32")) =>
            {
                let s = imm_of(s).filter(|&s| s < 32)?;
                src(a)?.scale(1 << s)
            }
            ("IMAD", _, [a, b, c])
                if mods
                    .iter()
                    .all(|m| matches!(*m, "MOV" | "SHL" | "U32" | "IADD")) =>
            {
                // a product of two non-constants has no shape
                let p = match (imm(a), imm(b)) {
                    (Some(x), Some(y)) => Affine::konst(x.checked_mul(y)?),
                    (Some(x), None) => src(b)?.scale(x)?,
                    (None, Some(y)) => src(a)?.scale(y)?,
                    (None, None) if is_rz(a) || is_rz(b) => Affine::konst(0),
                    (None, None) => return None,
                };
                p.add(src(c)?)
            }
            _ => None,
        }
    }

    /// The [`Affine`] value of source operand `o` of instruction `j`: a
    /// register (negated or not), `RZ` or an immediate.
    fn affine_operand(&self, j: usize, o: &Operand, depth: u32) -> Option<Affine> {
        match o {
            Operand::Reg(s, m) if !m.not && !m.abs && m.swz == crate::inst::Swz::None => {
                let v = self.affine_reg(j, *s, depth)?;
                if m.neg { v.scale(-1) } else { Some(v) }
            }
            Operand::Int(_) | Operand::Hex(_) => Some(Affine::konst(imm(o)?)),
            _ => None,
        }
    }

    /// The last writer of register `reg` before a guarded instruction `k`
    /// when it runs under the same guard: `k` and the writer lie in one
    /// straight run of instructions (each the only predecessor of the
    /// next), the writer is the last in it to write `reg`, and nothing
    /// between writes the guard's predicate. Wherever `k` runs, the writer
    /// ran just before with the value `k` reads.
    fn same_guard_writer(&self, k: usize, reg: u8) -> Option<usize> {
        let preds = self.preds.as_ref()?;
        let g = self.insts.get(k)?.guard.as_ref()?;
        let crate::Operand::Pred(p, _) = g else {
            return None;
        };
        let mut t = k;
        for _ in 0..64 {
            if t == 0 || preds[t].as_slice() != [t - 1] {
                return None;
            }
            let j = t - 1;
            if self.writes[j].contains(&reg) {
                return (self.insts[j].guard.as_ref() == Some(g)).then_some(j);
            }
            if self.writes_pred(j, *p) {
                return None;
            }
            t = j;
        }
        None
    }

    /// The c\[0\] byte `c0` whose doubleword register pair `r`, `r + 1`
    /// holds before instruction `k`: each register's only writer on every
    /// path from the entry is an unguarded `MOV` of the c\[0\] word at
    /// `c0` and `c0 + 4` respectively (Maxwell's way to take a base
    /// address from the driver bank).
    pub(crate) fn c0_pair(&self, k: usize, r: u8) -> Option<u32> {
        if r >= 254 {
            return None;
        }
        let word = |reg: u8| {
            let j = self
                .sole_writer(k, |j| self.writes[j].contains(&reg))
                .or_else(|| self.same_guard_writer(k, reg))?;
            let i = &self.insts[j];
            if self.writes[j].len() != 1 || !self.pwrites[j].is_empty() || !i.mods.is_empty() {
                return None;
            }
            match i.ops.as_slice() {
                [Operand::Reg(d, _), v] if *d == reg => c0_word(v),
                [Operand::Reg(d, _), v, m] if *d == reg && imm_of(m) == Some(0xf) => c0_word(v),
                _ => None,
            }
            .filter(|_| i.mnemonic == "MOV")
        };
        let lo = word(r)?;
        (lo.is_multiple_of(8) && word(r + 1)? == lo + 4).then_some(lo)
    }

    /// The [`AffineAddr`] register pair `r`, `r + 1` holds before
    /// instruction `k`: its low word is the c\[0\] word at `c0` plus an
    /// [`Affine`] value with the carry out (`IADD3.CCF lo, x, c[0][c0],
    /// mask`, or `IADD3 lo, Pc, x, c[0][c0], y`), and its high word the
    /// c\[0\] word at `c0 + 4` plus that carry and nothing else
    /// (`IADD3.X hi, RZ, c[0][c0 + 4], RZ, Pc, !PT`).
    pub(crate) fn affine_addr(&self, k: usize, r: u8) -> Option<AffineAddr> {
        if r >= 254 {
            return None;
        }
        let jl = self.sole_writer(k, |j| self.writes[j].contains(&r))?;
        let jh = self.sole_writer(k, |j| self.writes[j].contains(&(r + 1)))?;
        let (il, ih) = (&self.insts[jl], &self.insts[jh]);
        if self.writes[jl].len() != 1 || self.writes[jh].len() != 1 {
            return None;
        }
        // the low word: one c[0] word, the rest affine
        let (lo_srcs, carry): (Vec<&Operand>, u8) =
            match (il.mnemonic, il.mods.as_slice(), il.ops.as_slice()) {
                ("IADD3", [m], [Operand::Reg(d, _), a, b, Operand::Hex(_)])
                    if *m == crate::translate::pseudo::IADD_FLAGS && *d == r =>
                {
                    (vec![a, b], crate::translate::pseudo::CC_C)
                }
                ("IADD3", [], [Operand::Reg(d, _), Operand::Pred(p, false), x, y, z])
                    if *d == r && *p != 7 =>
                {
                    (vec![x, y, z], *p)
                }
                _ => return None,
            };
        let words: Vec<u32> = lo_srcs.iter().filter_map(|o| c0_word(o)).collect();
        let [c0] = words.as_slice() else {
            return None;
        };
        let c0 = *c0;
        if !c0.is_multiple_of(8) {
            return None;
        }
        let mut off = Affine::default();
        for &o in lo_srcs.iter().filter(|o| c0_word(o).is_none()) {
            off = off.add(self.affine_operand(jl, o, 0)?)?;
        }
        // the high word: the next c[0] word plus the carry
        let hi_ok = match (ih.mnemonic, ih.mods.as_slice(), ih.ops.as_slice()) {
            (
                "IADD3",
                ["X"],
                [
                    Operand::Reg(d, _),
                    x,
                    y,
                    z,
                    Operand::Pred(p, false),
                    Operand::Pred(7, true),
                ],
            ) if *d == r + 1 && *p == carry => {
                let srcs = [x, y, z];
                srcs.iter().filter(|o| c0_word(o) == Some(c0 + 4)).count() == 1
                    && srcs.iter().filter(|o| is_rz(o)).count() == 2
            }
            _ => false,
        };
        if !hi_ok || self.sole_writer(jh, |j| self.writes_pred(j, carry)) != Some(jl) {
            return None;
        }
        Some(AffineAddr { c0, off })
    }
}
