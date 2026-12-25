//! The ROM layout, the header and the vector table.

use crate::error::{Error, Result};

/// The address the ROM window starts at.
pub const ROM_BASE: u32 = 0x0700_0000;
/// The size of the ROM window; the image mirrors through it.
pub const WINDOW: usize = 16 * 1024 * 1024;
/// The smallest image: the header and the vector table.
pub const MIN: usize = 0x400;
/// Offset of the header from the end of the image.
pub const HEADER_FROM_END: usize = 0x220;
/// Offset of the vector table from the end of the image.
pub const VECTORS_FROM_END: usize = 0x200;
/// Length of the title field.
pub const TITLE_LEN: usize = 20;

/// The ROM size and how it fills the window.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// Image size in bytes.
    pub bytes: usize,
    /// Image size in Mbit.
    pub mbit: usize,
    /// How many times the image repeats in the 16 MiB window.
    pub mirrors: usize,
}

impl Layout {
    /// The layout of an image of `len` bytes.
    ///
    /// # Errors
    ///
    /// `len` is shorter than [`MIN`] or not a power of two of at most 16 MiB.
    pub fn of(len: usize) -> Result<Layout> {
        if len < MIN {
            return Err(Error::TooShort(len));
        }
        if !len.is_power_of_two() || len > WINDOW {
            return Err(Error::BadSize(len));
        }
        Ok(Layout {
            bytes: len,
            mbit: len * 8 / (1024 * 1024),
            mirrors: WINDOW / len,
        })
    }

    /// The image offset the CPU reads at `addr`, for an address in the ROM
    /// window or its mirror at the top of the address space.
    #[must_use]
    pub fn offset(&self, addr: u32) -> usize {
        (addr as usize) & (self.bytes - 1)
    }
}

/// One entry of the vector table: a 16-byte slot the CPU jumps into.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Vector {
    /// The name of the event.
    pub name: &'static str,
    /// The address the CPU jumps to.
    pub address: u32,
}

/// The vector slots, in address order.
pub const VECTORS: [Vector; 13] = [
    Vector {
        name: "game pad",
        address: 0xFFFF_FE00,
    },
    Vector {
        name: "timer",
        address: 0xFFFF_FE10,
    },
    Vector {
        name: "game pak",
        address: 0xFFFF_FE20,
    },
    Vector {
        name: "link port",
        address: 0xFFFF_FE30,
    },
    Vector {
        name: "VIP",
        address: 0xFFFF_FE40,
    },
    Vector {
        name: "floating-point exception",
        address: 0xFFFF_FF60,
    },
    Vector {
        name: "divide by zero",
        address: 0xFFFF_FF80,
    },
    Vector {
        name: "illegal opcode",
        address: 0xFFFF_FF90,
    },
    Vector {
        name: "trap 0x0-0xF",
        address: 0xFFFF_FFA0,
    },
    Vector {
        name: "trap 0x10-0x1F",
        address: 0xFFFF_FFB0,
    },
    Vector {
        name: "address trap",
        address: 0xFFFF_FFC0,
    },
    Vector {
        name: "duplexed exception",
        address: 0xFFFF_FFD0,
    },
    Vector {
        name: "reset",
        address: 0xFFFF_FFF0,
    },
];

/// A decoded header with its layout.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    /// The title, decoded from Shift-JIS and trimmed of NUL and spaces.
    pub title: String,
    /// The raw title bytes.
    pub title_raw: [u8; TITLE_LEN],
    /// The two-character maker code.
    pub maker: String,
    /// The four-character game code.
    pub game_code: String,
    /// The version byte (`1.x` is `x`).
    pub version: u8,
    /// Whether the five reserved bytes after the title are zero.
    pub reserved_zero: bool,
    /// The ROM layout.
    pub layout: Layout,
}

fn ascii(b: &[u8]) -> String {
    b.iter()
        .map(|&c| {
            if (0x20..0x7F).contains(&c) {
                c as char
            } else {
                ' '
            }
        })
        .collect::<String>()
        .trim()
        .to_string()
}

impl Header {
    /// Parse an image.
    ///
    /// # Errors
    ///
    /// The image is too short or not a power-of-two size.
    pub fn parse(image: &[u8]) -> Result<Header> {
        let layout = Layout::of(image.len())?;
        let h = &image[image.len() - HEADER_FROM_END..];
        let mut title_raw = [0u8; TITLE_LEN];
        title_raw.copy_from_slice(&h[..TITLE_LEN]);
        let end = title_raw.iter().position(|&b| b == 0).unwrap_or(TITLE_LEN);
        let (text, _, _) = encoding_rs::SHIFT_JIS.decode(&title_raw[..end]);
        let title = text
            .chars()
            .map(|c| if c.is_control() { ' ' } else { c })
            .collect::<String>()
            .trim_matches(|c: char| c == ' ' || c == '\u{3000}')
            .to_string();
        Ok(Header {
            title,
            title_raw,
            maker: ascii(&h[0x19..0x1B]),
            game_code: ascii(&h[0x1B..0x1F]),
            version: h[0x1F],
            reserved_zero: h[0x14..0x19].iter().all(|&b| b == 0),
            layout,
        })
    }

    /// The bytes of the 16-byte slot of `v` in `image`.
    #[must_use]
    pub fn slot<'a>(image: &'a [u8], v: &Vector) -> &'a [u8] {
        let at = image.len() - (0x1_0000_0000u64 - u64::from(v.address)) as usize;
        &image[at..at + 16]
    }
}
