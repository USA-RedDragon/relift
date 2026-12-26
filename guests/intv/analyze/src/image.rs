//! The CP1610's 16-bit word address map as discovery sees it: the system
//! ROM image the user gives at `0x1000-0x1FFF` (relift's own stand-in
//! later), and the cartridge's memory from the formats crate's [`Layout`],
//! with Mattel page-flipped chapters and Intellicart bankswitched
//! half-pages resolved through the page and bank a path has selected.
//!
//! Sources, facts only: the LUIGI V1.0 specification (Left Turn Only,
//! "Mattel Page Flipping Reference": a write of `$xA5y` to `$xFFF` flips
//! chapter `x` to page `y` when the page's PFE bit is set; `$0xxx` ignores
//! flips and `$4xxx` flips only `$4800-$4FFF`), the jzIntv
//! `doc/programming/intellicart.txt` (registers `$40-$5F`, one per 2K
//! half-page; the Intellicart address is `(addr & 0x7FF) + (bank << 8)`
//! modulo 64K; the registers are undefined when a program starts) and
//! `doc/programming/memory_map.txt` (8-bit scratch RAM `$0100-$01EF`,
//! 16-bit system RAM `$0200-$035F`, the devices).

use relift_intv_formats::map::{BANKSW, Layout, PFE, READ, WRITE};
use relift_ir::{AddrClass, IoMap, IoRange};

/// The first word of the system ROM.
pub const SYSTEM_BASE: u16 = 0x1000;

/// The system ROM's size in words.
pub const SYSTEM_LEN: usize = 0x1000;

/// The cartridge's universal data block, read by the EXEC.
///
/// The layout, from the Intellivision Wiki "Hello World Tutorial" (its
/// listing of an SDK-1600 header: `5004 0022 0050 BIDECLE MAIN`,
/// `500a 0014 0050 BIDECLE TITLE`, `500c 03c0 DECLE $03C0`, and its table
/// of the flag bits) and the SDK-1600 `examples/handdemo/handdemo.asm`
/// header: six BIDECLEs (low byte, then high byte, in two words) at
/// `0x5000` (MOB picture base), `0x5002` (process table), `0x5004`
/// (program start address), `0x5006` (background picture base), `0x5008`
/// (GRAM pictures), `0x500A` (title and date), then the flag word at
/// `0x500C`.
pub const HEADER: u16 = 0x5000;

/// The BIDECLE holding the program start address.
pub const HEADER_START: u16 = 0x5004;

/// The BIDECLE holding the address of the year word and the title string.
pub const HEADER_TITLE: u16 = 0x500A;

/// The flag word.
pub const HEADER_FLAGS: u16 = 0x500C;

/// The flag bit that makes the EXEC run the code right after the title
/// string's terminating 0 word.
pub const RUN_AFTER_TITLE: u16 = 0x80;

/// The longest title string searched for its terminating 0 word.
pub const TITLE_MAX: u16 = 0x100;

/// The first Intellicart bankswitch register.
pub const BANK_REGS: u16 = 0x40;

/// What a read of an address gives under a path's selections.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Fetch {
    /// The word there.
    Word(u16),
    /// Nothing answers the read.
    Absent,
    /// A page-flipped chapter whose page is not known.
    Page(u8),
    /// An Intellicart bankswitched half-page (by register, `0` for `$40`)
    /// whose bank is not known.
    Bank(u8),
}

/// The selections a read depends on: the page of each chapter and the bank
/// of each Intellicart half-page, `None` when not known.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Select {
    /// Per chapter (`addr >> 12`).
    pub pages: [Option<u8>; 16],
    /// Per bankswitch register (`register - 0x40`).
    pub banks: [Option<u8>; 32],
}

impl Select {
    /// The selections at reset: every chapter on page 0, every bank
    /// undefined.
    #[must_use]
    pub fn reset() -> Select {
        Select {
            pages: [Some(0); 16],
            banks: [None; 32],
        }
    }

    /// What `self` and `o` both hold.
    #[must_use]
    pub fn join(&self, o: &Select) -> Select {
        let mut s = self.clone();
        for (a, b) in s.pages.iter_mut().zip(&o.pages) {
            if a != b {
                *a = None;
            }
        }
        for (a, b) in s.banks.iter_mut().zip(&o.banks) {
            if a != b {
                *a = None;
            }
        }
        s
    }
}

