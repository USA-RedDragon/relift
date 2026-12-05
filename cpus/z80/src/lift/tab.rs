//! The data form of the generated templates and their interpreter.
//!
//! Every template the generator writes from the Sail model is one straight
//! run of statements: builder calls on values, reads and writes of `St`,
//! and lift-time arithmetic on the instruction's address and bytes. The
//! generator (`cpus/z80/gen/src/tables.rs`) writes each template as a
//! [`Tab`], a static list of [`Op`]s, and [`run`] carries them out with the
//! same calls in the same order as the template's code, so the lifted IR is
//! the same. As code, the templates were 9.5 MB of machine code that each
//! release link compiled again; as data they are one function and a table.
//! This runs only while relift lifts, never in emitted code.

use relift_ir::{BinOp, Builder, CmpOp, Reg, Value, Width};

use super::rt::{self, Kind, St, Target};

/// One template: the number of value and scalar slots it uses, and its
/// statements.
#[derive(Debug)]
pub struct Tab {
    /// Value slots.
    pub v: u16,
    /// Scalar slots.
    pub s: u16,
    /// The statements, in order.
    pub ops: &'static [Op],
}

/// An address a fetch or an operand read names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Addr {
    /// The instruction's address.
    Pc,
    /// A scalar slot.
    S(u16),
}

/// Where a branch goes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Tgt {
    /// The scalar slot, as 16 bits.
    S(u16),
    /// A constant address.
    N(u16),
    /// The instruction's address.
    Pc,
    /// The value slot.
    Dyn(u16),
}

/// A guard: the value slot of the condition, or none.
pub type G = Option<u16>;

/// One statement. `d` is the slot written; widths are in bits.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Op {
    /// `v[d] = b.konst(w, k)`.
    Konst(u16, u8, u64),
    /// `v[d] = b.konst(w, s[a])`.
    KonstS(u16, u8, u16),
    /// `v[d] = b.extract(v[a], lo, w)`.
    Extract(u16, u16, u8, u8),
    /// `v[d] = b.bin(op, v[a], v[b])`.
    Bin(u16, BinOp, u16, u16),
    /// `v[d] = b.concat(v[hi], v[lo])`.
    Concat(u16, u16, u16),
    /// `v[d] = b.not(v[a])`.
    Not(u16, u16),
    /// `v[d] = b.cmp(op, v[a], v[b])`.
    Cmp(u16, CmpOp, u16, u16),
    /// `v[d] = b.select(v[c], v[a], v[b])`.
    Select(u16, u16, u16, u16),
    /// `v[d] = b.sext(v[a], w)`.
    Sext(u16, u16, u8),
    /// `v[d] = b.zext(v[a], w)`.
    Zext(u16, u16, u8),
    /// `v[d] = b.and(v[a], v[b])`.
    And(u16, u16, u16),
    /// `v[d] = b.or(v[a], v[b])`.
    Or(u16, u16, u16),
    /// `v[d] = st.get(b, r)`.
    Get(u16, Reg),
    /// `st.set(b, r, v[a], g)`.
    Set(Reg, u16, G),
    /// `st.fetched(addr, t, None)`.
    Fetched(Addr, u32),
    /// `st.cycles(b, n, g)`.
    Cycles(u32, G),
    /// `v[d] = st.operand(b, addr, t, None)`.
    Operand(u16, Addr, u32),
    /// `v[d] = st.read(b, v[a], t, g)`.
    Read(u16, u16, u32, G),
    /// `st.write(b, v[a], v[v], t, g)`.
    Write(u16, u16, u32, G),
    /// `s[d] = st.pc().wrapping_add(n) & m`.
    PcAdd(u16, u32, u32),
    /// `s[d] = (st.pc() >> n) & m`.
    PcShr(u16, u8, u32),
    /// `s[d] = st.fetch(s[a])`.
    Fetch(u16, u16),
    /// `s[d] = rt::sext(s[a], w, n)`.
    SSext(u16, u16, u8, u8),
    /// `s[d] = s[a].wrapping_add(n) & m`.
    AddK(u16, u16, u32, u32),
    /// `s[d] = s[a].wrapping_add(s[b]) & m`.
    AddS(u16, u16, u16, u32),
    /// `s[d] = (s[a] >> n) & m`.
    Shr(u16, u16, u8, u32),
    /// `s[d] = (s[a] << n) | s[b]`.
    ShlOr(u16, u16, u8, u16),
    /// `v[d] = st.decide(b, v[c])`.
    Decide(u16, u16),
    /// `st.branch(b, target, kind, g)`.
    Branch(Tgt, Kind, G),
    /// `v[d] = st.port_in(b, v[p], t, None)`.
    PortIn(u16, u16, u32),
    /// `st.port_out(b, v[p], v[v], t, None)`.
    PortOut(u16, u16, u32),
    /// `v[d] = st.ret(b)`.
    Ret(u16),
    /// `st.halt(b, None)`.
    Halt,
}

