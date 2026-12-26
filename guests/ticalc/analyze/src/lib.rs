//! Discovery of the code of a Z80 TI calculator OS image.
//!
//! The walk, the constant tracking and the report are those of
//! `relift-cpu-z80-analyze`; this crate is the calculator's memory map as a
//! [`Machine`]: flash page 0 at 0x0000, a flash or RAM page at 0x4000 and at
//! 0x8000 (ports 6 and 7: bit 7 selects RAM, the low bits the page), and a
//! RAM page at 0xC000 (port 5), in map mode 0. A path whose page register is
//! not a known constant has no code to lift there: it is a stop.

use relift_cpu_z80_analyze::{
    Byte, Config, Machine, MapperReg, Mem, PagedCall, Report, State, analyze_machine,
};
use relift_ticalc_formats::Model;

/// `rst 0x20` with a page and a jump table index after it: the KnightOS
/// kernel's call into a flash page, which maps the page at 0x4000, calls
/// the page's entry `index` counted down from the page's last jump
/// (0x7FFD), and returns past the two bytes with the page restored.
const RST_PAGE_CALL: u8 = 0xE7;

/// The calculator's memory map for discovery.
pub struct Calc<'a> {
    rom: &'a [u8],
    pages: u32,
    mask: u32,
    ram_flag: u32,
    ram_mask: u32,
}

impl<'a> Calc<'a> {
    /// The map of `model` with the flash image `rom`.
    #[must_use]
    pub fn new(rom: &'a [u8], model: Model) -> Calc<'a> {
        let pages = (rom.len() / 0x4000).max(1) as u32;
        let (mask, ram_flag, ram_mask) = match model {
            Model::Ti83 | Model::Ti83p => (0x1f, 0x40, 1),
            Model::Ti84p => (0x3f, 0x80, 7),
            _ => (0x7f, 0x80, 7),
        };
        Calc {
            rom,
            pages,
            mask,
            ram_flag,
            ram_mask,
        }
    }

    fn flash(&self, v: u32, addr: u16) -> Byte {
        let page = v & self.mask;
        let off = page * 0x4000 + u32::from(addr & 0x3FFF);
        if page >= self.pages || off as usize >= self.rom.len() {
            return Byte::Unknown;
        }
        Byte::Rom(off)
    }
}

impl Machine for Calc<'_> {
    fn locate(&self, st: &State, addr: u16) -> Byte {
        if st.ctl.k().is_none_or(|c| c & 1 != 0) {
            return Byte::Unknown;
        }
        let slot = usize::from(addr >> 14);
        if slot == 0 {
            return self.flash(0, addr);
        }
        if let Some(cell) = st.banked_cell(addr) {
            return Byte::Ram(cell);
        }
        if slot == 3 {
            return Byte::Unknown;
        }
        match st.banks[slot].k() {
            Some(v) if v & self.ram_flag == 0 => self.flash(v, addr),
            _ => Byte::Unknown,
        }
    }

    fn rom_byte(&self, off: u32) -> u8 {
        self.rom.get(off as usize).copied().unwrap_or(0xFF)
    }

    fn port_reg(&self, port: u8) -> Option<MapperReg> {
        match port {
            4 => Some(MapperReg::Control),
            5 if self.ram_flag == 0x80 => Some(MapperReg::Bank(3)),
            6 => Some(MapperReg::Bank(1)),
            7 => Some(MapperReg::Bank(2)),
            _ => None,
        }
    }

    fn port_low_byte(&self) -> bool {
        true
    }

    fn power_on(&self) -> [u32; 4] {
        [0; 4]
    }

    fn mem(&self) -> Mem {
        Mem::banked(self.ram_flag, self.ram_mask)
    }

    fn entry_stack(&self) -> bool {
        true
    }

    fn paged_call(&self, st: &State, pc: u16, bytes: &[u8]) -> Option<PagedCall> {
        if pc >= 0x4000 || st.ctl.k().is_none_or(|c| c & 1 != 0) {
            return None;
        }
        let [RST_PAGE_CALL, page, index, ..] = *bytes else {
            return None;
        };
        if self.rom_byte(0x20) != 0xC3 || u32::from(page) & !self.mask != 0 {
            return None;
        }
        let bank = u32::from(page);
        let at = 0x8000u16.wrapping_sub(3 * (u16::from(index) + 1));
        let Byte::Rom(off) = self.flash(bank, at) else {
            return None;
        };
        let target = if self.rom_byte(off) == 0xC3 {
            u16::from_le_bytes([self.rom_byte(off + 1), self.rom_byte(off + 2)])
        } else {
            at
        };
        Some(PagedCall {
            slot: 1,
            bank,
            target,
        })
    }

    fn static_copies(&self) -> bool {
        true
    }

    fn summaries(&self) -> bool {
        true
    }
}

/// Discovery from reset, and reachable maskable interrupt entries.
#[must_use]
pub fn analyze(rom: &[u8], model: Model) -> Report {
    discover(rom, model, None)
}

/// [`analyze`] with at most `budget` instruction steps.
#[must_use]
pub fn analyze_with_budget(rom: &[u8], model: Model, budget: u64) -> Report {
    discover(rom, model, Some(budget))
}

fn discover(rom: &[u8], model: Model, budget: Option<u64>) -> Report {
    analyze_machine(
        Box::new(Calc::new(rom, model)),
        Config {
            nmi: false,
            irq: true,
            budget,
            join_reset: false,
        },
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_page_call_runs_the_page_jump_table_entry() {
        let mut rom = vec![0u8; 4 * 0x4000];
        rom[0x20] = 0xC3;
        rom[0x4000 + 0x3FFA..0x4000 + 0x4000]
            .copy_from_slice(&[0xC3, 0x78, 0x56, 0xC3, 0x34, 0x12]);
        let calc = Calc::new(&rom, Model::Ti84pse);
        let st = State::reset_in([0; 4], 0, calc.mem());
        let call = |pc, b: &[u8]| calc.paged_call(&st, pc, b);
        assert_eq!(
            call(0x100, &[0xE7, 1, 0]),
            Some(PagedCall {
                slot: 1,
                bank: 1,
                target: 0x1234,
            })
        );
        assert_eq!(call(0x100, &[0xE7, 1, 1]).map(|c| c.target), Some(0x5678));
        assert_eq!(call(0x4100, &[0xE7, 1, 0]), None);
        assert_eq!(call(0x100, &[0xCD, 1, 0]), None);
    }
}
