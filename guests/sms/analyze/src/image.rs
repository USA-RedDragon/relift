use relift_cpu_z80_analyze::{Abs, Byte, Machine, MapperReg, Mem, MemKind, State};
use relift_sms_formats::{MapperKind, banks::mirrored_offset};

impl Machine for Image<'_> {
    fn locate(&self, st: &State, addr: u16) -> Byte {
        Image::locate(self, st, addr)
    }
    fn rom_byte(&self, off: u32) -> u8 {
        Image::rom_byte(self, off)
    }
    fn cart_byte(&self, off: u32) -> u8 {
        Image::cart_byte(self, off)
    }
    fn bios_byte(&self, off: u16) -> u8 {
        Image::bios_byte(self, off)
    }
    fn mapper_write(&self, st: &State, addr: u16) -> Option<MapperReg> {
        Image::mapper_write(self, st, addr)
    }
    fn port_reg(&self, port: u8) -> Option<MapperReg> {
        (self.is_msx() && port == 0xA8).then_some(MapperReg::Control)
    }
    fn port_read_low_byte(&self) -> bool {
        self.is_msx()
    }
    fn read_select(&self, addr: u16) -> Option<u32> {
        Image::read_select(self, addr)
    }
    fn power_on(&self) -> [u32; 4] {
        Image::power_on(self)
    }
    fn power_ctl(&self) -> u32 {
        Image::power_ctl(self)
    }
    fn mem(&self) -> Mem {
        Image::mem(self)
    }
    fn run_visits(&self) -> u16 {
        if self.is_msx() { 32 } else { 256 }
    }
    fn fork_ram_bytes(&self) -> bool {
        self.is_msx()
    }
    fn instruction_fits(&self, source: Byte, addr: u16, len: u8) -> bool {
        !self.korean_8k()
            || !matches!(source, Byte::Cart(_))
            || (addr & 0x1fff) + u16::from(len) <= 0x2000
    }
}

pub(crate) struct Image<'a> {
    rom: &'a [u8],
    mapper: MapperKind,
    banks: u32,
    cv: Option<&'a [u8]>,
    msx: Option<Msx>,
}

/// The MSX1 cartridge in slot 1: its board and, for the plain board, the
/// page it starts at.
#[derive(Clone, Copy, Debug)]
struct Msx {
    base_page: u16,
    size: u32,
}

impl<'a> Image<'a> {
    const SEGA: Mem = Mem {
        lo: 0xC000,
        hi: 0xFFFF,
        mask: 0x1FFF,
        kind: MemKind::Flat,
    };
    const CV: Mem = Mem {
        lo: 0x6000,
        hi: 0x7FFF,
        mask: 0x3FF,
        kind: MemKind::Flat,
    };
    const MSX: Mem = Mem {
        lo: 0x0000,
        hi: 0xFFFF,
        mask: 0xFFFF,
        kind: MemKind::Slots { ram_slot: 3 },
    };

    pub(crate) fn new(rom: &'a [u8], mapper: MapperKind) -> Image<'a> {
        let banks = rom.len().div_ceil(0x4000).max(1) as u32;
        Image {
            rom,
            mapper,
            banks: banks.next_power_of_two(),
            cv: None,
            msx: None,
        }
    }

    /// An MSX1 cartridge in slot 1 with the 32 KiB BIOS image `bios` in
    /// slot 0, RAM in slot 3 and slot 2 empty, no slot expanded.
    pub(crate) fn msx1(rom: &'a [u8], mapper: MapperKind, bios: &'a [u8]) -> Image<'a> {
        Image {
            cv: Some(bios),
            msx: Some(Msx {
                base_page: msx_base_page(rom),
                size: rom.len().next_power_of_two().max(1) as u32,
            }),
            ..Image::new(rom, mapper)
        }
    }

    pub(crate) fn is_msx(&self) -> bool {
        self.msx.is_some()
    }

    /// Port 0xA8 at power on: page n in slot n.
    pub(crate) fn power_ctl(&self) -> u32 {
        if self.msx.is_some() { 0xE4 } else { 0 }
    }

    /// The MSX bank registers at power on.
    fn msx_power(&self) -> [u32; 4] {
        match self.mapper {
            MapperKind::Konami => [0, 1, 0, 0],
            MapperKind::KonamiScc => [0, 1, 2, 3],
            _ => [0; 4],
        }
    }

