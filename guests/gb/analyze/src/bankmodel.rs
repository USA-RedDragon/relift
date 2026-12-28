//! Which writes select the ROM bank, and which bank a register pair names.

use relift_gb_formats::MapperKind;
use rustyboi_core_lib::cartridge::RomMapping;
use std::cell::RefCell;

thread_local! {
    static MAPPINGS: RefCell<Vec<RomMapping>> = const { RefCell::new(Vec::new()) };
}

pub(crate) fn reset_mappings() {
    MAPPINGS.with_borrow_mut(Vec::clear);
}

fn record(mapping: RomMapping) -> Option<u16> {
    MAPPINGS.with_borrow_mut(|pool| {
        if let Some(i) = pool.iter().position(|&each| each == mapping) {
            return u16::try_from(i).ok();
        }
        let i = u16::try_from(pool.len()).ok()?;
        pool.push(mapping);
        Some(i)
    })
}

fn snapshot(id: u16) -> Option<RomMapping> {
    MAPPINGS.with_borrow(|pool| pool.get(usize::from(id)).copied())
}

/// The most banks for which a window address of an unknown bank is tried
/// in every bank.
const FEW_BANKS: usize = 4;

/// A ROM bank register.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BankReg {
    /// The low bank register.
    Lo,
    /// The upper bank register (MBC1 bits 5-6, MBC5 bit 8).
    Hi,
}

/// Why a bank number does not name a bank of the image.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct OutOfRange(pub u16);

/// The ROM banking of one mapper.
#[derive(Clone, Copy, Debug)]
pub struct BankModel {
    kind: Option<MapperKind>,
    banks: usize,
    ram_banks: usize,
    shared: Option<RomMapping>,
    mbc1_lower: bool,
}

impl BankModel {
    /// The model for `kind` with `banks` ROM banks, or `None` for a mapper
    /// whose ROM banking this analysis does not model.
    #[must_use]
    pub fn new(kind: MapperKind, banks: usize) -> Option<BankModel> {
        match kind {
            MapperKind::None
            | MapperKind::Mbc1
            | MapperKind::Mbc1M
            | MapperKind::Mbc2
            | MapperKind::Mbc3
            | MapperKind::Mbc5
            | MapperKind::Mbc6
            | MapperKind::Mbc7
            | MapperKind::Huc1
            | MapperKind::Huc3
            | MapperKind::PocketCamera
            | MapperKind::Tama5 => Some(BankModel {
                kind: Some(kind),
                banks,
                ram_banks: 0,
                shared: None,
                mbc1_lower: false,
            }),
            _ => None,
        }
    }

    /// The model of a cartridge whose ROM banking is not modelled (an
    /// unassigned type byte, MMM01): the common register
    /// is assumed, a constant written anywhere in `$2000-$3FFF` names the
    /// bank (a zero names bank 1), and the bank is not known before the
    /// first such write. A wrong guess only finds code in the wrong bank.
    #[must_use]
    // coverage: gb/registers mbc6:0x0000 mbc6:0x0400 mbc6:0x0800 mbc6:0x0C00 mbc6:0x1000 mbc6:0x2000
    // coverage: gb/registers mbc6:0x2800 mbc6:0x3000 mbc6:0x3800 mbc7:0x0000 mbc7:0x2000 mbc7:0x4000
    // coverage: gb/registers mbc7:0xA000 mbc7:0xA010 mbc7:0xA020 mbc7:0xA080 huc1:0x0000 huc1:0x2000
    // coverage: gb/registers huc1:0x4000 huc1:0xA000 huc3:0x0000 huc3:0x2000 huc3:0x4000 huc3:0xA000
    // coverage: gb/registers camera:0x0000 camera:0x2000 camera:0x4000 camera:0xA000 tama5:0xA000
    // coverage: gb/registers tama5:0xA001
    // coverage: gb/modes map.mbc6 map.mbc7 map.huc1 map.huc3 map.camera map.tama5 map.unl
    pub fn opaque(banks: usize) -> BankModel {
        BankModel {
            kind: None,
            banks,
            ram_banks: 0,
            shared: None,
            mbc1_lower: false,
        }
    }

