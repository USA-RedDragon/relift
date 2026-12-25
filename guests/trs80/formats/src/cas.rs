//! `.cas` cassette images: the bits a TRS-80 writes to tape, packed into
//! bytes, most significant bit first.
//!
//! A 250 or 500 baud tape (Model I Level I and Level II, the Model III's
//! low speed) is a leader of `0x00` bytes and the sync byte `0xA5`, then
//! bytes with no framing. A 1500 baud tape (Model III and 4) is a leader of
//! `0x55` bytes and the sync byte `0x7F`, then bytes of nine bits: a `0`
//! start bit and eight data bits. Both are found at any bit offset, so a
//! file whose bits are not byte aligned is read too.
//!
//! After the sync byte a SYSTEM tape has `0x55` and a six-character name,
//! then blocks (`0x3C`, a count where 0 means 256, a little-endian load
//! address, the data, and a checksum of the address bytes and the data),
//! and ends with `0x78` and the entry address. A BASIC tape has `0xD3`
//! three times and a one-character name, then the tokenized program; an
//! editor/assembler source tape has `0xD3` and a six-character name. A
//! Level I tape has a big-endian start and end address, the data and a
//! checksum byte; it is read best effort, and only when the checksum is
//! the data's sum or its negation, since the documents differ.

use crate::error::{Error, Result};

/// The tape speed, from the leader and sync byte.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Speed {
    /// The Model I and the Model III low speed: zero leader, `0xA5` sync.
    Low,
    /// The Model III and 4 high speed: `0x55` leader, `0x7F` sync.
    High,
}

impl Speed {
    /// A short name: `500` (or 250 for Level I) and `1500` baud.
    pub fn name(self) -> &'static str {
        match self {
            Speed::Low => "500 baud",
            Speed::High => "1500 baud",
        }
    }
}

/// What follows the sync byte.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Content {
    /// A machine-language SYSTEM tape.
    System,
    /// A tokenized Level II BASIC program.
    Basic,
    /// An editor/assembler source file.
    Source,
    /// A Level I tape (BASIC or machine code; best effort).
    LevelOne,
    /// Anything else, such as a data file written with `PRINT #-1`.
    Data,
}

impl Content {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Content::System => "system",
            Content::Basic => "basic",
            Content::Source => "source",
            Content::LevelOne => "level1",
            Content::Data => "data",
        }
    }
}

/// One SYSTEM block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Block {
    /// The load address.
    pub address: u16,
    /// The data bytes.
    pub data: Vec<u8>,
    /// The checksum on tape.
    pub checksum: u8,
    /// Whether the checksum matches the address and data.
    pub checksum_ok: bool,
}

/// A Level I program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LevelOne {
    /// The start address.
    pub start: u16,
    /// The end address as stored.
    pub end: u16,
    /// The data bytes.
    pub data: Vec<u8>,
    /// Whether the data and the checksum byte sum to zero.
    pub checksum_ok: bool,
}

/// A parsed cassette image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Cas {
    /// The tape speed.
    pub speed: Speed,
    /// The bit offset of the first bit after the sync byte.
    pub data_bit: usize,
    /// The bits of the leader before the sync byte.
    pub leader_bits: usize,
    /// What the tape holds.
    pub content: Content,
    /// The name in the header (SYSTEM, BASIC and source tapes).
    pub name: Option<String>,
    /// The SYSTEM blocks.
    pub blocks: Vec<Block>,
    /// The SYSTEM entry address.
    pub entry: Option<u16>,
    /// The Level I program.
    pub level_one: Option<LevelOne>,
    /// The bytes after the header of a BASIC, source or data tape.
    pub payload: Vec<u8>,
}

struct Bits<'a> {
    bytes: &'a [u8],
    at: usize,
    framed: bool,
}

impl Bits<'_> {
    fn bit(&mut self) -> Option<u8> {
        let b = self.bytes.get(self.at / 8)?;
        let v = (b >> (7 - self.at % 8)) & 1;
        self.at += 1;
        Some(v)
    }

    fn byte(&mut self) -> Option<u8> {
        if self.framed {
            self.bit()?;
        }
        let mut v = 0u8;
        for _ in 0..8 {
            v = (v << 1) | self.bit()?;
        }
        Some(v)
    }

    fn need(&mut self, what: &'static str) -> Result<u8> {
        self.byte().ok_or(Error::Truncated(what))
    }
}

fn bit(bytes: &[u8], at: usize) -> u8 {
    (bytes[at / 8] >> (7 - at % 8)) & 1
}

fn find_sync(bytes: &[u8], leader: u8, sync: u8, min_leader: usize) -> Option<(usize, usize)> {
    let total = bytes.len() * 8;
    for shift in 0..8 {
        let mut at = shift;
        let mut run = 0;
        while at + 8 <= total {
            let mut v = 0u8;
            for i in 0..8 {
                v = (v << 1) | bit(bytes, at + i);
            }
            if v == leader {
                run += 8;
                at += 8;
                continue;
            }
            if v == sync && run >= min_leader {
                return Some((at + 8, run));
            }
            break;
        }
    }
    None
}

fn text(bytes: &[u8]) -> String {
    bytes
        .iter()
        .map(|&b| {
            if (0x20..0x7F).contains(&b) {
                b as char
            } else {
                '?'
            }
        })
        .collect::<String>()
        .trim_end()
        .to_string()
}

