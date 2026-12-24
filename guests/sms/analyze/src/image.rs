use relift_sms_formats::{MapperKind, banks::mirrored_offset};

use crate::state::{Mem, State};
use crate::val::Abs;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum Byte {
    Rom(u32),
    Ram(u16),
    Bios(u16),
    Value(u8),
    Unknown,
}

pub(crate) struct Image<'a> {
    pub rom: &'a [u8],
    pub mapper: MapperKind,
    banks: u32,
    cv: Option<&'a [u8]>,
}

impl<'a> Image<'a> {
    pub(crate) fn new(rom: &'a [u8], mapper: MapperKind) -> Image<'a> {
        let banks = rom.len().div_ceil(0x4000).max(1) as u32;
        Image {
            rom,
            mapper,
            banks: banks.next_power_of_two(),
            cv: None,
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
        if self.cv.is_some() {
            Mem::CV
        } else {
            Mem::SEGA
        }
    }

    /// The power-on banks. On the ColecoVision `banks[1]` is the bank at
    /// 0x8000 and `banks[2]` the bank at 0xC000.
    pub(crate) fn power_on(&self) -> [u32; 3] {
        match self.mapper {
            MapperKind::MegaCart if self.cv.is_some() => [0, self.banks - 1, 0],
            _ if self.cv.is_some() => [0, 0, 1],
            MapperKind::Codemasters => [0, 1, 0],
            _ => [0, 1, 2],
        }
    }

    /// The MegaCart bank a read of `addr` selects at 0xC000.
    pub(crate) fn read_select(&self, addr: u16) -> Option<u32> {
        (self.cv.is_some() && self.mapper == MapperKind::MegaCart && addr >= 0xFFC0)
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
        if self.cv.is_some() {
            return self.locate_cv(st, addr);
        }
        if st.mem.holds(addr) {
            return Byte::Ram(st.ram_cell(addr));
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

    pub(crate) fn mapper_write(&self, addr: u16) -> Option<MapperReg> {
        match self.mapper {
            MapperKind::Codemasters => match addr {
                0x0000..=0x3FFF => Some(MapperReg::Bank(0)),
                0x4000..=0x7FFF => Some(MapperReg::Bank(1)),
                0x8000..=0xBFFF => Some(MapperReg::Bank(2)),
                _ => None,
            },
            MapperKind::Korea => (addr == 0xA000).then_some(MapperReg::Bank(2)),
            MapperKind::None
            | MapperKind::MegaCart
            | MapperKind::Ascii8
            | MapperKind::Ascii16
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

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum MapperReg {
    Bank(usize),
    Control,
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn sega_layout() {
        let rom = vec![0u8; 0x20000];
        let img = Image::new(&rom, MapperKind::Sega);
        let mut st = State::reset(img.power_on());
        assert_eq!(img.locate(&st, 0x0100), Byte::Rom(0x100));
        assert_eq!(img.locate(&st, 0x4123), Byte::Rom(0x4123));
        st.banks[0] = Abs::K(5);
        assert_eq!(img.locate(&st, 0x0100), Byte::Rom(0x100), "first KiB fixed");
        assert_eq!(img.locate(&st, 0x0400), Byte::Rom(5 * 0x4000 + 0x400));
        assert_eq!(img.locate(&st, 0xE001), Byte::Ram(0xC001));
        st.ctl = Abs::K(8);
        assert_eq!(img.locate(&st, 0x8000), Byte::Unknown);
        assert_eq!(img.mapper_write(0xFFFF), Some(MapperReg::Bank(2)));
        assert_eq!(img.offset(9, 0x8000), 0x4000, "bank numbers wrap");
    }
}
