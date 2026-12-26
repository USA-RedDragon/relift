//! The bank and page model of the B, B+ and Master, mirroring
//! `runtime/guests/bbc/machine.c`: what each 256-byte page of the CPU's view
//! shows in each state of ROMSEL, the B+'s VDUSEL and the Master's ACCCON,
//! and how a write to `$FE30` to `$FE3F` changes that state. Sources are
//! numbered for a guest adapter ([`Source::id`]); the RAM source is the
//! machine's 64 KiB (main, paged or ANDY, HAZEL, shadow) at the machine's
//! own offsets.

/// The computer.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Model {
    /// Model B: 32 KiB RAM, no paged or shadow RAM.
    B,
    /// Model B+: 12 KiB of paged RAM at `$8000` and 20 KiB of shadow RAM.
    BPlus,
    /// Master 128: ANDY, HAZEL, LYNNE and 64 KiB of sideways RAM.
    Master,
}

/// A source of bytes.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Source {
    /// The 64 KiB RAM.
    Ram,
    /// The MOS ROM image.
    Mos,
    /// The Master's 64 KiB sideways RAM (slots 4 to 7).
    SwRam,
    /// `$FC00` to `$FEFF`.
    Io,
    /// An empty slot: reads `$FF`.
    Open,
    /// The sideways ROM in a slot.
    Rom(u8),
}

impl Source {
    /// The dense id: 0 RAM, 1 MOS, 2 sideways RAM, 3 I/O, 4 open, 8 plus
    /// the slot for a ROM.
    pub fn id(self) -> u16 {
        match self {
            Source::Ram => 0,
            Source::Mos => 1,
            Source::SwRam => 2,
            Source::Io => 3,
            Source::Open => 4,
            Source::Rom(s) => 8 + u16::from(s),
        }
    }

    /// The name for reports: lowercase, `[a-z0-9_]`.
    pub fn name(self) -> String {
        match self {
            Source::Ram => "ram".into(),
            Source::Mos => "mos".into(),
            Source::SwRam => "swram".into(),
            Source::Io => "io".into(),
            Source::Open => "open".into(),
            Source::Rom(s) => format!("rom{s}"),
        }
    }

    /// Whether code found here is copied RAM that changes.
    pub fn writable(self) -> bool {
        matches!(self, Source::Ram | Source::SwRam)
    }
}

/// What a slot holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SlotKind {
    /// Nothing.
    Empty,
    /// A ROM image.
    Rom,
    /// A 16 KiB bank of sideways RAM, 0 to 3.
    Ram(u8),
}

/// The slots.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// One per slot.
    pub slots: [SlotKind; 16],
}

impl Layout {
    /// Power on: the Master has sideways RAM in slots 4 to 7, the others
    /// nothing; ROMs are put in with [`Layout::with_rom`].
    pub fn power_on(model: Model) -> Layout {
        let mut slots = [SlotKind::Empty; 16];
        if model == Model::Master {
            for (i, s) in slots[4..8].iter_mut().enumerate() {
                *s = SlotKind::Ram(i as u8);
            }
        }
        Layout { slots }
    }

    /// A ROM in `slot`.
    #[must_use]
    pub fn with_rom(mut self, slot: u8) -> Layout {
        self.slots[usize::from(slot & 15)] = SlotKind::Rom;
        self
    }
}

/// ACCCON bits.
pub mod acc {
    /// LYNNE shows at `$3000`.
    pub const X: u8 = 0x04;
    /// LYNNE shows at `$3000` for code in `$C000` to `$DFFF`.
    pub const E: u8 = 0x02;
    /// HAZEL over the MOS at `$C000` to `$DFFF`.
    pub const Y: u8 = 0x08;
    /// Reads of `$FC00` to `$FEFF` come from the MOS.
    pub const TST: u8 = 0x40;
}

/// The control state: what the CPU's view depends on. A part discovery did
/// not learn is `None`; [`Ctl::concrete`] expands it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Ctl {
    /// ROMSEL's low four bits.
    pub romsel: Option<u8>,
    /// ROMSEL bit 7 on the B+ and Master.
    pub ram_page: Option<bool>,
    /// The B+ VDUSEL latch.
    pub vdusel: Option<bool>,
    /// The Master's ACCCON.
    pub acccon: Option<u8>,
    /// Whether the code that runs is the VDU driver (`$C000` to `$DFFF`, or
    /// `$A000` to `$AFFF` on the B+ with paged RAM on), which decides the
    /// shadow view of data. The adapter sets it from the address it fetches.
    pub driver: bool,
}

/// The pages the model shows by default, matching the machine.
pub const ANDY_END: u16 = 0x9000;
/// The B+'s paged RAM end.
pub const BPLUS_PAGED_END: u16 = 0xB000;
/// Where the shadow RAM starts in the RAM source.
pub const SHADOW_BASE: u32 = 0xB000;
/// Where HAZEL starts in the RAM source.
pub const HAZEL_BASE: u32 = 0x9000;

/// One page of the CPU's view.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PageMap {
    /// The source.
    pub src: Source,
    /// The offset in it of the page's first byte.
    pub off: u32,
}

impl Ctl {
    /// The state at power on: slot 0, nothing paged.
    pub fn power_on() -> Ctl {
        Ctl {
            romsel: Some(0),
            ram_page: Some(false),
            vdusel: Some(false),
            acccon: Some(0),
            driver: false,
        }
    }

