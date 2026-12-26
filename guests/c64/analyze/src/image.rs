//! The C64's banked space as the 6510 sees it: the PLA decides from the
//! port lines LORAM, HIRAM and CHAREN and the cartridge's EXROM and GAME
//! lines which part answers an address, and the parts of the image set
//! (KERNAL, BASIC, character ROM, ROML, ROMH, program bytes in RAM) fill it.

use relift_c64_formats::{Cartridge, ChipKind, Mode, Prg};
use relift_ir::{AddrClass, IoMap, IoRange};

/// Where an instruction's bytes come from: the value of the runtime's
/// `rl_c64_source` that shows at the address on a read.
pub type Source = u32;

/// RAM (`RL_C64_SRC_RAM`).
pub const SRC_RAM: Source = 0;
/// The I/O area (`RL_C64_SRC_IO`); never code.
pub const SRC_IO: Source = 1;
/// BASIC ROM at `$A000` (`RL_C64_SRC_BASIC`).
pub const SRC_BASIC: Source = 2;
/// KERNAL ROM at `$E000` (`RL_C64_SRC_KERNAL`).
pub const SRC_KERNAL: Source = 3;
/// Character ROM at `$D000` (`RL_C64_SRC_CHAR`); data only, never code.
pub const SRC_CHAR: Source = 4;
/// ROML (`RL_C64_SRC_ROML`).
pub const SRC_ROML: Source = 5;
/// ROMH (`RL_C64_SRC_ROMH`).
pub const SRC_ROMH: Source = 6;
/// Nothing answers (`RL_C64_SRC_OPEN`).
pub const SRC_OPEN: Source = 7;

/// The size of the KERNAL and BASIC ROMs and of ROML and ROMH.
pub const ROM_8K: usize = 0x2000;

/// The port lines of a CPU port that has both registers known, or of the
/// power-on state: an input bit reads high.
pub const LINES_ALL: u8 = 7;

/// The part of the address space that answers, before the image decides
/// whether it has bytes for it.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Region {
    /// RAM.
    Ram,
    /// The I/O area.
    Io,
    /// BASIC ROM.
    Basic,
    /// KERNAL ROM.
    Kernal,
    /// Character ROM.
    Char,
    /// ROML.
    Roml,
    /// ROMH.
    Romh,
    /// Nothing.
    Open,
}

/// The region of `addr` for port lines `lines` (bit 0 LORAM, bit 1 HIRAM,
/// bit 2 CHAREN) and the cartridge lines `exrom` and `game` (`true` is
/// high), on a read by the CPU: the outputs of the runtime's `rl_c64_pla`
/// (`machine.c`) for each case, in the order its `decode` tests them.
#[must_use]
pub fn region(addr: u16, lines: u8, exrom: bool, game: bool) -> Region {
    let (l, h, c) = (lines & 1 != 0, lines & 2 != 0, lines & 4 != 0);
    let ultimax = exrom && !game;
    if ultimax {
        return match addr {
            0x0000..=0x0FFF => Region::Ram,
            0x8000..=0x9FFF => Region::Roml,
            0xD000..=0xDFFF => Region::Io,
            0xE000..=0xFFFF => Region::Romh,
            _ => Region::Open,
        };
    }
    let cart16 = !exrom && !game;
    match addr {
        0x8000..=0x9FFF if l && h && !exrom => Region::Roml,
        0xA000..=0xBFFF if h && cart16 => Region::Romh,
        0xA000..=0xBFFF if l && h && game => Region::Basic,
        0xD000..=0xDFFF if c && (l || h) && (game || cart16) => Region::Io,
        0xD000..=0xDFFF if !c && game && (l || h) => Region::Char,
        0xD000..=0xDFFF if !c && cart16 && h => Region::Char,
        0xE000..=0xFFFF if h && (game || cart16) => Region::Kernal,
        _ => Region::Ram,
    }
}

/// The CPU port's lines from its direction and data registers.
#[must_use]
pub fn lines_of(ddr: u8, port: u8) -> u8 {
    ((port & ddr) | !ddr) & 7
}

/// A cartridge the image reader could not use.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum CartError {
    /// The cartridge's lines show it is not visible.
    Off,
    /// A banked or unrecognised hardware type; only type 0 is read.
    Hardware(u16),
    /// A packet at a load address and size that is not ROML or ROMH.
    Chip {
        /// The load address.
        load: u16,
        /// The data length.
        len: usize,
    },
}

/// The image set.
#[derive(Clone, Debug)]
pub struct Image {
    kernal: Option<Vec<u8>>,
    basic: Option<Vec<u8>>,
    chargen: Option<Vec<u8>>,
    roml: Option<Vec<u8>>,
    romh: Option<(u16, Vec<u8>)>,
    exrom: bool,
    game: bool,
    ram: Vec<Option<u8>>,
    ram_blocks: Vec<(u16, u16)>,
    prg_roots: Vec<u16>,
}

