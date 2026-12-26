//! The 65C816 of a cartridge as the discovery engine sees it: its lifter
//! over the board's power-on address map, its block addresses with the
//! mode field, and the entry state of a frame.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use relift_cpu_w65c816::{MODE_SET, MODE_SHIFT, Mode, Options, STP, block_addr, lift_bytes, regs};
use relift_discover::arch::{Arch, Insn, kind_of};
use relift_discover::val::Val;
use relift_ir::IoMap;
use relift_snes_formats::{Map, Target, Vectors};

use crate::rewrite::{Shape, dispatch, rewrite};

/// The slots whose constant values make a call context: the direct page,
/// the data bank and the mode.
pub(crate) const ARGS: [u16; 5] = [regs::D.0, regs::DB.0, regs::FE.0, regs::FM.0, regs::FX.0];

/// The mode a block address names, when it has a mode field.
#[must_use]
pub fn mode_of(block: u32) -> Option<Mode> {
    let b = u64::from(block);
    if b >> 28 != 0 || b & MODE_SET == 0 {
        return None;
    }
    Mode::from_bits(((b >> MODE_SHIFT) & 7) as u8)
}

/// The block address of the instruction at the 24-bit `addr` in `mode`.
#[must_use]
pub fn unit(addr: u32, mode: Mode) -> u32 {
    block_addr(addr, mode) as u32
}

/// The 65C816 over a cartridge's ROM and address map.
pub(crate) struct Snes {
    rom: Rc<[u8]>,
    map: Map,
    cache: RefCell<HashMap<u64, Option<Rc<Insn>>>>,
    opts: Options,
    interrupts: bool,
}

impl Snes {
    pub(crate) fn new(rom: &[u8], map: Map, v: &Vectors) -> Snes {
        Snes {
            interrupts: [v.nmi, v.irq, v.abort, v.emu_nmi, v.emu_irq, v.emu_abort]
                .into_iter()
                .any(|a| a != 0),
            rom: Rc::from(rom),
            map,
            cache: RefCell::new(HashMap::new()),
            opts: Options::new(IoMap::memory()),
        }
    }

    /// The ROM byte at the 24-bit address `a`.
    pub(crate) fn rom_byte(&self, a: u32) -> Option<u8> {
        match self.map.resolve(a & 0xFF_FFFF) {
            Target::Rom(off) => self.rom.get(off).copied(),
            _ => None,
        }
    }

    fn lift_uncached(&self, pc: u64) -> Option<Rc<Insn>> {
        if pc >> 24 == 0 {
            let block = dispatch(pc as u32);
            return Some(Rc::new(Insn {
                kind: kind_of(&block, pc, 0, false),
                block,
                len: 0,
            }));
        }
        let mode = mode_of(u32::try_from(pc).ok()?)?;
        let a = (pc & 0xFF_FFFF) as u32;
        let mut bytes = Vec::with_capacity(4);
        for k in 0..4u32 {
            let x = (a & 0xFF_0000) | ((a + k) & 0xFFFF);
            match self.rom_byte(x) {
                Some(b) => bytes.push(b),
                None => break,
            }
        }
        let opcode = *bytes.first()?;
        let l = lift_bytes(&bytes, pc, &self.opts).ok()?;
        let len = l.len as u8;
        let block = rewrite(&l.block, &Shape { pc, mode, opcode });
        Some(Rc::new(Insn {
            kind: kind_of(&block, pc, len, opcode == 0xDB),
            block,
            len,
        }))
    }
}

impl Arch for Snes {
    fn aw(&self) -> u32 {
        24
    }

    fn big(&self) -> bool {
        false
    }

    fn sp(&self) -> u16 {
        regs::S.0
    }

    fn arg_slots(&self) -> &'static [u16] {
        &ARGS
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
        u32::try_from(pc).ok().filter(|b| mode_of(*b).is_some())
    }

    fn code(&self, a: u32) -> bool {
        let b = u64::from(a);
        if b >> 28 != 0 || (b >> 24 != 0 && b & MODE_SET == 0) {
            return false;
        }
        self.rom_byte(a).is_some()
    }

    fn image_len(&self) -> usize {
        self.rom.len()
    }

    fn immutable_byte(&self, a: u32) -> Option<u8> {
        self.rom_byte(a)
    }

    /// A ROM return stub (NOP* RTS) is mode-independent and has no
    /// alternate exit or nested calls. Do not assume interrupt handlers
    /// save either index.
    fn preserves(&self, entry: u32, slot: u16) -> bool {
        if self.interrupts || ![regs::X.0, regs::Y.0].contains(&slot) {
            return false;
        }
        for pc in entry..=(entry | 0xFFFF) {
            match self.rom_byte(pc) {
                Some(0xEA) => (),
                Some(0x60) => return true,
                _ => return false,
            }
        }
        false
    }

    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let mut v = 0u32;
        for k in 0..u32::from(size) {
            v |= u32::from(self.rom_byte(a.wrapping_add(k))?) << (8 * k);
        }
        Some(v)
    }

    fn ram(&self, a: u32) -> Option<u32> {
        match self.map.resolve(a & 0xFF_FFFF) {
            Target::Wram(off) => Some(0x7E_0000 + off as u32),
            _ => None,
        }
    }

    fn entry(&self) -> Vec<Val> {
        let mut r: Vec<Val> = (0..regs::DECLS.len()).map(|_| Val::Top).collect();
        for k in ARGS {
            r[usize::from(k)] = Val::In(k as u8, 0);
        }
        r[regs::S.index()] = Val::Sp(0);
        r
    }

    fn fixup(&self, regs: &mut [Val]) {
        regs[regs::PC.index()] = Val::Top;
    }

    fn halts(&self, name: &str, _args: &[Val]) -> bool {
        name == STP
    }

    fn halt(&self) -> Option<u64> {
        None
    }

    fn low(&self) -> u32 {
        0
    }
}
