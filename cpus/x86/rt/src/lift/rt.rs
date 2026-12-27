//! What the generated templates call: the instruction's bytes, the guest
//! state as the instruction sees it while it runs, its memory accesses,
//! faults and exit. The hand-written side of the cut line
//! (`cpus/x86/gen/src/cut.rs`); it holds no instruction semantics.
//!
//! The same `St` serves both modes ([`Mode`]): in 64-bit mode the registers
//! are those of [`crate::regs64`], addresses are 64 bits, and a
//! RIP-relative operand is the address of the next instruction plus its
//! displacement (the lifter gives the instruction length when it is only
//! known after the immediate, see [`St::with_len`]).
//!
//! Register writes are kept in `St` and emitted when the template ends, so
//! the model's reads see its own writes and a fault raised under a
//! run-time condition (an IR guard) still comes before every effect.
//!
//! A locked instruction (a LOCK prefix, or XCHG with a memory operand) is
//! one atomic read-modify-write: its one load is a first guess of the old
//! value, its one store a sequentially consistent compare-and-swap against
//! that guess, and when another thread changed the word in between, the
//! swap fails, no register is written, and the instruction runs again.

use relift_ir::{BinOp, Builder, CmpOp, Endian, Next, Op, Order, Reg, Value, Width};

use crate::decode::{Head, Map, Mode, modrm_tail, word};
use crate::{regs, regs64};

pub use super::LiftError;
pub use super::encoding::Encoding;

/// Where a branch goes.
#[derive(Clone, Copy, Debug)]
pub enum Target {
    /// A known address of 32-bit code.
    Const(u32),
    /// A known address of 64-bit code.
    Const64(u64),
    /// A computed address.
    Dynamic(Value),
}

/// How the instruction ends.
#[derive(Clone, Copy, Debug)]
pub enum End {
    /// It goes on (or branches as `St::next`).
    Normal,
    /// It raises exception `vector` with EIP at the instruction.
    Fault(u8),
    /// A software interrupt `INT n` with EIP after the instruction.
    Int(u8),
}

/// The guest state of one instruction while its template runs.
pub struct St<'a> {
    bytes: &'a [u8],
    head: Head,
    /// The first byte after the prefixes and the escape bytes, that is
    /// the opcode byte.
    op_at: usize,
    /// One past the last byte the template used.
    end: usize,
    pc: u64,
    mode: Mode,
    /// The instruction length a RIP-relative operand counts from, when the
    /// lifter knows it.
    len: Option<usize>,
    /// The instruction length the template's RIP-relative address counted
    /// from.
    rip_rel: Option<usize>,
    cur: Vec<Option<Value>>,
    written: Vec<Reg>,
    next: Option<(Target, Option<Value>)>,
    end_kind: End,
    effects: bool,
    bad: Option<&'static str>,
    /// The floating-point units the template used: bit 0 SSE, bit 1 x87.
    pub fp_units: u8,
    /// The template used a Zen 2-specific measured approximation.
    pub requires_zen2: bool,
    /// C1 of the last x87 operation: its result was rounded up.
    x87_c1: Option<Value>,
    lock: Lock,
    /// The memory operand of an x87 instruction in 64-bit mode had its
    /// canonical-address fault guarded at its effective address
    /// ([`St::ea`]), before the instruction's first floating-point
    /// operation.
    canon: bool,
    /// A floating-point operation (an intrinsic, an effect in the IR) was
    /// emitted.
    fp_done: bool,
}

/// Where a locked instruction's read-modify-write stands.
#[derive(Clone, Copy, Debug)]
enum Lock {
    /// Not a locked instruction.
    No,
    /// Locked; no load yet.
    Armed,
    /// Locked; loaded `old` at `addr`.
    Loaded { addr: Value, old: Value },
    /// Locked; the compare-and-swap of `new` at `addr` succeeded when `ok`
    /// is 1.
    Swapped { addr: Value, new: Value, ok: Value },
}

/// How an instruction left off.
pub struct Finished {
    /// Where execution goes.
    pub next: Next,
    /// How it ends.
    pub end: End,
    /// The instruction length in bytes.
    pub len: u32,
}

