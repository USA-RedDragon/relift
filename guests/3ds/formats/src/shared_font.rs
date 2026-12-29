//! A shared font dumped from the user's own console, in the forms such
//! dumps take, made ready for APT's GetSharedFont.
//!
//! relift never ships, fetches or commits one: the user names the file
//! (`game.font` in `relift.toml`), and without it the runtime serves
//! relift's own font ([`crate::sysfont`]). [`prepare`] takes:
//!
//! - the shared memory block as the console fills it (3dbrew \"System
//!   Font\"): a 0x80-byte header whose third word is the font's size, then
//!   the font with its magic `CFNU` and its pointers relocated to the
//!   address of the font in memory (0x18000080 on the console);
//! - the font alone: `CFNT` with its pointers as file offsets (a BCFNT
//!   file), or `CFNU` with its pointers relocated to any address;
//! - either of those compressed with LZ10 or LZ11 (a first byte of 0x10 or
//!   0x11 and a 24-bit decoded size; for LZ11 a size of 0 is followed by a
//!   32-bit size), as the system font's archive stores its BCFNT.
//!
//! It gives the font back as a BCFNT whose pointers are file offsets, with
//! the offsets of those pointer words, which is what the runtime relocates
//! when it maps the block, as it does for relift's own font. Nothing else
//! in the font changes. A file that is none of these, or whose sections do
//! not chain, is refused with the reason.

use crate::bcfnt::Font;
use crate::error::{Error, Result};

/// Size of the shared memory block GetSharedFont maps.
pub const BLOCK_SIZE: u32 = 0x33_2000;
/// Size of the block's header before the font.
pub const HEADER_SIZE: u32 = 0x80;
/// The largest font the block holds.
pub const MAX_FONT: u32 = BLOCK_SIZE - HEADER_SIZE;
/// Where the console's shared font block is mapped.
pub const CONSOLE_BASE: u32 = 0x1800_0000;

/// The form a dump came in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Form {
    /// The shared memory block: header and relocated `CFNU`.
    Block,
    /// A BCFNT file (`CFNT`, pointers as file offsets).
    Bcfnt,
    /// A `CFNU` font relocated to the address given.
    Relocated(u32),
}

/// A font ready for the shared block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SharedFont {
    /// The font as a BCFNT whose pointers are file offsets.
    pub bytes: Vec<u8>,
    /// Offsets of its nonzero pointer words, ascending.
    pub pointers: Vec<u32>,
    /// The region word of the block's header (1 when the dump had none).
    pub region: u32,
    /// The form of the dump.
    pub form: Form,
    /// Whether the dump was LZ10 or LZ11 compressed.
    pub compressed: bool,
}

impl SharedFont {
    /// The dump's form for people.
    pub fn describe(&self) -> String {
        let form = match self.form {
            Form::Block => "the shared font block".to_string(),
            Form::Bcfnt => "a BCFNT".to_string(),
            Form::Relocated(at) => format!("a font relocated to {at:#010x}"),
        };
        if self.compressed {
            format!("{form}, LZ compressed")
        } else {
            form
        }
    }
}

fn rd32(b: &[u8], at: u32) -> Result<u32> {
    let i = at as usize;
    b.get(i..i + 4)
        .map(|w| u32::from_le_bytes([w[0], w[1], w[2], w[3]]))
        .ok_or(Error::Malformed("a font pointer lies outside the font"))
}

fn wr32(b: &mut [u8], at: u32, v: u32) {
    let i = at as usize;
    b[i..i + 4].copy_from_slice(&v.to_le_bytes());
}

fn is_font(b: &[u8]) -> bool {
    matches!(b.get(..4), Some(b"CFNT" | b"CFNU"))
}

/// Decodes an LZ10 or LZ11 stream.
///
/// # Errors
///
/// The stream is not LZ10 or LZ11, claims more than a shared font holds,
/// or does not decode to its size.
pub fn lz_decompress(b: &[u8]) -> Result<Vec<u8>> {
    lz_decompress_limited(b, MAX_FONT as usize)
}

pub(crate) fn lz_decompress_limited(b: &[u8], limit: usize) -> Result<Vec<u8>> {
    let kind = *b.first().ok_or(Error::Lz("empty"))?;
    if b.len() < 4 || !matches!(kind, 0x10 | 0x11) {
        return Err(Error::Lz("not an LZ10 or LZ11 stream"));
    }
    let mut size = u32::from_le_bytes([b[1], b[2], b[3], 0]) as usize;
    let mut i = 4;
    if size == 0 && kind == 0x11 {
        size = rd32(b, 4).map_err(|_| Error::Lz("shorter than its header"))? as usize;
        i = 8;
    }
    if size == 0 || size > limit {
        return Err(Error::Lz(
            "its decompressed size is outside the allowed range",
        ));
    }
    let next = |i: &mut usize| -> Result<usize> {
        let v = *b.get(*i).ok_or(Error::Lz("the stream ends early"))?;
        *i += 1;
        Ok(usize::from(v))
    };
    let mut out = Vec::with_capacity(size);
    while out.len() < size {
        let flags = next(&mut i)?;
        for bit in (0..8).rev() {
            if out.len() >= size {
                break;
            }
            if flags >> bit & 1 == 0 {
                out.push(next(&mut i)? as u8);
                continue;
            }
            let b0 = next(&mut i)?;
            let b1 = next(&mut i)?;
            let (len, disp) = if kind == 0x10 {
                ((b0 >> 4) + 3, ((b0 & 15) << 8 | b1) + 1)
            } else {
                match b0 >> 4 {
                    0 => {
                        let b2 = next(&mut i)?;
                        (((b0 & 15) << 4 | b1 >> 4) + 0x11, ((b1 & 15) << 8 | b2) + 1)
                    }
                    1 => {
                        let b2 = next(&mut i)?;
                        let b3 = next(&mut i)?;
                        (
                            ((b0 & 15) << 12 | b1 << 4 | b2 >> 4) + 0x111,
                            ((b2 & 15) << 8 | b3) + 1,
                        )
                    }
                    n => (n + 1, ((b0 & 15) << 8 | b1) + 1),
                }
            };
            if disp > out.len() {
                return Err(Error::Lz("a match reaches before the start"));
            }
            for _ in 0..len.min(size - out.len()) {
                out.push(out[out.len() - disp]);
            }
        }
    }
    Ok(out)
}