    pub(crate) fn shared(mapping: RomMapping) -> Self {
        Self {
            shared: Some(mapping),
            ..Self::opaque(mapping.bank_count())
        }
    }

    pub(crate) fn uses_shared_mapping(&self) -> bool {
        self.shared.is_some()
    }

    pub(crate) fn with_mbc1_lower(self) -> Self {
        Self {
            mbc1_lower: true,
            ..self
        }
    }

    pub(crate) fn mbc1_lower(&self) -> bool {
        self.mbc1_lower
    }

    pub(crate) fn lower_shift(&self) -> Option<u32> {
        match self.kind {
            Some(MapperKind::Mbc1) if self.banks > 32 => Some(5),
            Some(MapperKind::Mbc1M) if self.banks > 16 => Some(4),
            _ => None,
        }
    }

    pub(crate) fn lower_bank(&self, hi: u16) -> Option<u16> {
        let bank = (usize::from(hi & 3) << self.lower_shift()?) % self.banks;
        Some(bank as u16)
    }

    pub(crate) fn remapped_lower(&self) -> bool {
        self.uses_shared_mapping() || self.mbc1_lower
    }

    pub(crate) fn shared_bank(id: u16, addr: u16) -> Option<u16> {
        u16::try_from(snapshot(id)?.bank_at(addr)?).ok()
    }

    pub(crate) fn shared_write(id: u16, addr: u16, value: Option<u8>) -> Option<u16> {
        record(snapshot(id)?.after_write(addr, value)?)
    }

    pub(crate) fn with_ram_banks(self, ram_banks: usize) -> Self {
        Self { ram_banks, ..self }
    }

    /// The mapper kind, or `None` when its banking is not modelled.
    #[must_use]
    pub fn kind(&self) -> Option<MapperKind> {
        self.kind
    }

    /// The register a write to `addr` selects, if any.
    #[must_use]
    pub fn classify(&self, addr: u16) -> Option<BankReg> {
        if self.uses_shared_mapping() {
            return None;
        }
        let Some(kind) = self.kind else {
            return (0x2000..=0x3FFF).contains(&addr).then_some(BankReg::Lo);
        };
        match kind {
            MapperKind::None => None,
            MapperKind::Mbc1 | MapperKind::Mbc1M => match addr {
                0x2000..=0x3FFF => Some(BankReg::Lo),
                0x4000..=0x5FFF => Some(BankReg::Hi),
                _ => None,
            },
            MapperKind::Mbc2 => (addr < 0x4000 && addr & 0x100 != 0).then_some(BankReg::Lo),
            MapperKind::Mbc3
            | MapperKind::Mbc7
            | MapperKind::Huc1
            | MapperKind::Huc3
            | MapperKind::PocketCamera => (0x2000..=0x3FFF).contains(&addr).then_some(BankReg::Lo),
            MapperKind::Mbc6 => match addr {
                0x2000..=0x27FF => Some(BankReg::Lo),
                0x3000..=0x37FF => Some(BankReg::Hi),
                _ => None,
            },
            MapperKind::Mbc5 => match addr {
                0x2000..=0x2FFF => Some(BankReg::Lo),
                0x3000..=0x3FFF => Some(BankReg::Hi),
                _ => None,
            },
            _ => None,
        }
    }

    pub(crate) fn split_rom(&self) -> bool {
        self.kind == Some(MapperKind::Mbc6)
    }

    pub(crate) fn mbc6_flash_port(&self, addr: u16) -> Option<u16> {
        if !self.split_rom() {
            return None;
        }
        match addr {
            0x2800..=0x2FFF => Some(0),
            0x3800..=0x3FFF => Some(2),
            _ => None,
        }
    }

    pub(crate) fn mbc6_window_shift(addr: u16) -> u16 {
        if addr < 0x6000 { 0 } else { 2 }
    }

