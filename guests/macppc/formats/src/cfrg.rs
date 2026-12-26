//! The `cfrg` 0 resource (code fragment resource, version 1), read from the
//! resource's own bytes: a 32-byte header, then one member entry per
//! fragment. Reading the resource fork that holds it is not this crate's
//! job.

use crate::be;
use crate::error::{Error, Result};
use crate::pef::Architecture;

/// The size of the resource header.
pub const HEADER_LEN: usize = 32;
/// The fixed part of a member entry, before the name's characters.
pub const MEMBER_FIXED_LEN: usize = 43;
/// `length` meaning the fragment runs to the end of the data fork.
pub const GOES_TO_EOF: u32 = 0;

/// What a fragment is for (`usage`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Usage {
    /// 0: an import library.
    ImportLibrary,
    /// 1: an application.
    Application,
    /// 2: a drop-in addition (plug-in).
    DropIn,
    /// 3: a stub library.
    StubLibrary,
    /// 4: a weak stub library.
    WeakStubLibrary,
    /// Any other value.
    Other(u8),
}

impl Usage {
    /// The usage of byte `v`.
    pub fn from_byte(v: u8) -> Usage {
        match v {
            0 => Usage::ImportLibrary,
            1 => Usage::Application,
            2 => Usage::DropIn,
            3 => Usage::StubLibrary,
            4 => Usage::WeakStubLibrary,
            v => Usage::Other(v),
        }
    }

    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Usage::ImportLibrary => "import",
            Usage::Application => "application",
            Usage::DropIn => "dropin",
            Usage::StubLibrary => "stub",
            Usage::WeakStubLibrary => "weakstub",
            Usage::Other(_) => "unknown",
        }
    }
}

/// Where a fragment's container is (`where`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Location {
    /// 0: in memory.
    Memory,
    /// 1: in the file's data fork, at `offset` for `length` bytes.
    DataFork,
    /// 2: in a resource: `offset` is its type and `length` its id.
    Resource,
    /// Any other value.
    Other(u8),
}

impl Location {
    /// The location of byte `v`.
    pub fn from_byte(v: u8) -> Location {
        match v {
            0 => Location::Memory,
            1 => Location::DataFork,
            2 => Location::Resource,
            v => Location::Other(v),
        }
    }

    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Location::Memory => "memory",
            Location::DataFork => "data-fork",
            Location::Resource => "resource",
            Location::Other(_) => "unknown",
        }
    }
}

/// One member entry.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Member {
    /// `architecture`.
    pub architecture: Architecture,
    /// `updateLevel`.
    pub update_level: u8,
    /// `currentVersion`.
    pub current_version: u32,
    /// `oldDefVersion`.
    pub old_def_version: u32,
    /// `uUsage1`: an application's stack size.
    pub app_stack_size: u32,
    /// `uUsage2`: an application's subfolder id (the libraries folder).
    pub app_subfolder_id: u16,
    /// `usage`.
    pub usage: Usage,
    /// `where`.
    pub location: Location,
    /// `offset`.
    pub offset: u32,
    /// `length` ([`GOES_TO_EOF`] for the rest of the fork).
    pub length: u32,
    /// `uWhere1`.
    pub where1: u32,
    /// `extensionCount`.
    pub extension_count: u16,
    /// `memberSize`: the entry's bytes, extensions included.
    pub member_size: u16,
    /// The fragment name (a Pascal string).
    pub name: String,
}

impl Member {
    /// The data fork bytes `offset..offset+length` (to the end for
    /// [`GOES_TO_EOF`]) of a data-fork member, or `None` for other
    /// locations.
    ///
    /// # Errors
    ///
    /// The range is outside `fork`.
    pub fn data<'a>(&self, fork: &'a [u8]) -> Result<Option<&'a [u8]>> {
        if self.location != Location::DataFork {
            return Ok(None);
        }
        let at = self.offset as usize;
        let len = if self.length == GOES_TO_EOF {
            fork.len()
                .checked_sub(at)
                .ok_or(Error::Truncated("cfrg data fork range"))?
        } else {
            self.length as usize
        };
        be::slice(fork, at, len, "cfrg data fork range").map(Some)
    }
}

/// A `cfrg` resource.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Cfrg {
    /// `version` (1).
    pub version: u16,
    /// The member entries.
    pub members: Vec<Member>,
}

impl Cfrg {
    /// Read the resource bytes `b`.
    ///
    /// # Errors
    ///
    /// The version is not 1, or an entry is cut short or smaller than its
    /// own name.
    pub fn parse(b: &[u8]) -> Result<Cfrg> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        be::slice(b, 0, HEADER_LEN, "cfrg header")?;
        let version = be::u16(b, 10, "cfrg version")?;
        if version != 1 {
            return Err(Error::Unsupported(format!("cfrg version {version}")));
        }
        let count = be::u16(b, 30, "cfrg memberCount")?;
        let mut at = HEADER_LEN;
        let mut members = Vec::with_capacity(usize::from(count));
        for i in 0..count {
            let m = be::slice(b, at, MEMBER_FIXED_LEN, "cfrg member")?;
            let name_len = usize::from(m[42]);
            let name = be::text(be::slice(b, at + 43, name_len, "cfrg member name")?);
            let member_size = be::u16(b, at + 40, "memberSize")?;
            if usize::from(member_size) < MEMBER_FIXED_LEN + name_len {
                return Err(Error::Malformed(format!(
                    "cfrg member {i}: memberSize {member_size} is smaller than its name"
                )));
            }
            be::slice(b, at, usize::from(member_size), "cfrg member")?;
            members.push(Member {
                architecture: Architecture::from_tag(be::tag(b, at, "cfrg architecture")?),
                update_level: m[7],
                current_version: be::u32(b, at + 8, "currentVersion")?,
                old_def_version: be::u32(b, at + 12, "oldDefVersion")?,
                app_stack_size: be::u32(b, at + 16, "uUsage1")?,
                app_subfolder_id: be::u16(b, at + 20, "uUsage2")?,
                usage: Usage::from_byte(m[22]),
                location: Location::from_byte(m[23]),
                offset: be::u32(b, at + 24, "offset")?,
                length: be::u32(b, at + 28, "length")?,
                where1: be::u32(b, at + 32, "uWhere1")?,
                extension_count: be::u16(b, at + 38, "extensionCount")?,
                member_size,
                name,
            });
            at += usize::from(member_size);
        }
        Ok(Cfrg { version, members })
    }
}
