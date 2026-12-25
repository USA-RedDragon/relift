//! What the discovery found, per unit of code.

use std::collections::BTreeMap;

use crate::input::UnitKind;

/// A discovered function.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Function {
    /// The entry address.
    pub entry: u32,
    /// Why it is one: `entry`, `pointer`, `call`, `address`, or the name
    /// of the vector or call that installs it (`install:vbl`).
    pub how: String,
    /// Instructions in it.
    pub instructions: u32,
    /// Bytes of those instructions.
    pub bytes: u32,
}

/// A transfer the walk could not resolve, or bytes that are no
/// instruction: the lifted program stops there with a report.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Open {
    /// The address of the instruction.
    pub pc: u32,
    /// `call`, `jump` or `invalid`.
    pub kind: &'static str,
    /// Where the target came from (`loaded`, `argument`, `returned`,
    /// `computed`, `unknown`), or why the bytes do not lift.
    pub why: String,
}

/// One system call number and every site that makes it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct OsCall {
    /// The trap number: 1 GEMDOS, 2 GEM, 13 BIOS, 14 XBIOS, 10 line-A.
    pub trap: u8,
    /// The function number, when the code pushes it as a constant.
    pub function: Option<u32>,
    /// The sites.
    pub sites: Vec<u32>,
}

/// A code address the program installs for the system to call.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Install {
    /// The instruction or call that installs it.
    pub site: u32,
    /// The slot written: a vector address, or `None` for a call that names
    /// the slot with a value that is not a constant.
    pub slot: Option<u32>,
    /// The handler.
    pub handler: u32,
    /// `store`, `setexc`, `xbtimer`, `mfpint`, `supexec`, `initmouse`.
    pub via: &'static str,
}

/// Something only a concrete run can settle.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Finding {
    /// The site.
    pub site: u32,
    /// What the code does there.
    pub what: String,
}

/// The discovery of one unit.
#[derive(Clone, Debug)]
pub struct UnitReport {
    /// The path or name.
    pub name: String,
    /// What it is.
    pub kind: UnitKind,
    /// The address of the first loaded byte.
    pub base: u32,
    /// The entry address.
    pub entry: u32,
    /// Text bytes.
    pub text_len: u32,
    /// The functions by entry.
    pub functions: Vec<Function>,
    /// Basic blocks: start and end, end exclusive.
    pub blocks: Vec<(u32, u32)>,
    /// Instruction addresses and lengths.
    pub instructions: BTreeMap<u32, u8>,
    /// Text bytes the instructions cover.
    pub covered: u32,
    /// Transfers left open, and unlifted bytes.
    pub open: Vec<Open>,
    /// System calls by number.
    pub os_calls: Vec<OsCall>,
    /// Code addresses installed as handlers.
    pub installs: Vec<Install>,
    /// Places that need a concrete run.
    pub findings: Vec<Finding>,
    /// Rounds of handler seeding.
    pub rounds: u32,
}

impl UnitReport {
    /// The fraction of the text the instructions cover.
    #[must_use]
    pub fn coverage(&self) -> f64 {
        if self.text_len == 0 {
            0.0
        } else {
            f64::from(self.covered) / f64::from(self.text_len)
        }
    }
}

/// The discovery of an input.
#[derive(Clone, Debug, Default)]
pub struct Report {
    /// One per program, boot sector and `AUTO` program.
    pub units: Vec<UnitReport>,
}