impl<'a> St<'a> {
    /// The state for the instruction `bytes` at `pc`, whose prefixes and
    /// opcode `head` has read.
    pub fn new(bytes: &'a [u8], head: Head, pc: u64) -> St<'a> {
        let op_at = head.after_opcode - 1;
        let xchg_mem = head.map() == Map::Base
            && matches!(head.opcode(), 0x86 | 0x87)
            && head.modrm() >> 6 != 3;
        let lock = if head.word & word::LOCK != 0 || xchg_mem {
            Lock::Armed
        } else {
            Lock::No
        };
        St {
            bytes,
            head,
            op_at,
            end: head.after_opcode,
            pc,
            mode: head.mode,
            len: None,
            rip_rel: None,
            cur: Vec::new(),
            written: Vec::new(),
            next: None,
            end_kind: End::Normal,
            effects: false,
            bad: None,
            lock,
            fp_units: 0,
            requires_zen2: false,
            x87_c1: None,
            canon: false,
            fp_done: false,
        }
    }

    /// The state as [`St::new`], for an instruction of `len` bytes, the
    /// length a RIP-relative operand counts from.
    pub fn with_len(bytes: &'a [u8], head: Head, pc: u64, len: usize) -> St<'a> {
        let mut st = St::new(bytes, head, pc);
        st.len = Some(len);
        st
    }

    /// Whether the template computed a RIP-relative address, and the
    /// instruction length it counted from.
    pub fn rip_relative(&self) -> Option<usize> {
        self.rip_rel
    }

    /// The instruction length as far as the template has read the bytes.
    pub fn finish_len(&self) -> usize {
        self.end
    }

    /// The register of general-purpose register `n` in this mode.
    fn gpr_reg(&self, n: u32) -> Reg {
        match self.mode {
            Mode::Protected => regs::gpr(n & 7),
            Mode::Long => regs64::gpr(n & 15),
        }
    }

    /// The address width.
    fn aw(&self) -> Width {
        match self.mode {
            Mode::Protected => Width::W32,
            Mode::Long => Width::W64,
        }
    }

    /// `pc + n` in the address width.
    fn pc_plus(&self, n: u64) -> u64 {
        let v = self.pc.wrapping_add(n);
        match self.mode {
            Mode::Protected => v & 0xFFFF_FFFF,
            Mode::Long => v,
        }
    }

    fn at(&mut self, off: usize) -> u128 {
        match self.bytes.get(off) {
            Some(b) => {
                self.end = self.end.max(off + 1);
                u128::from(*b)
            }
            None => {
                self.bad = Some("an instruction past the bytes given");
                0
            }
        }
    }

    /// Records that the template used the byte at offset `k` from the
    /// first escape or opcode byte (the opcode and the byte after it come
    /// from the template word).
    pub fn used(&mut self, k: u32) {
        let off = self.head.prefixes + k as usize;
        let _ = self.at(off);
    }

    /// The byte at offset `k` from the first escape or opcode byte.
    pub fn byte(&mut self, k: u32) -> u128 {
        let off = self.head.prefixes + k as usize;
        self.at(off)
    }

    /// The byte at offset `k` from the opcode byte (a VEX template's
    /// bytes, whose prefix is two or three bytes long).
    pub fn op_byte(&mut self, k: u32) -> u128 {
        let off = self.op_at + k as usize;
        self.at(off)
    }

    /// Records that the template used the byte at offset `k` from the
    /// opcode byte.
    pub fn used_op(&mut self, k: u32) {
        let _ = self.op_byte(k);
    }

    /// VEX.vvvv as the model holds it (`Head::vvvv`).
    pub fn vvvv(&self) -> i128 {
        i128::from(self.head.vvvv)
    }

    fn modrm_at(&self) -> usize {
        self.op_at + 1
    }

    fn tail(&self) -> usize {
        let m = self.head.modrm();
        let sib = self.bytes.get(self.modrm_at() + 1).copied().unwrap_or(0);
        modrm_tail(m, sib, self.head.addr16())
    }

    /// The byte at offset `k` after the ModR/M memory operand.
    pub fn imm(&mut self, k: u32) -> u128 {
        let off = self.modrm_at() + 1 + self.tail() + k as usize;
        self.at(off)
    }

    /// The address of the next instruction, as far as the template has
    /// read the bytes.
    pub fn next_pc(&self) -> u128 {
        u128::from(self.pc_plus(self.end as u64))
    }

    /// The segment of the ModR/M memory operand: the override, or SS for a
    /// base of ESP or EBP (BP in 16-bit addressing), DS otherwise.
    pub fn ea_seg(&self) -> i128 {
        if let Some(s) = self.head.seg() {
            return i128::from(s);
        }
        let m = self.head.modrm();
        let (md, rm) = (m >> 6, m & 7);
        if self.mode == Mode::Long {
            let base = if rm == 4 {
                self.bytes.get(self.modrm_at() + 1).copied().unwrap_or(0) & 7
            } else {
                rm
            };
            let ss = !self.head.rex(word::REX_B) && (base == 4 || (base == 5 && md != 0));
            return if ss { 2 } else { 3 };
        }
        let ss = if self.head.addr16() {
            matches!(rm, 2 | 3) || (rm == 6 && md != 0)
        } else if rm == 4 {
            let sib = self.bytes.get(self.modrm_at() + 1).copied().unwrap_or(0);
            let base = sib & 7;
            base == 4 || (base == 5 && md != 0)
        } else {
            rm == 5 && md != 0
        };
        if ss { 2 } else { 3 }
    }

    fn disp(&mut self, off: usize, n: usize) -> u32 {
        let mut v = 0u32;
        for k in 0..n {
            v |= (self.at(off + k) as u32) << (8 * k);
        }
        match n {
            1 => v as u8 as i8 as i32 as u32,
            2 => v as u16 as i16 as i32 as u32,
            _ => v,
        }
    }

    /// The offset of the ModR/M memory operand (zero-extended to 64 bits,
    /// before the segment base).
    pub fn ea(&mut self, b: &mut Builder) -> Value {
        let m = self.head.modrm();
        let (md, rm) = (m >> 6, m & 7);
        let at = self.modrm_at();
        let _ = self.at(at);
        if self.mode == Mode::Long {
            let v = self.ea64(b, md, rm, at + 1);
            if self.head.map() == Map::Base
                && (0xD8..=0xDF).contains(&self.head.opcode())
                && md != 3
            {
                self.canonical_guard(b, v);
            }
            return v;
        }
        let v = if self.head.addr16() {
            self.ea16(b, md, rm, at + 1)
        } else {
            self.ea32(b, md, rm, at + 1)
        };
        b.zext(v, Width::W64)
    }

    /// The 64-bit mode effective address: REX.B and REX.X extend the base
    /// and index, `mod 00 r/m 101` is RIP-relative, and with the
    /// address-size prefix the sum is truncated to 32 bits.
    fn ea64(&mut self, b: &mut Builder, md: u8, rm: u8, at: usize) -> Value {
        let a32 = self.head.addr_bits() == 32;
        let rb = u32::from(self.head.rex(word::REX_B)) << 3;
        let rx = u32::from(self.head.rex(word::REX_X)) << 3;
        let mut p = at;
        let mut disp_len = match md {
            1 => 1,
            2 => 4,
            _ => 0,
        };
        if rm == 5 && md == 0 {
            let d = self.disp(p, 4);
            let len = self.len.unwrap_or(p + 4);
            self.rip_rel = Some(len);
            let len = len as u64;
            let ea = self.pc_plus(len).wrapping_add(d as i32 as i64 as u64);
            let ea = if a32 { ea & 0xFFFF_FFFF } else { ea };
            return b.konst(Width::W64, u128::from(ea));
        }
        let mut base: Option<Value> = None;
        let mut index: Option<(Value, u8)> = None;
        if rm == 4 {
            let sib = self.at(p) as u8;
            p += 1;
            let (scale, idx, bs) = (sib >> 6, (sib >> 3) & 7, sib & 7);
            let ix = u32::from(idx) | rx;
            if ix != 4 {
                let r = self.get(b, regs64::gpr(ix));
                index = Some((r, scale));
            }
            if bs == 5 && md == 0 {
                disp_len = 4;
            } else {
                base = Some(self.get(b, regs64::gpr(u32::from(bs) | rb)));
            }
        } else {
            base = Some(self.get(b, regs64::gpr(u32::from(rm) | rb)));
        }
        let d = self.disp(p, disp_len) as i32 as i64 as u64;
        let w = Width::W64;
        let index = index.map(|(r, scale)| {
            if scale == 0 {
                r
            } else {
                let s = b.konst(w, u128::from(scale));
                b.bin(BinOp::Shl, r, s)
            }
        });
        let mut acc = match (base, index) {
            (Some(x), Some(y)) => Some(b.bin(BinOp::Add, x, y)),
            (Some(x), None) | (None, Some(x)) => Some(x),
            (None, None) => None,
        };
        if disp_len != 0 || acc.is_none() {
            let k = b.konst(w, u128::from(d));
            acc = Some(match acc {
                Some(a) if d != 0 => b.bin(BinOp::Add, a, k),
                Some(a) => a,
                None => k,
            });
        }
        let v = acc.unwrap_or_else(|| b.konst(w, 0));
        if a32 {
            let t = b.trunc(v, Width::W32);
            b.zext(t, Width::W64)
        } else {
            v
        }
    }

    fn ea32(&mut self, b: &mut Builder, md: u8, rm: u8, at: usize) -> Value {
        let mut base: Option<Value> = None;
        let mut index: Option<Value> = None;
        let mut p = at;
        let mut disp_len = match md {
            1 => 1,
            2 => 4,
            _ => 0,
        };
        if rm == 4 {
            let sib = self.at(p) as u8;
            p += 1;
            let (scale, idx, bs) = (sib >> 6, (sib >> 3) & 7, sib & 7);
            if idx != 4 {
                let r = self.get(b, regs::gpr(u32::from(idx)));
                index = Some(if scale == 0 {
                    r
                } else {
                    let s = b.konst(Width::W32, u128::from(scale));
                    b.bin(BinOp::Shl, r, s)
                });
            }
            if bs == 5 && md == 0 {
                disp_len = 4;
            } else {
                base = Some(self.get(b, regs::gpr(u32::from(bs))));
            }
        } else if rm == 5 && md == 0 {
            disp_len = 4;
        } else {
            base = Some(self.get(b, regs::gpr(u32::from(rm))));
        }
        let d = self.disp(p, disp_len);
        let mut acc = match (base, index) {
            (Some(x), Some(y)) => Some(b.bin(BinOp::Add, x, y)),
            (Some(x), None) | (None, Some(x)) => Some(x),
            (None, None) => None,
        };
        if disp_len != 0 || acc.is_none() {
            let k = b.konst(Width::W32, u128::from(d));
            acc = Some(match acc {
                Some(a) if d != 0 => b.bin(BinOp::Add, a, k),
                Some(a) => a,
                None => k,
            });
        }
        acc.unwrap_or_else(|| b.konst(Width::W32, 0))
    }

    fn ea16(&mut self, b: &mut Builder, md: u8, rm: u8, at: usize) -> Value {
        let w16 = Width::W16;
        let r16 = |s: &mut Self, b: &mut Builder, n: u32| {
            let v = s.get(b, regs::gpr(n));
            b.trunc(v, w16)
        };
        let (bx, bp, si, di) = (3, 5, 6, 7);
        let sum = |s: &mut Self, b: &mut Builder, x: u32, y: u32| {
            let p = r16(s, b, x);
            let q = r16(s, b, y);
            b.bin(BinOp::Add, p, q)
        };
        let disp_len = match md {
            1 => 1,
            2 => 2,
            _ if rm == 6 => 2,
            _ => 0,
        };
        let base = match rm {
            0 => Some(sum(self, b, bx, si)),
            1 => Some(sum(self, b, bx, di)),
            2 => Some(sum(self, b, bp, si)),
            3 => Some(sum(self, b, bp, di)),
            4 => Some(r16(self, b, si)),
            5 => Some(r16(self, b, di)),
            6 if md == 0 => None,
            6 => Some(r16(self, b, bp)),
            _ => Some(r16(self, b, bx)),
        };
        let d = self.disp(at, disp_len) as u16;
        let k = b.konst(w16, u128::from(d));
        let v = match base {
            Some(x) if disp_len != 0 => b.bin(BinOp::Add, x, k),
            Some(x) => x,
            None => k,
        };
        b.zext(v, Width::W32)
    }

    /// The current value of `r`.
    pub fn get(&mut self, b: &mut Builder, r: Reg) -> Value {
        if let Some(Some(v)) = self.cur.get(r.index()) {
            return *v;
        }
        b.get(r)
    }

    /// Writes `v` to `r`, or, under the condition `g`, keeps the old value
    /// when `g` is 0.
    pub fn set(&mut self, b: &mut Builder, r: Reg, v: Value, g: Option<Value>) {
        let v = match g {
            Some(g) => {
                let old = self.get(b, r);
                b.select(g, v, old)
            }
            None => v,
        };
        if self.cur.len() <= r.index() {
            self.cur.resize(r.index() + 1, None);
        }
        if self.cur[r.index()].is_none() {
            self.written.push(r);
        }
        self.cur[r.index()] = Some(v);
    }

    /// General-purpose register `i` as `os` bits; with `hi`, an 8-bit
    /// access to 4 to 7 is AH, CH, DH or BH.
    pub fn gpr(&mut self, b: &mut Builder, i: u32, os: u32, hi: bool) -> Value {
        if os == 8 && hi && (4..8).contains(&i) {
            let r = self.gpr_reg(i - 4);
            let r = self.get(b, r);
            return b.extract(r, 8, Width::W8);
        }
        let r = self.gpr_reg(i);
        let r = self.get(b, r);
        let full = b.width(r).bits();
        match os {
            n if n == full => r,
            n if n > full => b.zext(r, Width::new(n)),
            n => b.trunc(r, Width::new(n)),
        }
    }

    /// Writes general-purpose register `i` with `v`: 8 and 16 bits merge
    /// into the register (with `hi`, 8 bits to 4 to 7 are AH to BH). In
    /// 32-bit code 32 bits replace it and 64 bits keep the low half; in
    /// 64-bit mode 32 bits are zero-extended and 64 bits replace it.
    pub fn set_gpr(&mut self, b: &mut Builder, i: u32, v: Value, hi: bool, g: Option<Value>) {
        let w = b.width(v).bits();
        let (n, lo) = if w == 8 && hi && (4..8).contains(&i) {
            (i - 4, 8)
        } else {
            (i, 0)
        };
        let r = self.gpr_reg(n);
        let new = match (self.mode, w) {
            (Mode::Protected, 32) | (Mode::Long, 64) => v,
            (Mode::Protected, 64) => b.trunc(v, Width::W32),
            (Mode::Long, 32) => b.zext(v, Width::W64),
            _ => {
                let old = self.get(b, r);
                insert(b, old, v, lo)
            }
        };
        self.set(b, r, new, g);
    }

    /// The base of segment `s` (the model's numbering): FS and GS have one.
    pub fn seg_base(&mut self, b: &mut Builder, s: u32) -> Value {
        let long = self.mode == Mode::Long;
        let base = match (s, long) {
            (4, false) => self.get(b, regs::FS_BASE),
            (5, false) => self.get(b, regs::GS_BASE),
            (4, true) => return self.get(b, regs64::FS_BASE),
            (5, true) => return self.get(b, regs64::GS_BASE),
            _ => return b.konst(Width::W64, 0),
        };
        b.zext(base, Width::W64)
    }

    fn addr(&self, b: &mut Builder, a: Value) -> Value {
        let aw = self.aw();
        match b.width(a) {
            w if w == aw => a,
            w if w.bits() < aw.bits() => b.zext(a, aw),
            _ => b.trunc(a, aw),
        }
    }

    /// Reads `n` bits at the linear address `a`.
    pub fn load(&mut self, b: &mut Builder, a: Value, n: u32, g: Option<Value>) -> Value {
        let a = self.addr(b, a);
        if let Some(g) = g {
            if !matches!(self.lock, Lock::No) || !n.is_multiple_of(8) || n > 128 {
                self.bad = Some("a load under a run-time condition of this kind");
                return b.konst(Width::new(n), 0);
            }
            let g = b.zext(g, Width::new(128));
            let a = b.zext(a, Width::new(128));
            let k = b.konst(Width::new(128), u128::from(n / 8));
            let v = b.intrinsic(super::LOAD_IF, &[g, a, k], Some(Width::new(128)));
            return if n == 128 {
                v
            } else {
                b.trunc(v, Width::new(n))
            };
        }
        if !matches!(n, 8 | 16 | 32 | 64 | 128) {
            if !matches!(self.lock, Lock::No) {
                self.bad = Some("a locked access of an odd width");
            }
            let mut acc: Option<Value> = None;
            let mut done = 0;
            for w in pieces(n) {
                let aw = b.width(a);
                let off = b.konst(aw, u128::from(done / 8));
                let at = b.add(a, off);
                let v = b.load(at, Width::new(w), Endian::Little, Order::Plain);
                acc = Some(match acc {
                    None => v,
                    Some(lo) => b.concat(v, lo),
                });
                done += w;
            }
            return acc.unwrap_or_else(|| b.konst(Width::new(n), 0));
        }
        match self.lock {
            Lock::Loaded { addr, old: v } | Lock::Swapped { addr, new: v, .. }
                if same(b, addr, a) && b.width(v).bits() == n =>
            {
                return v;
            }
            _ => {}
        }
        let v = b.load(a, Width::new(n), Endian::Little, Order::Plain);
        match self.lock {
            Lock::No => {}
            Lock::Armed => self.lock = Lock::Loaded { addr: a, old: v },
            Lock::Loaded { addr, old } if same(b, addr, a) && b.width(old).bits() != n => {
                self.lock = Lock::Loaded { addr: a, old: v };
            }
            Lock::Swapped { addr, new, .. } if same(b, addr, a) && b.width(new).bits() != n => {}
            Lock::Loaded { .. } | Lock::Swapped { .. } => {
                self.bad = Some("a locked instruction that loads two words");
            }
        }
        v
    }

    /// Writes `v` at the linear address `a`.
    pub fn store(&mut self, b: &mut Builder, a: Value, v: Value, g: Option<Value>) {
        let a = self.addr(b, a);
        self.effects = true;
        let n = b.width(v).bits();
        if let Some(g) = g {
            if !matches!(self.lock, Lock::No) || !n.is_multiple_of(8) || n > 128 {
                self.bad = Some("a store under a run-time condition of this kind");
                return;
            }
            let g = b.zext(g, Width::new(128));
            let a = b.zext(a, Width::new(128));
            let v = if n == 128 {
                v
            } else {
                b.zext(v, Width::new(128))
            };
            let k = b.konst(Width::new(128), u128::from(n / 8));
            b.intrinsic(super::STORE_IF, &[g, a, v, k], None);
            return;
        }
        if !matches!(n, 8 | 16 | 32 | 64 | 128) {
            if !matches!(self.lock, Lock::No) {
                self.bad = Some("a locked access of an odd width");
            }
            let mut done = 0;
            for w in pieces(n) {
                let aw = b.width(a);
                let off = b.konst(aw, u128::from(done / 8));
                let at = b.add(a, off);
                let part = b.extract(v, done, Width::new(w));
                b.store(at, part, Endian::Little, Order::Plain);
                done += w;
            }
            return;
        }
        match self.lock {
            Lock::No => b.store(a, v, Endian::Little, Order::Plain),
            Lock::Loaded { addr, old } => {
                if b.width(old) != b.width(v) {
                    self.bad = Some("a locked store of another width than its load");
                    return;
                }
                let seen = b.compare_swap(addr, old, v, Endian::Little, Order::SeqCst);
                let ok = b.cmp(CmpOp::Eq, seen, old);
                self.lock = Lock::Swapped { addr, new: v, ok };
            }
            Lock::Armed | Lock::Swapped { .. } => {
                self.bad = Some("a locked store without one load before it");
            }
        }
    }

    /// C1 after the instruction's x87 operations: whether the last result
    /// was rounded up, 0 when it had none.
    pub fn x87_c1(&mut self, b: &mut Builder) -> Value {
        match self.x87_c1 {
            Some(v) => v,
            None => b.konst(Width::W1, 0),
        }
    }

    /// `IN`: the `w`-bit value of port `port` ([`super::PORT_IN`]). Under a
    /// run-time condition it is not expressible.
    pub fn port_in(&mut self, b: &mut Builder, port: Value, w: u32, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("a port read under a run-time condition");
        }
        self.effects = true;
        let p = b.zext(port, Width::W32);
        let k = b.konst(Width::W32, u128::from(w));
        let v = b.intrinsic(super::PORT_IN, &[p, k], Some(Width::W32));
        if w == 32 {
            v
        } else {
            b.trunc(v, Width::new(w))
        }
    }

    /// `OUT`: writes the `w`-bit `v` to port `port` ([`super::PORT_OUT`]).
    pub fn port_out(&mut self, b: &mut Builder, port: Value, v: Value, w: u32, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a port write under a run-time condition");
        }
        self.effects = true;
        let p = b.zext(port, Width::W32);
        let x = if w == 32 { v } else { b.zext(v, Width::W32) };
        let k = b.konst(Width::W32, u128::from(w));
        b.intrinsic(super::PORT_OUT, &[p, x, k], None);
    }

