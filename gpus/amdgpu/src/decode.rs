//! The table-driven decoder.
//!
//! An instruction is the encoding whose fixed bits match, that lists the
//! opcode in its `OP` field, and whose condition holds (a literal dword
//! when a source field is 255, the SDWA, DPP and NSA forms). An encoding
//! with a condition wins over one without; among equals, the one with more
//! fixed bits wins.

use crate::Isa;
use crate::table::{Encoding, Op, extract};

/// The longest instruction, in dwords (MIMG with three NSA dwords).
pub const MAX_WORDS: usize = 5;

/// A decoded instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Inst {
    pub isa: Isa,
    /// Index into the table's ops.
    pub index: u16,
    /// The instruction's dwords; those past [`Inst::words`] are zero.
    pub raw: [u32; MAX_WORDS],
}

impl Inst {
    pub fn op(&self) -> &'static Op {
        &self.isa.table().ops[usize::from(self.index)]
    }

    pub fn encoding(&self) -> &'static Encoding {
        &self.isa.table().encodings[usize::from(self.op().encoding)]
    }

    /// The instruction's name in capitals (`V_ADD_F32`).
    pub fn name(&self) -> &'static str {
        self.op().name
    }

    /// Length in dwords.
    pub fn words(&self) -> usize {
        (self.encoding().bits / 32) as usize
    }

    /// The dwords of the instruction.
    pub fn bytes_le(&self) -> Vec<u8> {
        self.raw[..self.words()]
            .iter()
            .flat_map(|w| w.to_le_bytes())
            .collect()
    }

    /// A field's value, if the encoding has the field.
    pub fn field(&self, name: &str) -> Option<u32> {
        let f = self.encoding().fields.iter().find(|f| f.name == name)?;
        Some(extract(&self.raw, f.spans))
    }
}

/// Why words did not decode.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// No encoding of the generation matches the first dword.
    Unknown(u32),
    UnknownMimg {
        opcode: u32,
        fields: String,
    },
    /// The encoding needs more dwords than were given.
    Truncated {
        needed: usize,
        have: usize,
    },
}

impl std::fmt::Display for Error {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            Error::Unknown(w) => write!(f, "no instruction matches {w:#010x}"),
            Error::UnknownMimg { opcode, fields } => {
                write!(f, "unknown MIMG opcode {opcode}:{fields}")
            }
            Error::Truncated { needed, have } => {
                write!(f, "instruction needs {needed} dwords, {have} given")
            }
        }
    }
}

impl std::error::Error for Error {}

/// Decoding for one generation.
pub trait Decode {
    /// The instruction at the start of `words`.
    fn decode(&self, words: &[u32]) -> Result<Inst, Error>;

    /// Every instruction of `words`, in order, stopping at the first error.
    fn decode_all(&self, words: &[u32]) -> Result<Vec<Inst>, Error> {
        let mut out = Vec::new();
        let mut at = 0;
        while at < words.len() {
            let inst = self.decode(&words[at..])?;
            at += inst.words();
            out.push(inst);
        }
        Ok(out)
    }
}

impl Decode for Isa {
    fn decode(&self, words: &[u32]) -> Result<Inst, Error> {
        let table = self.table();
        let mut raw = [0u32; MAX_WORDS];
        let n = words.len().min(MAX_WORDS);
        raw[..n].copy_from_slice(&words[..n]);
        let low = u64::from(raw[0]) | u64::from(raw[1]) << 32;
        let mut best: Option<((bool, u32), u16, usize)> = None;
        for e in table.encodings {
            if low & e.mask != e.value {
                continue;
            }
            let opcode = e
                .fields
                .iter()
                .find(|f| f.name == "OP")
                .map_or(0, |f| extract(&raw, f.spans));
            let entry = e.ops.binary_search_by_key(&opcode, |&(o, _)| u32::from(o));
            if e.name == "ENC_MIMG"
                && (entry.is_err()
                    || (opcode == 160 && !crate::ps5::sample_160(&raw))
                    || (opcode == 165 && !crate::ps5::sample_165(&raw)))
            {
                if n < 2 {
                    return Err(Error::Truncated { needed: 2, have: n });
                }
                return Err(unknown_mimg(e, opcode, &raw));
            }
            let Ok(at) = entry else { continue };
            let index = e.ops[at].1;
            let op = &table.ops[usize::from(index)];
            if !holds(e, op, &raw) {
                continue;
            }
            let rank = (!op.when.is_empty(), e.mask.count_ones());
            if best.is_none_or(|(r, _, _)| rank > r) {
                best = Some((rank, index, (e.bits / 32) as usize));
            }
        }
        let Some((_, index, len)) = best else {
            return Err(Error::Unknown(raw[0]));
        };
        if words.len() < len {
            return Err(Error::Truncated {
                needed: len,
                have: words.len(),
            });
        }
        for w in raw.iter_mut().skip(len) {
            *w = 0;
        }
        Ok(Inst {
            isa: *self,
            index,
            raw,
        })
    }
}

fn holds(e: &Encoding, op: &Op, raw: &[u32]) -> bool {
    if op.when.is_empty() {
        return true;
    }
    op.when.iter().any(|alt| {
        alt.iter().all(|(name, values)| {
            e.fields
                .iter()
                .find(|f| f.name == *name)
                .is_some_and(|f| values.contains(&(extract(raw, f.spans) as u16)))
        })
    })
}
pub(crate) fn unknown_mimg(e: &Encoding, opcode: u32, raw: &[u32; MAX_WORDS]) -> Error {
    use std::fmt::Write;
    let mut fields = String::new();
    for field in e.fields {
        let name = match field.name {
            "ENCODING" | "OP" | "VDATA" | "SRSRC" | "SSAMP" => continue,
            name if name.starts_with("VADDR") => continue,
            "UNORM" => "UNRM",
            name => name,
        };
        write!(fields, " {name}={}", extract(raw, field.spans)).unwrap();
    }
    Error::UnknownMimg { opcode, fields }
}
