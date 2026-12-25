//! The UEF tape image: the magic `UEF File!` and a NUL, a minor and a major
//! version byte, then chunks of a 16-bit id, a 32-bit length and the data,
//! all little-endian. The file may be gzip-compressed as a whole.
//!
//! The tape's bytes are the data of the 0x0100 chunks (8N1 bytes) and of the
//! 0x0104 chunks with 8-bit packets; the carrier tones and gaps between them
//! only space the blocks out. The cassette filing system's blocks are read
//! from those bytes by [`crate::cfs`].

use std::io::Read;

use crate::cfs::{self, Block, TapeFile};
use crate::error::{Error, Result};

/// The 10 bytes every UEF file starts with.
pub const MAGIC: &[u8; 10] = b"UEF File!\0";
/// The largest file inflated from gzip, far above any real tape.
pub const MAX_INFLATED: u64 = 64 << 20;

/// The machine the 0x0005 chunk names.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Machine {
    /// BBC Model A.
    ModelA,
    /// Acorn Electron.
    Electron,
    /// BBC Model B.
    ModelB,
    /// BBC Master.
    Master,
    /// Acorn Atom.
    Atom,
    /// A value the format does not define.
    Other(u8),
}

impl Machine {
    fn from_nibble(n: u8) -> Machine {
        match n {
            0 => Machine::ModelA,
            1 => Machine::Electron,
            2 => Machine::ModelB,
            3 => Machine::Master,
            4 => Machine::Atom,
            v => Machine::Other(v),
        }
    }

    /// The machine's name.
    #[must_use]
    pub fn name(self) -> String {
        match self {
            Machine::ModelA => "bbc-a".into(),
            Machine::Electron => "electron".into(),
            Machine::ModelB => "bbc-b".into(),
            Machine::Master => "master".into(),
            Machine::Atom => "atom".into(),
            Machine::Other(v) => format!("unknown-{v}"),
        }
    }
}

/// One chunk, as stored.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Chunk {
    /// The chunk id.
    pub id: u16,
    /// The offset of its id in the (inflated) file.
    pub at: usize,
    /// Its data.
    pub data: Vec<u8>,
}

impl Chunk {
    /// The name of a chunk id the format defines, or `None`.
    #[must_use]
    pub fn name(id: u16) -> Option<&'static str> {
        Some(match id {
            0x0000 => "origin",
            0x0001 => "instructions",
            0x0003 => "inlay",
            0x0005 => "target machine",
            0x0006 => "bit multiplexing",
            0x0007 => "extra palette",
            0x0008 => "rom hint",
            0x0009 => "short title",
            0x000A => "visible area",
            0x0100 => "data, implicit 8N1",
            0x0101 => "data, multiplexed",
            0x0102 => "data, explicit bits",
            0x0104 => "data, defined format",
            0x0110 => "carrier tone",
            0x0111 => "carrier tone with dummy byte",
            0x0112 => "gap, integer",
            0x0113 => "base frequency",
            0x0114 => "security cycles",
            0x0115 => "phase change",
            0x0116 => "gap, floating point",
            0x0117 => "data encoding",
            0x0120 => "position marker",
            0x0130 => "tape set info",
            0x0131 => "start of tape side",
            _ => return None,
        })
    }
}

/// A read UEF file.
#[derive(Clone, Debug)]
pub struct Uef {
    /// Whether the file was gzip-compressed.
    pub gzip: bool,
    /// The format version, (major, minor).
    pub version: (u8, u8),
    /// The chunks in file order.
    pub chunks: Vec<Chunk>,
}

