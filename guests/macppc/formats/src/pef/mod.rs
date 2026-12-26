//! The PEF container (Preferred Executable Format, Apple's "Mac OS Runtime
//! Architectures", 1997, chapter 8): the 40-byte container header, the
//! 28-byte section headers and the section name table, and the contents of
//! each section, unpacked and zero-extended as the Code Fragment Manager
//! instantiates it.

pub mod hash;
pub mod loader;
pub mod pidata;
pub mod reloc;

use crate::be;
use crate::error::{Error, Result};

pub use loader::Loader;

/// The size of the container header.
pub const HEADER_LEN: usize = 40;
/// The size of one section header.
pub const SECTION_HEADER_LEN: usize = 28;
/// `tag1`: `Joy!`.
pub const TAG1: [u8; 4] = *b"Joy!";
/// `tag2`: `peff`.
pub const TAG2: [u8; 4] = *b"peff";

/// Whether `b` starts with a PEF container's two tags.
pub fn is_pef(b: &[u8]) -> bool {
    b.len() >= 8 && b[..4] == TAG1 && b[4..8] == TAG2
}

/// The instruction set a container was built for.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Architecture {
    /// `pwpc`: PowerPC.
    PowerPc,
    /// `m68k`: CFM-68K.
    M68k,
    /// Any other code.
    Other([u8; 4]),
}

impl Architecture {
    /// The architecture of the four-character code `t`.
    pub fn from_tag(t: [u8; 4]) -> Architecture {
        match &t {
            b"pwpc" => Architecture::PowerPc,
            b"m68k" => Architecture::M68k,
            _ => Architecture::Other(t),
        }
    }

    /// The four-character code.
    pub fn tag(self) -> [u8; 4] {
        match self {
            Architecture::PowerPc => *b"pwpc",
            Architecture::M68k => *b"m68k",
            Architecture::Other(t) => t,
        }
    }
}

/// The container header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Header {
    /// `architecture`.
    pub architecture: Architecture,
    /// `formatVersion` (1).
    pub format_version: u32,
    /// `dateTimeStamp`: seconds since 1904-01-01.
    pub date_time_stamp: u32,
    /// `oldDefVersion`.
    pub old_def_version: u32,
    /// `oldImpVersion`.
    pub old_imp_version: u32,
    /// `currentVersion`.
    pub current_version: u32,
    /// `sectionCount`: every section.
    pub section_count: u16,
    /// `instSectionCount`: the sections instantiated in memory, which come first.
    pub inst_section_count: u16,
}

/// What a section holds (`sectionKind`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SectionKind {
    /// 0: read-only executable code.
    Code,
    /// 1: uncompressed read/write data, then zero-initialized data.
    UnpackedData,
    /// 2: read/write data built by a pattern program ([`pidata`]).
    PatternData,
    /// 3: read-only data.
    Constant,
    /// 4: the loader section ([`loader`]).
    Loader,
    /// 5: reserved for debugging.
    Debug,
    /// 6: data that may also be executed.
    ExecutableData,
    /// 7: reserved for exception records.
    Exception,
    /// 8: reserved for traceback records.
    Traceback,
    /// Any other value.
    Other(u8),
}

impl SectionKind {
    /// The kind of byte `v`.
    pub fn from_byte(v: u8) -> SectionKind {
        match v {
            0 => SectionKind::Code,
            1 => SectionKind::UnpackedData,
            2 => SectionKind::PatternData,
            3 => SectionKind::Constant,
            4 => SectionKind::Loader,
            5 => SectionKind::Debug,
            6 => SectionKind::ExecutableData,
            7 => SectionKind::Exception,
            8 => SectionKind::Traceback,
            v => SectionKind::Other(v),
        }
    }