    /// The 8 KiB unit of the cartridge at `a`, None for open bus, None
    /// with `known` false when a bank register is not known.
    fn msx_unit(&self, st: &State, x: Msx, a: u16) -> Result<Option<u32>, ()> {
        let half = u32::from(a >> 13);
        let bank = |i: usize| st.banks[i].k().ok_or(());
        Ok(match self.mapper {
            MapperKind::Ascii8 | MapperKind::KonamiScc => {
                Some(bank((((half + 6) & 7) & 3) as usize)?)
            }
            MapperKind::Ascii8Sram => {
                let b = bank((((half + 6) & 7) & 3) as usize)?;
                if b & ((x.size >> 13).max(1)) != 0 {
                    return Err(());
                }
                Some(b)
            }
            MapperKind::Ascii16 => Some(bank((((a >> 14) + 1) & 1) as usize)? * 2 + (half & 1)),
            MapperKind::Ascii16Sram => {
                let b = bank((((a >> 14) + 1) & 1) as usize)?;
                if b & 0x10 != 0 {
                    return Err(());
                }
                Some(b * 2 + (half & 1))
            }
            MapperKind::Konami => {
                if (2..=5).contains(&half) {
                    Some(bank((half - 2) as usize)?)
                } else {
                    None
                }
            }
            _ => {
                let off = u32::from(a.wrapping_sub(x.base_page * 0x4000));
                if self.rom.len() <= 0x2000 {
                    ((a >> 14) == x.base_page).then_some(0)
                } else {
                    (off < self.rom.len() as u32).then_some(off >> 13)
                }
            }
        })
    }

    fn msx_slot(st: &State, a: u16) -> Option<u32> {
        st.ctl.k().map(|c| (c >> (2 * u32::from(a >> 14))) & 3)
    }

    fn locate_msx(&self, st: &State, x: Msx, addr: u16) -> Byte {
        match Self::msx_slot(st, addr) {
            None => Byte::Unknown,
            Some(0) => {
                if addr < 0x8000 {
                    Byte::Bios(addr)
                } else {
                    Byte::Value(0xFF)
                }
            }
            Some(1) => match self.msx_unit(st, x, addr) {
                Err(()) => Byte::Unknown,
                Ok(None) => Byte::Value(0xFF),
                Ok(Some(u)) => Byte::Cart(((u << 13) | u32::from(addr & 0x1FFF)) & (x.size - 1)),
            },
            Some(2) => Byte::Value(0xFF),
            _ => Byte::Ram(st.ram_cell(addr)),
        }
    }

    /// The byte at `off` of the MSX cartridge padded to a power of two by
    /// repeating it.
    pub(crate) fn cart_byte(&self, off: u32) -> u8 {
        if self.korean_8k() {
            return self.rom.get(off as usize).copied().unwrap_or(0xFF);
        }
        if self.rom.is_empty() {
            0xFF
        } else {
            self.rom[off as usize % self.rom.len()]
        }
    }

    fn msx_mapper_write(&self, st: &State, addr: u16) -> Option<MapperReg> {
        if Self::msx_slot(st, addr) != Some(1) {
            return None;
        }
        let half = addr >> 13;
        match self.mapper {
            MapperKind::Ascii8 | MapperKind::Ascii8Sram => (0x6000..=0x7FFF)
                .contains(&addr)
                .then(|| MapperReg::Bank(usize::from((addr >> 11) & 3))),
            MapperKind::Ascii16 => match addr {
                0x6000..=0x6FFF => Some(MapperReg::Bank(0)),
                0x7000..=0xBFFF => Some(MapperReg::Bank(1)),
                _ => None,
            },
            MapperKind::Ascii16Sram => match addr {
                0x6000..=0x67FF => Some(MapperReg::Bank(0)),
                0x7000..=0x77FF => Some(MapperReg::Bank(1)),
                _ => None,
            },
            MapperKind::Konami => (3..=5)
                .contains(&half)
                .then(|| MapperReg::Bank(usize::from(half - 2))),
            MapperKind::KonamiScc => ((0x4000..=0xBFFF).contains(&addr)
                && (0x1000..=0x17FF).contains(&(addr & 0x1FFF)))
            .then(|| MapperReg::Bank(usize::from(half - 2))),
            _ => None,
        }
    }