    /// `RDMSR`: the 64-bit register `msr` ([`super::RDMSR`]).
    pub fn rdmsr(&mut self, b: &mut Builder, msr: Value, g: Option<Value>) -> Value {
        if g.is_some() {
            self.bad = Some("an MSR read under a run-time condition");
        }
        self.effects = true;
        let m = b.zext(msr, Width::W32);
        b.intrinsic(super::RDMSR, &[m], Some(Width::W64))
    }

    /// `WRMSR`: register `msr` gets `v` ([`super::WRMSR`]).
    pub fn wrmsr(&mut self, b: &mut Builder, msr: Value, v: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("an MSR write under a run-time condition");
        }
        self.effects = true;
        let m = b.zext(msr, Width::W32);
        let x = b.zext(v, Width::W64);
        b.intrinsic(super::WRMSR, &[m, x], None);
    }

    /// The system operation `op` ([`super::sys`]) on `a` and `b64`
    /// ([`super::SYS`]); gives its 64-bit result (0 where it has none).
    pub fn sys(
        &mut self,
        b: &mut Builder,
        op: u32,
        a: Value,
        b64: Value,
        g: Option<Value>,
    ) -> Value {
        if g.is_some() {
            self.bad = Some("a system instruction under a run-time condition");
        }
        self.effects = true;
        let k = b.konst(Width::W32, u128::from(op));
        let a = b.zext(a, Width::W64);
        let x = b.zext(b64, Width::W64);
        b.intrinsic(super::SYS, &[k, a, x], Some(Width::W64))
    }

    /// A memory fence of `order` (MFENCE, LFENCE, SFENCE).
    pub fn fence(&mut self, b: &mut Builder, order: Order) {
        self.effects = true;
        b.fence(order);
    }

    /// Runs floating-point operation `f` ([`super::fp`]) on `args`: the
    /// intrinsic, with the control register after the operands; its flags
    /// go to MXCSR (SSE) or the x87 status word. Gives the result,
    /// `f.width` bits. Under `g` the flags are kept when `g` is 0. The
    /// block then starts with the guard of [`super::TRAP_FP_UNMASKED`].
    pub fn fp(
        &mut self,
        b: &mut Builder,
        f: &super::fp::FpFn,
        args: &[Value],
        g: Option<Value>,
    ) -> Value {
        use super::fp::{C1_AT, FLAGS_AT, Unit};
        let long = self.mode == Mode::Long;
        let (mxcsr, fcw, fsw) = if long {
            (regs64::MXCSR, regs64::FCW, regs64::FSW)
        } else {
            (regs::MXCSR, regs::FCW, regs::FSW)
        };
        let ctl_reg = match f.unit {
            Unit::Sse => mxcsr,
            Unit::X87 => fcw,
        };
        self.fp_units |= match f.unit {
            Unit::Sse => 1,
            Unit::X87 => 2,
        };
        let ctl = self.get(b, ctl_reg);
        let mut a: Vec<Value> = args.iter().map(|v| b.zext(*v, Width::W128)).collect();
        a.push(b.zext(ctl, Width::W128));
        let raw = b.intrinsic(f.name, &a, Some(Width::W128));
        self.fp_done = true;
        let flags = b.extract(raw, FLAGS_AT, Width::new(6));
        match f.unit {
            Unit::Sse => {
                let f32w = b.zext(flags, Width::W32);
                let new = b.or(ctl, f32w);
                self.set(b, mxcsr, new, g);
            }
            Unit::X87 => {
                let sw = self.get(b, fsw);
                let f16 = b.zext(flags, Width::W16);
                let new = b.or(sw, f16);
                self.set(b, fsw, new, g);
                let c1 = b.extract(raw, C1_AT, Width::W1);
                self.x87_c1 = Some(match (g, self.x87_c1) {
                    (Some(g), Some(old)) => b.select(g, c1, old),
                    (Some(g), None) => {
                        let zero = b.konst(Width::W1, 0);
                        b.select(g, c1, zero)
                    }
                    (None, _) => c1,
                });
            }
        }
        b.extract(raw, 0, Width::new(f.width))
    }

    /// Loads segment register `seg` (the model's numbering) with `sel`
    /// through the guest layer ([`super::LOAD_SEG`]), which gives the new
    /// base for FS and GS (0 for the others) and faults a selector it
    /// refuses. Under a run-time condition it is not expressible.
    pub fn load_seg(&mut self, b: &mut Builder, seg: u32, sel: Value, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("a segment load under a run-time condition");
            return;
        }
        let s = b.konst(Width::W32, u128::from(seg));
        let sel32 = b.zext(sel, Width::W32);
        self.effects = true;
        let sel16 = b.trunc(sel32, Width::W16);
        if self.mode == Mode::Long {
            let base = b.intrinsic(super::LOAD_SEG, &[s, sel32], Some(Width::W64));
            self.set(b, regs64::seg(seg), sel16, None);
            match seg {
                4 => self.set(b, regs64::FS_BASE, base, None),
                5 => self.set(b, regs64::GS_BASE, base, None),
                _ => {}
            }
            return;
        }
        let base = b.intrinsic(super::LOAD_SEG, &[s, sel32], Some(Width::W32));
        self.set(b, regs::seg(seg), sel16, None);
        match seg {
            4 => self.set(b, regs::FS_BASE, base, None),
            5 => self.set(b, regs::GS_BASE, base, None),
            _ => {}
        }
    }

    /// Records a branch to `t`, taken when `g` is 1 (always without `g`).
    pub fn branch(&mut self, _b: &mut Builder, t: Target, g: Option<Value>) {
        if self.next.is_some() {
            self.bad = Some("two branches");
        }
        self.next = Some((t, g));
    }

    /// Raises exception `vector` (EIP at the instruction), when `g` is 1
    /// (always without `g`).
    pub fn fault(&mut self, b: &mut Builder, vector: u8, g: Option<Value>) {
        match g {
            Some(g) => {
                if self.canon && self.fp_done && matches!(vector, 12 | 13) {
                    return;
                }
                if self.effects {
                    self.bad = Some("a fault after a store");
                }
                b.guard(g, super::FAULT_BASE + u32::from(vector));
            }
            None => self.end_kind = End::Fault(vector),
        }
    }

    /// The #GP (or #SS for a stack segment) of a non-canonical linear
    /// address: an x87 instruction's operand is checked when its effective
    /// address is formed, since its value comes from a floating-point
    /// operation the IR counts as an effect and no guard may follow one.
    /// The template's own check of the same address is then dropped
    /// ([`St::fault`]). Hand-lifted instructions call it on their own memory
    /// operand.
    pub fn canonical_guard(&mut self, b: &mut Builder, ea: Value) {
        let seg = self.ea_seg();
        let base = self.seg_base(b, u32::try_from(seg).unwrap_or(0));
        let a = b.bin(BinOp::Add, ea, base);
        let top = b.extract(a, 47, Width::new(17));
        let zero = b.konst(Width::new(17), 0);
        let ones = b.konst(Width::new(17), 0x1_FFFF);
        let nz = b.cmp(CmpOp::Ne, top, zero);
        let no = b.cmp(CmpOp::Ne, top, ones);
        let bad = b.and(nz, no);
        let vector: u8 = if seg == 2 { 12 } else { 13 };
        b.guard(bad, super::FAULT_BASE + u32::from(vector));
        self.canon = true;
    }

    /// `INT n`.
    pub fn int(&mut self, _b: &mut Builder, n: u8, g: Option<Value>) {
        if g.is_some() {
            self.bad = Some("INT under a run-time condition");
        }
        self.end_kind = End::Int(n);
    }

    /// Refuses an instruction that reaches an undefined value at `site`
    /// (`function#n`, see `relift_cpu_x86::profile::UNDEFINED`) that no native
    /// measurement covers. The template calls it under the lift-time
    /// condition the value is made under.
    ///
    /// # Errors
    ///
    /// Always.
    pub fn unmeasured(&mut self, site: &'static str) -> Result<(), LiftError> {
        Err(LiftError::Unmeasured(site))
    }

    /// The placeholder of an unmeasured undefined value of `w` bits, which
    /// [`St::unmeasured`] keeps from being used.
    pub fn undefined(&mut self, b: &mut Builder, w: u32) -> Value {
        b.konst(Width::new(w), 0)
    }

    /// Emits the register writes and gives the exit.
    ///
    /// # Errors
    ///
    /// The template did something `St` cannot express.
    pub fn finish(self, b: &mut Builder) -> Result<Finished, &'static str> {
        if let Some(e) = self.bad {
            return Err(e);
        }
        let after = self.pc_plus(self.end as u64);
        if let Some(n) = self.len
            && n != self.end
        {
            return Err("an instruction whose length changed between passes");
        }
        let ok = match self.lock {
            Lock::Swapped { ok, .. } => Some(ok),
            Lock::Loaded { .. } if !matches!(self.end_kind, End::Normal) => None,
            Lock::Loaded { .. } => return Err("a locked load without its store"),
            Lock::No | Lock::Armed => None,
        };
        for r in &self.written {
            if let Some(Some(v)) = self.cur.get(r.index()) {
                let v = match ok {
                    Some(ok) => {
                        let old = b.get(*r);
                        b.select(ok, *v, old)
                    }
                    None => *v,
                };
                b.set(*r, v);
            }
        }
        if let Some(ok) = ok {
            if self.next.is_some() || !matches!(self.end_kind, End::Normal) {
                return Err("a locked instruction that branches or traps");
            }
            return Ok(Finished {
                next: Next::Select {
                    cond: ok,
                    taken: after,
                    not_taken: self.pc,
                },
                end: self.end_kind,
                len: self.end as u32,
            });
        }
        let konst = |t: Target| match t {
            Target::Const(c) => Some(u64::from(c)),
            Target::Const64(c) => Some(c),
            Target::Dynamic(_) => None,
        };
        let next = match (self.end_kind, self.next) {
            (End::Fault(_), _) => Next::Const(self.pc),
            (_, None) => Next::Const(after),
            (_, Some((Target::Dynamic(v), None))) => Next::Dynamic(self.addr(b, v)),
            (_, Some((Target::Dynamic(v), Some(g)))) => {
                let v = self.addr(b, v);
                let n = b.konst(self.aw(), u128::from(after));
                Next::Dynamic(b.select(g, v, n))
            }
            (_, Some((t, None))) => Next::Const(konst(t).unwrap_or(after)),
            (_, Some((t, Some(g)))) => Next::Select {
                cond: g,
                taken: konst(t).unwrap_or(after),
                not_taken: after,
            },
        };
        Ok(Finished {
            next,
            end: self.end_kind,
            len: self.end as u32,
        })
    }
}

