//! Small structures of the application: boot blocks, `vers`, `SIZE` and the
//! Finder info of a file.

use crate::error::{Error, Result};
use crate::util::{be16, be32, fixed_pstring, pstring, tag};

/// The signature of boot blocks, `LK`.
pub const BOOT_SIGNATURE: u16 = 0x4C4B;

/// The boot blocks: the first two sectors of a bootable volume.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BootBlocks {
    /// The branch instruction at the entry (`bbEntry`).
    pub entry: u32,
    /// The version word (`bbVersion`).
    pub version: u16,
    /// The page flags (`bbPageFlags`).
    pub page_flags: u16,
    /// The system file name (`bbSysName`).
    pub system_name: String,
    /// The shell, normally the Finder (`bbShellName`).
    pub shell_name: String,
    /// The first debugger name (`bbDbg1Name`).
    pub debugger_name: String,
    /// The startup screen name (`bbScreenName`).
    pub screen_name: String,
    /// The startup program name (`bbHelloName`).
    pub hello_name: String,
    /// The clipboard file name (`bbScrapName`).
    pub scrap_name: String,
    /// The number of file control blocks (`bbCntFCBs`).
    pub fcb_count: u16,
    /// The number of event queue elements (`bbCntEvts`).
    pub event_count: u16,
}

impl BootBlocks {
    /// Parse the first 1024 bytes of a volume, if they carry the `LK` signature.
    ///
    /// # Errors
    ///
    /// The bytes are short or the signature is absent.
    pub fn parse(b: &[u8]) -> Result<Self> {
        if b.len() < 138 {
            return Err(Error::Truncated("boot blocks"));
        }
        if be16(b, 0, "boot blocks")? != BOOT_SIGNATURE {
            return Err(Error::Malformed("no LK boot block signature".into()));
        }
        Ok(BootBlocks {
            entry: be32(b, 2, "boot blocks")?,
            version: be16(b, 6, "boot blocks")?,
            page_flags: be16(b, 8, "boot blocks")?,
            system_name: fixed_pstring(b, 10, 16, "boot blocks")?,
            shell_name: fixed_pstring(b, 26, 16, "boot blocks")?,
            debugger_name: fixed_pstring(b, 42, 16, "boot blocks")?,
            screen_name: fixed_pstring(b, 74, 16, "boot blocks")?,
            hello_name: fixed_pstring(b, 90, 16, "boot blocks")?,
            scrap_name: fixed_pstring(b, 106, 16, "boot blocks")?,
            fcb_count: be16(b, 122, "boot blocks")?,
            event_count: be16(b, 124, "boot blocks")?,
        })
    }
}

/// The release stage of a `vers` resource.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Stage {
    /// `0x20`.
    Development,
    /// `0x40`.
    Alpha,
    /// `0x60`.
    Beta,
    /// `0x80`.
    Release,
    /// Any other byte.
    Other(u8),
}

/// A `vers` resource.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Vers {
    /// The major version, binary-coded decimal.
    pub major: u8,
    /// The minor version.
    pub minor: u8,
    /// The bug-fix version.
    pub bugfix: u8,
    /// The release stage.
    pub stage: Stage,
    /// The pre-release number.
    pub pre_release: u8,
    /// The region code.
    pub region: u16,
    /// The short version string.
    pub short: String,
    /// The long version string.
    pub long: String,
}

fn bcd(n: u8) -> u8 {
    (n >> 4) * 10 + (n & 15)
}

impl Vers {
    /// Parse the data of a `vers` resource.
    ///
    /// # Errors
    ///
    /// The data is shorter than its fields.
    pub fn parse(d: &[u8]) -> Result<Self> {
        if d.len() < 8 {
            return Err(Error::Truncated("vers"));
        }
        let stage = match d[2] {
            0x20 => Stage::Development,
            0x40 => Stage::Alpha,
            0x60 => Stage::Beta,
            0x80 => Stage::Release,
            o => Stage::Other(o),
        };
        let (short, next) = pstring(d, 6, "vers")?;
        let (long, _) = pstring(d, next, "vers")?;
        Ok(Vers {
            major: bcd(d[0]),
            minor: d[1] >> 4,
            bugfix: d[1] & 15,
            stage,
            pre_release: bcd(d[3]),
            region: be16(d, 4, "vers")?,
            short,
            long,
        })
    }
}

/// A `SIZE` resource: the Process Manager's flags and partition sizes.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Size {
    /// The flag word.
    pub flags: u16,
    /// The preferred partition size in bytes.
    pub preferred: u32,
    /// The minimum partition size in bytes.
    pub minimum: u32,
}

/// The named bits of the `SIZE` flag word, from bit 15 down.
pub const SIZE_FLAGS: [(u16, &str); 16] = [
    (0x8000, "saveScreen"),
    (0x4000, "acceptSuspendResumeEvents"),
    (0x2000, "disableOption"),
    (0x1000, "canBackground"),
    (0x0800, "activateOnFGSwitch"),
    (0x0400, "onlyBackground"),
    (0x0200, "getFrontClicks"),
    (0x0100, "acceptAppDiedEvents"),
    (0x0080, "is32BitCompatible"),
    (0x0040, "isHighLevelEventAware"),
    (0x0020, "localAndRemoteHLEvents"),
    (0x0010, "isStationeryAware"),
    (0x0008, "useTextEditServices"),
    (0x0004, "reserved2"),
    (0x0002, "reserved1"),
    (0x0001, "reserved0"),
];

impl Size {
    /// Parse the data of a `SIZE` resource.
    ///
    /// # Errors
    ///
    /// The data is shorter than 10 bytes.
    pub fn parse(d: &[u8]) -> Result<Self> {
        Ok(Size {
            flags: be16(d, 0, "SIZE")?,
            preferred: be32(d, 2, "SIZE")?,
            minimum: be32(d, 6, "SIZE")?,
        })
    }

    /// The names of the set flag bits.
    pub fn flag_names(&self) -> Vec<&'static str> {
        SIZE_FLAGS
            .iter()
            .filter(|(m, _)| self.flags & m != 0)
            .map(|(_, n)| *n)
            .collect()
    }

    /// Whether the program declares itself 32-bit clean.
    pub fn is_32_bit_compatible(&self) -> bool {
        self.flags & 0x0080 != 0
    }
}

/// The Finder info of a file: type, creator and flags.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct FinderInfo {
    /// The file type.
    pub file_type: [u8; 4],
    /// The creator.
    pub creator: [u8; 4],
    /// The Finder flags.
    pub flags: u16,
}

impl FinderInfo {
    /// Read the first 10 bytes of a `FInfo`.
    ///
    /// # Errors
    ///
    /// The bytes are shorter than 10.
    pub fn parse(b: &[u8]) -> Result<Self> {
        Ok(FinderInfo {
            file_type: tag(b, 0, "FInfo")?,
            creator: tag(b, 4, "FInfo")?,
            flags: be16(b, 8, "FInfo")?,
        })
    }
}