    pub(crate) fn mbc6_rom_selected(select: u16, addr: u16) -> bool {
        (select >> Self::mbc6_window_shift(addr)) & 3 == 1
    }

    pub(crate) fn reset_selector(&self) -> u16 {
        if let Some(mapping) = self.shared {
            record(mapping).unwrap_or(0)
        } else if self.split_rom() {
            0b0101
        } else {
            0
        }
    }

    pub(crate) fn tama5_port(&self, addr: u16) -> Option<bool> {
        (self.kind == Some(MapperKind::Tama5) && (0xA000..0xC000).contains(&addr))
            .then_some(addr & 1 != 0)
    }

    pub(crate) fn tama5_register(selector: u16) -> Option<BankReg> {
        match selector {
            0 => Some(BankReg::Lo),
            1 => Some(BankReg::Hi),
            _ => None,
        }
    }

    /// The register content after writing `value` to `reg`.
    #[must_use]
    pub fn register_value(&self, reg: BankReg, value: u8) -> u16 {
        let v = u16::from(value);
        let Some(kind) = self.kind else {
            return if reg == BankReg::Lo { v } else { 0 };
        };
        if reg == BankReg::Lo
            && let Some(mask) = Self::direct_mask(kind)
        {
            return v & mask;
        }
        match (kind, reg) {
            (MapperKind::Mbc1 | MapperKind::Mbc1M, BankReg::Lo) => v & 0x1F,
            (MapperKind::Mbc2, BankReg::Lo) => v & 0x0F,
            (MapperKind::Mbc3, BankReg::Lo) if self.banks > 128 || self.ram_banks > 4 => v,
            (MapperKind::Mbc3, BankReg::Lo) => v & 0x7F,
            (MapperKind::Mbc5, BankReg::Lo) => v,
            (MapperKind::Tama5, _) => v & 0x0F,
            (MapperKind::Mbc6, _) => v,
            (MapperKind::Mbc1 | MapperKind::Mbc1M, BankReg::Hi) => v & 3,
            (MapperKind::Mbc5, BankReg::Hi) => v & 1,
            _ => 0,
        }
    }

    fn direct_mask(kind: MapperKind) -> Option<u16> {
        match kind {
            MapperKind::Mbc6 | MapperKind::Mbc7 => Some(0xFF),
            MapperKind::Huc1 | MapperKind::PocketCamera => Some(0x3F),
            MapperKind::Huc3 => Some(0x7F),
            _ => None,
        }
    }

    /// Whether the upper register can change the bank for this image, so a
    /// bank selected through the low register alone is not known without it.
    #[must_use]
    pub fn hi_matters(&self) -> bool {
        match self.kind {
            Some(MapperKind::Mbc1) => self.banks > 32,
            Some(MapperKind::Mbc1M) => self.banks > 16,
            Some(MapperKind::Mbc5) => self.banks > 256,
            Some(MapperKind::Tama5) => self.banks > 16 || !self.banks.is_power_of_two(),
            _ => false,
        }
    }

    /// The bank for the register contents, taking an unknown upper register
    /// as zero when it cannot matter.
    ///
    /// # Errors
    ///
    /// The bank is not in the image.
    pub fn resolve(&self, lo: Option<u16>, hi: Option<u8>) -> Option<Result<u16, OutOfRange>> {
        if self.kind == Some(MapperKind::None) {
            return Some(Ok(1));
        }
        let lo = lo?;
        match hi {
            Some(h) => Some(self.effective(lo, h)),
            None if !self.hi_matters() => Some(self.effective(lo, 0)),
            None => None,
        }
    }

    /// Every bank the window can hold, when the image has so few banks
    /// that code may try each where the bank is not known.
    #[must_use]
    pub fn few(&self) -> Option<Vec<u16>> {
        if self.kind.is_none() || self.banks > FEW_BANKS {
            return None;
        }
        let mut v: Vec<u16> = (0..=0xFF)
            .flat_map(|lo| (0..4).map(move |hi| (lo, hi)))
            .filter_map(|(lo, hi)| self.effective(lo, hi).ok())
            .collect();
        v.sort_unstable();
        v.dedup();
        Some(v)
    }