/// Whether `x` and `y` are one value: the same instruction, or the same
/// pure operation (no memory access) on operands that are one value. The
/// templates of the group opcodes compute their memory operand's address,
/// and read it, twice.
fn same(b: &Builder, x: Value, y: Value) -> bool {
    if x == y {
        return true;
    }
    let (Some(ox), Some(oy)) = (b.op(x), b.op(y)) else {
        return false;
    };
    let pure = matches!(
        ox,
        Op::Const(_)
            | Op::Get(_)
            | Op::Un(..)
            | Op::Bin(..)
            | Op::Cmp(..)
            | Op::Select(..)
            | Op::Ext(..)
            | Op::Extract(..)
            | Op::Concat(..)
    );
    pure && b.width(x) == b.width(y)
        && ox.map_values(&|_| x) == oy.map_values(&|_| x)
        && ox
            .operands()
            .iter()
            .zip(oy.operands())
            .all(|(p, q)| same(b, *p, q))
}

/// The access widths, low first, an `n`-bit access (a multiple of 8, the
/// 80 bits of an x87 register) is made of, as the C the emitter writes has
/// only 8, 16, 32, 64 and 128 bits.
fn pieces(n: u32) -> Vec<u32> {
    let mut out = Vec::new();
    let mut left = n;
    while left > 0 {
        let w = [128, 64, 32, 16, 8]
            .into_iter()
            .find(|w| *w <= left)
            .unwrap_or(8);
        out.push(w);
        left = left.saturating_sub(w);
    }
    out
}