/// Carries out the template `t` for `st`.
///
/// # Panics
///
/// Where the template's code would: an ill-typed builder call.
pub fn run(t: &Tab, b: &mut Builder, st: &mut St) {
    let mut v = vec![Value(0); usize::from(t.v)];
    let mut s = vec![0u128; usize::from(t.s)];
    let w = |bits: u8| Width::new(u32::from(bits));
    let g = |v: &[Value], g: G| g.map(|k| v[usize::from(k)]);
    for op in t.ops {
        match *op {
            Op::Konst(d, n, k) => v[usize::from(d)] = b.konst(w(n), u128::from(k)),
            Op::KonstS(d, n, a) => v[usize::from(d)] = b.konst(w(n), s[usize::from(a)]),
            Op::Extract(d, a, lo, n) => {
                v[usize::from(d)] = b.extract(v[usize::from(a)], u32::from(lo), w(n));
            }
            Op::Bin(d, o, x, y) => {
                v[usize::from(d)] = b.bin(o, v[usize::from(x)], v[usize::from(y)])
            }
            Op::Concat(d, x, y) => {
                v[usize::from(d)] = b.concat(v[usize::from(x)], v[usize::from(y)])
            }
            Op::Not(d, a) => v[usize::from(d)] = b.not(v[usize::from(a)]),
            Op::Cmp(d, o, x, y) => {
                v[usize::from(d)] = b.cmp(o, v[usize::from(x)], v[usize::from(y)])
            }
            Op::Select(d, c, x, y) => {
                v[usize::from(d)] =
                    b.select(v[usize::from(c)], v[usize::from(x)], v[usize::from(y)]);
            }
            Op::Sext(d, a, n) => v[usize::from(d)] = b.sext(v[usize::from(a)], w(n)),
            Op::Zext(d, a, n) => v[usize::from(d)] = b.zext(v[usize::from(a)], w(n)),
            Op::And(d, x, y) => v[usize::from(d)] = b.and(v[usize::from(x)], v[usize::from(y)]),
            Op::Or(d, x, y) => v[usize::from(d)] = b.or(v[usize::from(x)], v[usize::from(y)]),
            Op::Get(d, r) => v[usize::from(d)] = st.get(b, r),
            Op::Set(r, a, c) => {
                let c = g(&v, c);
                st.set(b, r, v[usize::from(a)], c);
            }
            Op::Fetched(a, t) => {
                let a = addr(st, &s, a);
                st.fetched(a, t, None);
            }
            Op::Cycles(n, c) => {
                let c = g(&v, c);
                st.cycles(b, n, c);
            }
            Op::Operand(d, a, t) => {
                let a = addr(st, &s, a);
                v[usize::from(d)] = st.operand(b, a, t, None);
            }
            Op::Read(d, a, t, c) => {
                let c = g(&v, c);
                v[usize::from(d)] = st.read(b, v[usize::from(a)], t, c);
            }
            Op::Write(a, x, t, c) => {
                let c = g(&v, c);
                st.write(b, v[usize::from(a)], v[usize::from(x)], t, c);
            }
            Op::PcAdd(d, n, m) => {
                s[usize::from(d)] = st.pc().wrapping_add(u128::from(n)) & u128::from(m);
            }
            Op::PcShr(d, n, m) => s[usize::from(d)] = (st.pc() >> n) & u128::from(m),
            Op::Fetch(d, a) => s[usize::from(d)] = st.fetch(s[usize::from(a)]),
            Op::SSext(d, a, x, n) => {
                s[usize::from(d)] = rt::sext(s[usize::from(a)], u32::from(x), u32::from(n));
            }
            Op::AddK(d, a, n, m) => {
                s[usize::from(d)] = s[usize::from(a)].wrapping_add(u128::from(n)) & u128::from(m);
            }
            Op::AddS(d, a, x, m) => {
                s[usize::from(d)] =
                    s[usize::from(a)].wrapping_add(s[usize::from(x)]) & u128::from(m);
            }
            Op::Shr(d, a, n, m) => s[usize::from(d)] = (s[usize::from(a)] >> n) & u128::from(m),
            Op::ShlOr(d, a, n, x) => {
                s[usize::from(d)] = (s[usize::from(a)] << n) | s[usize::from(x)]
            }
            Op::Decide(d, c) => v[usize::from(d)] = st.decide(b, v[usize::from(c)]),
            Op::Branch(t, k, c) => {
                let c = g(&v, c);
                let t = match t {
                    Tgt::S(a) => Target::Const(s[usize::from(a)] as u16),
                    Tgt::N(n) => Target::Const(n),
                    Tgt::Pc => Target::Const(st.pc() as u16),
                    Tgt::Dyn(a) => Target::Dynamic(v[usize::from(a)]),
                };
                st.branch(b, t, k, c);
            }
            Op::PortIn(d, p, t) => v[usize::from(d)] = st.port_in(b, v[usize::from(p)], t, None),
            Op::PortOut(p, x, t) => st.port_out(b, v[usize::from(p)], v[usize::from(x)], t, None),
            Op::Ret(d) => v[usize::from(d)] = st.ret(b),
            Op::Halt => st.halt(b, None),
        }
    }
}

fn addr(st: &St, s: &[u128], a: Addr) -> u128 {
    match a {
        Addr::Pc => st.pc(),
        Addr::S(k) => s[usize::from(k)],
    }
}
