//! The two CPUs the discovery walks: the 68000 over a cartridge and the
//! Z80 over a sound driver image, each with its lifter, its memory map and
//! the entry state of a frame.

use std::cell::RefCell;
use std::collections::{HashMap, HashSet};
use std::rc::Rc;

use relift_ir::{Block, Flow, IoMap, Next};

use crate::val::Val;

/// What an instruction's block does to control, as the table and
/// plausibility rules see it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Kind {
    /// Goes on to the next instruction, or branches conditionally.
    Plain,
    /// Always branches to a known address.
    Bra,
    /// Jumps through a computed address.
    Jmp,
    /// Returns.
    Ret,
    /// Takes an exception that does not come back, stops or resets: no
    /// code a table points at does this first.
    Bad,
}

/// One lifted instruction.
pub(crate) struct Insn {
    pub block: Block,
    pub len: u8,
    pub kind: Kind,
}

/// A CPU and the memory it sees.
pub(crate) trait Arch {
    /// The address width in bits, also the width of a pointer.
    fn aw(&self) -> u32;
    /// Whether memory is big endian.
    fn big(&self) -> bool;
    /// The stack pointer slot.
    fn sp(&self) -> u16;
    /// The slots whose constant values make a call context.
    fn arg_slots(&self) -> &'static [u16];
    /// Whether an entry slot holds an even pointer when used as one.
    fn aligned(&self, slot: u8) -> bool;
    /// The instruction at block address `pc`.
    fn lift(&self, pc: u64) -> Option<Rc<Insn>>;
    /// The instruction address a block address belongs to, if it is an
    /// instruction of its own.
    fn insn_addr(&self, pc: u64) -> Option<u32>;
    /// Whether code can be at `a` (else it is RAM or a device).
    fn code(&self, a: u32) -> bool;
    /// The constant `size` bytes at `a`, when the bytes never change.
    fn rom(&self, a: u32, size: u8) -> Option<u32>;
    /// The canonical address of RAM at `a`.
    fn ram(&self, a: u32) -> Option<u32>;
    /// The state at a frame's entry before its context.
    fn entry(&self) -> Vec<Val>;
    /// What the walk assumes after every block.
    fn fixup(&self, regs: &mut [Val]);
    /// Whether intrinsic `name` with `args` stops the CPU for good.
    fn halts(&self, name: &str, args: &[Val]) -> bool;
    /// The block address of a halted CPU.
    fn halt(&self) -> Option<u64>;
    /// The smallest plausible code address.
    fn low(&self) -> u32;
}

fn kind_of(block: &Block, pc: u64, len: u8, bad: bool) -> Kind {
    if bad {
        return Kind::Bad;
    }
    match (block.exit.flow, block.exit.next) {
        (Flow::Return, _) => Kind::Ret,
        (Flow::Jump, Next::Const(n)) if n != pc + u64::from(len) => Kind::Bra,
        (Flow::Jump, Next::Dynamic(_)) => Kind::Jmp,
        _ => Kind::Plain,
    }
}

/// The 68000 of a Mega Drive cartridge.
pub(crate) struct M68k {
    rom: Rc<[u8]>,
    cache: RefCell<HashMap<u64, Option<Rc<Insn>>>>,
    opts: relift_cpu_m68k::Options,
}

impl M68k {
    pub(crate) fn new(rom: Rc<[u8]>) -> M68k {
        M68k {
            rom,
            cache: RefCell::new(HashMap::new()),
            opts: relift_cpu_m68k::Options::new(IoMap::memory()),
        }
    }

    pub(crate) fn bytes(&self) -> &[u8] {
        &self.rom
    }

    fn lift_uncached(&self, pc: u64) -> Option<Rc<Insn>> {
        let a = usize::try_from(pc).ok()?;
        if pc & 1 != 0 || a + 2 > self.rom.len() || pc >= 0x40_0000 {
            return None;
        }
        let mut b = [0u8; 10];
        let n = (self.rom.len() - a).min(10);
        b[..n].copy_from_slice(&self.rom[a..a + n]);
        let l = relift_cpu_m68k::lift_bytes(&b, pc, &self.opts).ok()?;
        if a + usize::from(l.len) > self.rom.len() {
            return None;
        }
        let word = u16::from_be_bytes([b[0], b[1]]);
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

/// The data and address register slots of the 68000.
const M68K_ARGS: [u16; 15] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14];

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
        if let Some(x) = self.cache.borrow().get(&pc) {
            return x.clone();
        }
        let x = self.lift_uncached(pc);
        self.cache.borrow_mut().insert(pc, x.clone());
        x
    }

    fn insn_addr(&self, pc: u64) -> Option<u32> {
        u32::try_from(pc).ok().filter(|p| *p < 0x100_0000)
    }

    fn code(&self, a: u32) -> bool {
        (a as usize) < self.rom.len() && a < 0x40_0000
    }

    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let a = a & 0xFF_FFFF;
        let end = a as usize + usize::from(size);
        if end > self.rom.len() || a >= 0x40_0000 {
            return None;
        }
        Some(
            self.rom[a as usize..end]
                .iter()
                .fold(0u32, |acc, b| (acc << 8) | u32::from(*b)),
        )
    }

    fn ram(&self, a: u32) -> Option<u32> {
        let a = a & 0xFF_FFFF;
        (a >= 0xE0_0000).then_some(0xFF_0000 | (a & 0xFFFF))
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

    fn low(&self) -> u32 {
        0x200
    }
}