/// `old` with `v` written at bit `lo`.
fn insert(b: &mut Builder, old: Value, v: Value, lo: u32) -> Value {
    let ow = b.width(old).bits();
    let vw = b.width(v).bits();
    let mut parts = Vec::new();
    if lo + vw < ow {
        parts.push(b.extract(old, lo + vw, Width::new(ow - lo - vw)));
    }
    parts.push(v);
    if lo > 0 {
        parts.push(b.extract(old, 0, Width::new(lo)));
    }
    let mut acc = parts[0];
    for p in &parts[1..] {
        acc = b.concat(acc, *p);
    }
    acc
}

/// The segment override of the template word, or `default`.
pub fn seg_or(w: u128, default: i128) -> i128 {
    match (w as u64 & crate::decode::word::SEG) >> crate::decode::word::SEG_SHIFT {
        0 => default,
        n => n as i128 - 1,
    }
}

/// The two's complement value of the low `w` bits of `x`.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    (sint(x, w) as u128) & mask(n)
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}

fn amount(n: i128) -> u32 {
    n.clamp(0, 255) as u32
}

/// `x >> n`, 0 once `n` reaches 128.
pub fn lshr(x: u128, n: i128) -> u128 {
    x.checked_shr(amount(n)).unwrap_or(0)
}

