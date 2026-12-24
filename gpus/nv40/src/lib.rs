//! The RSX's NV40-family shader microcode: vertex programs ([`vp`]) and
//! fragment programs ([`fp`]), each decoded from its 128-bit instructions,
//! listed, and translated to SPIR-V ([`translate`]); [`cgbin`] reads the
//! RSXS container (`.vpo`, `.fpo`) that PSL1GHT's rsx-cgc writes.

pub mod cgbin;
pub mod fp;
pub mod translate;
pub mod vp;

pub use translate::{Options, translate_fp, translate_vp};

/// Why a program could not be decoded or translated.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// The bytes are not a valid program or container.
    Invalid(String),
    /// The program uses an instruction the translator does not lower yet:
    /// translation stops here and emits nothing, so a caller must report
    /// it as a stop, never run the program without it.
    Unsupported {
        /// `"vp"` or `"fp"`.
        unit: &'static str,
        /// Index of the instruction.
        pc: usize,
        /// Its mnemonic.
        op: &'static str,
    },
}

impl Error {
    pub(crate) fn invalid(s: impl Into<String>) -> Error {
        Error::Invalid(s.into())
    }
}

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            Error::Invalid(s) => f.write_str(s),
            Error::Unsupported { unit, pc, op } => {
                write!(f, "{unit} instruction {pc}: {op} is not translated yet")
            }
        }
    }
}

impl std::error::Error for Error {}

/// A decoded program of either unit.
#[derive(Clone, Debug)]
pub enum Program {
    Vertex(vp::Program),
    Fragment(fp::Program),
}

/// Decodes a program held in an RSXS container.
pub fn decode(bytes: &[u8]) -> Result<Program, Error> {
    let c = cgbin::parse(bytes)?;
    match c.profile {
        cgbin::Profile::Vertex => Ok(Program::Vertex(vp::decode(c.ucode)?)),
        cgbin::Profile::Fragment => Ok(Program::Fragment(fp::decode(c.ucode)?)),
    }
}

/// Translates a program decoded by [`decode`].
pub fn translate(p: &Program, o: &Options) -> Result<Vec<u32>, Error> {
    match p {
        Program::Vertex(v) => translate_vp(v, o),
        Program::Fragment(f) => translate_fp(f, o),
    }
}

/// The listing of a program decoded by [`decode`].
pub fn disasm(p: &Program) -> String {
    match p {
        Program::Vertex(v) => vp::disasm(v),
        Program::Fragment(f) => fp::disasm(f),
    }
}

/// The swizzle letters.
pub(crate) const XYZW: [char; 4] = ['x', 'y', 'z', 'w'];

/// Condition names, in encoding order.
pub const COND: [&str; 8] = ["FL", "LT", "EQ", "LE", "GT", "NE", "GE", "TR"];

/// `.xyzw`-style suffix of a swizzle, empty for the identity.
pub(crate) fn swz_text(s: [u8; 4]) -> String {
    if s == [0, 1, 2, 3] {
        return String::new();
    }
    let mut t = String::from(".");
    if s.iter().all(|&c| c == s[0]) {
        t.push(XYZW[s[0] as usize]);
    } else {
        t.extend(s.iter().map(|&c| XYZW[c as usize & 3]));
    }
    t
}

/// `.xz`-style suffix of a write mask (bit 0 = x), empty for all four.
pub(crate) fn mask_text(m: u8) -> String {
    if m == 15 {
        return String::new();
    }
    let mut t = String::from(".");
    for (i, c) in XYZW.iter().enumerate() {
        if m & (1 << i) != 0 {
            t.push(*c);
        }
    }
    t
}