impl Default for Image {
    fn default() -> Image {
        Image::new()
    }
}

impl Image {
    /// An image with no part: no cartridge, RAM with no known byte.
    #[must_use]
    pub fn new() -> Image {
        Image {
            kernal: None,
            basic: None,
            chargen: None,
            roml: None,
            romh: None,
            exrom: true,
            game: true,
            ram: vec![None; 0x10000],
            ram_blocks: Vec::new(),
            prg_roots: Vec::new(),
        }
    }

    /// The KERNAL ROM (`$E000-$FFFF`).
    #[must_use]
    pub fn with_kernal(mut self, rom: &[u8]) -> Image {
        self.kernal = Some(rom.to_vec());
        self
    }

    /// The BASIC ROM (`$A000-$BFFF`).
    #[must_use]
    pub fn with_basic(mut self, rom: &[u8]) -> Image {
        self.basic = Some(rom.to_vec());
        self
    }

    /// The character ROM: data, never code.
    #[must_use]
    pub fn with_char(mut self, rom: &[u8]) -> Image {
        self.chargen = Some(rom.to_vec());
        self
    }

    /// `bytes` loaded into RAM at `addr`, cut at `$FFFF`.
    #[must_use]
    pub fn with_ram(mut self, addr: u16, bytes: &[u8]) -> Image {
        let n = bytes.len().min(0x10000 - usize::from(addr));
        for (i, b) in bytes[..n].iter().enumerate() {
            self.ram[usize::from(addr) + i] = Some(*b);
        }
        if n > 0 {
            self.ram_blocks
                .push((addr, (usize::from(addr) + n - 1) as u16));
        }
        self
    }

    /// A program loaded at its load address; its start is the `SYS` target
    /// of a BASIC stub, else the load address unless that is `$0801`.
    #[must_use]
    pub fn with_prg(mut self, prg: &Prg) -> Image {
        self = self.with_ram(prg.load, &prg.data);
        if let Some(a) = prg.sys_address() {
            self.prg_roots.push(a);
        } else if prg.load != relift_c64_formats::prg::BASIC_START {
            self.prg_roots.push(prg.load);
        }
        self
    }

    /// A cartridge by its parts: ROML at `$8000`, ROMH at `$A000` or
    /// `$E000` (`$E000` in Ultimax), and the lines it holds.
    #[must_use]
    pub fn with_cart_parts(
        mut self,
        roml: Option<&[u8]>,
        romh: Option<&[u8]>,
        exrom: bool,
        game: bool,
    ) -> Image {
        self.roml = roml.map(<[u8]>::to_vec);
        let base = if exrom && !game { 0xE000 } else { 0xA000 };
        self.romh = romh.map(|r| (base, r.to_vec()));
        self.exrom = exrom;
        self.game = game;
        self
    }

    /// A type 0 CRT.
    ///
    /// # Errors
    ///
    /// The cartridge is not type 0, is off, or has a ROM packet that is
    /// neither ROML nor ROMH.
    pub fn with_cartridge(self, crt: &Cartridge) -> Result<Image, CartError> {
        if crt.hardware.0 != 0 {
            return Err(CartError::Hardware(crt.hardware.0));
        }
        let mode = crt.mode();
        if mode == Mode::Off {
            return Err(CartError::Off);
        }
        let (mut roml, mut romh) = (None, None);
        for c in crt.chips.iter().filter(|c| c.kind == ChipKind::Rom) {
            match c.load {
                0x8000 => {
                    if c.data.len() > ROM_8K && mode != Mode::Ultimax {
                        romh = Some(c.data[ROM_8K..].to_vec());
                        roml = Some(c.data[..ROM_8K].to_vec());
                    } else {
                        roml = Some(c.data.clone());
                    }
                }
                0xA000 | 0xE000 => romh = Some(c.data.clone()),
                load => {
                    return Err(CartError::Chip {
                        load,
                        len: c.data.len(),
                    });
                }
            }
        }
        Ok(self.with_cart_parts(roml.as_deref(), romh.as_deref(), crt.exrom, crt.game))
    }

    /// The EXROM line (`true` is high).
    #[must_use]
    pub fn exrom(&self) -> bool {
        self.exrom
    }

    /// The GAME line (`true` is high).
    #[must_use]
    pub fn game(&self) -> bool {
        self.game
    }

    /// Whether a cartridge in Ultimax mode is present.
    #[must_use]
    pub fn ultimax(&self) -> bool {
        self.exrom && !self.game
    }

    /// Whether a KERNAL is present.
    #[must_use]
    pub fn has_kernal(&self) -> bool {
        self.kernal.is_some()
    }

    /// Whether a BASIC ROM is present.
    #[must_use]
    pub fn has_basic(&self) -> bool {
        self.basic.is_some()
    }