/// Turns the font in `f` (pointers relocated by `base`) into file offsets
/// and lists its pointer words.
fn to_offsets(f: &mut [u8], base: u32) -> Result<Vec<u32>> {
    let len = f.len() as u32;
    let mut ptrs = Vec::new();
    let fix = |f: &mut [u8], at: u32, ptrs: &mut Vec<u32>| -> Result<u32> {
        let v = rd32(f, at)?;
        if v == 0 {
            return Ok(0);
        }
        let off = v
            .checked_sub(base)
            .filter(|o| (8..len).contains(o))
            .ok_or(Error::Malformed("a font pointer lies outside the font"))?;
        wr32(f, at, off);
        ptrs.push(at);
        Ok(off)
    };
    let header = u32::from(u16::from_le_bytes([f[6], f[7]]));
    let finf = header + 8;
    let tglp = fix(f, finf + 8, &mut ptrs)?;
    if tglp == 0 {
        return Err(Error::Malformed("the font has no glyph sheets"));
    }
    fix(f, tglp + 0x14, &mut ptrs)?;
    let mut next = fix(f, finf + 12, &mut ptrs)?;
    let mut n = 0;
    while next != 0 {
        n += 1;
        if n > 0x1_0000 {
            return Err(Error::Malformed("the CWDH chain does not end"));
        }
        next = fix(f, next + 4, &mut ptrs)?;
    }
    let mut next = fix(f, finf + 16, &mut ptrs)?;
    let mut n = 0;
    while next != 0 {
        n += 1;
        if n > 0x1_0000 {
            return Err(Error::Malformed("the CMAP chain does not end"));
        }
        next = fix(f, next + 8, &mut ptrs)?;
    }
    ptrs.sort_unstable();
    ptrs.dedup();
    Ok(ptrs)
}

/// The address a relocated font was at: its TGLP pointer less the offset
/// of the first TGLP section after FINF.
fn relocated_base(f: &[u8]) -> Result<u32> {
    let header = u32::from(u16::from_le_bytes([f[6], f[7]]));
    let finf_size = rd32(f, header + 4)?;
    let tglp_ptr = rd32(f, header + 16)?;
    let from = (header + finf_size) as usize & !3;
    let at = (from..f.len().saturating_sub(4))
        .step_by(4)
        .find(|&i| &f[i..i + 4] == b"TGLP")
        .ok_or(Error::BadMagic("TGLP"))? as u32;
    tglp_ptr
        .checked_sub(at + 8)
        .ok_or(Error::Malformed("the TGLP pointer is not relocated"))
}

fn font_part(b: &[u8]) -> Result<(&[u8], Form, u32)> {
    if is_font(b) {
        return Ok((b, Form::Bcfnt, 1));
    }
    let h = HEADER_SIZE as usize;
    if b.len() > h + 0x20 && is_font(&b[h..]) {
        let size = rd32(b, 8)? as usize;
        let end = if size == 0 { b.len() } else { h + size };
        let font = b.get(h..end).ok_or(Error::Malformed(
            "the block's header gives a size past its end",
        ))?;
        let region = rd32(b, 4)?;
        return Ok((font, Form::Block, if region == 0 { 1 } else { region }));
    }
    Err(Error::BadMagic("CFNT"))
}

/// Reads a dump of the user's shared font in any of the forms above.
///
/// # Errors
///
/// The file is not one of the forms, is larger than the shared block, or
/// its header, sections or pointers do not read as a BCFNT.
pub fn prepare(dump: &[u8]) -> Result<SharedFont> {
    let (raw, compressed) = if matches!(dump.first(), Some(0x10 | 0x11)) && !is_font(dump) {
        (lz_decompress(dump)?, true)
    } else {
        (dump.to_vec(), false)
    };
    let (font, form, region) = font_part(&raw)?;
    if font.len() < 0x40 {
        return Err(Error::TooShort {
            what: "a shared font",
            len: font.len(),
        });
    }
    if font.len() > MAX_FONT as usize {
        return Err(Error::Unsupported(
            "a font larger than the shared font block",
        ));
    }
    if u16::from_le_bytes([font[4], font[5]]) != 0xFEFF {
        return Err(Error::Unsupported("a big-endian BCFNT"));
    }
    let header = u16::from_le_bytes([font[6], font[7]]);
    if !(0x14..0x40).contains(&header) || &font[header as usize..header as usize + 4] != b"FINF" {
        return Err(Error::BadMagic("FINF"));
    }
    let declared = rd32(font, 12)? as usize;
    let mut bytes = font[..declared.clamp(0x40, font.len())].to_vec();
    let relocated = &bytes[..4] == b"CFNU";
    let base = if relocated {
        relocated_base(&bytes)?
    } else {
        0
    };
    bytes[..4].copy_from_slice(b"CFNT");
    let pointers = to_offsets(&mut bytes, base)?;
    Font::parse(&bytes)?;
    let form = match form {
        Form::Bcfnt if relocated => Form::Relocated(base),
        f => f,
    };
    Ok(SharedFont {
        bytes,
        pointers,
        region,
        form,
        compressed,
    })
}