/// The bankswitch register (`register - 0x40`) of the half-page holding
/// `addr`.
#[must_use]
pub fn bank_reg(addr: u16) -> u8 {
    (((addr >> 11) & 1) << 4) as u8 | (addr >> 12) as u8
}

/// What the EXEC finds in the universal data block.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Header {
    /// The program start address.
    pub start: Option<u16>,
    /// The address of the year word and the title string.
    pub title: Option<u16>,
    /// The flag word.
    pub flags: Option<u16>,
    /// The code after the title string, when the flag asks for it.
    pub after_title: Option<u16>,
}

/// The system ROM and the cartridge.
#[derive(Clone, Debug)]
pub struct Image {
    system: Option<Vec<u16>>,
    layout: Layout,
}

impl Image {
    /// The map with `system` (when given, words from `0x1000`) and the
    /// cartridge `layout`.
    #[must_use]
    pub fn new(system: Option<&[u16]>, layout: &Layout) -> Image {
        Image {
            system: system.map(|s| s.iter().take(SYSTEM_LEN).copied().collect()),
            layout: layout.clone(),
        }
    }

    /// Whether a system ROM image was given.
    #[must_use]
    pub fn has_system(&self) -> bool {
        self.system.is_some()
    }

    /// The cartridge's memory and tables.
    #[must_use]
    pub fn layout(&self) -> &Layout {
        &self.layout
    }

    /// Whether `addr` is in the system ROM's range.
    #[must_use]
    pub fn in_system(addr: u16) -> bool {
        (SYSTEM_BASE..SYSTEM_BASE + SYSTEM_LEN as u16).contains(&addr)
    }

    /// Whether chapter `chap` responds to page flips.
    #[must_use]
    pub fn chapter_flips(&self, chap: u8) -> bool {
        if chap == 0 {
            return false;
        }
        let base = usize::from(chap) << 4;
        self.layout.flip[base..base + 16]
            .iter()
            .any(|f| f & PFE != 0)
    }

    fn paged(&self, addr: u16) -> bool {
        let chap = (addr >> 12) as u8;
        self.chapter_flips(chap) && !(chap == 4 && addr < 0x4800)
    }

    fn bankswitched(&self, addr: u16) -> bool {
        self.layout.perm[usize::from(addr >> 8) & !7] & BANKSW != 0
    }

    /// Whether a write to `addr` may land in the cartridge's writable
    /// memory or the console's RAM, so a later read sees it.
    #[must_use]
    pub fn writable(&self, addr: u16) -> bool {
        if Image::in_system(addr) && self.has_system() {
            return false;
        }
        if (0x0100..=0x01EF).contains(&addr) || (0x0200..=0x035F).contains(&addr) {
            return true;
        }
        self.layout.perm[usize::from(addr >> 8)] & WRITE != 0
    }

    /// Whether a write to `addr` keeps only its low 8 bits.
    #[must_use]
    pub fn narrow(&self, addr: u16) -> bool {
        (0x0100..=0x01EF).contains(&addr)
            || self.layout.perm[usize::from(addr >> 8)] & relift_intv_formats::map::NARROW != 0
    }

    /// Whether the word at `addr` cannot change: system ROM or cartridge
    /// memory that is readable and not writable.
    #[must_use]
    pub fn fixed(&self, addr: u16) -> bool {
        if Image::in_system(addr) && self.has_system() {
            return true;
        }
        let p = self.layout.perm[usize::from(addr >> 8)];
        p & READ != 0 && p & WRITE == 0
    }