    /// The fully known states this one may stand for.
    pub fn concrete(&self, model: Model) -> Vec<Ctl> {
        let romsel: Vec<u8> = self.romsel.map_or((0..16).collect(), |v| vec![v]);
        let pages: Vec<bool> = match (model, self.ram_page) {
            (Model::B, _) => vec![false],
            (_, Some(v)) => vec![v],
            (_, None) => vec![false, true],
        };
        let vdu: Vec<bool> = match (model, self.vdusel) {
            (Model::BPlus, None) => vec![false, true],
            (Model::BPlus, Some(v)) => vec![v],
            _ => vec![false],
        };
        let acc: Vec<u8> = match (model, self.acccon) {
            (Model::Master, None) => (0..=255).collect(),
            (Model::Master, Some(v)) => vec![v],
            _ => vec![0],
        };
        let mut out = Vec::new();
        for &r in &romsel {
            for &p in &pages {
                for &v in &vdu {
                    for &a in &acc {
                        out.push(Ctl {
                            romsel: Some(r),
                            ram_page: Some(p),
                            vdusel: Some(v),
                            acccon: Some(a),
                            driver: self.driver,
                        });
                    }
                }
            }
        }
        out
    }

    /// What two paths agree on: `self` when equal, else the differing parts
    /// not known.
    #[must_use]
    pub fn join(&self, other: &Ctl) -> Ctl {
        fn j<T: PartialEq + Copy>(a: Option<T>, b: Option<T>) -> Option<T> {
            if a == b { a } else { None }
        }
        Ctl {
            romsel: j(self.romsel, other.romsel),
            ram_page: j(self.ram_page, other.ram_page),
            vdusel: j(self.vdusel, other.vdusel),
            acccon: j(self.acccon, other.acccon),
            driver: self.driver || other.driver,
        }
    }

    fn shadow(&self, model: Model) -> bool {
        let acc = self.acccon.unwrap_or(0);
        match model {
            Model::B => false,
            Model::BPlus => self.vdusel == Some(true) && self.driver,
            Model::Master => acc & acc::X != 0 || (acc & acc::E != 0 && self.driver),
        }
    }

    /// The state after a bus cycle: a write to `$FE30` to `$FE3F` sets
    /// ROMSEL, VDUSEL or ACCCON. `data` is the byte written when known; the
    /// bool is whether a switch was made with an unknown byte.
    #[must_use]
    pub fn access(&self, model: Model, addr: u16, write: bool, data: Option<u8>) -> (Ctl, bool) {
        let mut c = *self;
        if !write || !(0xFE30..=0xFE3F).contains(&addr) {
            return (c, false);
        }
        let off = addr & 0xFF;
        let which = match model {
            Model::Master => Some((off >> 2) & 3),
            Model::BPlus if off & 7 == 0 => Some(0),
            Model::BPlus if off & 7 == 4 => Some(4),
            Model::B if off & 7 == 0 => Some(0),
            _ => None,
        };
        match which {
            Some(0) => {
                c.romsel = data.map(|v| v & 0x0F);
                c.ram_page = if model == Model::B {
                    Some(false)
                } else {
                    data.map(|v| v & 0x80 != 0)
                };
            }
            Some(1) => c.acccon = data,
            Some(4) => c.vdusel = data.map(|v| v & 0x80 != 0),
            _ => return (c, false),
        }
        (c, data.is_none())
    }
}

/// What page `page` (address >> 8) shows for data reads and fetches in the
/// fully known state `ctl`.
pub fn read_page(model: Model, layout: &Layout, ctl: &Ctl, page: u8) -> PageMap {
    let a = u32::from(page) << 8;
    let acc = ctl.acccon.unwrap_or(0);
    let master = model == Model::Master;
    if a < 0x8000 {
        if a >= 0x3000 && ctl.shadow(model) {
            return PageMap {
                src: Source::Ram,
                off: SHADOW_BASE + (a - 0x3000),
            };
        }
        return PageMap {
            src: Source::Ram,
            off: a,
        };
    }
    if a < 0xC000 {
        let end = if master { ANDY_END } else { BPLUS_PAGED_END };
        if model != Model::B && ctl.ram_page == Some(true) && a < u32::from(end) {
            return PageMap {
                src: Source::Ram,
                off: a,
            };
        }
        return match layout.slots[usize::from(ctl.romsel.unwrap_or(0) & 15)] {
            SlotKind::Rom => PageMap {
                src: Source::Rom(ctl.romsel.unwrap_or(0) & 15),
                off: a - 0x8000,
            },
            SlotKind::Ram(b) => PageMap {
                src: Source::SwRam,
                off: u32::from(b) * 0x4000 + (a - 0x8000),
            },
            SlotKind::Empty => PageMap {
                src: Source::Open,
                off: 0,
            },
        };
    }
    if (0xFC00..0xFF00).contains(&a) {
        if master && acc & acc::TST != 0 {
            return PageMap {
                src: Source::Mos,
                off: a - 0xC000,
            };
        }
        return PageMap {
            src: Source::Io,
            off: 0,
        };
    }
    if master && acc & acc::Y != 0 && a < 0xE000 {
        return PageMap {
            src: Source::Ram,
            off: HAZEL_BASE + (a - 0xC000),
        };
    }
    PageMap {
        src: Source::Mos,
        off: a - 0xC000,
    }
}

/// Where a write to `page` lands, or `None` when nothing takes it (ROM,
/// I/O, an empty slot).
pub fn write_page(model: Model, layout: &Layout, ctl: &Ctl, page: u8) -> Option<PageMap> {
    let p = read_page(model, layout, ctl, page);
    if p.src.writable() { Some(p) } else { None }
}
