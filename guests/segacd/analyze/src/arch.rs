//! The two 68000s of a Mega-CD as the discovery sees them: the same CPU
//! (lifter, entry state, halts) as the Genesis discovery, over the main
//! CPU's map with the boot ROM at `$000000` or over the sub CPU's map with
//! the recovered PRG-RAM image.

use std::rc::Rc;

pub(crate) use relift_discover::arch::{Arch, Insn, LiftCache, kind_of};
use relift_discover::val::Val;
use relift_ir::IoMap;

/// Main-side RAM address of the disc's initial program.
pub const IP_BASE: u32 = 0xff_0000;
/// Sub-side PRG RAM address of the disc's system module.
pub const SP_BASE: u32 = 0x6000;
/// The bytes of the boot ROM window on the main CPU.
pub const BIOS_LEN: u32 = 0x2_0000;

/// The PRG-RAM window on the main CPU: one 128 KiB bank of PRG-RAM.
pub const PRG_WINDOW: (u32, u32) = (0x2_0000, 0x4_0000);

/// The main CPU's Word RAM.
pub const MAIN_WORD_RAM: (u32, u32) = (0x20_0000, 0x24_0000);

/// The sub CPU's PRG-RAM.
pub const PRG_RAM_LEN: u32 = 0x8_0000;

/// The sub BIOS jump table in PRG-RAM, end exclusive.
pub const JUMP_TABLE: (u32, u32) = (0x5F00, 0x6000);

/// The sub CPU's Word RAM (2M mode at `$080000`, 1M mode banks at
/// `$0C0000`).
pub const SUB_WORD_RAM: (u32, u32) = (0x8_0000, 0xE_0000);

/// The sub CPU's backup RAM window (odd bytes).
pub const BACKUP_RAM: (u32, u32) = (0xFE_0000, 0xFF_0000);

/// Which CPU and the memory it runs from.
pub(crate) enum Side {
    /// The main 68000 over the boot ROM.
    Main(Rc<[u8]>, Rc<[u8]>),
    /// The sub 68000 over PRG-RAM: the image and which bytes were written.
    Sub(Rc<[u8]>, Rc<[bool]>),
}

/// A Mega-CD 68000.
pub(crate) struct M68k {
    side: Side,
    cache: LiftCache,
    opts: relift_cpu_m68k::Options,
}

impl M68k {
    pub(crate) fn main(bios: Rc<[u8]>) -> M68k {
        M68k::main_with_ip(bios, Rc::from([]))
    }

    pub(crate) fn main_with_ip(bios: Rc<[u8]>, ip: Rc<[u8]>) -> M68k {
        M68k::new(Side::Main(bios, ip))
    }

    pub(crate) fn sub(image: Rc<[u8]>, valid: Rc<[bool]>) -> M68k {
        M68k::new(Side::Sub(image, valid))
    }

    fn new(side: Side) -> M68k {
        M68k {
            side,
            cache: LiftCache::default(),
            opts: relift_cpu_m68k::Options::new(IoMap::memory()),
        }
    }

    pub(crate) fn is_sub(&self) -> bool {
        matches!(self.side, Side::Sub(..))
    }

    /// The byte the CPU fetches code from at `a`, if code can be there.
    pub(crate) fn byte(&self, a: u32) -> Option<u8> {
        match &self.side {
            Side::Main(rom, _) if a < BIOS_LEN => rom.get(a as usize).copied(),
            Side::Main(_, ip) => ip.get(a.checked_sub(IP_BASE)? as usize).copied(),
            Side::Sub(img, valid) => {
                let i = a as usize;
                (a < PRG_RAM_LEN && valid.get(i) == Some(&true)).then(|| img[i])
            }
        }
    }

    /// The big-endian long at `a` the CPU can fetch.
    pub(crate) fn long(&self, a: u32) -> Option<u32> {
        (0..4).try_fold(0u32, |acc, k| {
            Some((acc << 8) | u32::from(self.byte(a + k)?))
        })
    }

    fn lift_at(&self, pc: u64, a: u32) -> Option<relift_cpu_m68k::lift::Lifted> {
        if a & 1 != 0 || !self.code(a) {
            return None;
        }
        let mut b = [0u8; 10];
        let mut n = 0;
        for (k, slot) in b.iter_mut().enumerate() {
            match self.byte(a + k as u32) {
                Some(v) => {
                    *slot = v;
                    n = k + 1;
                }
                None => break,
            }
        }
        if n < 2 {
            return None;
        }
        let l = relift_cpu_m68k::lift_bytes(&b, pc, &self.opts).ok()?;
        (usize::from(l.len) <= n).then_some(l)
    }

