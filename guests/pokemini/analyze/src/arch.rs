//! The S1C88 of a cartridge as the discovery engine sees it: its lifter
//! over the console's address map, the walk's own blocks of
//! [`crate::rewrite`], the BIOS as the runtime's HLE, code in RAM from the
//! bytes known to be there, and the entry state of a frame.

use std::cell::RefCell;
use std::collections::BTreeMap;
use std::rc::Rc;

use relift_cpu_s1c88::{HALF, Options, lift_bytes, physical, regs};
use relift_discover::arch::{Arch, Insn, LiftCache, kind_of};
use relift_discover::val::Val;
use relift_ir::Block;

use crate::image::{Byte, Image};
use crate::rewrite::{
    BIOS_END, BOOT, BOOT_RET, CLAMP_N, CLAMP_T, OWN, bios_stub, boot, boot_ret, clamp, dispatch,
    dispatch_target, dispatched, fused, ret_block, returned, rewrite, sides,
};

/// The opcode of `CP A,#n`.
const CP_A: u8 = 0x32;

/// A compare of A with a constant and the conditional branch after it.
pub(crate) struct Pair {
    cp: Block,
    br: Block,
    sides: [Vec<u8>; 2],
}

/// The slots whose constant values make a call context: the code banks
/// and the data pages.
pub(crate) const ARGS: [u16; 5] = [regs::NB.0, regs::CB.0, regs::EP.0, regs::XP.0, regs::YP.0];

/// The most bytes an instruction has.
const FETCH: u32 = 4;

/// The lifter's block address of an instruction or of the taken half of
/// one: the half's flag and the instruction's block address.
fn split(pc: u64) -> Option<(bool, u64)> {
    let a = pc & 0xFF_FFFF;
    let half = match pc & !0xFF_FFFF {
        0 => false,
        HALF => true,
        _ => return None,
    };
    (BIOS_END..OWN).contains(&a).then_some((half, a))
}

/// The S1C88 over a cartridge image and the RAM bytes known to hold code.
pub(crate) struct Mini<'a> {
    img: Image<'a>,
    ram: BTreeMap<u32, u8>,
    reset: u64,
    opts: Options,
    cache: LiftCache,
    bounded: RefCell<std::collections::BTreeSet<u64>>,
}

impl<'a> Mini<'a> {
    pub(crate) fn new(img: Image<'a>, ram: BTreeMap<u32, u8>, reset: u64) -> Mini<'a> {
        Mini {
            img,
            ram,
            reset,
            opts: crate::analysis::options(),
            cache: LiftCache::default(),
            bounded: RefCell::default(),
        }
    }

    /// The instruction bytes at physical address `phys`: from the
    /// cartridge, or the RAM bytes known.
    pub(crate) fn fetch(&self, phys: u32) -> Option<Vec<u8>> {
        match self.img.locate(phys) {
            Byte::Cart(_) => Some(
                (0..FETCH)
                    .map(|i| self.img.fixed(phys + i).unwrap_or(0xFF))
                    .collect(),
            ),
            Byte::Ram => {
                let b: Vec<u8> = (0..FETCH)
                    .map_while(|i| self.ram.get(&(phys + i)).copied())
                    .collect();
                (!b.is_empty()).then_some(b)
            }
            Byte::Bios | Byte::Device => None,
        }
    }

    /// The lifted block at the lifter's block address `addr`, as lifted.
    pub(crate) fn lifted(&self, addr: u64) -> Option<Block> {
        let bytes = self.fetch(physical(addr))?;
        lift_bytes(&bytes, addr, &self.opts).ok().map(|l| l.block)
    }

    pub(crate) fn site_addr(&self, pc: u64) -> Option<u32> {
        split(pc).map(|(_, addr)| addr as u32)
    }

    /// The RAM bytes of the instruction at `a` of `len` bytes.
    pub(crate) fn ram_bytes(&self, a: u32, len: u8) -> Vec<u8> {
        (0..u32::from(len))
            .filter_map(|i| self.ram.get(&(a + i)).copied())
            .collect()
    }

    /// The compare and branch pair at the instruction at `pc`, if it is
    /// one.
    pub(crate) fn pair(&self, pc: u64) -> Option<Pair> {
        let bytes = self.fetch(physical(pc))?;
        if bytes.first() != Some(&CP_A) {
            return None;
        }
        let cp = lift_bytes(&bytes, pc, &self.opts).ok()?;
        let relift_ir::Next::Const(next) = cp.block.exit.next else {
            return None;
        };
        if split(next).is_none_or(|(h, _)| h) || cp.block.exit.flow != relift_ir::Flow::Jump {
            return None;
        }
        let br = lift_bytes(&self.fetch(physical(next))?, next, &self.opts).ok()?;
        let n = bytes.get(1).copied()?;
        let sides = sides(&br.block, n)?;
        Some(Pair {
            cp: cp.block,
            br: br.block,
            sides,
        })
    }

    /// The instructions the unit at `a` of `len` bytes holds: itself, or
    /// the compare and the branch of a pair.
    pub(crate) fn parts(&self, a: u32, len: u8) -> Vec<(u32, u8)> {
        match self.pair(u64::from(a)) {
            Some(p) => vec![(a, p.cp.len as u8), (p.br.pc as u32, p.br.len as u8)],
            None => vec![(a, len)],
        }
    }

    pub(crate) fn bounded(&self) -> usize {
        self.bounded.borrow().len()
    }

    fn clamped(&self, pc: u64) -> Option<Block> {
        let base = pc & !0xFF_FFFF;
        if base != CLAMP_T && base != CLAMP_N {
            return None;
        }
        let p = self.pair(pc & 0xFF_FFFF)?;
        let relift_ir::Next::Select {
            taken, not_taken, ..
        } = p.br.exit.next
        else {
            return None;
        };
        let (values, target) = if base == CLAMP_T {
            (&p.sides[0], taken)
        } else {
            (&p.sides[1], not_taken)
        };
        if (1..=relift_discover::val::SET_MAX).contains(&values.len()) {
            self.bounded.borrow_mut().insert(pc & 0xFF_FFFF);
        }
        Some(clamp(pc, values, target))
    }

    fn own(&self, pc: u64) -> Option<Block> {
        if let Some(b) = self.clamped(pc) {
            return Some(b);
        }
        if pc == BOOT {
            return Some(boot(self.reset));
        }
        if pc == BOOT_RET {
            return Some(boot_ret());
        }
        if returned(pc).is_some() {
            return ret_block(pc);
        }
        if dispatched(pc).is_some() {
            if let Some(t) = dispatch_target(pc)
                && self.lift(t).is_none()
            {
                return None;
            }
            return dispatch(pc);
        }
        (pc < BIOS_END).then(|| bios_stub(pc))
    }

    fn lift_uncached(&self, pc: u64) -> Option<Rc<Insn>> {
        if split(pc).is_none() {
            let block = self.own(pc)?;
            return Some(Rc::new(Insn {
                kind: kind_of(&block, pc, 0, false),
                block,
                len: 0,
            }));
        }
        if let Some(p) = self.pair(pc) {
            let block = fused(&p.cp, &p.br, pc);
            return Some(Rc::new(Insn {
                kind: kind_of(&block, pc, block.len as u8, false),
                len: block.len as u8,
                block,
            }));
        }
        let bytes = self.fetch(physical(pc))?;
        let l = lift_bytes(&bytes, pc, &self.opts).ok()?;
        let len = l.len as u8;
        let block = rewrite(&l.block, pc);
        Some(Rc::new(Insn {
            kind: kind_of(&block, pc, len, false),
            block,
            len,
        }))
    }
}

impl Arch for Mini<'_> {
    fn guess_tables(&self) -> bool {
        false
    }

