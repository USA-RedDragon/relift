//! The one memory model all three formats read into: LUIGI's, which was
//! made to unify BIN+CFG and .ROM. The cartridge owns a 512K-word memory
//! (Locutus RAM, of which the Intellicart's 64K words are the first part).
//! Each 256-word paragraph of the CP1610's map has a mapping (bits 23:8 of
//! a cartridge address) and permissions; each of the 16 4K chapters has up
//! to 16 Mattel pages in the page flipping table. The initial state of the
//! tables is what the cartridge shows at reset.

use std::collections::BTreeMap;

/// Readable.
pub const READ: u8 = 1;
/// Writable.
pub const WRITE: u8 = 2;
/// Writes update only the low 8 bits.
pub const NARROW: u8 = 4;
/// Intellicart bankswitched (checked on the first paragraph of a 2K
/// half-page).
pub const BANKSW: u8 = 8;
/// Page-flip enable, in a page flipping table entry.
pub const PFE: u16 = 8;

/// The cartridge memory's size in words (Locutus: 19 address bits).
pub const CART_WORDS: u32 = 0x8_0000;

/// An inclusive range of CP1610 addresses.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Range {
    /// First address.
    pub lo: u16,
    /// Last address.
    pub hi: u16,
}

/// The kind of a memory attribute range.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum MemKind {
    /// Readable only.
    Rom,
    /// Readable and writable.
    Ram,
    /// Writable only.
    Wom,
}

/// A memory attribute range: kind and width (8 or 16 bits).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct MemAttr {
    /// The addresses.
    pub range: Range,
    /// ROM, RAM or WOM.
    pub kind: MemKind,
    /// 8 or 16.
    pub width: u8,
}

/// A block of words the cartridge loads into its own memory, outside the
/// CP1610's map.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Preload {
    /// The first cartridge address.
    pub at: u32,
    /// The words.
    pub words: Vec<u16>,
}

/// A segment as the image lists it, for display: where it shows in the
/// CP1610's map and, for a Mattel paged segment, its page.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Segment {
    /// The CP1610 addresses.
    pub range: Range,
    /// The Mattel page, if paged.
    pub page: Option<u8>,
    /// Where the words sit in the cartridge memory.
    pub at: u32,
}

/// How a program gets on with a peripheral (the CFGVAR and LUIGI
/// compatibility field).
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Compat {
    /// Must not be present.
    Incompatible,
    /// Works with or without it.
    #[default]
    Tolerates,
    /// Does more when it is present.
    Enhanced,
    /// Needs it.
    Requires,
}

impl Compat {
    /// From the 2-bit LUIGI and CFGVAR code (0 incompatible ... 3 requires).
    #[must_use]
    pub fn from_code(c: u8) -> Compat {
        match c & 3 {
            0 => Compat::Incompatible,
            1 => Compat::Tolerates,
            2 => Compat::Enhanced,
            _ => Compat::Requires,
        }
    }

    /// From the 2-bit code of the .ROM metadata tag 0x06 (00 don't care,
    /// 01 supports, 10 requires, 11 incompatible).
    #[must_use]
    pub fn from_rom_tag(c: u8) -> Compat {
        match c & 3 {
            0 => Compat::Tolerates,
            1 => Compat::Enhanced,
            2 => Compat::Requires,
            _ => Compat::Incompatible,
        }
    }

    /// The 2-bit LUIGI code.
    #[must_use]
    pub fn code(self) -> u8 {
        match self {
            Compat::Incompatible => 0,
            Compat::Tolerates => 1,
            Compat::Enhanced => 2,
            Compat::Requires => 3,
        }
    }

    /// The name relift prints.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Compat::Incompatible => "incompatible",
            Compat::Tolerates => "tolerates",
            Compat::Enhanced => "enhanced",
            Compat::Requires => "requires",
        }
    }

    /// Whether the machine should have the peripheral attached.
    #[must_use]
    pub fn wants(self) -> bool {
        matches!(self, Compat::Enhanced | Compat::Requires)
    }
}

/// The peripherals and cartridge features a program asks for.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Features {
    /// The Entertainment Computer System.
    pub ecs: Compat,
    /// The Intellivoice.
    pub voice: Compat,
    /// The Intellivision II.
    pub intv2: Compat,
    /// The Keyboard Component.
    pub kc: Compat,
    /// The TutorVision.
    pub tv: Compat,
    /// JLP accelerator mode, 0 to 3.
    pub jlp_accel: u8,
    /// JLP flash save size in 1.5 KB sectors.
    pub jlp_flash: u16,
    /// The LTO memory mapper at $1000-$14FF.
    pub lto_mapper: bool,
}