impl Uef {
    /// Read a UEF file, inflating it first when it starts with the gzip
    /// magic.
    ///
    /// # Errors
    ///
    /// The file is empty, does not inflate, has no UEF magic, or a chunk runs
    /// past its end.
    /// coverage: bbc/formats uef.header uef.gzip uef.chunks
    pub fn parse(bytes: &[u8]) -> Result<Uef> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        let gzip = bytes.starts_with(&[0x1F, 0x8B]);
        let owned;
        let raw = if gzip {
            let mut v = Vec::new();
            flate2::read::GzDecoder::new(bytes)
                .take(MAX_INFLATED + 1)
                .read_to_end(&mut v)
                .map_err(|e| Error::Gzip(e.to_string()))?;
            if v.len() as u64 > MAX_INFLATED {
                return Err(Error::Gzip(format!("inflates past {MAX_INFLATED} bytes")));
            }
            owned = v;
            owned.as_slice()
        } else {
            bytes
        };
        if raw.len() < 12 || &raw[..10] != MAGIC {
            return Err(Error::NotUef);
        }
        let mut chunks = Vec::new();
        let mut at = 12;
        while at < raw.len() {
            if raw.len() - at < 6 {
                return Err(Error::ChunkTruncated { at, len: 0 });
            }
            let id = u16::from_le_bytes([raw[at], raw[at + 1]]);
            let len = u32::from_le_bytes([raw[at + 2], raw[at + 3], raw[at + 4], raw[at + 5]]);
            let start = at + 6;
            let end = start
                .checked_add(len as usize)
                .filter(|&e| e <= raw.len())
                .ok_or(Error::ChunkTruncated { at, len })?;
            chunks.push(Chunk {
                id,
                at,
                data: raw[start..end].to_vec(),
            });
            at = end;
        }
        Ok(Uef {
            gzip,
            version: (raw[11], raw[10]),
            chunks,
        })
    }

    /// The machine the 0x0005 chunk names, if there is one.
    #[must_use]
    /// coverage: bbc/formats uef.machine
    pub fn machine(&self) -> Option<Machine> {
        self.chunks
            .iter()
            .find(|c| c.id == 0x0005 && !c.data.is_empty())
            .map(|c| Machine::from_nibble(c.data[0] & 0x0F))
    }

    /// The text of the 0x0009 short title, or of the 0x0000 origin.
    #[must_use]
    pub fn text(&self, id: u16) -> Option<String> {
        self.chunks.iter().find(|c| c.id == id).map(|c| {
            let end = c.data.iter().position(|&b| b == 0).unwrap_or(c.data.len());
            String::from_utf8_lossy(&c.data[..end]).into_owned()
        })
    }

    /// The tape's bytes: the 0x0100 data and the 0x0104 data with 8-bit
    /// packets, in order.
    #[must_use]
    /// coverage: bbc/formats uef.data.0100 uef.data.0104
    pub fn tape_bytes(&self) -> Vec<u8> {
        let mut out = Vec::new();
        for c in &self.chunks {
            match c.id {
                0x0100 => out.extend_from_slice(&c.data),
                0x0104 if c.data.len() >= 3 && c.data[0] == 8 => {
                    out.extend_from_slice(&c.data[3..]);
                }
                _ => {}
            }
        }
        out
    }

    /// Ids of chunks the reader keeps but does not interpret for files (the
    /// multiplexed and explicit-bit data), in order, without repeats.
    #[must_use]
    pub fn uninterpreted_data(&self) -> Vec<u16> {
        let mut out = Vec::new();
        for c in &self.chunks {
            let skip =
                matches!(c.id, 0x0101 | 0x0102) || (c.id == 0x0104 && c.data.first() != Some(&8));
            if skip && !out.contains(&c.id) {
                out.push(c.id);
            }
        }
        out
    }

    /// The cassette filing system blocks on the tape.
    ///
    /// # Errors
    ///
    /// A block is malformed.
    pub fn blocks(&self) -> Result<Vec<Block>> {
        cfs::blocks(&self.tape_bytes())
    }

    /// The cassette filing system files on the tape.
    ///
    /// # Errors
    ///
    /// A block is malformed.
    pub fn files(&self) -> Result<Vec<TapeFile>> {
        Ok(cfs::files(&self.blocks()?))
    }
}