    fn aw(&self) -> u32 {
        24
    }

    fn big(&self) -> bool {
        false
    }

    fn sp(&self) -> u16 {
        regs::SP.0
    }

    fn arg_slots(&self) -> &'static [u16] {
        &ARGS
    }

    fn aligned(&self, _slot: u8) -> bool {
        false
    }

    fn lift(&self, pc: u64) -> Option<Rc<Insn>> {
        self.cache.get(pc, || self.lift_uncached(pc))
    }

    fn insn_addr(&self, pc: u64) -> Option<u32> {
        match split(pc) {
            Some((false, a)) => u32::try_from(a).ok(),
            _ => None,
        }
    }

    fn code(&self, a: u32) -> bool {
        let pc = u64::from(a);
        if dispatched(pc).is_some() {
            return dispatch_target(pc)
                .and_then(|t| u32::try_from(t).ok())
                .is_none_or(|t| self.code(t));
        }
        let Some((_, real)) = split(pc) else {
            return true;
        };
        let phys = physical(real);
        if Image::in_ram(phys) {
            return self.ram.contains_key(&phys);
        }
        self.img.rom_offset(phys).is_some()
    }

    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let mut v = 0u32;
        for k in 0..u32::from(size) {
            v |= u32::from(self.img.fixed(a.wrapping_add(k) & 0xFF_FFFF)?) << (8 * k);
        }
        Some(v)
    }

    fn ram(&self, a: u32) -> Option<u32> {
        Image::in_ram(a).then_some(a & 0xFF_FFFF)
    }

    fn entry(&self) -> Vec<Val> {
        let mut r: Vec<Val> = (0..regs::DECLS.len()).map(|_| Val::Top).collect();
        for k in ARGS {
            r[usize::from(k)] = Val::In(k as u8, 0);
        }
        r[regs::SP.index()] = Val::Sp(0);
        r
    }

    fn fixup(&self, _regs: &mut [Val]) {}

    fn halts(&self, _name: &str, _args: &[Val]) -> bool {
        false
    }

    fn halt(&self) -> Option<u64> {
        None
    }

    fn low(&self) -> u32 {
        BIOS_END as u32
    }
}

#[test]
fn copied_ram_is_lifted_again_in_the_next_image() {
    let image = Image::new(&[]);
    let at = 0x1800;
    let first = Mini::new(image.clone(), BTreeMap::from([(at, 0xF8)]), 0x2200);
    let pc = u64::from(at);
    let ret = first.lift(pc).unwrap();
    assert!(Rc::ptr_eq(&ret, &first.lift(pc).unwrap()));
    let second = Mini::new(image, BTreeMap::from([(at, CP_A), (at + 1, 7)]), 0x2200);
    let compare = second.lift(pc).unwrap();
    assert_eq!((ret.len, compare.len), (1, 2));
    assert!(Rc::ptr_eq(&ret, &first.lift(pc).unwrap()));
}
