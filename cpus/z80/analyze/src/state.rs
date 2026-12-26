use std::collections::BTreeSet;
use std::rc::Rc;

use relift_cpu_z80::regs;

use crate::ram::Ram;
use crate::val::Abs;

pub(crate) const RAM: u16 = 0xC000;

/// How a machine decides which addresses are RAM.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum MemKind {
    /// RAM at one fixed range.
    Flat,
    /// Four 16 KiB pages selected by the two-bit fields of the control register.
    Slots { ram_slot: u32 },
    /// Slot 3 is RAM; slots 1 and 2 are RAM when the bank flag is set.
    /// Physical pages that cannot fit in the RAM cell key are not tracked.
    Banked { ram_flag: u32, page_mask: u32 },
}

/// Where a console's work RAM sits and how its cells mirror.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Mem {
    pub lo: u16,
    pub hi: u16,
    pub mask: u16,
    pub kind: MemKind,
}

impl Mem {
    #[must_use]
    pub fn holds(self, a: u16) -> bool {
        (self.lo..=self.hi).contains(&a)
    }

    pub(crate) fn cell(self, a: u16) -> u16 {
        if matches!(self.kind, MemKind::Slots { .. }) {
            a
        } else {
            RAM | (a & self.mask)
        }
    }

    /// A banked machine's RAM in 16 KiB pages.
    #[must_use]
    pub fn banked(ram_flag: u32, page_mask: u32) -> Self {
        Self {
            lo: 0x4000,
            hi: 0xFFFF,
            mask: 0xFFFF,
            kind: MemKind::Banked {
                ram_flag,
                page_mask,
            },
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub(crate) struct Frame {
    pub ret: u16,
    pub sp: u16,
}

/// What a function analysed once for all its callers changed since its
/// entry: the registers it set (by index), the RAM cells it stored and
/// whether it stored at an unknown address.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(crate) struct Effects {
    pub regs: u32,
    pub cells: BTreeSet<u16>,
    pub wild: bool,
    pub banks: u8,
}

impl Effects {
    fn union(a: &Option<Rc<Effects>>, b: &Option<Rc<Effects>>) -> Option<Rc<Effects>> {
        match (a, b) {
            (Some(x), Some(y)) if Rc::ptr_eq(x, y) || x == y => Some(x.clone()),
            (Some(x), Some(y)) => Some(Rc::new(Effects {
                regs: x.regs | y.regs,
                cells: x.cells.union(&y.cells).copied().collect(),
                wild: x.wild || y.wild,
                banks: x.banks | y.banks,
            })),
            (Some(x), None) | (None, Some(x)) => Some(x.clone()),
            (None, None) => None,
        }
    }
}

/// The state of a path: registers, known RAM and the machine's mapper
/// registers (`banks` by slot, `ctl`).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    pub(crate) pc: u16,
    pub(crate) regs: Vec<Abs>,
    pub(crate) ram: Ram,
    pub(crate) code_cells: Rc<BTreeSet<u16>>,
    pub banks: [Abs; 4],
    pub ctl: Abs,
    pub(crate) calls: Vec<Frame>,
    pub(crate) irq: bool,
    pub(crate) irq_sp: Option<u16>,
    pub(crate) tag: Option<(u16, u32)>,
    pub(crate) tag_age: u16,
    pub(crate) ctx: u32,
    pub(crate) eff: Option<Rc<Effects>>,
    pub(crate) guard: Option<[u16; 2]>,
    pub(crate) base: u16,
    pub mem: Mem,
}

const CALLS_MAX: usize = 24;

pub(crate) const TAG_LIFE: u16 = 12;

impl State {
    #[cfg(test)]
    pub(crate) fn reset(banks: [u32; 3]) -> State {
        State::reset_in(
            [banks[0], banks[1], banks[2], 0],
            0,
            Mem {
                lo: RAM,
                hi: 0xFFFF,
                mask: 0x1FFF,
                kind: MemKind::Flat,
            },
        )
    }

