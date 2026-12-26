//! The SH-4 of the Dreamcast running a boot ROM: the ROM at physical 0 (seen
//! through the P0, P1 and P2 mirrors) and the RAM images the ROM copies its
//! code into, each with its lifter, its memory map and the entry state of a
//! frame.

use std::cell::RefCell;
use std::collections::HashMap;
use std::rc::Rc;

use relift_cpu_sh::{Options, Variant, regs};
use relift_discover::arch::{Arch, Insn, kind_of};
use relift_discover::val::Val;
use relift_ir::IoMap;

/// The bytes of the boot ROM window.
pub const ROM_WINDOW: u32 = 0x20_0000;

/// The physical base of system RAM.
pub const RAM_BASE: u32 = 0x0C00_0000;

/// The bytes of system RAM.
pub const RAM_LEN: u32 = 0x100_0000;

/// The physical address of a P0, P1 or P2 address (the MMU is off); `None`
/// for P3 and P4.
#[must_use]
pub fn phys(a: u32) -> Option<u32> {
    matches!(a >> 29, 0 | 4 | 5).then_some(a & 0x1FFF_FFFF)
}

/// The physical start of the RAM the boot ROM copies its code to: the
/// discovery treats it as a watched window, not as RAM cells.
pub const COPY_WINDOW: u32 = RAM_BASE;

/// The bytes of the copy window.
pub const COPY_LEN: u32 = 0x1_0000;

/// The physical RAM address of `a` (RAM is mirrored four times), if RAM.
#[must_use]
pub fn ram_phys(a: u32) -> Option<u32> {
    let p = phys(a)?;
    (0x0C00_0000..0x1000_0000)
        .contains(&p)
        .then_some(RAM_BASE | (p & (RAM_LEN - 1)))
}

/// Code copied into RAM: the bytes at a physical RAM base and which of them
/// were written.
#[derive(Clone, Debug)]
pub struct Image {
    /// The physical RAM address of the first byte.
    pub base: u32,
    /// The bytes.
    pub bytes: Rc<[u8]>,
    /// Which bytes were written.
    pub valid: Rc<[bool]>,
}

impl Image {
    fn byte(&self, p: u32) -> Option<u8> {
        let k = p.checked_sub(self.base)? as usize;
        (k < self.bytes.len() && self.valid[k]).then(|| self.bytes[k])
    }
}

/// The SH-4 over a boot ROM and the RAM images found so far.
pub struct Sh4 {
    rom: Rc<[u8]>,
    images: Vec<Image>,
    cache: RefCell<HashMap<u64, Option<Rc<Insn>>>>,
    opts: Options,
}

const ARGS: [u16; 15] = [0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14];

impl Sh4 {
    /// The CPU over `rom` and the RAM `images`.
    #[must_use]
    pub fn new(rom: Rc<[u8]>, images: Vec<Image>) -> Sh4 {
        Sh4 {
            rom,
            images,
            cache: RefCell::new(HashMap::new()),
            opts: Options::new(IoMap::memory(), Variant::Sh4),
        }
    }

    /// The byte of code or constant data at `a`: ROM, or a written byte of a
    /// RAM image.
    #[must_use]
    pub fn byte(&self, a: u32) -> Option<u8> {
        let p = phys(a)?;
        if p < ROM_WINDOW {
            return self.rom.get(p as usize).copied();
        }
        let r = ram_phys(a)?;
        self.images.iter().find_map(|i| i.byte(r))
    }

    /// The instruction word at `a`.
    #[must_use]
    pub fn word(&self, a: u32) -> Option<u16> {
        Some(u16::from_le_bytes([
            self.byte(a)?,
            self.byte(a.wrapping_add(1))?,
        ]))
    }

    fn lift_uncached(&self, pc: u64) -> Option<Rc<Insn>> {
        let a = u32::try_from(pc).ok()?;
        if a & 1 != 0 {
            return None;
        }
        let w0 = self.byte(a)?;
        let w1 = self.byte(a.wrapping_add(1))?;
        let mut b = vec![w0, w1];
        for k in 2..4 {
            match self.byte(a.wrapping_add(k)) {
                Some(x) => b.push(x),
                None => break,
            }
        }
        let l = relift_cpu_sh::lift_bytes(&b, pc, &self.opts).ok()?;
        let len = l.len as u8;
        let bad = l.vector.is_some();
        Some(Rc::new(Insn {
            kind: kind_of(&l.block, pc, len, bad),
            block: l.block,
            len,
        }))
    }
}

impl Arch for Sh4 {
    fn aw(&self) -> u32 {
        32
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
        if let Some(x) = self.cache.borrow().get(&pc) {
            return x.clone();
        }
        let x = self.lift_uncached(pc);
        self.cache.borrow_mut().insert(pc, x.clone());
        x
    }

    fn insn_addr(&self, pc: u64) -> Option<u32> {
        u32::try_from(pc).ok()
    }

    fn code(&self, a: u32) -> bool {
        self.byte(a).is_some()
    }

    fn rom(&self, a: u32, size: u8) -> Option<u32> {
        let mut v = 0u32;
        for k in 0..u32::from(size) {
            v |= u32::from(self.byte(a.wrapping_add(k))?) << (8 * k);
        }
        Some(v)
    }

    fn image_len(&self) -> usize {
        self.rom.len()
    }

    fn immutable_byte(&self, a: u32) -> Option<u8> {
        let p = phys(a)?;
        if p >= ROM_WINDOW {
            return None;
        }
        self.rom.get(p as usize).copied()
    }

    fn ram(&self, a: u32) -> Option<u32> {
        ram_phys(a).filter(|r| !(COPY_WINDOW..COPY_WINDOW + COPY_LEN).contains(r))
    }

    fn entry(&self) -> Vec<Val> {
        let n = regs::file(Variant::Sh4).len();
        let mut r: Vec<Val> = (0..n).map(|_| Val::Top).collect();
        for k in ARGS {
            r[usize::from(k)] = Val::In(k as u8, 0);
        }
        r[regs::SP.index()] = Val::Sp(0);
        r[regs::PR.index()] = Val::Ret(0);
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
        0
    }
}
