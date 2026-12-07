//! The Wii U GPU, Latte (an AMD R7xx part).
//!
//! * [`regs`]: the register table, generated from AMD's public
//!   "Radeon R6xx/R7xx 3D Register Reference Guide"
//!   (<https://xorg.freedesktop.org/docs/AMD/old/R6xx_3D_Registers.pdf>) by
//!   `tools/gen_regs.py`. Offsets are the guide's byte offsets in the
//!   register space; the guide covers the 3D blocks (CB, DB, PA, SMX, SPI,
//!   SQ, SX, TP, VGT).
//! * [`surface`]: GX2 surface size and alignment, and tiling/detiling of
//!   the 2D-tiled (macro tiled) and 1D-tiled thin modes.
//!
//! Cemu's behaviour is the oracle for the numbers (`gx2out/tri.log`); no
//! emulator code is used.

pub mod c_header;
pub mod regs;
#[path = "regs_table.rs"]
mod regs_table;
pub mod surface;

/// How a register may be accessed, per the guide.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Access {
    Read,
    Write,
    ReadWrite,
}

/// One bit field of a register, bits `hi..=lo`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Field {
    pub name: &'static str,
    pub hi: u8,
    pub lo: u8,
}

impl Field {
    /// The field's value in `word`.
    pub const fn get(&self, word: u32) -> u32 {
        let width = (self.hi - self.lo + 1) as u32;
        let mask = if width >= 32 {
            u32::MAX
        } else {
            (1u32 << width) - 1
        };
        (word >> self.lo) & mask
    }
}

/// A register or a register array (`last` is the last element's byte
/// offset, as the guide gives it).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Reg {
    pub block: &'static str,
    pub name: &'static str,
    pub access: Access,
    pub byte: u32,
    pub last: Option<u32>,
    pub fields: &'static [Field],
}

impl Reg {
    /// Number of elements: 1 for a plain register, else the array's.
    /// Elements are 4 bytes apart unless the table names a bracket range
    /// with a wider step; the guide gives only first and last offsets.
    pub fn span(&self) -> u32 {
        self.last.map_or(4, |l| l - self.byte + 4)
    }

    /// Whether byte offset `off` falls in this register (array: any word
    /// between first and last).
    pub fn contains(&self, off: u32) -> bool {
        off >= self.byte && off < self.byte + self.span()
    }

    /// The field called `name`.
    pub fn field(&self, name: &str) -> Option<&'static Field> {
        self.fields.iter().find(|f| f.name == name)
    }
}
