//! GEMDOS executables (`.prg`, `.tos`, `.ttp`, `.app`, `.acc`): a 28-byte
//! header (`$601A`, the text, data, BSS and symbol sizes, the program flags
//! and the absolute flag), the text and data segments, the symbol table,
//! then the relocation table: a 32-bit offset of the first long to fix up
//! (0 for none) and one byte per further fixup (1 skips 254 bytes, an even
//! value advances that far, 0 ends).

use crate::error::{Error, Result, be16, be32, need};

/// The magic word of a GEMDOS executable.
pub const MAGIC: u16 = 0x601A;
/// The header size.
pub const HEADER: usize = 28;

/// A parsed GEMDOS executable.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Program {
    /// Text segment bytes.
    pub text_len: u32,
    /// Data segment bytes.
    pub data_len: u32,
    /// BSS bytes, zeroed by the loader.
    pub bss_len: u32,
    /// Symbol table bytes.
    pub symbols_len: u32,
    /// The program flags: fast load, fast RAM, memory protection.
    pub flags: u32,
    /// Whether the absolute flag is set (no relocation).
    pub absolute: bool,
    /// The text and data, as one block.
    pub image: Vec<u8>,
    /// The offsets into `image` of every long the loader adds the base to.
    pub relocations: Vec<u32>,
}

impl Program {
    /// Parse a GEMDOS executable.
    ///
    /// # Errors
    ///
    /// A wrong magic word, segments that run past the file, or a relocation table that runs
    /// past it or points outside text and data.
    ///
    /// coverage: atarist/formats prg.header prg.reloc
    pub fn parse(b: &[u8]) -> Result<Self> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        need("prg header", b, HEADER)?;
        let magic = be16(b, 0);
        if magic != MAGIC {
            return Err(Error::BadMagic {
                what: "prg header",
                found: u32::from(magic),
            });
        }
        let text_len = be32(b, 2);
        let data_len = be32(b, 6);
        let bss_len = be32(b, 10);
        let symbols_len = be32(b, 14);
        let flags = be32(b, 22);
        let absolute = be16(b, 26) != 0;
        let image_len = u64::from(text_len) + u64::from(data_len);
        let reloc_at = HEADER as u64 + image_len + u64::from(symbols_len);
        if reloc_at > b.len() as u64 {
            return Err(Error::Truncated {
                what: "prg segments",
                need: usize::try_from(reloc_at).unwrap_or(usize::MAX),
                len: b.len(),
            });
        }
        let image = b[HEADER..HEADER + image_len as usize].to_vec();
        let mut relocations = Vec::new();
        let r = reloc_at as usize;
        if !absolute && r + 4 <= b.len() {
            let first = be32(b, r);
            if first != 0 {
                let mut at = first;
                relocations.push(at);
                let mut i = r + 4;
                loop {
                    let Some(&step) = b.get(i) else {
                        return Err(Error::Truncated {
                            what: "prg relocation table",
                            need: i + 1,
                            len: b.len(),
                        });
                    };
                    i += 1;
                    match step {
                        0 => break,
                        1 => at += 254,
                        n if !n.is_multiple_of(2) => {
                            return Err(Error::invalid(
                                "prg relocation table",
                                format!("odd step {n} at byte {}", i - 1),
                            ));
                        }
                        n => {
                            at += u32::from(n);
                            relocations.push(at);
                        }
                    }
                }
            }
        }
        for &at in &relocations {
            if u64::from(at) + 4 > image_len || !at.is_multiple_of(2) {
                return Err(Error::invalid(
                    "prg relocation table",
                    format!("fixup at {at:#x} is outside text and data or odd"),
                ));
            }
        }
        Ok(Program {
            text_len,
            data_len,
            bss_len,
            symbols_len,
            flags,
            absolute,
            image,
            relocations,
        })
    }

    /// The text and data loaded at `base` with every fixup applied.
    #[must_use]
    pub fn relocate(&self, base: u32) -> Vec<u8> {
        let mut out = self.image.clone();
        for &at in &self.relocations {
            let a = at as usize;
            let v = be32(&out, a).wrapping_add(base);
            out[a..a + 4].copy_from_slice(&v.to_be_bytes());
        }
        out
    }
}