    /// The spec's name.
    pub fn name(self) -> &'static str {
        match self {
            SectionKind::Code => "code",
            SectionKind::UnpackedData => "unpackedData",
            SectionKind::PatternData => "patternInitData",
            SectionKind::Constant => "constant",
            SectionKind::Loader => "loader",
            SectionKind::Debug => "debug",
            SectionKind::ExecutableData => "executableData",
            SectionKind::Exception => "exception",
            SectionKind::Traceback => "traceback",
            SectionKind::Other(_) => "unknown",
        }
    }

    /// Whether the Code Fragment Manager makes an instance of it in memory.
    pub fn instantiated(self) -> bool {
        matches!(
            self,
            SectionKind::Code
                | SectionKind::UnpackedData
                | SectionKind::PatternData
                | SectionKind::Constant
                | SectionKind::ExecutableData
        )
    }
}

/// How the instance of a section is shared (`shareKind`).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ShareKind {
    /// 1: one instance per process.
    Process,
    /// 4: one instance for every process.
    Global,
    /// 5: one instance, writable only in privileged mode.
    Protected,
    /// Any other value (0 in sections that are not instantiated).
    Other(u8),
}

impl ShareKind {
    /// The share kind of byte `v`.
    pub fn from_byte(v: u8) -> ShareKind {
        match v {
            1 => ShareKind::Process,
            4 => ShareKind::Global,
            5 => ShareKind::Protected,
            v => ShareKind::Other(v),
        }
    }

    /// The spec's name.
    pub fn name(self) -> &'static str {
        match self {
            ShareKind::Process => "processShare",
            ShareKind::Global => "globalShare",
            ShareKind::Protected => "protectedShare",
            ShareKind::Other(_) => "none",
        }
    }
}

/// One section header and its name.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Section {
    /// The name from the section name table, if `nameOffset` is not -1.
    pub name: Option<String>,
    /// `nameOffset`.
    pub name_offset: i32,
    /// `defaultAddress`: the linker's preferred address.
    pub default_address: u32,
    /// `totalSize`: the instance's size, zero-filled past `unpacked_size`.
    pub total_size: u32,
    /// `unpackedSize`: the explicitly initialized part.
    pub unpacked_size: u32,
    /// `packedSize`: the bytes in the container.
    pub packed_size: u32,
    /// `containerOffset`: where those bytes start.
    pub container_offset: u32,
    /// `sectionKind`.
    pub kind: SectionKind,
    /// `shareKind`.
    pub share: ShareKind,
    /// `alignment`: a power of two.
    pub alignment: u8,
}

/// A parsed PEF container. It borrows nothing: the methods that read
/// section contents take the same bytes again.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Container {
    /// The container header.
    pub header: Header,
    /// The sections in order; their index is the section number.
    pub sections: Vec<Section>,
}

