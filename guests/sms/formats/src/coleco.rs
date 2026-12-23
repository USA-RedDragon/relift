//! The ColecoVision cartridge header at the start of the `$8000` window.

/// Largest cartridge without bank switching.
pub const PLAIN_MAX: usize = 0x8000;
/// Size of one MegaCart bank.
pub const BANK_SIZE: usize = 0x4000;
/// Where the cartridge window starts in the CPU address space.
pub const LOAD_ADDR: u16 = 0x8000;
/// Header length up to the title text.
pub const LEN: usize = 0x24;

/// Whether the cartridge shows the title screen.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Boot {
    /// `AA 55`: the BIOS shows the title screen and waits.
    TitleScreen,
    /// `55 AA`: the BIOS skips the title screen.
    Skip,
}

impl Boot {
    /// A short lowercase name, stable for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Boot::TitleScreen => "title-screen",
            Boot::Skip => "skip-title",
        }
    }
}

/// How the cartridge maps into the address space.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Banking {
    /// Up to 32 KiB at `$8000`.
    Plain,
    /// 16 KiB banks: the last bank fixed at `$8000`, a read of `$FFC0-$FFFF`
    /// selects the bank at `$C000`.
    MegaCart {
        /// The number of 16 KiB banks.
        banks: usize,
    },
}

/// The names of the eight jump vectors at `+$0C`.
pub const VECTOR_NAMES: [&str; 8] = [
    "rst08", "rst10", "rst18", "rst20", "rst28", "rst30", "rst38", "nmi",
];

/// A decoded ColecoVision header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ColecoHeader {
    /// Where the header sits in the ROM.
    pub offset: usize,
    /// The boot mode the first two bytes name.
    pub boot: Boot,
    /// Pointer at `+2` to the sprite name table in RAM.
    pub sprite_name_table: u16,
    /// Pointer at `+4` to the sprite order table in RAM.
    pub sprite_order_table: u16,
    /// Pointer at `+6` to the work buffer in RAM.
    pub work_buffer: u16,
    /// Pointer at `+8` to the controller map in RAM.
    pub controller_map: u16,
    /// The game start address at `+10`.
    pub start: u16,
    /// The eight 3-byte vectors at `+12..+36`: `RST $08` to `RST $38`, then
    /// the NMI.
    pub vectors: [[u8; 3]; 8],
    /// The text after the vectors, `LINE2/LINE1/YEAR`.
    pub title: String,
    /// The plain or MegaCart layout.
    pub banking: Banking,
}

impl ColecoHeader {
    /// Where the header sits for an image of `len` bytes: at the start up to
    /// 32 KiB, in the last (fixed) bank above.
    #[must_use]
    pub fn offset_for(len: usize) -> usize {
        if len > PLAIN_MAX {
            (len - 1) / BANK_SIZE * BANK_SIZE
        } else {
            0
        }
    }

    /// Decode the header of `rom`, or `None` when the boot bytes are not
    /// `AA 55` or `55 AA` or the ROM is too short.
    #[must_use]
    pub fn read(rom: &[u8]) -> Option<ColecoHeader> {
        let offset = Self::offset_for(rom.len());
        let h = rom.get(offset..offset + LEN)?;
        let boot = match [h[0], h[1]] {
            [0xAA, 0x55] => Boot::TitleScreen,
            [0x55, 0xAA] => Boot::Skip,
            _ => return None,
        };
        let word = |i: usize| u16::from_le_bytes([h[i], h[i + 1]]);
        let mut vectors = [[0u8; 3]; 8];
        for (n, v) in vectors.iter_mut().enumerate() {
            v.copy_from_slice(&h[12 + n * 3..15 + n * 3]);
        }
        let title = rom[offset + LEN..]
            .iter()
            .take(64)
            .take_while(|b| (0x20..0x7F).contains(*b) || **b == 0x1D || **b == 0x1E)
            .map(|&b| match b {
                0x1D => '\u{a9}',
                0x1E => '\u{2122}',
                b => char::from(b),
            })
            .collect();
        let banking = if rom.len() > PLAIN_MAX {
            Banking::MegaCart {
                banks: rom.len().div_ceil(BANK_SIZE),
            }
        } else {
            Banking::Plain
        };
        Some(ColecoHeader {
            offset,
            boot,
            sprite_name_table: word(2),
            sprite_order_table: word(4),
            work_buffer: word(6),
            controller_map: word(8),
            start: word(10),
            vectors,
            title,
            banking,
        })
    }

    /// The target of vector `n` (see [`VECTOR_NAMES`]) when it is a `JP`.
    #[must_use]
    pub fn vector_target(&self, n: usize) -> Option<u16> {
        let v = self.vectors.get(n)?;
        (v[0] == 0xC3).then(|| u16::from_le_bytes([v[1], v[2]]))
    }
}