/// The cartridge's memory and its tables.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Layout {
    /// Per paragraph: bits 23:8 of the cartridge address it maps to.
    pub mmap: [u16; 256],
    /// Per paragraph: `READ`, `WRITE`, `NARROW`, `BANKSW`.
    pub perm: [u8; 256],
    /// Per chapter and page (`chapter << 4 | page`): permissions in bits
    /// 2:0, `PFE` in bit 3, bits 15:4 of the page's cartridge address.
    pub flip: [u16; 256],
    /// The cartridge memory's contents, sparse, by cartridge address.
    pub words: BTreeMap<u32, u16>,
}

impl Default for Layout {
    fn default() -> Self {
        let mut mmap = [0u16; 256];
        for (i, m) in mmap.iter_mut().enumerate() {
            *m = i as u16;
        }
        Layout {
            mmap,
            perm: [0; 256],
            flip: [0; 256],
            words: BTreeMap::new(),
        }
    }
}

impl Layout {
    /// Store `words` at cartridge address `at` onward.
    pub fn load(&mut self, at: u32, words: &[u16]) {
        for (i, &w) in words.iter().enumerate() {
            self.words.insert((at + i as u32) & (CART_WORDS - 1), w);
        }
    }

    /// Set `bits` on every paragraph `range` touches.
    pub fn grant(&mut self, range: Range, bits: u8) {
        for p in &mut self.perm[usize::from(range.lo >> 8)..=usize::from(range.hi >> 8)] {
            *p |= bits;
        }
    }

    /// The cartridge address of CP1610 address `addr` under the initial
    /// mapping.
    #[must_use]
    pub fn cart_addr(&self, addr: u16) -> u32 {
        ((u32::from(self.mmap[usize::from(addr >> 8)]) << 8) | u32::from(addr & 0xFF))
            & (CART_WORDS - 1)
    }

    /// The word a read of CP1610 address `addr` gives at reset, or `None`
    /// when the cartridge does not answer the read.
    #[must_use]
    pub fn read(&self, addr: u16) -> Option<u16> {
        if self.perm[usize::from(addr >> 8)] & READ == 0 {
            return None;
        }
        Some(*self.words.get(&self.cart_addr(addr)).unwrap_or(&0))
    }

    /// The readable CP1610 ranges at reset, merged.
    #[must_use]
    pub fn readable(&self) -> Vec<Range> {
        self.ranges(|p| p & READ != 0)
    }

    /// The writable CP1610 ranges at reset, merged, with their width.
    #[must_use]
    pub fn writable(&self) -> Vec<(Range, u8)> {
        let mut out = Vec::new();
        for narrow in [false, true] {
            for r in self.ranges(|p| p & WRITE != 0 && (p & NARROW != 0) == narrow) {
                out.push((r, if narrow { 8 } else { 16 }));
            }
        }
        out.sort_by_key(|(r, _)| r.lo);
        out
    }

    /// The bankswitched 2K half-pages, merged.
    #[must_use]
    pub fn bankswitched(&self) -> Vec<Range> {
        self.ranges(|p| p & BANKSW != 0)
    }

    /// The chapters with page flipping enabled, with their pages present.
    #[must_use]
    pub fn paged(&self) -> Vec<(u8, Vec<u8>)> {
        let mut out = Vec::new();
        for chap in 0..16u8 {
            let base = usize::from(chap) << 4;
            if self.flip[base..base + 16].iter().any(|f| f & PFE != 0) {
                let pages = (0..16u8)
                    .filter(|&pg| self.flip[base + usize::from(pg)] & 7 != 0)
                    .collect();
                out.push((chap, pages));
            }
        }
        out
    }

    fn ranges(&self, keep: impl Fn(u8) -> bool) -> Vec<Range> {
        let mut out: Vec<Range> = Vec::new();
        for (p, &bits) in self.perm.iter().enumerate() {
            if !keep(bits) {
                continue;
            }
            let lo = (p as u16) << 8;
            match out.last_mut() {
                Some(r) if u32::from(r.hi) + 1 == u32::from(lo) => r.hi = lo | 0xFF,
                _ => out.push(Range { lo, hi: lo | 0xFF }),
            }
        }
        out
    }
}
