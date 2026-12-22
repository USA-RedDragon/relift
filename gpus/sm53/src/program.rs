//! An NVN Maxwell program as GLSLC writes it: a 0x30-byte code header
//! (the u32 0x12345678 first), the 0x50-byte shader program header (SPH)
//! of a graphics program, then the code in bundles.
//!
//! The code's extent is what control can reach from its first instruction:
//! branch, call and the SSY/PBK/PCNT targets, with a path ending at an
//! unconditional EXIT, BRA, BRK, CONT, SYNC, RET or KIL, as Ryujinx's
//! decoder (MIT) follows it. A target on a scheduling word (GLSLC emits
//! them) runs from the bundle's first instruction.

use crate::bundle::BUNDLE;
use crate::form::Op;
use relift_gpu_nv::program::Stage;

/// The first word of a code header.
pub const CODE_MAGIC: u32 = 0x1234_5678;
/// Bytes in the code header.
pub const CODE_HEADER_LEN: usize = 0x30;
/// A dedicated compute header places the first bundle at +0x100.
pub const COMPUTE_MAGIC: u32 = 0x1234_5679;
/// Bytes in a dedicated compute header.
pub const COMPUTE_HEADER_LEN: usize = 0x100;
/// Bytes in a Maxwell SPH.
pub const SPH_LEN: usize = 0x50;

/// A Maxwell shader program header (20 words).
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sph {
    pub words: [u32; 20],
}

impl Sph {
    /// The SPH at the start of `b`, when its first word has type 1
    /// (vertex, tessellation, geometry) or 2 (pixel), version 3 and a
    /// known stage (field positions from Ryujinx's ShaderHeader, MIT).
    pub fn parse(b: &[u8]) -> Option<Sph> {
        let mut words = [0u32; 20];
        for (i, w) in words.iter_mut().enumerate() {
            *w = u32::from_le_bytes(b.get(4 * i..4 * i + 4)?.try_into().ok()?);
        }
        let s = Sph { words };
        let kind = s.words[0] & 0x1f;
        let version = (s.words[0] >> 5) & 0x1f;
        if !(kind == 1 || kind == 2) || version != 3 {
            return None;
        }
        s.stage()?;
        Some(s)
    }

    /// The stage of bits 10 to 13 of word 0.
    pub fn stage(&self) -> Option<Stage> {
        Some(match (self.words[0] >> 10) & 0xf {
            1 => Stage::Vertex,
            2 => Stage::TessControl,
            3 => Stage::TessEval,
            4 => Stage::Geometry,
            5 => Stage::Fragment,
            _ => return None,
        })
    }
}

/// Why bytes are not a program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ParseError {
    /// The bytes do not start with a code header.
    NoHeader,
    /// No pattern matches the reachable word at this code offset.
    Unknown { at: u64, word: u64 },
    /// Control reaches this code offset, outside the bytes.
    OutOfBounds { at: u64 },
    /// The branch at `at` targets a negative or unaligned offset.
    BadTarget { at: u64, target: i64 },
}

impl std::fmt::Display for ParseError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ParseError::NoHeader => f.write_str("no NVN code header"),
            ParseError::Unknown { at, word } => {
                write!(f, "unknown instruction {word:#018x} at {at:#x}")
            }
            ParseError::OutOfBounds { at } => write!(f, "control reaches {at:#x}, past the bytes"),
            ParseError::BadTarget { at, target } => {
                write!(f, "the branch at {at:#x} targets {target:#x}")
            }
        }
    }
}

impl std::error::Error for ParseError {}

/// One program: its SPH (none for compute) and its code bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Program {
    pub sph: Option<Sph>,
    /// The code, from its first bundle through the last one control reaches.
    pub code: Vec<u8>,
    /// Control leaves through an indirect or absolute jump (BRX, JMP, JMX,
    /// JCAL) whose targets the walk does not know, so
    /// the extent may be short.
    pub indirect: bool,
}

