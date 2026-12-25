use relift_cpu_z80::regs;

use crate::ram::Ram;
use crate::val::Abs;

pub(crate) const RAM: u16 = 0xC000;

/// How a machine decides which addresses are RAM.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum MemKind {
    /// RAM at one fixed range.
    Flat,
    /// The MSX1: a page is RAM when its slot (port 0xA8) is 3.
    Msx,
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
    pub(crate) const SEGA: Mem = Mem {
        lo: RAM,
        hi: 0xFFFF,
        mask: 0x1FFF,
        kind: MemKind::Flat,
    };
    pub(crate) const CV: Mem = Mem {
        lo: 0x6000,
        hi: 0x7FFF,
        mask: 0x3FF,
        kind: MemKind::Flat,
    };
    pub(crate) const MSX: Mem = Mem {
        lo: 0x0000,
        hi: 0xFFFF,
        mask: 0xFFFF,
        kind: MemKind::Msx,
    };

    pub(crate) fn holds(self, a: u16) -> bool {
        (self.lo..=self.hi).contains(&a)
    }

    pub(crate) fn cell(self, a: u16) -> u16 {
        if self.kind == MemKind::Msx {
            a
        } else {
            RAM | (a & self.mask)
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub(crate) struct Frame {
    pub ret: u16,
    pub sp: u16,
}

/// The state of a path: registers, known RAM and the machine's mapper
/// registers (`banks` by slot, `ctl`).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct State {
    pub(crate) pc: u16,
    pub(crate) regs: Vec<Abs>,
    pub(crate) ram: Ram,
    pub banks: [Abs; 4],
    pub ctl: Abs,
    pub(crate) calls: Vec<Frame>,
    pub(crate) irq: bool,
    pub(crate) irq_sp: Option<u16>,
    pub(crate) tag: Option<(u16, u32)>,
    pub(crate) tag_age: u16,
    pub mem: Mem,
}

const CALLS_MAX: usize = 24;

pub(crate) const TAG_LIFE: u16 = 12;

impl State {
    #[cfg(test)]
    pub(crate) fn reset(banks: [u32; 3]) -> State {
        State::reset_in([banks[0], banks[1], banks[2], 0], 0, Mem::SEGA)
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
            banks: banks.map(Abs::K),
            ctl: Abs::K(ctl),
            calls: Vec::new(),
            irq: false,
            irq_sp: None,
            tag: None,
            tag_age: 0,
            mem,
        }
    }

    pub(crate) fn ram_cell(&self, a: u16) -> u16 {
        self.mem.cell(a)
    }

    /// The MSX1 primary slot page `a` is in, when port 0xA8 is known.
    pub(crate) fn msx_slot(&self, a: u16) -> Option<u32> {
        self.ctl.k().map(|c| (c >> (2 * u32::from(a >> 14))) & 3)
    }

    /// Whether a byte at `a` is work RAM now: on the MSX1, when page `a`
    /// shows slot 3.
    pub(crate) fn in_ram(&self, a: u16) -> bool {
        match self.mem.kind {
            MemKind::Msx => self.msx_slot(a) == Some(3),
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
            sp: rep(self.reg(regs::SP)),
            calls: self.calls.iter().map(|f| f.ret).collect(),
            irq: self.irq,
            irq_sp: self.irq_sp,
            tag: self.tag,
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
        State {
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
            mem: self.mem,
        }
    }

    pub(crate) fn join(&self, o: &State) -> State {
        let mut s = self.widen(o);
        for (i, r) in s.regs.iter_mut().enumerate() {
            *r = self.regs[i].join(&o.regs[i]);
        }
        s.ram = self.ram.merge(&o.ram, Abs::join);
        s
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