    fn lift_uncached(&self, pc: u64) -> Option<Rc<Insn>> {
        let a = u32::try_from(pc).ok()?;
        let l = self.lift_at(pc, a)?;
        let word = u16::from_be_bytes([self.byte(a)?, self.byte(a + 1)?]);
        let ast = relift_cpu_m68k::decode(word).ast();
        let bad = matches!(l.vector, Some(v) if !(32..48).contains(&v))
            || matches!(ast, "RESET" | "STOP" | "ILLEGAL");
        let len = l.len as u8;
        Some(Rc::new(Insn {
            kind: kind_of(&l.block, pc, len, bad),
            block: l.block,
            len,
        }))
    }
}

const M68K_ARGS: [u16; 15] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14];

fn within(a: u32, r: (u32, u32)) -> bool {
    (r.0..r.1).contains(&a)
}

impl Arch for M68k {
    fn aw(&self) -> u32 {
        32
    }

    fn big(&self) -> bool {
        true
    }

    fn sp(&self) -> u16 {
        relift_cpu_m68k::regs::ISP.0
    }

    fn arg_slots(&self) -> &'static [u16] {
        &M68K_ARGS
    }

    fn aligned(&self, slot: u8) -> bool {
        (8..15).contains(&slot)
    }

    fn lift(&self, pc: u64) -> Option<Rc<Insn>> {
        self.cache.get(pc, || self.lift_uncached(pc))
    }

    fn insn_addr(&self, pc: u64) -> Option<u32> {
        u32::try_from(pc).ok().filter(|p| *p < 0x100_0000)
    }

    fn code(&self, a: u32) -> bool {
        match &self.side {
            Side::Main(..) => self.byte(a).is_some(),
            Side::Sub(..) => a < PRG_RAM_LEN,
        }
    }

    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let a = a & 0xFF_FFFF;
        if matches!(self.side, Side::Main(..)) && a >= IP_BASE {
            return None;
        }
        if let Side::Sub(..) = self.side {
            let end = a + u32::from(size);
            if a < JUMP_TABLE.1 && end > JUMP_TABLE.0 {
                return None;
            }
        }
        (0..u32::from(size)).try_fold(0u32, |acc, k| {
            Some((acc << 8) | u32::from(self.byte(a + k)?))
        })
    }

    fn ram(&self, a: u32) -> Option<u32> {
        let a = a & 0xFF_FFFF;
        match self.side {
            Side::Main(..) if a >= 0xE0_0000 => Some(0xFF_0000 | (a & 0xFFFF)),
            Side::Main(..) if within(a, PRG_WINDOW) || within(a, MAIN_WORD_RAM) => Some(a),
            Side::Sub(..) if a < PRG_RAM_LEN || within(a, SUB_WORD_RAM) => Some(a),
            Side::Sub(..) if within(a, BACKUP_RAM) => Some(a),
            _ => None,
        }
    }

    fn entry(&self) -> Vec<Val> {
        use relift_cpu_m68k::regs;
        let mut r: Vec<Val> = (0..regs::DECLS.len()).map(|_| Val::Top).collect();
        for k in 0..15u8 {
            r[usize::from(k)] = Val::In(k, 0);
        }
        r[regs::ISP.index()] = Val::Sp(0);
        r[regs::S.index()] = Val::K(1);
        r[regs::T1.index()] = Val::K(0);
        r[regs::PSTATE.index()] = Val::K(0);
        r
    }

    fn fixup(&self, regs: &mut [Val]) {
        use relift_cpu_m68k::regs as r;
        regs[r::S.index()] = Val::K(1);
        regs[r::T1.index()] = Val::K(0);
        regs[r::CYC.index()] = Val::Top;
        if regs[r::PSTATE.index()] != Val::K(2) {
            regs[r::PSTATE.index()] = Val::K(0);
        }
    }

    fn halts(&self, name: &str, args: &[Val]) -> bool {
        name == relift_cpu_m68k::STOP && args.first() == Some(&Val::K(7))
    }

    fn halt(&self) -> Option<u64> {
        Some(relift_cpu_m68k::HALT)
    }

    fn fault_target(&self, pc: u64, code: u32) -> Option<u32> {
        let index = code.checked_sub(relift_cpu_m68k::lift::rt::SITE)?;
        let taken = self.lift_at(
            relift_cpu_m68k::site_addr(pc, index),
            u32::try_from(pc).ok()?,
        )?;
        let target = self.long(taken.vector? * 4)? & 0xFF_FFFF;
        (target >= self.low() && target & 1 == 0).then_some(target)
    }

    fn low(&self) -> u32 {
        if self.is_sub() { 0x100 } else { 0x200 }
    }
}
