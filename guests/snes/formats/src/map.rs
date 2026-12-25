//! The CPU address map of each board, in the state the board powers up in.
//!
//! Boards with a memory controller (SA-1, S-DD1, SPC7110) can change the
//! mapping of their upper banks at run time; [`Map::resolve`] gives the
//! power-on mapping, and the runtime applies the controller's registers.

use crate::header::{Chip, Layout};

/// The address `addr` of a memory of `size` bytes that the board fills up
/// to a power of two by mirroring its upper part: a 3 MiB ROM shows its
/// last 1 MiB twice in the 4 MiB window.
#[must_use]
pub fn mirror(addr: usize, size: usize) -> usize {
    if size == 0 {
        return 0;
    }
    let mut addr = addr;
    let mut size = size;
    let mut base = 0;
    let mut mask = 1usize << (usize::BITS - 1 - (addr | size).leading_zeros());
    while addr >= size {
        while addr & mask == 0 {
            mask >>= 1;
        }
        addr -= mask;
        if size > mask {
            size -= mask;
            base += mask;
        }
        mask >>= 1;
    }
    base + addr
}

/// How the board decodes the CPU's address bus.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// 32 KiB banks in the upper half of each bank.
    LoRom,
    /// 64 KiB banks.
    HiRom,
    /// 64 KiB banks, the second 4 MiB at banks `$40-$7D` and `$00-$3F`.
    ExHiRom,
    /// SA-1 with its Super MMC, I-RAM and BW-RAM.
    Sa1,
    /// Super FX with its Game Pak RAM.
    SuperFx,
    /// S-DD1 with its 1 MiB bank switching.
    Sdd1,
    /// SPC7110: the program ROM only; its data ROM is read through the chip.
    Spc7110,
}

impl Kind {
    /// The short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::LoRom => "lorom",
            Kind::HiRom => "hirom",
            Kind::ExHiRom => "exhirom",
            Kind::Sa1 => "sa1",
            Kind::SuperFx => "superfx",
            Kind::Sdd1 => "sdd1",
            Kind::Spc7110 => "spc7110",
        }
    }
}

/// What a CPU address reaches.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Target {
    /// The cartridge ROM at this offset.
    Rom(usize),
    /// The cartridge save RAM (or Super FX Game Pak RAM) at this offset.
    Sram(usize),
    /// SA-1 BW-RAM at this offset.
    Bwram(usize),
    /// SA-1 I-RAM at this offset.
    Iram(usize),
    /// The 128 KiB work RAM at this offset.
    Wram(usize),
    /// A DSP-n data register (`false`) or status register (`true`).
    Dsp(bool),
    /// A register of the cartridge's chip.
    ChipIo(u16),
    /// The console's own registers (PPU, APU ports, CPU, DMA).
    Io(u16),
    /// Nothing answers: open bus.
    Open,
}

/// A board's address map.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Map {
    /// The decoding.
    pub kind: Kind,
    /// The ROM length.
    pub rom_len: usize,
    /// The save RAM length (BW-RAM for the SA-1, Game Pak RAM for the
    /// Super FX).
    pub sram_len: usize,
    /// Whether a DSP-n sits on the bus.
    pub dsp: bool,
}

const SA1_BLOCK: usize = 0x10_0000;

impl Map {
    /// The map of a board.
    #[must_use]
    pub fn for_cart(layout: Layout, chip: Chip, rom_len: usize, sram_len: usize) -> Map {
        let kind = match (chip, layout) {
            (Chip::Sa1, _) => Kind::Sa1,
            (Chip::SuperFx, _) => Kind::SuperFx,
            (Chip::Sdd1, _) => Kind::Sdd1,
            (Chip::Spc7110, _) => Kind::Spc7110,
            (_, Layout::LoRom) => Kind::LoRom,
            (_, Layout::HiRom) => Kind::HiRom,
            (_, Layout::ExHiRom) => Kind::ExHiRom,
        };
        Map {
            kind,
            rom_len,
            sram_len,
            dsp: chip == Chip::Dsp,
        }
    }

    fn rom(&self, at: usize) -> Target {
        Target::Rom(mirror(at, self.rom_len))
    }

    fn sram(&self, at: usize) -> Target {
        if self.sram_len == 0 {
            Target::Open
        } else {
            Target::Sram(mirror(at, self.sram_len))
        }
    }

    /// What 24-bit CPU address `addr` reaches at power-on.
    #[must_use]
    pub fn resolve(&self, addr: u32) -> Target {
        let bank = ((addr >> 16) & 0xFF) as usize;
        let off = (addr & 0xFFFF) as usize;
        if bank & 0xFE == 0x7E {
            return Target::Wram(((bank & 1) << 16) | off);
        }
        let system = bank & 0x40 == 0;
        if system && off < 0x2000 {
            return Target::Wram(off);
        }
        if system && off < 0x6000 {
            return self.io(off as u16);
        }
        match self.kind {
            Kind::LoRom => self.lorom(bank, off, system),
            Kind::HiRom => self.hirom(bank, off, system),
            Kind::ExHiRom => self.exhirom(bank, off, system),
            Kind::Sa1 => self.sa1(bank, off, system),
            Kind::SuperFx => self.superfx(bank, off, system),
            Kind::Sdd1 => self.sdd1(bank, off, system),
            Kind::Spc7110 => self.spc7110(bank, off, system),
        }
    }

