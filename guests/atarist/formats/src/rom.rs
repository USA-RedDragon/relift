//! User-supplied system ROMs and cartridges. relift never ships a TOS ROM;
//! a user may import one, and this reads its header so the guest can place
//! it and tell machines apart. Cartridge images are the 128 KiB that appear
//! at `$FA0000`, raw or after a 4-byte header.

use crate::error::{Error, Result, be16, be32, need};

/// The TOS ROM header.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct TosHeader {
    /// The version word, `$0104` for 1.04.
    pub version: u16,
    /// The reset handler address.
    pub reset: u32,
    /// The address the ROM runs at: `$FC0000` or `$E00000`.
    pub base: u32,
    /// The build date as stored (BCD `MMDDYYYY`).
    pub date: u32,
    /// The configuration word: bit 0 PAL, bits 1 to 15 the country.
    pub config: u16,
}

impl TosHeader {
    /// Whether the ROM is set up for 50 Hz video.
    #[must_use]
    pub fn pal(&self) -> bool {
        self.config & 1 != 0
    }

    /// The country code.
    #[must_use]
    pub fn country(&self) -> u16 {
        self.config >> 1
    }
}

/// The ROM sizes TOS comes in: 192 KiB (ST), 256 KiB (STE), 512 KiB (TT, Falcon).
pub const TOS_SIZES: [usize; 3] = [192 << 10, 256 << 10, 512 << 10];

/// Read the header of a TOS ROM image.
///
/// # Errors
///
/// A size TOS does not come in, no branch at the start, a base other than `$FC0000` or
/// `$E00000`, or a reset address outside the ROM.
///
/// coverage: atarist/formats tos.header
pub fn tos(b: &[u8]) -> Result<TosHeader> {
    if b.is_empty() {
        return Err(Error::Empty);
    }
    if !TOS_SIZES.contains(&b.len()) {
        return Err(Error::invalid(
            "tos rom",
            format!("{} bytes is not a TOS size", b.len()),
        ));
    }
    need("tos header", b, 0x30)?;
    let entry = be16(b, 0);
    if entry >> 8 != 0x60 {
        return Err(Error::BadMagic {
            what: "tos header",
            found: u32::from(entry),
        });
    }
    let h = TosHeader {
        version: be16(b, 2),
        reset: be32(b, 4),
        base: be32(b, 8),
        date: be32(b, 0x18),
        config: be16(b, 0x1C),
    };
    if h.base != 0x00FC_0000 && h.base != 0x00E0_0000 {
        return Err(Error::invalid("tos header", format!("base {:#x}", h.base)));
    }
    if h.reset < h.base || h.reset >= h.base + b.len() as u32 {
        return Err(Error::invalid(
            "tos header",
            format!("reset {:#x} is outside the ROM", h.reset),
        ));
    }
    Ok(h)
}

/// The magic long of a cartridge whose programs the desktop lists.
pub const CART_APPLICATION: u32 = 0xABCD_EF42;
/// The magic long of a cartridge TOS runs before booting.
pub const CART_DIAGNOSTIC: u32 = 0xFA52_235F;
/// The cartridge window size.
pub const CART_SIZE: usize = 128 << 10;

/// One program of an application cartridge.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CartProgram {
    /// The `$FA0000`-based address of the next header, 0 for the last.
    pub next: u32,
    /// The init routine: bits 24 to 31 say when TOS calls it.
    pub init: u32,
    /// The run address.
    pub run: u32,
    /// The size in bytes.
    pub size: u32,
    /// The file name.
    pub name: String,
}

/// What a cartridge image holds.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum CartKind {
    /// Programs the desktop lists.
    Application(Vec<CartProgram>),
    /// A cartridge TOS jumps to before booting.
    Diagnostic,
    /// No known magic; the bytes are mapped as they are.
    Raw,
}

/// A cartridge image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cartridge {
    /// The 128 KiB that appear at `$FA0000`.
    pub rom: Vec<u8>,
    /// The kind.
    pub kind: CartKind,
}

/// Read a cartridge image: 128 KiB raw, or after a 4-byte header.
///
/// # Errors
///
/// Another size, or a program chain that leaves the window or loops.
///
/// coverage: atarist/formats cart.header
pub fn cartridge(b: &[u8]) -> Result<Cartridge> {
    if b.is_empty() {
        return Err(Error::Empty);
    }
    let rom = match b.len() {
        CART_SIZE => b.to_vec(),
        n if n == CART_SIZE + 4 => b[4..].to_vec(),
        n => {
            return Err(Error::invalid(
                "cartridge",
                format!("{n} bytes is not 128 KiB"),
            ));
        }
    };
    let kind = match be32(&rom, 0) {
        CART_DIAGNOSTIC => CartKind::Diagnostic,
        CART_APPLICATION => {
            let mut progs = Vec::new();
            let mut at = 4usize;
            loop {
                if at + 34 > rom.len() || progs.len() > 256 {
                    return Err(Error::invalid(
                        "cartridge",
                        format!("program header at {at:#x}"),
                    ));
                }
                let name_bytes = &rom[at + 20..(at + 34).min(rom.len())];
                let end = name_bytes.iter().position(|&c| c == 0).unwrap_or(14);
                let p = CartProgram {
                    next: be32(&rom, at),
                    init: be32(&rom, at + 4),
                    run: be32(&rom, at + 8),
                    size: be32(&rom, at + 16),
                    name: String::from_utf8_lossy(&name_bytes[..end]).into_owned(),
                };
                let next = p.next;
                progs.push(p);
                if next == 0 {
                    break;
                }
                if !(0x00FA_0000..0x00FA_0000 + CART_SIZE as u32).contains(&next) {
                    return Err(Error::invalid(
                        "cartridge",
                        format!("next header {next:#x} is outside the window"),
                    ));
                }
                let n = (next - 0x00FA_0000) as usize;
                if n <= at {
                    return Err(Error::invalid("cartridge", "the program chain loops"));
                }
                at = n;
            }
            CartKind::Application(progs)
        }
        _ => CartKind::Raw,
    };
    Ok(Cartridge { rom, kind })
}