    /// The register contents after reset.
    #[must_use]
    pub fn reset(&self) -> (u16, u8) {
        if self.split_rom() { (2, 3) } else { (1, 0) }
    }

    /// The registers that select `bank`.
    #[must_use]
    pub fn split(&self, bank: u16) -> (u16, u8) {
        let hi = |shift: u32| u8::try_from(bank >> shift).unwrap_or(0);
        match self.kind {
            Some(MapperKind::Mbc1) => (bank & 0x1F, hi(5)),
            Some(MapperKind::Mbc1M) => {
                let low = bank & 0x0F;
                (if low == 0 { 0x10 } else { low }, hi(4))
            }
            Some(MapperKind::Mbc5) => (bank & 0xFF, hi(8)),
            Some(MapperKind::Tama5) => (bank & 0x0F, hi(4)),
            _ => (bank, 0),
        }
    }

    /// The bank mapped at `$4000-$7FFF` for the register contents `lo` and
    /// `hi`: the zero-to-one remap, the field widths and the wrap of a
    /// number above the image size.
    ///
    /// # Errors
    ///
    /// The bank is not in the image.
    pub fn effective(&self, lo: u16, hi: u8) -> Result<u16, OutOfRange> {
        let Some(kind) = self.kind else {
            let raw = if lo == 0 { 1 } else { lo };
            let bank = usize::from(raw) & self.banks.next_power_of_two().saturating_sub(1);
            return if bank < self.banks {
                Ok(u16::try_from(bank).unwrap_or(u16::MAX))
            } else {
                Err(OutOfRange(raw))
            };
        };
        if kind == MapperKind::Tama5 {
            let raw = u16::from(hi & 0x0F) << 4 | (lo & 0x0F);
            return Ok(u16::try_from(usize::from(raw) % self.banks.max(1)).unwrap_or(u16::MAX));
        }
        if let Some(mask) = Self::direct_mask(kind) {
            let bank = usize::from(lo & mask) % self.banks.max(1);
            return Ok(u16::try_from(bank).unwrap_or(u16::MAX));
        }
        let low = match kind {
            MapperKind::Mbc5 => lo,
            MapperKind::Mbc1M if lo & 0x1F != 0 => lo & 0x0F,
            MapperKind::Mbc1M => 1,
            _ if lo == 0 => 1,
            _ => lo,
        };
        let h = u16::from(hi);
        let raw = match kind {
            MapperKind::None | MapperKind::Mbc2 | MapperKind::Mbc3 => low,
            MapperKind::Mbc1 => (h << 5) | low,
            MapperKind::Mbc1M => (h << 4) | low,
            _ => (h << 8) | low,
        };
        if kind == MapperKind::None {
            return Ok(1);
        }
        let mask = self.banks.next_power_of_two().saturating_sub(1);
        let bank = usize::from(raw) & mask;
        if bank < self.banks {
            Ok(u16::try_from(bank).unwrap_or(u16::MAX))
        } else {
            Err(OutOfRange(raw))
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mbc1_remaps_zero_and_joins_the_upper_bits() {
        let m = BankModel::new(MapperKind::Mbc1, 128).expect("modelled");
        assert_eq!(m.effective(0, 0), Ok(1));
        assert_eq!(m.effective(0, 1), Ok(0x21));
        assert_eq!(m.effective(0x1F, 3), Ok(0x7F));
        assert_eq!(m.register_value(BankReg::Lo, 0xE5), 5);
    }

    #[test]
    fn mbc1m_keeps_bit_four_for_zero_remap_in_both_modes() {
        use crate::state::{Bv, State, WindowBank};

        let m = BankModel::new(MapperKind::Mbc1M, 64)
            .expect("modelled")
            .with_mbc1_lower();
        for mode in 0..=1u16 {
            for high in 0..=u8::MAX {
                for low in 0..=u8::MAX {
                    let base = u16::from(high & 3) << 4;
                    let selected = if low & 0x1F == 0 { 1 } else { low & 0x0F };
                    let mut state = State::symbolic();
                    state.lo = Bv::Known(m.register_value(BankReg::Lo, low));
                    state.hi = Bv::Known(m.register_value(BankReg::Hi, high));
                    state.cart_selector = Bv::Known(mode);
                    assert_eq!(
                        state.window_bank(&m, 0x4000),
                        WindowBank::Known(base | u16::from(selected)),
                        "LOW={low:#04x} BANK2={high:#04x} MODE={mode}",
                    );
                    assert_eq!(
                        state.window_bank(&m, 0),
                        WindowBank::Known(if mode == 0 { 0 } else { base }),
                    );
                }
            }
        }
        for bank in 0..64 {
            let (lo, hi) = m.split(bank);
            assert_eq!(m.effective(lo, hi), Ok(bank));
        }
    }

    #[test]
    fn mbc5_allows_bank_zero_and_nine_bits() {
        let m = BankModel::new(MapperKind::Mbc5, 512).expect("modelled");
        assert_eq!(m.effective(0, 0), Ok(0));
        assert_eq!(m.effective(0x23, 1), Ok(0x123));
        assert_eq!(m.classify(0x3000), Some(BankReg::Hi));
        assert_eq!(m.classify(0x2100), Some(BankReg::Lo));
        assert_eq!(m.split(0x123), (0x23, 1));
    }

    #[test]
    fn small_images_wrap_the_bank_number() {
        let m = BankModel::new(MapperKind::Mbc3, 8).expect("modelled");
        assert_eq!(m.effective(0x0A, 0), Ok(2));
        let odd = BankModel::new(MapperKind::Mbc5, 72).expect("modelled");
        assert_eq!(odd.effective(100, 0), Err(OutOfRange(100)));
    }

    #[test]
    fn mbc2_selects_on_address_bit_eight() {
        let m = BankModel::new(MapperKind::Mbc2, 16).expect("modelled");
        assert_eq!(m.classify(0x2100), Some(BankReg::Lo));
        assert_eq!(m.classify(0x2000), None);
    }

    #[test]
    fn an_unbanked_cartridge_always_maps_bank_one() {
        let m = BankModel::new(MapperKind::None, 2).expect("modelled");
        assert_eq!(m.resolve(None, None), Some(Ok(1)));
    }

    #[test]
    fn unmodelled_mappers_are_refused() {
        assert!(BankModel::new(MapperKind::Mmm01, 64).is_none());
    }

    #[test]
    fn a_small_image_lists_every_bank_the_window_can_hold() {
        let m = BankModel::new(MapperKind::Mbc5, 2).expect("modelled");
        assert_eq!(m.few(), Some(vec![0, 1]));
        let m = BankModel::new(MapperKind::Mbc1, 4).expect("modelled");
        assert_eq!(m.few(), Some(vec![0, 1, 2, 3]));
        assert_eq!(
            BankModel::new(MapperKind::Mbc1, 8).and_then(|m| m.few()),
            None
        );
        assert_eq!(BankModel::opaque(2).few(), None);
    }

    #[test]
    fn an_opaque_model_takes_a_constant_written_at_2000_to_3fff_as_the_bank() {
        let m = BankModel::opaque(32);
        assert_eq!(m.resolve(None, None), None);
        assert_eq!(m.classify(0x3F00), Some(BankReg::Lo));
        assert_eq!(m.classify(0x4000), None);
        assert_eq!(m.register_value(BankReg::Lo, 0x0E), 0x0E);
        assert_eq!(m.resolve(Some(0x0E), None), Some(Ok(14)));
        assert_eq!(m.resolve(Some(0), None), Some(Ok(1)));
        assert_eq!(m.resolve(Some(40), None), Some(Ok(8)));
        let odd = BankModel::opaque(20);
        assert_eq!(odd.resolve(Some(25), None), Some(Err(OutOfRange(25))));
    }
}