impl Program {
    /// The program at the start of `b` (its code header).
    ///
    /// # Errors
    ///
    /// See [`ParseError`].
    pub fn parse(b: &[u8]) -> Result<Program, ParseError> {
        let magic = b
            .get(..4)
            .map(|m| u32::from_le_bytes([m[0], m[1], m[2], m[3]]));
        let (rest, sph) = match magic {
            Some(CODE_MAGIC) if b.len() >= CODE_HEADER_LEN => {
                let rest = &b[CODE_HEADER_LEN..];
                (rest, Sph::parse(rest))
            }
            Some(COMPUTE_MAGIC) if b.len() >= COMPUTE_HEADER_LEN => {
                (&b[COMPUTE_HEADER_LEN..], None)
            }
            _ => return Err(ParseError::NoHeader),
        };
        let code = if sph.is_some() {
            rest.get(SPH_LEN..).unwrap_or(&[])
        } else {
            rest
        };
        let (end, indirect) = extent(code)?;
        Ok(Program {
            sph,
            code: code[..end].to_vec(),
            indirect,
        })
    }

    /// The stage: from the SPH, compute without one.
    pub fn stage(&self) -> Stage {
        self.sph
            .as_ref()
            .and_then(Sph::stage)
            .unwrap_or(Stage::Compute)
    }
}

/// The signed 24-bit branch offset of `w` (bits 20 to 43), added to the
/// offset after the instruction.
fn target(at: u64, w: u64) -> i64 {
    let imm = (((w >> 20) & 0xff_ffff) as i64) << 40 >> 40;
    at as i64 + 8 + imm
}

/// Whether `w` always takes its branch: predicate PT not negated, and for
/// BRA and EXIT the condition code test T.
fn always(op: Op, w: u64) -> bool {
    let pt = (w >> 16) & 0xf == 7;
    let cc = !matches!(op, Op::Bra | Op::Exit | Op::Ret | Op::Longjmp) || w & 0x1f == 0xf;
    pt && cc
}

/// One past the last code byte control reaches, rounded up to a bundle, and
/// whether an indirect jump leaves the walk.
fn extent(code: &[u8]) -> Result<(usize, bool), ParseError> {
    let bundles = code.as_chunks::<BUNDLE>().0;
    let word_at = |at: u64| -> Result<u64, ParseError> {
        let pos = usize::try_from(at).map_err(|_| ParseError::OutOfBounds { at })?;
        let bundle = bundles
            .get(pos / BUNDLE)
            .ok_or(ParseError::OutOfBounds { at })?;
        Ok(u64::from_le_bytes(
            bundle.as_chunks::<8>().0[pos % BUNDLE / 8],
        ))
    };
    let mut seen = std::collections::HashSet::new();
    let mut todo = vec![8u64];
    let mut end = 0u64;
    let mut indirect = false;
    while let Some(mut at) = todo.pop() {
        loop {
            if !seen.insert(at) {
                break;
            }
            let w = word_at(at)?;
            let inst = crate::Inst::decode(w, at).ok_or(ParseError::Unknown { at, word: w })?;
            end = end.max(at + 8);
            let next = if (at + 8).is_multiple_of(BUNDLE as u64) {
                at + 16
            } else {
                at + 8
            };
            match inst.op() {
                Op::Bra if inst.guard() == Some((7, true)) => {}
                Op::Bra | Op::Ssy | Op::Pbk | Op::Pcnt | Op::Cal | Op::Pret | Op::Plongjmp => {
                    let t = target(at, w);
                    if t < 0 || t & 7 != 0 {
                        return Err(ParseError::BadTarget { at, target: t });
                    }
                    let t = t as u64;
                    todo.push(if crate::bundle::is_sched(t) { t + 8 } else { t });
                    if inst.op() == Op::Bra && always(inst.op(), w) {
                        break;
                    }
                }
                Op::Bpt if inst.get("Bpt") != Some(5) => break,
                Op::Ide | Op::Rtt | Op::Stp => break,
                Op::Idp if inst.guard() == Some((7, false)) => break,
                Op::Exit | Op::Brk | Op::Cont | Op::Sync | Op::Ret | Op::Kil | Op::Longjmp => {
                    if always(inst.op(), w) {
                        break;
                    }
                }
                Op::Brx | Op::Jmp | Op::Jmx => {
                    indirect = true;
                    if always(inst.op(), w) {
                        break;
                    }
                }
                Op::Jcal => indirect = true,
                _ => {}
            }
            at = next;
        }
    }
    let end = (end as usize).div_ceil(BUNDLE) * BUNDLE;
    Ok((end, indirect))
}