    /// The state at reset: the mapper registers `banks` and `ctl` and the RAM layout.
    #[must_use]
    pub fn reset_in(banks: [u32; 4], ctl: u32, mem: Mem) -> State {
        let mut regs = vec![Abs::T; regs::DECLS.len()];
        for r in [regs::IFF1, regs::IFF2, regs::IM, regs::EIDELAY] {
            regs[r.index()] = Abs::K(0);
        }
        State {
            pc: 0,
            regs,
            ram: if mem.kind == MemKind::Flat {
                Ram::default()
            } else {
                Ram::full()
            },
            code_cells: Rc::default(),
            banks: banks.map(Abs::K),
            ctl: Abs::K(ctl),
            calls: Vec::new(),
            irq: false,
            irq_sp: None,
            tag: None,
            tag_age: 0,
            ctx: 0,
            eff: None,
            guard: None,
            base: 0,
            mem,
        }
    }

    #[must_use]
    pub fn ram_cell(&self, a: u16) -> u16 {
        if matches!(self.mem.kind, MemKind::Banked { .. }) {
            return self.banked_cell(a).expect("mapped RAM address");
        }
        self.mem.cell(a)
    }

    /// The RAM cell at `a` of a banked machine, when `a` is RAM now.
    #[must_use]
    pub fn banked_cell(&self, a: u16) -> Option<u16> {
        let MemKind::Banked {
            ram_flag,
            page_mask,
        } = self.mem.kind
        else {
            return None;
        };
        let slot = usize::from(a >> 14);
        let bank = match slot {
            0 => return None,
            3 => self.banks[3].k()?,
            _ => {
                let v = self.banks[slot].k()?;
                if v & ram_flag == 0 {
                    return None;
                }
                v
            }
        };
        let page = bank & page_mask;
        (page < 4).then(|| {
            RAM.wrapping_add((page as u16) << 14)
                .wrapping_add(a & 0x3FFF)
        })
    }

    fn page_slot(&self, a: u16) -> Option<u32> {
        self.ctl.k().map(|c| (c >> (2 * u32::from(a >> 14))) & 3)
    }

    /// Whether a byte at `a` is work RAM under the current mapping.
    pub(crate) fn in_ram(&self, a: u16) -> bool {
        match self.mem.kind {
            MemKind::Slots { ram_slot } => self.page_slot(a) == Some(ram_slot),
            MemKind::Banked { .. } => self.banked_cell(a).is_some(),
            MemKind::Flat => self.mem.holds(a),
        }
    }

    pub(crate) fn reg(&self, r: relift_ir::Reg) -> &Abs {
        &self.regs[r.index()]
    }

    pub(crate) fn sp(&self) -> Option<u16> {
        self.reg(regs::SP).k().map(|v| v as u16)
    }

    pub(crate) fn track_calls(&mut self, push: Option<Frame>) {
        if let Some(sp) = self.sp() {
            while self.calls.last().is_some_and(|f| f.sp < sp) {
                self.calls.pop();
            }
        }
        if let Some(f) = push {
            self.calls.push(f);
            if self.calls.len() > CALLS_MAX {
                self.calls.remove(0);
            }
        }
    }

    /// Notes registers `regs` (by index) and RAM cells `cells` as set by
    /// the function this path runs in, and a store at an unknown address
    /// when `wild`.
    pub(crate) fn note(&mut self, regs: &[usize], cells: &[u16], wild: bool) {
        let Some(e) = self.eff.as_mut() else {
            return;
        };
        let fresh = regs.iter().any(|r| e.regs & (1 << r) == 0)
            || cells.iter().any(|c| !e.cells.contains(c))
            || (wild && !e.wild);
        if !fresh {
            return;
        }
        let e = Rc::make_mut(e);
        for r in regs {
            e.regs |= 1 << r;
        }
        e.cells.extend(cells.iter().copied());
        e.wild |= wild;
    }

    /// Notes the bank register of slot `slot` (4 for the control
    /// register) as set by the function this path runs in.
    pub(crate) fn note_bank(&mut self, slot: usize) {
        let Some(e) = self.eff.as_mut() else {
            return;
        };
        if e.banks & (1 << slot) == 0 {
            Rc::make_mut(e).banks |= 1 << slot;
        }
    }

    pub(crate) fn interruptible(&self) -> bool {
        self.reg(regs::IFF1) != &Abs::K(0) && self.reg(regs::EIDELAY) != &Abs::K(1)
    }

