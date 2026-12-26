//! OS-9/68K memory modules as stored in CD-RTOS files: a header, a body
//! and a three-byte CRC, back to back. All integers are big-endian.
//!
//! Header offsets: 0 sync `0x4AFC`, 2 system revision, 4 size, 8 owner, 12
//! name offset, 16 access, 18 type, 19 language, 20 attributes, 21
//! revision, 22 edition, 24 usage offset, 28 symbol offset, 46 header
//! parity (the one's complement of the exclusive-or of the 23 words before
//! it). From 48: execution offset and default trap entry for system, file
//! manager, driver, program and trap library modules; memory size for
//! driver, program and trap library; stack size, initialized data offset
//! and initialized references offset for program and trap library; the
//! trap library also has initialization and termination offsets at 72 and
//! 76. The last three bytes are the 24-bit CRC (polynomial `0x800063`,
//! initial value `0xFFFFFF`, over the module without the CRC, stored
//! complemented).

use crc::{Algorithm, Crc};

use crate::error::{Error, Result};

/// The module sync word.
pub const SYNC: u16 = 0x4AFC;
/// Bytes of the standard header, parity included.
pub const HEADER_LEN: usize = 48;
const PARITY_AT: usize = 46;

const ALGORITHM: Algorithm<u32> = Algorithm {
    width: 24,
    poly: 0x80_0063,
    init: 0xFF_FFFF,
    refin: false,
    refout: false,
    xorout: 0xFF_FFFF,
    check: 0x20_0FA5,
    residue: 0,
};

/// The OS-9 24-bit CRC of `data`, as stored (complemented) after a module.
#[must_use]
pub fn crc24(data: &[u8]) -> u32 {
    Crc::<u32>::new(&ALGORITHM).checksum(data)
}

/// The module type code.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ModuleType {
    /// 1: program.
    Program,
    /// 2: subroutine.
    Subroutine,
    /// 3: multi-module.
    Multi,
    /// 4: data.
    Data,
    /// 5: configuration status descriptor.
    Csd,
    /// 11: user trap library.
    TrapLib,
    /// 12: system module.
    System,
    /// 13: file manager.
    FileManager,
    /// 14: device driver.
    Driver,
    /// 15: device descriptor.
    Device,
    /// Any other code.
    Other(u8),
}

impl ModuleType {
    /// The type of a code.
    #[must_use]
    pub fn from_code(c: u8) -> Self {
        match c {
            1 => Self::Program,
            2 => Self::Subroutine,
            3 => Self::Multi,
            4 => Self::Data,
            5 => Self::Csd,
            11 => Self::TrapLib,
            12 => Self::System,
            13 => Self::FileManager,
            14 => Self::Driver,
            15 => Self::Device,
            c => Self::Other(c),
        }
    }

    /// The code.
    #[must_use]
    pub fn code(self) -> u8 {
        match self {
            Self::Program => 1,
            Self::Subroutine => 2,
            Self::Multi => 3,
            Self::Data => 4,
            Self::Csd => 5,
            Self::TrapLib => 11,
            Self::System => 12,
            Self::FileManager => 13,
            Self::Driver => 14,
            Self::Device => 15,
            Self::Other(c) => c,
        }
    }

    /// A short name for reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Self::Program => "program",
            Self::Subroutine => "subroutine",
            Self::Multi => "multi",
            Self::Data => "data",
            Self::Csd => "csd",
            Self::TrapLib => "traplib",
            Self::System => "system",
            Self::FileManager => "filemanager",
            Self::Driver => "driver",
            Self::Device => "device",
            Self::Other(_) => "other",
        }
    }

    fn header_len(self) -> usize {
        match self {
            Self::System | Self::FileManager => 56,
            Self::Driver => 60,
            Self::Program => 72,
            Self::TrapLib => 80,
            _ => HEADER_LEN,
        }
    }
}

/// One module of a file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Module<'a> {
    /// Offset of the module in the file.
    pub offset: usize,
    /// System revision.
    pub sys_rev: u16,
    /// Size in bytes, the CRC included.
    pub size: u32,
    /// Owner: group in the high half, user in the low half.
    pub owner: u32,
    /// Offset of the name from the module start.
    pub name_offset: u32,
    /// Access permissions.
    pub access: u16,
    /// The type.
    pub kind: ModuleType,
    /// Language code.
    pub lang: u8,
    /// Attribute bits: 0x80 re-entrant, 0x40 sticky, 0x20 system state.
    pub attr: u8,
    /// Revision level.
    pub rev: u8,
    /// Edition.
    pub edition: u16,
    /// Usage comments offset.
    pub usage: u32,
    /// Symbol table offset.
    pub symbol: u32,
    /// The stored header parity.
    pub parity: u16,
    /// Whether the header parity matches.
    pub parity_ok: bool,
    /// The stored CRC.
    pub crc: u32,
    /// Whether the CRC matches.
    pub crc_ok: bool,
    /// The name; empty when its offset leaves the module.
    pub name: String,
    /// Execution offset, where the type has one.
    pub exec: Option<u32>,
    /// Default user trap entry, where the type has one.
    pub excpt: Option<u32>,
    /// Memory size, where the type has one.
    pub mem: Option<u32>,
    /// Stack size, where the type has one.
    pub stack: Option<u32>,
    /// Initialized data offset, where the type has one.
    pub idata: Option<u32>,
    /// Initialized references offset, where the type has one.
    pub irefs: Option<u32>,
    /// Trap initialization offset, trap libraries only.
    pub init: Option<u32>,
    /// Trap termination offset, trap libraries only.
    pub term: Option<u32>,
    /// All bytes of the module.
    pub bytes: &'a [u8],
}

fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

/// The header parity of the first 46 bytes of `header`.
#[must_use]
pub fn header_parity(header: &[u8]) -> u16 {
    !header[..PARITY_AT]
        .as_chunks::<2>()
        .0
        .iter()
        .fold(0u16, |a, w| a ^ u16::from_be_bytes(*w))
}

impl<'a> Module<'a> {
    /// Parse the module at the start of `bytes`, which sits at `offset` in
    /// its file. The parity and CRC checks are reported, not enforced.
    ///
    /// # Errors
    ///
    /// No sync word, or a size or field that leaves the bytes.
    pub fn parse(bytes: &'a [u8], offset: usize) -> Result<Self> {
        if bytes.len() < 2 {
            return Err(Error::TooShort(bytes.len()));
        }
        let sync = be16(bytes, 0);
        if sync != SYNC {
            return Err(Error::NotAModule(sync));
        }
        if bytes.len() < HEADER_LEN + 3 {
            return Err(Error::BadModule(offset, "shorter than a header and CRC"));
        }
        let size = be32(bytes, 4);
        let total = size as usize;
        if total < HEADER_LEN + 3 || total > bytes.len() {
            return Err(Error::BadModule(offset, "size outside the file"));
        }
        let b = &bytes[..total];
        let kind = ModuleType::from_code(b[18]);
        if total < kind.header_len() + 3 {
            return Err(Error::BadModule(offset, "header longer than the module"));
        }
        let name_offset = be32(b, 12);
        let name = b
            .get(name_offset as usize..total - 3)
            .map(|s| {
                let mut out = Vec::new();
                for &c in s {
                    if c == 0 {
                        break;
                    }
                    out.push(c & 0x7F);
                    if c & 0x80 != 0 {
                        break;
                    }
                }
                String::from_utf8_lossy(&out).into_owned()
            })
            .unwrap_or_default();
        let parity = be16(b, PARITY_AT);
        let crc = u32::from_be_bytes([0, b[total - 3], b[total - 2], b[total - 1]]);
        let hl = kind.header_len();
        let at = |off: usize| (off + 4 <= hl).then(|| be32(b, off));
        let has_exec = matches!(
            kind,
            ModuleType::System
                | ModuleType::FileManager
                | ModuleType::Driver
                | ModuleType::Program
                | ModuleType::TrapLib
        );
        let prog = matches!(kind, ModuleType::Program | ModuleType::TrapLib);
        Ok(Self {
            offset,
            sys_rev: be16(b, 2),
            size,
            owner: be32(b, 8),
            name_offset,
            access: be16(b, 16),
            kind,
            lang: b[19],
            attr: b[20],
            rev: b[21],
            edition: be16(b, 22),
            usage: be32(b, 24),
            symbol: be32(b, 28),
            parity,
            parity_ok: parity == header_parity(b),
            crc,
            crc_ok: crc == crc24(&b[..total - 3]),
            name,
            exec: at(48).filter(|_| has_exec),
            excpt: at(52).filter(|_| has_exec),
            mem: at(56).filter(|_| matches!(kind, ModuleType::Driver) || prog),
            stack: at(60).filter(|_| prog),
            idata: at(64).filter(|_| prog),
            irefs: at(68).filter(|_| prog),
            init: at(72).filter(|_| kind == ModuleType::TrapLib),
            term: at(76).filter(|_| kind == ModuleType::TrapLib),
            bytes: b,
        })
    }

    /// Whether both checks pass.
    #[must_use]
    pub fn is_valid(&self) -> bool {
        self.parity_ok && self.crc_ok
    }
}

/// The modules of a file, back to back.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Modules<'a> {
    /// The modules in file order.
    pub modules: Vec<Module<'a>>,
    /// Bytes after the last module.
    pub trailer: &'a [u8],
}

impl<'a> Modules<'a> {
    /// Split `bytes` into modules. The first must start at byte 0; after a
    /// module, anything that is not a sync word is the trailer.
    ///
    /// # Errors
    ///
    /// The file does not start with a module, or a module is malformed.
    pub fn parse(bytes: &'a [u8]) -> Result<Self> {
        let mut modules = Vec::new();
        let mut at = 0;
        while at < bytes.len() {
            if !modules.is_empty() && !bytes[at..].starts_with(&SYNC.to_be_bytes()) {
                break;
            }
            let m = Module::parse(&bytes[at..], at)?;
            at += m.size as usize;
            modules.push(m);
        }
        Ok(Self {
            modules,
            trailer: &bytes[at..],
        })
    }
}