    /// A ColecoVision cartridge with the BIOS image `bios` at 0x0000.
    pub(crate) fn colecovision(rom: &'a [u8], mapper: MapperKind, bios: &'a [u8]) -> Image<'a> {
        Image {
            cv: Some(bios),
            ..Image::new(rom, mapper)
        }
    }

    pub(crate) fn mem(&self) -> Mem {
        if self.msx.is_some() {
            Self::MSX
        } else if self.cv.is_some() {
            Self::CV
        } else {
            Self::SEGA
        }
    }

    fn korean_8k(&self) -> bool {
        self.msx.is_none()
            && self.cv.is_none()
            && matches!(self.mapper, MapperKind::KoreaMsx | MapperKind::Nemesis)
    }

    /// The power-on banks. On the ColecoVision `banks[1]` is the bank at
    /// 0x8000 and `banks[2]` the bank at 0xC000.
    pub(crate) fn power_on(&self) -> [u32; 4] {
        if self.msx.is_some() {
            return self.msx_power();
        }
        if self.korean_8k() {
            return [2, 3, 4, 5];
        }
        let b = match self.mapper {
            MapperKind::MegaCart if self.cv.is_some() => [0, self.banks - 1, 0],
            _ if self.cv.is_some() => [0, 0, 1],
            MapperKind::Codemasters => [0, 1, 0],
            _ => [0, 1, 2],
        };
        [b[0], b[1], b[2], 0]
    }

    /// The MegaCart bank a read of `addr` selects at 0xC000.
    pub(crate) fn read_select(&self, addr: u16) -> Option<u32> {
        (self.cv.is_some()
            && self.msx.is_none()
            && self.mapper == MapperKind::MegaCart
            && addr >= 0xFFC0)
            .then(|| u32::from(addr) & (self.banks - 1))
    }

    pub(crate) fn bios_byte(&self, off: u16) -> u8 {
        self.cv
            .and_then(|b| b.get(usize::from(off)).copied())
            .unwrap_or(0xFF)
    }

    fn locate_cv(&self, st: &State, addr: u16) -> Byte {
        match addr {
            0x0000..=0x1FFF => Byte::Bios(addr),
            0x2000..=0x5FFF => Byte::Value(0xFF),
            0x6000..=0x7FFF => Byte::Ram(st.ram_cell(addr)),
            _ => {
                if let Some(b) = self.read_select(addr) {
                    return Byte::Value(b as u8);
                }
                match st.banks[usize::from(addr >> 14) - 1].k() {
                    Some(b) => Byte::Rom(self.offset(b, addr)),
                    None => Byte::Unknown,
                }
            }
        }
    }

    pub(crate) fn offset(&self, bank: u32, addr: u16) -> u32 {
        let slot_base = ((bank % self.banks) * 0x4000) as usize;
        let physical_base = mirrored_offset(self.rom.len(), slot_base).unwrap_or(0);
        (physical_base as u32 & !0x3fff) + u32::from(addr & 0x3fff)
    }

    fn bank(st: &State, slot: usize) -> Option<u32> {
        st.banks[slot].k()
    }

    pub(crate) fn locate(&self, st: &State, addr: u16) -> Byte {
        if let Some(x) = self.msx {
            return self.locate_msx(st, x, addr);
        }
        if self.cv.is_some() {
            return self.locate_cv(st, addr);
        }
        if st.mem.holds(addr) {
            return Byte::Ram(st.ram_cell(addr));
        }
        if self.korean_8k() {
            let pages = self.rom.len().div_ceil(0x2000).max(1) as u32;
            let window = u32::from(addr >> 13);
            let page = match window {
                0 if self.mapper == MapperKind::Nemesis => pages - 1,
                0 | 1 => window % pages,
                2..=5 => {
                    let Some(raw) = Self::bank(st, (window - 2) as usize) else {
                        return Byte::Unknown;
                    };
                    raw % pages
                }
                _ => return Byte::Unknown,
            };
            return Byte::Cart(page * 0x2000 + u32::from(addr & 0x1fff));
        }
        let slot = usize::from(addr >> 14);
        match self.mapper {
            MapperKind::Codemasters => {
                if slot == 2 && addr >= 0xA000 && st.ctl == Abs::K(1) {
                    return Byte::Unknown;
                }
            }
            _ => {
                if addr < 0x400 {
                    return Byte::Rom(u32::from(addr));
                }
                if slot == 2 && st.ctl.k().is_none_or(|c| c & 8 != 0) {
                    return Byte::Unknown;
                }
            }
        }
        match Self::bank(st, slot) {
            Some(b) => Byte::Rom(self.offset(b, addr)),
            None => Byte::Unknown,
        }
    }

    pub(crate) fn rom_byte(&self, off: u32) -> u8 {
        mirrored_offset(self.rom.len(), off as usize).map_or(0xFF, |at| self.rom[at])
    }

    pub(crate) fn mapper_write(&self, st: &State, addr: u16) -> Option<MapperReg> {
        if self.msx.is_some() {
            return self.msx_mapper_write(st, addr);
        }
        match self.mapper {
            MapperKind::Codemasters => match addr {
                0x0000..=0x3FFF => Some(MapperReg::Bank(0)),
                0x4000..=0x7FFF => Some(MapperReg::Bank(1)),
                0x8000..=0xBFFF => Some(MapperReg::Bank(2)),
                _ => None,
            },
            MapperKind::Korea => (addr == 0xA000).then_some(MapperReg::Bank(2)),
            MapperKind::KoreaMsx | MapperKind::Nemesis => {
                (self.korean_8k() && addr < 4).then_some(MapperReg::Bank(usize::from(addr ^ 2)))
            }
            MapperKind::None
            | MapperKind::MegaCart
            | MapperKind::Ascii8
            | MapperKind::Ascii16
            | MapperKind::Ascii8Sram
            | MapperKind::Ascii16Sram
            | MapperKind::Konami
            | MapperKind::KonamiScc => None,
            MapperKind::Sega => match addr {
                0xFFFC => Some(MapperReg::Control),
                0xFFFD => Some(MapperReg::Bank(0)),
                0xFFFE => Some(MapperReg::Bank(1)),
                0xFFFF => Some(MapperReg::Bank(2)),
                _ => None,
            },
        }
    }
}