/// `x << n` within `w` bits.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(amount(n)).unwrap_or(0) & mask(w)
}

/// Arithmetic `x >> n` within `w` bits.
pub fn ashr(x: u128, n: i128, w: u32) -> u128 {
    let s = sint(x, w);
    (s >> amount(n).min(127)) as u128 & mask(w)
}

/// Count of leading zeros of the low `w` bits of `x`.
pub fn clz(x: u128, w: u32) -> i128 {
    i128::from(w) - i128::from(128 - (x & mask(w)).leading_zeros())
}

/// Truncating division; 0 for division by zero.
pub fn tdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.wrapping_div(b) }
}

/// Remainder of truncating division; `a` for division by zero.
pub fn tmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.wrapping_rem(b) }
}

/// Floor (Euclidean) division; 0 for division by zero.
pub fn fdiv(a: i128, b: i128) -> i128 {
    if b == 0 { 0 } else { a.div_euclid(b) }
}

/// Euclidean remainder; `a` for division by zero.
pub fn fmod(a: i128, b: i128) -> i128 {
    if b == 0 { a } else { a.rem_euclid(b) }
}

/// `2^n`, 0 outside 0 to 126.
pub fn pow2(n: i128) -> i128 {
    if (0..127).contains(&n) { 1i128 << n } else { 0 }
}