    fn io(&self, off: u16) -> Target {
        let chip = match self.kind {
            Kind::Sa1 => (0x2200..0x2400).contains(&off),
            Kind::SuperFx => (0x3000..0x3500).contains(&off),
            Kind::Sdd1 => (0x4800..0x4808).contains(&off),
            Kind::Spc7110 => (0x4800..0x4850).contains(&off),
            _ => false,
        };
        if self.kind == Kind::Sa1 && (0x3000..0x3800).contains(&off) {
            return Target::Iram(usize::from(off) - 0x3000);
        }
        if chip {
            Target::ChipIo(off)
        } else {
            Target::Io(off)
        }
    }

    fn lorom(&self, bank: usize, off: usize, _system: bool) -> Target {
        let b = bank & 0x7F;
        if self.dsp {
            if self.rom_len <= 0x10_0000 && (0x30..0x40).contains(&b) && off >= 0x8000 {
                return Target::Dsp(off >= 0xC000);
            }
            if self.rom_len > 0x10_0000 && (0x60..0x70).contains(&b) && off < 0x8000 {
                return Target::Dsp(off >= 0x4000);
            }
        }
        if (0x70..0x7E).contains(&b) && off < 0x8000 {
            return self.sram((b & 0x0F) * 0x8000 + off);
        }
        if off >= 0x8000 {
            return self.rom(b * 0x8000 + off - 0x8000);
        }
        Target::Open
    }

    fn hirom(&self, bank: usize, off: usize, system: bool) -> Target {
        let b = bank & 0x7F;
        if system && (0x6000..0x8000).contains(&off) {
            if self.dsp && b < 0x20 {
                return Target::Dsp(off >= 0x7000);
            }
            if b >= 0x20 {
                return self.sram((b & 0x1F) * 0x2000 + off - 0x6000);
            }
            return Target::Open;
        }
        self.rom(((b & 0x3F) << 16) | off)
    }

    fn exhirom(&self, bank: usize, off: usize, system: bool) -> Target {
        if system && (0x6000..0x8000).contains(&off) {
            if bank >= 0x80 {
                return self.sram((bank & 0x1F) * 0x2000 + off - 0x6000);
            }
            return Target::Open;
        }
        let high = if bank & 0x80 == 0 { 0x40_0000 } else { 0 };
        self.rom(high | ((bank & 0x3F) << 16) | off)
    }

    fn sa1(&self, bank: usize, off: usize, system: bool) -> Target {
        if system && (0x6000..0x8000).contains(&off) {
            return self.bwram(off - 0x6000);
        }
        if system {
            let block = ((bank >> 6) & 2) | ((bank >> 5) & 1);
            return self.rom(block * SA1_BLOCK + (bank & 0x1F) * 0x8000 + off - 0x8000);
        }
        if bank >= 0xC0 {
            let block = (bank >> 4) & 3;
            return self.rom(block * SA1_BLOCK + ((bank & 0x0F) << 16) + off);
        }
        if (0x40..0x50).contains(&bank) {
            return self.bwram(((bank & 0x0F) << 16) | off);
        }
        Target::Open
    }

    fn bwram(&self, at: usize) -> Target {
        if self.sram_len == 0 {
            Target::Open
        } else {
            Target::Bwram(mirror(at, self.sram_len))
        }
    }

    fn superfx(&self, bank: usize, off: usize, system: bool) -> Target {
        if system && (0x6000..0x8000).contains(&off) {
            return self.sram(off - 0x6000);
        }
        if system {
            return self.rom((bank & 0x3F) * 0x8000 + off - 0x8000);
        }
        let b = bank & 0x7F;
        if (0x40..0x60).contains(&b) {
            return self.rom(((b & 0x1F) << 16) | off);
        }
        if (0x70..0x72).contains(&b) {
            return self.sram(((b & 1) << 16) | off);
        }
        Target::Open
    }

    fn sdd1(&self, bank: usize, off: usize, system: bool) -> Target {
        let b = bank & 0x7F;
        if bank >= 0xC0 {
            let block = (bank >> 4) & 3;
            return self.rom((block << 20) | ((bank & 0x0F) << 16) | off);
        }
        if (0x70..0x7E).contains(&b) && off < 0x8000 {
            return self.sram((b & 0x0F) * 0x8000 + off);
        }
        if system && off >= 0x8000 {
            return self.rom((bank & 0x3F) * 0x8000 + off - 0x8000);
        }
        Target::Open
    }

    fn spc7110(&self, bank: usize, off: usize, system: bool) -> Target {
        if system && (0x6000..0x8000).contains(&off) {
            return self.sram(off - 0x6000);
        }
        let b = bank & 0x7F;
        if system && b < 0x10 {
            return self.rom((b << 16) | off);
        }
        if (0xC0..0xD0).contains(&bank) {
            return self.rom(((bank & 0x0F) << 16) | off);
        }
        Target::Open
    }
}