/// The plain MSX board's first page, by the AB header rule the machine
/// uses (`auto_page` of runtime/guests/sms/msx.c).
fn msx_base_page(rom: &[u8]) -> u16 {
    let len = rom.len();
    if len >= 0x10000 {
        return 0;
    }
    let ab = |o: usize| rom.get(o..o + 2) == Some(b"AB");
    if len < 16 || !ab(0) {
        return if len == 0xC000 && ab(0x4000) { 0 } else { 1 };
    }
    let (mut n, mut high) = (0, 0);
    for i in (2..10).step_by(2) {
        let p = u16::from_le_bytes([rom[i], rom[i + 1]]);
        if p != 0 {
            n += 1;
            high += u32::from((0x8000..0xC000).contains(&p));
        }
    }
    if n > 0 && n == high { 2 } else { 1 }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sega_layout() {
        let rom = vec![0u8; 0x20000];
        let img = Image::new(&rom, MapperKind::Sega);
        let mut st = State::reset_in(img.power_on(), img.power_ctl(), img.mem());
        assert_eq!(img.locate(&st, 0x0100), Byte::Rom(0x100));
        assert_eq!(img.locate(&st, 0x4123), Byte::Rom(0x4123));
        st.banks[0] = Abs::K(5);
        assert_eq!(img.locate(&st, 0x0100), Byte::Rom(0x100), "first KiB fixed");
        assert_eq!(img.locate(&st, 0x0400), Byte::Rom(5 * 0x4000 + 0x400));
        assert_eq!(img.locate(&st, 0xE001), Byte::Ram(0xC001));
        st.ctl = Abs::K(8);
        assert_eq!(img.locate(&st, 0x8000), Byte::Unknown);
        assert_eq!(img.mapper_write(&st, 0xFFFF), Some(MapperReg::Bank(2)));
        assert_eq!(img.offset(9, 0x8000), 0x4000, "bank numbers wrap");
    }
}