/// The Z80 of a Mega Drive running an 8 KiB driver image.
pub(crate) struct Z80 {
    image: Rc<[u8]>,
    valid: Rc<[bool]>,
    written: HashSet<u16>,
    cache: RefCell<HashMap<u64, Option<Rc<Insn>>>>,
    opts: relift_cpu_z80::Options,
}

const Z80_ARGS: [u16; 9] = [0, 9, 10, 11, 12, 13, 14, 15, 16];

impl Z80 {
    pub(crate) fn new(image: Rc<[u8]>, valid: Rc<[bool]>, written: HashSet<u16>) -> Z80 {
        Z80 {
            image,
            valid,
            written,
            cache: RefCell::new(HashMap::new()),
            opts: relift_cpu_z80::Options::new(IoMap::memory()),
        }
    }

    fn byte(&self, a: u32) -> u8 {
        self.image[(a & 0x1FFF) as usize % self.image.len()]
    }

    fn valid(&self, a: u32) -> bool {
        self.valid[(a & 0x1FFF) as usize % self.valid.len()]
    }

    fn lift_uncached(&self, pc: u64) -> Option<Rc<Insn>> {
        let a = (pc & 0xFFFF) as u32;
        if !self.code(a) || (pc >> 16) > 1 {
            return None;
        }
        let b: Vec<u8> = (0..4).map(|k| self.byte(a + k)).collect();
        let l = relift_cpu_z80::lift_bytes(&b, pc, &self.opts).ok()?;
        let len = l.len as u8;
        if (0..u32::from(len)).any(|k| !self.valid(a + k)) {
            return None;
        }
        Some(Rc::new(Insn {
            kind: kind_of(&l.block, pc, len, false),
            block: l.block,
            len,
        }))
    }
}

impl Arch for Z80 {
    fn aw(&self) -> u32 {
        16
    }

    fn big(&self) -> bool {
        false
    }

    fn sp(&self) -> u16 {
        relift_cpu_z80::regs::SP.0
    }

    fn arg_slots(&self) -> &'static [u16] {
        &Z80_ARGS
    }

    fn aligned(&self, _slot: u8) -> bool {
        false
    }

    fn lift(&self, pc: u64) -> Option<Rc<Insn>> {
        if let Some(x) = self.cache.borrow().get(&pc) {
            return x.clone();
        }
        let x = self.lift_uncached(pc);
        self.cache.borrow_mut().insert(pc, x.clone());
        x
    }

    fn insn_addr(&self, pc: u64) -> Option<u32> {
        (pc < 0x1_0000).then_some(pc as u32)
    }

    fn code(&self, a: u32) -> bool {
        a < 0x4000
    }

    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let mut v = 0u32;
        for k in 0..u32::from(size) {
            let x = (a + k) & 0xFFFF;
            if x >= 0x4000 || !self.valid(x) || self.written.contains(&((x & 0x1FFF) as u16)) {
                return None;
            }
            v |= u32::from(self.byte(x)) << (8 * k);
        }
        Some(v)
    }

    fn ram(&self, a: u32) -> Option<u32> {
        let a = a & 0xFFFF;
        (a < 0x4000).then_some(a & 0x1FFF)
    }

    fn entry(&self) -> Vec<Val> {
        use relift_cpu_z80::regs;
        let n = usize::from(regs::PC.0) + 1;
        let mut r: Vec<Val> = (0..n).map(|_| Val::Top).collect();
        for k in Z80_ARGS {
            r[usize::from(k)] = Val::In(k as u8, 0);
        }
        r[regs::SP.index()] = Val::Sp(0);
        r
    }

    fn fixup(&self, regs: &mut [Val]) {
        use relift_cpu_z80::regs as r;
        regs[r::R.index()] = Val::Top;
        regs[r::Q.index()] = Val::Top;
        regs[r::WZ.index()] = Val::Top;
    }

    fn halts(&self, name: &str, args: &[Val]) -> bool {
        name == relift_cpu_z80::HALT && args.first() == Some(&Val::K(0))
    }

    fn halt(&self) -> Option<u64> {
        None
    }

    fn low(&self) -> u32 {
        0
    }
}