    pub(crate) fn key(&self) -> Key {
        let rep = |a: &Abs| a.k().unwrap_or(u32::MAX);
        Key {
            pc: self.pc,
            banks: [
                rep(&self.banks[0]),
                rep(&self.banks[1]),
                rep(&self.banks[2]),
                rep(&self.banks[3]),
            ],
            ctl: rep(&self.ctl),
            sp: match self.sp() {
                Some(v) if self.ctx != 0 => u32::from(v.wrapping_sub(self.base)),
                _ => rep(self.reg(regs::SP)),
            },
            calls: self.calls.iter().map(|f| f.ret).collect(),
            irq: self.irq,
            irq_sp: match self.irq_sp {
                Some(v) if self.ctx != 0 => Some(v.wrapping_sub(self.base)),
                v => v,
            },
            tag: self.tag,
            ctx: self.ctx,
        }
    }

    pub(crate) fn widen(&self, o: &State) -> State {
        let regs = self
            .regs
            .iter()
            .zip(&o.regs)
            .map(|(a, b)| a.widen(b))
            .collect();
        let ram = self.ram.merge(&o.ram, Abs::widen);
        let mut out = State {
            pc: self.pc,
            regs,
            ram,
            banks: [0, 1, 2, 3].map(|i| self.banks[i].widen(&o.banks[i])),
            ctl: self.ctl.widen(&o.ctl),
            calls: self.calls.clone(),
            irq: self.irq,
            irq_sp: self.irq_sp,
            tag: self.tag,
            tag_age: self.tag_age.min(o.tag_age),
            ctx: self.ctx,
            eff: Effects::union(&self.eff, &o.eff),
            code_cells: if self.code_cells == o.code_cells {
                self.code_cells.clone()
            } else {
                Rc::new(
                    self.code_cells
                        .intersection(&o.code_cells)
                        .copied()
                        .collect(),
                )
            },
            guard: self.guard,
            base: self.base,
            mem: self.mem,
        };
        self.rebase(o, &mut out);
        out
    }

    pub(crate) fn join(&self, o: &State) -> State {
        let mut s = self.widen(o);
        for (i, r) in s.regs.iter_mut().enumerate() {
            *r = self.regs[i].join(&o.regs[i]);
        }
        s.ram = self.ram.merge(&o.ram, Abs::join);
        self.rebase(o, &mut s);
        s
    }

    /// The stack pointer of `out`, a merge of `self` and `o` in one
    /// function analysed for all callers, kept when both sit at the same
    /// depth below their entries.
    fn rebase(&self, o: &State, out: &mut State) {
        if self.ctx == 0 || self.base == o.base {
            return;
        }
        let rel = |s: &State| s.sp().map(|v| v.wrapping_sub(s.base));
        out.regs[regs::SP.index()] = match (rel(self), rel(o)) {
            (Some(a), Some(b)) if a == b => Abs::K(u32::from(self.base.wrapping_add(a))),
            _ => Abs::T,
        };
    }
}

#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub(crate) struct Key {
    pub pc: u16,
    pub banks: [u32; 4],
    pub ctl: u32,
    pub sp: u32,
    pub calls: Vec<u16>,
    pub irq: bool,
    pub irq_sp: Option<u16>,
    pub tag: Option<(u16, u32)>,
    pub ctx: u32,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn calls_unwind_with_the_stack() {
        let mut s = State::reset([0, 1, 2]);
        s.regs[regs::SP.index()] = Abs::K(0xDFEE);
        s.track_calls(Some(Frame {
            ret: 0x123,
            sp: 0xDFEE,
        }));
        s.regs[regs::SP.index()] = Abs::K(0xDFEC);
        s.track_calls(None);
        assert_eq!(s.calls.len(), 1, "a push inside the call keeps it");
        s.regs[regs::SP.index()] = Abs::K(0xDFF0);
        s.track_calls(None);
        assert!(s.calls.is_empty(), "the return popped it");
    }

    #[test]
    fn widen_and_join() {
        let mut a = State::reset([0, 1, 2]);
        let mut b = a.clone();
        a.regs[0] = Abs::K(1);
        b.regs[0] = Abs::K(2);
        a.ram.insert(0xC000, Abs::K(5));
        assert_eq!(a.widen(&b).regs[0], Abs::T);
        assert_eq!(a.join(&b).regs[0], Abs::of(vec![1, 2]));
        assert_eq!(a.widen(&b).ram.get(0xC000), Some(&Abs::T));
    }
}