/// `a << n` on integers.
pub fn shl_int(a: i128, n: i128) -> i128 {
    a.checked_shl(amount(n)).unwrap_or(0)
}

/// `a >> n` on integers, rounding toward minus infinity.
pub fn shr_int(a: i128, n: i128) -> i128 {
    a >> amount(n).min(127)
}

/// `x << n` on Sail integers held in 128 bits: exact when the result fits,
/// else the sign-saturated value with its low 64 bits clear (what the exact
/// product truncates to in 64 bits, and beyond any saturation bound).
pub fn shl_int_ir(b: &mut Builder, x: Value, n: Value) -> Value {
    let w = Width::W128;
    let exact = b.bin(relift_ir::BinOp::Shl, x, n);
    let back = b.bin(relift_ir::BinOp::AShr, exact, n);
    let k128 = b.konst(w, 128);
    let in_range = b.cmp(relift_ir::CmpOp::Ult, n, k128);
    let same = b.cmp(relift_ir::CmpOp::Eq, back, x);
    let small = b.and(in_range, same);
    let zero = b.konst(w, 0);
    let is_zero = b.cmp(relift_ir::CmpOp::Eq, x, zero);
    let neg = b.cmp(relift_ir::CmpOp::Slt, x, zero);
    let hi_pos = b.konst(w, (u128::MAX >> 1) & !u128::from(u64::MAX));
    let hi_neg = b.konst(w, 1u128 << 127);
    let sat = b.select(neg, hi_neg, hi_pos);
    let big = b.select(is_zero, zero, sat);
    b.select(small, exact, big)
}