impl Container {
    /// Read the header, section headers and names of the container at the
    /// start of `b`, checking that every section's bytes are inside `b`.
    ///
    /// # Errors
    ///
    /// The tags are wrong, the format version is not 1, or a header or
    /// section lies outside `b`.
    pub fn parse(b: &[u8]) -> Result<Container> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        if !is_pef(b) {
            return Err(Error::Unsupported(
                "not a PEF container (no Joy!peff)".into(),
            ));
        }
        be::slice(b, 0, HEADER_LEN, "PEF container header")?;
        let header = Header {
            architecture: Architecture::from_tag(be::tag(b, 8, "architecture")?),
            format_version: be::u32(b, 12, "formatVersion")?,
            date_time_stamp: be::u32(b, 16, "dateTimeStamp")?,
            old_def_version: be::u32(b, 20, "oldDefVersion")?,
            old_imp_version: be::u32(b, 24, "oldImpVersion")?,
            current_version: be::u32(b, 28, "currentVersion")?,
            section_count: be::u16(b, 32, "sectionCount")?,
            inst_section_count: be::u16(b, 34, "instSectionCount")?,
        };
        if header.format_version != 1 {
            return Err(Error::Unsupported(format!(
                "PEF format version {}",
                header.format_version
            )));
        }
        if header.inst_section_count > header.section_count {
            return Err(Error::Malformed(
                "instSectionCount is larger than sectionCount".into(),
            ));
        }
        let count = usize::from(header.section_count);
        let names_at = HEADER_LEN + count * SECTION_HEADER_LEN;
        be::slice(
            b,
            HEADER_LEN,
            count * SECTION_HEADER_LEN,
            "PEF section headers",
        )?;
        let mut sections = Vec::with_capacity(count);
        for i in 0..count {
            let at = HEADER_LEN + i * SECTION_HEADER_LEN;
            let name_offset = be::u32(b, at, "nameOffset")? as i32;
            let s = Section {
                name: if name_offset < 0 {
                    None
                } else {
                    Some(be::cstr(
                        b,
                        names_at + name_offset as usize,
                        "section name",
                    )?)
                },
                name_offset,
                default_address: be::u32(b, at + 4, "defaultAddress")?,
                total_size: be::u32(b, at + 8, "totalSize")?,
                unpacked_size: be::u32(b, at + 12, "unpackedSize")?,
                packed_size: be::u32(b, at + 16, "packedSize")?,
                container_offset: be::u32(b, at + 20, "containerOffset")?,
                kind: SectionKind::from_byte(b[at + 24]),
                share: ShareKind::from_byte(b[at + 25]),
                alignment: b[at + 26],
            };
            be::slice(
                b,
                s.container_offset as usize,
                s.packed_size as usize,
                "PEF section contents",
            )?;
            if s.kind.instantiated() && s.unpacked_size > s.total_size {
                return Err(Error::Malformed(format!(
                    "section {i}: unpackedSize {} is larger than totalSize {}",
                    s.unpacked_size, s.total_size
                )));
            }
            sections.push(s);
        }
        Ok(Container { header, sections })
    }

    /// The raw bytes of section `i` in the container.
    ///
    /// # Errors
    ///
    /// There is no section `i`, or its bytes are outside `b`.
    pub fn raw<'a>(&self, b: &'a [u8], i: usize) -> Result<&'a [u8]> {
        let s = self.section(i)?;
        be::slice(
            b,
            s.container_offset as usize,
            s.packed_size as usize,
            "PEF section contents",
        )
    }

    /// The section numbered `i`.
    ///
    /// # Errors
    ///
    /// There is no such section.
    pub fn section(&self, i: usize) -> Result<&Section> {
        self.sections
            .get(i)
            .ok_or_else(|| Error::Malformed(format!("no section {i}")))
    }

    /// The instance of section `i` as the Code Fragment Manager makes it:
    /// the raw or pattern-unpacked bytes, then zeros up to `totalSize`.
    ///
    /// # Errors
    ///
    /// The section is not instantiated, its pattern program is malformed, or
    /// its initialized part is not `unpackedSize` bytes.
    pub fn instantiate(&self, b: &[u8], i: usize) -> Result<Vec<u8>> {
        let s = self.section(i)?;
        let raw = self.raw(b, i)?;
        let mut v = match s.kind {
            SectionKind::PatternData => pidata::unpack(raw, s.unpacked_size as usize)?,
            k if k.instantiated() => raw.to_vec(),
            k => {
                return Err(Error::Unsupported(format!(
                    "section {i} ({}) is not instantiated",
                    k.name()
                )));
            }
        };
        if v.len() != s.unpacked_size as usize {
            return Err(Error::Malformed(format!(
                "section {i}: {} initialized bytes, unpackedSize says {}",
                v.len(),
                s.unpacked_size
            )));
        }
        v.resize(s.total_size as usize, 0);
        Ok(v)
    }

    /// The index of the loader section, if there is one.
    pub fn loader_index(&self) -> Option<usize> {
        self.sections
            .iter()
            .position(|s| s.kind == SectionKind::Loader)
    }

    /// Read the loader section.
    ///
    /// # Errors
    ///
    /// There is no loader section, or it is malformed.
    pub fn loader(&self, b: &[u8]) -> Result<Loader> {
        let i = self
            .loader_index()
            .ok_or_else(|| Error::Malformed("no loader section".into()))?;
        Loader::parse(self.raw(b, i)?)
    }
}