/// The tape speed of a file whose leader and sync byte are found, and the
/// bit after the sync byte.
pub fn detect(bytes: &[u8]) -> Option<(Speed, usize, usize)> {
    if let Some((at, run)) = find_sync(bytes, 0x55, 0x7F, 16) {
        return Some((Speed::High, at, run));
    }
    find_sync(bytes, 0x00, 0xA5, 0).map(|(at, run)| (Speed::Low, at, run))
}

impl Cas {
    /// Parse a cassette image.
    ///
    /// # Errors
    ///
    /// The file is empty, has no leader and sync byte at any bit offset, or
    /// a SYSTEM block or Level I program runs past the end.
    pub fn parse(bytes: &[u8]) -> Result<Cas> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let Some((speed, data_bit, leader_bits)) = detect(bytes) else {
            return Err(Error::Unsupported(
                "no cassette leader and sync byte (0x00..0xA5 or 0x55..0x7F) at any bit offset"
                    .into(),
            ));
        };
        let mut r = Bits {
            bytes,
            at: data_bit,
            framed: speed == Speed::High,
        };
        let mut cas = Cas {
            speed,
            data_bit,
            leader_bits,
            content: Content::Data,
            name: None,
            blocks: Vec::new(),
            entry: None,
            level_one: None,
            payload: Vec::new(),
        };
        let start = r.at;
        let first = r.need("cassette header")?;
        match first {
            0x55 => {
                cas.content = Content::System;
                let name: Vec<u8> = (0..6)
                    .map(|_| r.need("SYSTEM name"))
                    .collect::<Result<_>>()?;
                cas.name = Some(text(&name));
                cas.read_system(&mut r)?;
            }
            0xD3 => {
                let save = r.at;
                let two = [r.byte(), r.byte()];
                if two == [Some(0xD3), Some(0xD3)] {
                    cas.content = Content::Basic;
                    let n = r.need("BASIC name")?;
                    cas.name = Some(text(&[n]));
                } else {
                    r.at = save;
                    cas.content = Content::Source;
                    let name: Vec<u8> = (0..6)
                        .map(|_| r.need("source name"))
                        .collect::<Result<_>>()?;
                    cas.name = Some(text(&name));
                }
                cas.payload = std::iter::from_fn(|| r.byte()).collect();
            }
            _ => {
                r.at = start;
                if speed == Speed::Low
                    && let Some(l) = level_one(&mut r)
                {
                    cas.content = Content::LevelOne;
                    cas.level_one = Some(l);
                } else {
                    r.at = start;
                    cas.payload = std::iter::from_fn(|| r.byte()).collect();
                }
            }
        }
        Ok(cas)
    }

    fn read_system(&mut self, r: &mut Bits<'_>) -> Result<()> {
        loop {
            match r.need("SYSTEM block")? {
                0x3C => {
                    let count = match r.need("SYSTEM block count")? {
                        0 => 256,
                        n => usize::from(n),
                    };
                    let lo = r.need("SYSTEM block address")?;
                    let hi = r.need("SYSTEM block address")?;
                    let data: Vec<u8> = (0..count)
                        .map(|_| r.need("SYSTEM block data"))
                        .collect::<Result<_>>()?;
                    let checksum = r.need("SYSTEM block checksum")?;
                    let sum = data
                        .iter()
                        .fold(lo.wrapping_add(hi), |a, &b| a.wrapping_add(b));
                    self.blocks.push(Block {
                        address: u16::from_le_bytes([lo, hi]),
                        data,
                        checksum,
                        checksum_ok: sum == checksum,
                    });
                }
                0x78 => {
                    let lo = r.need("SYSTEM entry address")?;
                    let hi = r.need("SYSTEM entry address")?;
                    self.entry = Some(u16::from_le_bytes([lo, hi]));
                    return Ok(());
                }
                other => {
                    return Err(Error::Malformed(format!(
                        "SYSTEM tape: byte ${other:02X} where a block (0x3C) or the end (0x78) belongs"
                    )));
                }
            }
        }
    }

    /// Whether every SYSTEM block and the Level I program check out.
    pub fn checksums_ok(&self) -> bool {
        self.blocks.iter().all(|b| b.checksum_ok)
            && self.level_one.as_ref().is_none_or(|l| l.checksum_ok)
    }
}

fn level_one(r: &mut Bits<'_>) -> Option<LevelOne> {
    let a = [r.byte()?, r.byte()?, r.byte()?, r.byte()?];
    let start = u16::from_be_bytes([a[0], a[1]]);
    let end = u16::from_be_bytes([a[2], a[3]]);
    if end < start {
        return None;
    }
    let rest: Vec<u8> = std::iter::from_fn(|| r.byte()).collect();
    for len in [usize::from(end - start) + 1, usize::from(end - start)] {
        if rest.len() > len {
            let data = &rest[..len];
            let sum = data.iter().fold(0u8, |s, &b| s.wrapping_add(b));
            if sum.wrapping_add(rest[len]) == 0 || sum == rest[len] {
                return Some(LevelOne {
                    start,
                    end,
                    data: data.to_vec(),
                    checksum_ok: true,
                });
            }
        }
    }
    None
}