    /// What a read of `addr` gives under `sel`.
    #[must_use]
    pub fn fetch(&self, addr: u16, sel: &Select) -> Fetch {
        if let Some(s) = &self.system
            && Image::in_system(addr)
        {
            return s
                .get(usize::from(addr - SYSTEM_BASE))
                .map_or(Fetch::Absent, |w| Fetch::Word(*w));
        }
        let chap = (addr >> 12) as u8;
        if self.paged(addr) {
            let Some(page) = sel.pages[usize::from(chap)] else {
                return Fetch::Page(chap);
            };
            let f = self.layout.flip[usize::from(chap) << 4 | usize::from(page)];
            if f & u16::from(READ) == 0 {
                return Fetch::Absent;
            }
            let para = u32::from((addr >> 8) & 0xF);
            let at = ((u32::from(f & 0xFFF0) + para) << 8) | u32::from(addr & 0xFF);
            return Fetch::Word(self.word(at));
        }
        if self.layout.perm[usize::from(addr >> 8)] & READ == 0 {
            return Fetch::Absent;
        }
        if self.bankswitched(addr) {
            let r = bank_reg(addr);
            let Some(b) = sel.banks[usize::from(r)] else {
                return Fetch::Bank(r);
            };
            let at = (u32::from(addr & 0x7FF) + (u32::from(b) << 8)) & 0xFFFF;
            return Fetch::Word(self.word(at));
        }
        self.layout.read(addr).map_or(Fetch::Absent, Fetch::Word)
    }

    fn word(&self, at: u32) -> u16 {
        *self.layout.words.get(&at).unwrap_or(&0)
    }

    /// The word at `addr` under `sel`, if known.
    #[must_use]
    pub fn word_at(&self, addr: u16, sel: &Select) -> Option<u16> {
        match self.fetch(addr, sel) {
            Fetch::Word(w) => Some(w),
            _ => None,
        }
    }

    /// Up to three words from `addr` under `sel`, stopping at the first
    /// that is not known: enough for any instruction.
    #[must_use]
    pub fn window(&self, addr: u16, sel: &Select) -> Vec<u16> {
        (0..3u16)
            .map_while(|i| self.word_at(addr.wrapping_add(i), sel))
            .collect()
    }

    /// The universal data block at reset.
    #[must_use]
    pub fn header(&self) -> Header {
        let sel = Select::reset();
        let w = |a: u16| self.word_at(a, &sel);
        let bidecle = |a: u16| Some((w(a)? & 0xFF) | ((w(a + 1)? & 0xFF) << 8));
        let start = bidecle(HEADER_START);
        let title = bidecle(HEADER_TITLE);
        let flags = w(HEADER_FLAGS);
        let after_title = match (title, flags) {
            (Some(t), Some(f)) if f & RUN_AFTER_TITLE != 0 => (1..=TITLE_MAX)
                .map(|i| t.wrapping_add(i))
                .find(|a| w(*a) == Some(0))
                .map(|a| a.wrapping_add(1)),
            _ => None,
        };
        Header {
            start,
            title,
            flags,
            after_title,
        }
    }
}

/// The address map the lifter classifies accesses with: the STIC, the
/// Intellicart registers, the Intellivoice, the ECS UART and PSG, the PSG
/// and controllers, GROM and GRAM reach the machine; the rest is memory.
#[must_use]
pub fn io_map() -> IoMap {
    let r = |first: u64, last: u64, class: AddrClass| IoRange {
        first,
        last,
        read: class,
        write: class,
    };
    IoMap {
        ranges: vec![
            r(0x0000, 0x00FF, AddrClass::Device),
            r(0x0100, 0x01EF, AddrClass::Memory),
            r(0x01F0, 0x01FF, AddrClass::Device),
            r(0x3000, 0x3FFF, AddrClass::Device),
            r(0x4000, 0x403F, AddrClass::Device),
        ],
        default: AddrClass::Memory,
    }
}

/// The bankswitch register a write to `addr` reaches, if it is one.
#[must_use]
pub fn bank_write(addr: u16) -> Option<u8> {
    (BANK_REGS..BANK_REGS + 0x20)
        .contains(&addr)
        .then(|| (addr - BANK_REGS) as u8)
}

/// The chapter and page a write of `value` to `addr` flips, if it is a
/// page flip request.
#[must_use]
pub fn flip_write(addr: u16, value: u16) -> Option<(u8, u8)> {
    (addr & 0x0FFF == 0x0FFF && addr & 0xF000 == value & 0xF000 && value & 0x0FF0 == 0x0A50)
        .then_some(((addr >> 12) as u8, (value & 0xF) as u8))
}
