//! The kinds of program variable on the Z80 family and the eZ80 model.

use crate::model::Family;

/// The address the 83 Plus and 84 Plus OS runs an assembly program at.
pub const Z80_RUN_ADDR: u32 = 0x9D95;
/// The address the 84 Plus CE OS runs an assembly program at.
pub const CE_RUN_ADDR: u32 = 0xD1_A881;

/// What a program variable holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ProgramKind {
    /// Tokenised TI-BASIC.
    Basic,
    /// Z80 machine code behind the `AsmPrgm` token.
    Z80Asm,
    /// `AsmPrgm` followed by hexadecimal digit text: machine code as text.
    Z80AsmHex,
    /// eZ80 machine code behind the `0xEF 0x7B` prefix.
    CeAsm,
}

impl ProgramKind {
    /// A short name for tool output.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            ProgramKind::Basic => "basic",
            ProgramKind::Z80Asm => "z80-asm",
            ProgramKind::Z80AsmHex => "z80-asm-hex",
            ProgramKind::CeAsm => "ce-asm",
        }
    }
}

/// A classified program variable.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Program {
    /// The kind.
    pub kind: ProgramKind,
    /// The address the OS runs the code at, for assembly kinds.
    pub load_addr: Option<u32>,
    /// The code bytes after the prefix (hex text decoded), for assembly kinds.
    pub code: Vec<u8>,
    /// The length word at the front of the variable data.
    pub declared_len: u16,
    /// Whether the length word matches the data.
    pub len_ok: bool,
}

fn hex_val(c: u8) -> Option<u8> {
    match c {
        b'0'..=b'9' => Some(c - b'0'),
        b'A'..=b'F' => Some(c - b'A' + 10),
        _ => None,
    }
}

fn decode_hex(text: &[u8]) -> Option<Vec<u8>> {
    if text.is_empty() || !text.len().is_multiple_of(2) {
        return None;
    }
    text.chunks(2)
        .map(|p| Some(hex_val(p[0])? << 4 | hex_val(p[1])?))
        .collect()
}

/// Classify the data of a program variable (the length word included).
/// `None` when the data is shorter than its length word.
#[must_use]
pub fn classify(family: Family, data: &[u8]) -> Option<Program> {
    if data.len() < 2 {
        return None;
    }
    let declared_len = u16::from_le_bytes([data[0], data[1]]);
    let body = &data[2..];
    let len_ok = usize::from(declared_len) == body.len();
    let (kind, load_addr, code) = match family {
        Family::Ez80 => ce(body),
        Family::Z80 => z80(body),
        Family::M68k => return None,
    };
    Some(Program {
        kind,
        load_addr,
        code,
        declared_len,
        len_ok,
    })
}

/// coverage: ticalc/formats prog.ce-asm
fn ce(body: &[u8]) -> (ProgramKind, Option<u32>, Vec<u8>) {
    if body.starts_with(&[0xEF, 0x7B]) {
        (ProgramKind::CeAsm, Some(CE_RUN_ADDR), body[2..].to_vec())
    } else {
        (ProgramKind::Basic, None, Vec::new())
    }
}

/// coverage: ticalc/formats prog.z80-asm prog.z80-asm-hex
fn z80(body: &[u8]) -> (ProgramKind, Option<u32>, Vec<u8>) {
    if !body.starts_with(&[0xBB, 0x6D]) {
        return basic();
    }
    let rest = &body[2..];
    match decode_hex(rest) {
        Some(code) => (ProgramKind::Z80AsmHex, Some(Z80_RUN_ADDR), code),
        None => (ProgramKind::Z80Asm, Some(Z80_RUN_ADDR), rest.to_vec()),
    }
}

/// coverage: ticalc/formats prog.basic
fn basic() -> (ProgramKind, Option<u32>, Vec<u8>) {
    (ProgramKind::Basic, None, Vec::new())
}
