//! The journal, detected only: the journal info block the volume header
//! points at and the journal header it locates. Transactions are never
//! read or replayed.

use crate::be;
use crate::error::Result;

/// `flags` bit: the journal is inside the volume (`kJIJournalInFSMask`).
pub const JOURNAL_IN_FS: u32 = 0x0000_0001;
/// `flags` bit: the journal is on another device.
pub const JOURNAL_ON_OTHER_DEVICE: u32 = 0x0000_0002;
/// `flags` bit: the journal must be initialized before use.
pub const JOURNAL_NEED_INIT: u32 = 0x0000_0004;
/// `magic` of a journal header: `JNLx`.
pub const JOURNAL_HEADER_MAGIC: u32 = 0x4A4E_4C78;
/// `endian` of a journal header.
pub const ENDIAN_MAGIC: u32 = 0x1234_5678;
/// The bytes of a journal header that are read.
pub const JOURNAL_HEADER_LEN: usize = 44;

/// A journal header. It is written in the byte order of the machine that
/// made it; `big_endian` says which was found.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct JournalHeader {
    /// Whether the header is big-endian.
    pub big_endian: bool,
    /// `start`: the oldest transaction, from the header.
    pub start: u64,
    /// `end`: the end of the newest transaction.
    pub end: u64,
    /// `size`: the journal's bytes, header included.
    pub size: u64,
    /// `blhdr_size`.
    pub blhdr_size: u32,
    /// `jhdr_size`.
    pub jhdr_size: u32,
}

impl JournalHeader {
    /// Read a journal header from `b` at `at`; `None` when its magic and
    /// endian words match neither byte order.
    ///
    /// # Errors
    ///
    /// `b` is too short.
    pub fn parse(b: &[u8], at: usize) -> Result<Option<JournalHeader>> {
        let s = be::slice(b, at, JOURNAL_HEADER_LEN, "journal header")?;
        let big = u32::from_be_bytes([s[0], s[1], s[2], s[3]]) == JOURNAL_HEADER_MAGIC
            && u32::from_be_bytes([s[4], s[5], s[6], s[7]]) == ENDIAN_MAGIC;
        let little = u32::from_le_bytes([s[0], s[1], s[2], s[3]]) == JOURNAL_HEADER_MAGIC
            && u32::from_le_bytes([s[4], s[5], s[6], s[7]]) == ENDIAN_MAGIC;
        if !big && !little {
            return Ok(None);
        }
        let u32_at = |i: usize| {
            let w = [s[i], s[i + 1], s[i + 2], s[i + 3]];
            if big {
                u32::from_be_bytes(w)
            } else {
                u32::from_le_bytes(w)
            }
        };
        let u64_at = |i: usize| {
            let (hi, lo) = if big { (i, i + 4) } else { (i + 4, i) };
            (u64::from(u32_at(hi)) << 32) | u64::from(u32_at(lo))
        };
        Ok(Some(JournalHeader {
            big_endian: big,
            start: u64_at(8),
            end: u64_at(16),
            size: u64_at(24),
            blhdr_size: u32_at(32),
            jhdr_size: u32_at(40),
        }))
    }

    /// Whether the journal holds no transactions (`start == end`).
    pub fn is_empty(&self) -> bool {
        self.start == self.end
    }
}

/// The journal of a volume.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Journal {
    /// `journalInfoBlock` of the volume header.
    pub info_block: u32,
    /// The journal info block's `flags`.
    pub flags: u32,
    /// `offset`: the journal's byte offset in the volume.
    pub offset: u64,
    /// `size`: the journal's bytes.
    pub size: u64,
    /// The journal header, when the journal is inside the volume and its
    /// magic matches.
    pub header: Option<JournalHeader>,
}

impl Journal {
    /// Read the journal info block at byte `at` of volume `b`, then the
    /// header of a journal inside the volume.
    ///
    /// # Errors
    ///
    /// The info block or the header is outside `b`.
    pub fn parse(b: &[u8], info_block: u32, at: usize) -> Result<Journal> {
        let flags = be::u32(b, at, "journal info flags")?;
        let hi = |i: usize| be::u32(b, at + i, "journal info").map(u64::from);
        let offset = (hi(36)? << 32) | hi(40)?;
        let size = (hi(44)? << 32) | hi(48)?;
        let header = if flags & JOURNAL_IN_FS != 0 && flags & JOURNAL_ON_OTHER_DEVICE == 0 {
            let at = usize::try_from(offset)
                .map_err(|_| crate::error::Error::Truncated("journal header"))?;
            JournalHeader::parse(b, at)?
        } else {
            None
        };
        Ok(Journal {
            info_block,
            flags,
            offset,
            size,
            header,
        })
    }
}