    /// Whether a ROML part is present.
    #[must_use]
    pub fn has_roml(&self) -> bool {
        self.roml.is_some()
    }

    /// The start addresses of programs loaded into RAM.
    #[must_use]
    pub fn prg_roots(&self) -> &[u16] {
        &self.prg_roots
    }

    /// The address ranges loaded into RAM, in load order.
    #[must_use]
    pub fn ram_blocks(&self) -> &[(u16, u16)] {
        &self.ram_blocks
    }

    /// The source `region` is when the image has bytes for it.
    #[must_use]
    pub fn source_of(&self, r: Region) -> Source {
        match r {
            Region::Ram => SRC_RAM,
            Region::Io => SRC_IO,
            Region::Basic => SRC_BASIC,
            Region::Kernal => SRC_KERNAL,
            Region::Char => SRC_CHAR,
            Region::Roml => SRC_ROML,
            Region::Romh => SRC_ROMH,
            Region::Open => SRC_OPEN,
        }
    }

    fn rom_of(&self, src: Source) -> Option<(u16, &[u8])> {
        match src {
            SRC_BASIC => self.basic.as_deref().map(|r| (0xA000, r)),
            SRC_KERNAL => self.kernal.as_deref().map(|r| (0xE000, r)),
            SRC_CHAR => self.chargen.as_deref().map(|r| (0xD000, r)),
            SRC_ROML => self.roml.as_deref().map(|r| (0x8000, r)),
            SRC_ROMH => self.romh.as_ref().map(|(b, r)| (*b, r.as_slice())),
            _ => None,
        }
    }

    /// The source that shows at `addr` for `lines`, whether or not the
    /// image has bytes for it.
    #[must_use]
    pub fn source(&self, addr: u16, lines: u8) -> Source {
        self.source_of(region(addr, lines, self.exrom, self.game))
    }

    /// The sources that can show at `addr`: the one for `lines`, or one
    /// for each of the eight line values with the first of them (smallest
    /// value) that gives it.
    #[must_use]
    pub fn sources(&self, addr: u16, lines: Option<u8>) -> Vec<(Source, u8)> {
        if let Some(l) = lines {
            return vec![(self.source(addr, l), l)];
        }
        let mut out: Vec<(Source, u8)> = Vec::new();
        for l in 0..8u8 {
            let s = self.source(addr, l);
            if !out.iter().any(|(x, _)| *x == s) {
                out.push((s, l));
            }
        }
        out
    }

    /// The byte at `addr` as `src` shows it there: a ROM byte, a program
    /// byte loaded into RAM, or `None`.
    #[must_use]
    pub fn byte_in(&self, addr: u16, src: Source) -> Option<u8> {
        if src == SRC_RAM {
            return self.ram[usize::from(addr)];
        }
        let (base, rom) = self.rom_of(src)?;
        let off = usize::from(addr.checked_sub(base)?);
        rom.get(off).copied()
    }

    /// The ROM byte at `addr` under `lines`; `None` for RAM and for a
    /// source with no bytes.
    #[must_use]
    pub fn rom_byte(&self, addr: u16, lines: Option<u8>) -> Option<u8> {
        let s = self.source(addr, lines?);
        if s == SRC_RAM {
            None
        } else {
            self.byte_in(addr, s)
        }
    }

    /// Up to eight bytes from `addr` in `src`, stopping at the first that
    /// is not there.
    #[must_use]
    pub fn window(&self, addr: u16, src: Source) -> Vec<u8> {
        (0..8u16)
            .map(|k| addr.wrapping_add(k))
            .take_while(|a| *a >= addr)
            .map_while(|a| self.byte_in(a, src))
            .collect()
    }
}

/// The address map the lifter classifies accesses with, as
/// `runtime/guests/c64/cpu.h` asks: the 6510 port at `$0000-$0001` and
/// every read of `$8000-$FFFF` and write to `$D000-$DFFF` reach the
/// machine; RAM is memory; with an Ultimax cartridge `$1000-$7FFF` and
/// `$C000-$CFFF` reach it too, as RAM is not there. A write to a ROM range
/// lands in the RAM beneath it.
#[must_use]
pub fn io_map(ultimax: bool) -> IoMap {
    let r = |first: u64, last: u64, read: AddrClass, write: AddrClass| IoRange {
        first,
        last,
        read,
        write,
    };
    let (m, d) = (AddrClass::Memory, AddrClass::Device);
    let open = if ultimax { d } else { m };
    IoMap {
        ranges: vec![
            r(0x0000, 0x0001, d, d),
            r(0x0002, 0x0FFF, m, m),
            r(0x1000, 0x7FFF, open, open),
            r(0x8000, 0xBFFF, d, m),
            r(0xC000, 0xCFFF, open, open),
            r(0xD000, 0xDFFF, d, d),
            r(0xE000, 0xFFFF, d, m),
        ],
        default: d,
    }
}
