//! The ARM Image Format header, 128 bytes of 32-bit words. The 3DO ARM
//! runs big-endian, so the byte order is chosen from word 4: the order in
//! which it reads as a `SWI` wins, big-endian first.
//!
//! Words: 0 decompress code, 1 self-relocation code, 2 zero-init code,
//! 3 entry, 4 exit SWI, 5 read-only size, 6 read-write size, 7 debug size,
//! 8 zero-init size, 9 debug type, 10 image base, 11 workspace, 12 address
//! mode, 13 data base, 14 and 15 reserved.
//!
//! Rules implemented here:
//! - Words 0 to 3 are either the no-operation `MOV R0,R0` (`0xE1A00000`) or
//!   an always-condition `BL` (`0xEBxxxxxx`). A `BL` at word `k` targets
//!   `image_base + 4k + 8 + 4 * sign_extend(imm24)`; so the entry address is
//!   `image_base + 0x0C + 8 + 4 * offset`.
//! - Word 0 not a no-operation means the image is compressed.
//! - Word 4 is a `SWI` (`0xEFxxxxxx`).
//! - Word 12 low byte is 0 or 26 (26-bit) or 32 (32-bit); bit 8 (`0x100`)
//!   says the data base word is in use.
//! - The three sizes and the debug size count from the start of the file
//!   (header included); the file must hold them. Bytes after them are the
//!   `trailer`, kept untouched and not interpreted.

use crate::error::{Error, Result};

/// The size of the header in bytes.
pub const HEADER_LEN: usize = 128;
const NOP: u32 = 0xE1A0_0000;

/// A header word that is a no-operation or a `BL`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum EntryWord {
    /// The no-operation word.
    Nop,
    /// A branch-and-link: the signed word offset and the target address.
    Bl {
        /// The signed 24-bit offset in words.
        offset: i32,
        /// The address the branch reaches.
        target: u32,
    },
}

/// A parsed AIF header and the bytes after the image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Aif<'a> {
    /// Word 0.
    pub decompress: EntryWord,
    /// Word 1.
    pub self_reloc: EntryWord,
    /// Word 2.
    pub zero_init_code: EntryWord,
    /// Word 3.
    pub entry: EntryWord,
    /// Word 4, the exit `SWI`.
    pub exit: u32,
    /// Word 5.
    pub ro_size: u32,
    /// Word 6.
    pub rw_size: u32,
    /// Word 7.
    pub debug_size: u32,
    /// Word 8.
    pub zero_init_size: u32,
    /// Word 9.
    pub debug_type: u32,
    /// Word 10.
    pub image_base: u32,
    /// Word 11.
    pub workspace: u32,
    /// Word 12, whole.
    pub address_mode: u32,
    /// Word 13.
    pub data_base: u32,
    /// Whether the words are stored big-endian.
    pub big_endian: bool,
    /// The bytes after the sizes the header declares.
    pub trailer: &'a [u8],
}

fn word(b: &[u8], i: usize, big: bool) -> u32 {
    let w = [b[i * 4], b[i * 4 + 1], b[i * 4 + 2], b[i * 4 + 3]];
    if big {
        u32::from_be_bytes(w)
    } else {
        u32::from_le_bytes(w)
    }
}

fn code_word(base: u32, i: usize, w: u32) -> Result<EntryWord> {
    if w == NOP {
        return Ok(EntryWord::Nop);
    }
    if w >> 24 != 0xEB {
        return Err(Error::AifBadWord(i, "neither a no-op nor BL", w));
    }
    let offset = ((w << 8) as i32) >> 8;
    let target = base
        .wrapping_add(i as u32 * 4)
        .wrapping_add(8)
        .wrapping_add((offset as u32).wrapping_mul(4));
    Ok(EntryWord::Bl { offset, target })
}

impl<'a> Aif<'a> {
    /// Parse and validate the header of an executable file.
    ///
    /// # Errors
    ///
    /// The file is under 128 bytes, a header word breaks the rules above,
    /// or the declared sizes exceed the file.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        if bytes.len() < HEADER_LEN {
            return Err(Error::AifTooShort(bytes.len()));
        }
        let big = word(bytes, 4, true) >> 24 == 0xEF && word(bytes, 4, false) >> 24 != 0xEF;
        let base = word(bytes, 10, big);
        let decompress = code_word(base, 0, word(bytes, 0, big))?;
        let self_reloc = code_word(base, 1, word(bytes, 1, big))?;
        let zero_init_code = code_word(base, 2, word(bytes, 2, big))?;
        let entry = code_word(base, 3, word(bytes, 3, big))?;
        let exit = word(bytes, 4, big);
        if exit >> 24 != 0xEF {
            return Err(Error::AifBadWord(4, "not a SWI", exit));
        }
        let mode = word(bytes, 12, big);
        if !matches!(mode & 0xFF, 0 | 26 | 32) || mode & !0x1FF != 0 {
            return Err(Error::AifBadWord(12, "unknown address mode", mode));
        }
        if base & 3 != 0 {
            return Err(Error::AifBadWord(
                10,
                "image base is not word aligned",
                base,
            ));
        }
        let (ro, rw, dbg) = (
            word(bytes, 5, big),
            word(bytes, 6, big),
            word(bytes, 7, big),
        );
        let need = u64::from(ro) + u64::from(rw) + u64::from(dbg);
        let need = need.max(HEADER_LEN as u64);
        if need > bytes.len() as u64 {
            return Err(Error::AifSizeMismatch(need, bytes.len()));
        }
        Ok(Self {
            decompress,
            self_reloc,
            zero_init_code,
            entry,
            exit,
            big_endian: big,
            ro_size: ro,
            rw_size: rw,
            debug_size: dbg,
            zero_init_size: word(bytes, 8, big),
            debug_type: word(bytes, 9, big),
            image_base: base,
            workspace: word(bytes, 11, big),
            address_mode: mode,
            data_base: word(bytes, 13, big),
            trailer: &bytes[need as usize..],
        })
    }

    /// Whether word 0 holds decompression code.
    #[must_use]
    pub fn compressed(&self) -> bool {
        self.decompress != EntryWord::Nop
    }

    /// The program entry: the target of the entry `BL`, or `None` when
    /// word 3 is a no-operation.
    #[must_use]
    pub fn entry_address(&self) -> Option<u32> {
        match self.entry {
            EntryWord::Bl { target, .. } => Some(target),
            EntryWord::Nop => None,
        }
    }

    /// The address width in bits: 26 or 32; a zero mode counts as 26.
    #[must_use]
    pub fn address_bits(&self) -> u32 {
        if self.address_mode & 0xFF == 32 {
            32
        } else {
            26
        }
    }

    /// Whether the data base word is in use.
    #[must_use]
    pub fn has_data_base(&self) -> bool {
        self.address_mode & 0x100 != 0
    }
}
