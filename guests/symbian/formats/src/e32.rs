//! EKA1 E32 images: the executables of Symbian OS 6.0 to 8.0a (`.app`,
//! `.exe`, `.dll`), uncompressed. EKA2 images are recognised by their
//! header format ([`HeaderFormat`]) and refused with a named error.
//!
//! A 124-byte header, then the code section (text, the import address table, constant data, the export directory), the
//! initialised data, the import section (one block per DLL: its name and
//! the ordinals imported from it), and code and data relocation blocks of
//! 4 KiB pages.

use crate::{rd_u16, rd_u32, rd_u64, uid_checksum, word_sum};
use std::fmt;

/// The size of the EKA1 image header.
pub const HEADER_SIZE: usize = 124;
/// The header signature, `EPOC` in file order.
pub const SIGNATURE: u32 = 0x434F_5045;
/// UID1 of an executable.
pub const UID_EXE: u32 = 0x1000_007A;
/// UID1 of a DLL, which an application also is.
pub const UID_DLL: u32 = 0x1000_0079;
/// UID2 of an application DLL (`.app`).
pub const UID_APP: u32 = 0x1000_39CE;

const MAX_DLLS: usize = 4096;

/// The header format of an E32 image, from bits 24 to 27 of the flags
/// word. EKA1 (Symbian OS 6.0 to 8.0a) leaves them clear; EKA2 (8.1b and
/// 9.x) sets them for its J-format (compressed) and V-format (compressed,
/// with capabilities and an export description) headers, whose field
/// layout after the signature differs from EKA1's.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum HeaderFormat {
    /// The EKA1 header this reader parses.
    Eka1,
    /// EKA2 J-format: a header CRC, a compression type and an uncompressed
    /// size; not read yet.
    Eka2J,
    /// EKA2 V-format: the J-format plus security information and an export
    /// description; not read yet.
    Eka2V,
    /// Format bits this reader does not know.
    Unknown(u8),
}

impl HeaderFormat {
    /// The format named by a header's flags word.
    pub fn of_flags(flags: u32) -> HeaderFormat {
        match (flags >> 24) & 0x0F {
            0 => HeaderFormat::Eka1,
            1 => HeaderFormat::Eka2J,
            2 => HeaderFormat::Eka2V,
            v => HeaderFormat::Unknown(v as u8),
        }
    }

    /// The format of an image's bytes: `None` when the bytes are too short
    /// or carry no `EPOC` signature.
    pub fn detect(bytes: &[u8]) -> Option<HeaderFormat> {
        if bytes.len() < HEADER_SIZE || rd_u32(bytes, 16)? != SIGNATURE {
            return None;
        }
        Some(HeaderFormat::of_flags(rd_u32(bytes, 44)?))
    }
}

/// The CPU an image is built for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Cpu {
    /// `ECpuUnknown`, 0.
    Unknown,
    /// `ECpuX86`, 0x1000: emulator builds.
    X86,
    /// `ECpuArmV4`, 0x2000: ARMv4T, the N-Gage's ARM920T (ARM and Thumb).
    Arm,
    /// `ECpuArmV5`, 0x2001.
    ArmV5,
    /// Any other value.
    Other(u32),
}

impl Cpu {
    /// The CPU of a header's raw value.
    ///
    /// coverage: symbian/e32 cpu.0x1000 cpu.0x2000 cpu.0x2001
    pub fn from_raw(v: u32) -> Cpu {
        match v {
            0 => Cpu::Unknown,
            0x1000 => Cpu::X86,
            0x2000 => Cpu::Arm,
            0x2001 => Cpu::ArmV5,
            o => Cpu::Other(o),
        }
    }

    /// The raw header value.
    pub fn raw(self) -> u32 {
        match self {
            Cpu::Unknown => 0,
            Cpu::X86 => 0x1000,
            Cpu::Arm => 0x2000,
            Cpu::ArmV5 => 0x2001,
            Cpu::Other(o) => o,
        }
    }

    /// Whether relift lifts code for this CPU: only ARMv4T.
    pub fn is_lifted(self) -> bool {
        self == Cpu::Arm
    }
}

/// The process priority a header asks for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Priority {
    Low,
    Background,
    Foreground,
    High,
    WindowServer,
    FileServer,
    RealTimeServer,
    Supervisor,
    Other(u32),
}

impl Priority {
    /// The priority of a header's raw value.
    pub fn from_raw(v: u32) -> Priority {
        match v {
            150 => Priority::Low,
            250 => Priority::Background,
            350 => Priority::Foreground,
            450 => Priority::High,
            650 => Priority::WindowServer,
            750 => Priority::FileServer,
            850 => Priority::RealTimeServer,
            950 => Priority::Supervisor,
            o => Priority::Other(o),
        }
    }
}

/// The header flags word.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Flags(pub u32);

impl Flags {
    /// `KImageDll`: the image is a DLL.
    ///
    /// coverage: symbian/e32 flag.0x01
    pub fn dll(self) -> bool {
        self.0 & 0x01 != 0
    }

    /// `KImageNoCallEntryPoint`: the loader does not call the entry point.
    ///
    /// coverage: symbian/e32 flag.0x02
    pub fn no_call_entry(self) -> bool {
        self.0 & 0x02 != 0
    }

    /// `KImageFixedAddressExe`: the executable runs at its link address.
    ///
    /// coverage: symbian/e32 flag.0x04
    pub fn fixed_address(self) -> bool {
        self.0 & 0x04 != 0
    }
}

/// What an image is, from its UIDs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ImageKind {
    /// UID1 `0x1000007A`.
    Exe,
    /// UID1 `0x10000079` with any UID2 but the application one.
    Dll,
    /// UID1 `0x10000079`, UID2 `0x100039CE`: an application, `uid` its UID3.
    App { uid: u32 },
    /// Any other UID1.
    Other { uid1: u32 },
}

/// The EKA1 image header, field for field.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    pub uids: [u32; 3],
    pub uid_check: u32,
    pub signature: u32,
    pub cpu: Cpu,
    pub code_checksum: u32,
    pub data_checksum: u32,
    /// Major, minor, build.
    pub version: (i8, i8, i16),
    /// Microseconds since 0000-01-01.
    pub time: u64,
    pub flags: Flags,
    pub code_size: u32,
    pub data_size: u32,
    pub heap_min: i32,
    pub heap_max: i32,
    pub stack: i32,
    pub bss_size: u32,
    /// Offset of the entry point in the code section.
    pub entry: u32,
    pub code_base: u32,
    pub data_base: u32,
    pub dll_ref_count: u32,
    /// File offset of the export directory, 0 when there is none.
    pub export_dir_offset: u32,
    pub export_count: u32,
    /// Size of the text at the start of the code section; the import
    /// address table follows it.
    pub text_size: u32,
    pub code_offset: u32,
    pub data_offset: u32,
    pub import_offset: u32,
    pub code_reloc_offset: u32,
    pub data_reloc_offset: u32,
    pub priority: Priority,
}

/// One import block: a DLL and the ordinals imported from it, in import
/// address table order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    pub dll: String,
    pub ordinals: Vec<u32>,
}

/// One export: an ordinal (from 1) and its offset in the code section.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Export {
    pub ordinal: u32,
    pub code_offset: u32,
}

/// The type nibble of a relocation entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RelocKind {
    /// `0x1000`: the word points into the code section.
    Text,
    /// `0x2000`: the word points into the data section.
    Data,
    /// `0x3000`: the loader infers the section from the word's value.
    Inferred,
}

/// One relocation: the word at `offset` in its section.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Reloc {
    /// The 4 KiB page of the block, an offset in the section.
    pub page: u32,
    /// The offset of the word in the section: page plus the 12-bit entry.
    pub offset: u32,
    pub kind: RelocKind,
}

/// A parsed and checked E32 image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct E32Image {
    pub header: Header,
    pub imports: Vec<Import>,
    pub exports: Vec<Export>,
    pub code_relocs: Vec<Reloc>,
    pub data_relocs: Vec<Reloc>,
    code: Vec<u8>,
    data: Vec<u8>,
}

/// Why an E32 image could not be read.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum E32Error {
    /// The file is shorter than the header.
    TooShort { len: usize },
    /// The header does not carry the `EPOC` signature.
    BadSignature { found: u32 },
    /// The image has an EKA2 (Symbian OS 8.1b or 9.x) header; this reader
    /// reads EKA1 images only.
    UnsupportedEka2 { format: HeaderFormat },
    /// The header's format bits name no known format.
    UnknownFormat { bits: u8 },
    /// The stored UID checksum does not match the UIDs.
    UidChecksum { stored: u32, computed: u32 },
    /// A size or count field is negative.
    NegativeSize { field: &'static str, value: i32 },
    /// A section lies outside the file.
    OutOfBounds {
        what: &'static str,
        offset: u64,
        size: u64,
        len: usize,
    },
    /// The code section's word sum does not match the header.
    CodeChecksum { stored: u32, computed: u32 },
    /// The data section's word sum does not match the header.
    DataChecksum { stored: u32, computed: u32 },
    /// The text size is larger than the code section.
    TextSize { text_size: u32, code_size: u32 },
    /// The entry point lies outside the code section.
    EntryOutsideCode { entry: u32, code_size: u32 },
    /// The import section is malformed.
    Import { reason: String },
    /// The export directory is malformed.
    Exports { reason: String },
    /// An export points outside the code section.
    ExportOutsideCode { ordinal: u32, offset: u32 },
    /// A relocation section is malformed.
    Reloc { what: &'static str, reason: String },
    /// A relocation section's count does not match its entries.
    RelocCount {
        what: &'static str,
        stored: u32,
        found: u32,
    },
    /// A relocation entry has an unknown type nibble.
    RelocType {
        what: &'static str,
        offset: u32,
        kind: u8,
    },
    /// A relocated word lies outside its section.
    RelocTarget { what: &'static str, offset: u32 },
    /// The import address table disagrees with the import section.
    Iat { index: usize },
}

impl fmt::Display for E32Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            E32Error::TooShort { len } => {
                write!(
                    f,
                    "{len} bytes is shorter than the {HEADER_SIZE}-byte E32 header"
                )
            }
            E32Error::UnsupportedEka2 { format } => write!(
                f,
                "an EKA2 image ({format:?} header): only EKA1 images are read"
            ),
            E32Error::UnknownFormat { bits } => {
                write!(f, "header format {bits} is neither EKA1 nor EKA2")
            }
            E32Error::BadSignature { found } => {
                write!(f, "no EPOC signature (found {found:#010x})")
            }
            E32Error::UidChecksum { stored, computed } => write!(
                f,
                "UID checksum {stored:#010x} does not match the UIDs ({computed:#010x})"
            ),
            E32Error::NegativeSize { field, value } => write!(f, "{field} is negative ({value})"),
            E32Error::OutOfBounds {
                what,
                offset,
                size,
                len,
            } => write!(
                f,
                "{what} at {offset:#x}, {size:#x} bytes, lies outside the {len:#x}-byte file"
            ),
            E32Error::CodeChecksum { stored, computed } => write!(
                f,
                "code checksum {stored:#010x} does not match the code ({computed:#010x})"
            ),
            E32Error::DataChecksum { stored, computed } => write!(
                f,
                "data checksum {stored:#010x} does not match the data ({computed:#010x})"
            ),
            E32Error::TextSize {
                text_size,
                code_size,
            } => write!(
                f,
                "text size {text_size:#x} exceeds the code size {code_size:#x}"
            ),
            E32Error::EntryOutsideCode { entry, code_size } => write!(
                f,
                "entry point {entry:#x} lies outside the {code_size:#x}-byte code section"
            ),
            E32Error::Import { reason } => write!(f, "import section: {reason}"),
            E32Error::Exports { reason } => write!(f, "export directory: {reason}"),
            E32Error::ExportOutsideCode { ordinal, offset } => {
                write!(f, "export {ordinal} points outside the code ({offset:#x})")
            }
            E32Error::Reloc { what, reason } => write!(f, "{what}: {reason}"),
            E32Error::RelocCount {
                what,
                stored,
                found,
            } => write!(f, "{what}: count {stored} but {found} entries"),
            E32Error::RelocType { what, offset, kind } => {
                write!(f, "{what}: entry at {offset:#x} has unknown type {kind}")
            }
            E32Error::RelocTarget { what, offset } => {
                write!(f, "{what}: word at {offset:#x} lies outside its section")
            }
            E32Error::Iat { index } => write!(
                f,
                "import address table entry {index} disagrees with the import section"
            ),
        }
    }
}

impl std::error::Error for E32Error {}

fn word(b: &[u8], at: usize) -> u32 {
    rd_u32(b, at).unwrap_or(0)
}

fn non_negative(field: &'static str, v: u32) -> Result<u32, E32Error> {
    if v > i32::MAX as u32 {
        return Err(E32Error::NegativeSize {
            field,
            value: v as i32,
        });
    }
    Ok(v)
}

fn section<'a>(
    bytes: &'a [u8],
    what: &'static str,
    offset: u32,
    size: u32,
) -> Result<&'a [u8], E32Error> {
    let start = offset as usize;
    let oob = || E32Error::OutOfBounds {
        what,
        offset: u64::from(offset),
        size: u64::from(size),
        len: bytes.len(),
    };
    let end = start.checked_add(size as usize).ok_or_else(oob)?;
    bytes.get(start..end).ok_or_else(oob)
}

impl Header {
    /// Reads the header fields; checks only the length.
    ///
    /// coverage: symbian/e32 section.header
    pub fn read(bytes: &[u8]) -> Result<Header, E32Error> {
        if bytes.len() < HEADER_SIZE {
            return Err(E32Error::TooShort { len: bytes.len() });
        }
        let w = |at| word(bytes, at);
        let version = (
            bytes[32] as i8,
            bytes[33] as i8,
            rd_u16(bytes, 34).unwrap_or(0) as i16,
        );
        Ok(Header {
            uids: [w(0), w(4), w(8)],
            uid_check: w(12),
            signature: w(16),
            cpu: Cpu::from_raw(w(20)),
            code_checksum: w(24),
            data_checksum: w(28),
            version,
            time: rd_u64(bytes, 36).unwrap_or(0),
            flags: Flags(w(44)),
            code_size: w(48),
            data_size: w(52),
            heap_min: w(56) as i32,
            heap_max: w(60) as i32,
            stack: w(64) as i32,
            bss_size: w(68),
            entry: w(72),
            code_base: w(76),
            data_base: w(80),
            dll_ref_count: w(84),
            export_dir_offset: w(88),
            export_count: w(92),
            text_size: w(96),
            code_offset: w(100),
            data_offset: w(104),
            import_offset: w(108),
            code_reloc_offset: w(112),
            data_reloc_offset: w(116),
            priority: Priority::from_raw(w(120)),
        })
    }
}

impl E32Image {
    /// Parses and checks an image: signature, UID checksum, section bounds,
    /// code and data checksums, text size, entry point, imports, exports and
    /// both relocation sections.
    ///
    /// coverage: symbian/e32 check.uid check.code check.data
    pub fn parse(bytes: &[u8]) -> Result<E32Image, E32Error> {
        let h = Header::read(bytes)?;
        if h.signature != SIGNATURE {
            return Err(E32Error::BadSignature { found: h.signature });
        }
        match HeaderFormat::of_flags(h.flags.0) {
            HeaderFormat::Eka1 => {}
            HeaderFormat::Unknown(bits) => return Err(E32Error::UnknownFormat { bits }),
            format => return Err(E32Error::UnsupportedEka2 { format }),
        }
        let computed = uid_checksum(h.uids[0], h.uids[1], h.uids[2]);
        if computed != h.uid_check {
            return Err(E32Error::UidChecksum {
                stored: h.uid_check,
                computed,
            });
        }
        non_negative("code size", h.code_size)?;
        non_negative("data size", h.data_size)?;
        non_negative("bss size", h.bss_size)?;
        non_negative("DLL reference count", h.dll_ref_count)?;
        non_negative("export count", h.export_count)?;
        non_negative("text size", h.text_size)?;
        let code = section(bytes, "code", h.code_offset, h.code_size)?;
        let data = if h.data_size == 0 {
            &[][..]
        } else if h.data_offset == 0 {
            return Err(E32Error::OutOfBounds {
                what: "data",
                offset: 0,
                size: u64::from(h.data_size),
                len: bytes.len(),
            });
        } else {
            section(bytes, "data", h.data_offset, h.data_size)?
        };
        let computed = word_sum(code);
        if computed != h.code_checksum {
            return Err(E32Error::CodeChecksum {
                stored: h.code_checksum,
                computed,
            });
        }
        let computed = word_sum(data);
        if computed != h.data_checksum {
            return Err(E32Error::DataChecksum {
                stored: h.data_checksum,
                computed,
            });
        }
        if h.text_size > h.code_size {
            return Err(E32Error::TextSize {
                text_size: h.text_size,
                code_size: h.code_size,
            });
        }
        if h.entry >= h.code_size && h.code_size != 0 {
            return Err(E32Error::EntryOutsideCode {
                entry: h.entry,
                code_size: h.code_size,
            });
        }
        let imports = read_imports(bytes, &h)?;
        let exports = read_exports(bytes, &h)?;
        let code_relocs = read_relocs(bytes, h.code_reloc_offset, "code relocations", code.len())?;
        let data_relocs = read_relocs(bytes, h.data_reloc_offset, "data relocations", data.len())?;
        Ok(E32Image {
            header: h,
            imports,
            exports,
            code_relocs,
            data_relocs,
            code: code.to_vec(),
            data: data.to_vec(),
        })
    }

    /// The code section.
    ///
    /// coverage: symbian/e32 section.code
    pub fn code(&self) -> &[u8] {
        &self.code
    }

    /// The initialised data section.
    ///
    /// coverage: symbian/e32 section.data
    pub fn data(&self) -> &[u8] {
        &self.data
    }

    /// The text: the start of the code section, before the import address
    /// table.
    pub fn text(&self) -> &[u8] {
        &self.code[..self.header.text_size as usize]
    }

    /// What the image is, from its UIDs.
    ///
    /// coverage: symbian/e32 uid.0x1000007A uid.0x10000079 uid.0x100039CE
    pub fn kind(&self) -> ImageKind {
        match self.header.uids {
            [UID_EXE, _, _] => ImageKind::Exe,
            [UID_DLL, UID_APP, uid] => ImageKind::App { uid },
            [UID_DLL, _, _] => ImageKind::Dll,
            [uid1, _, _] => ImageKind::Other { uid1 },
        }
    }

    /// The import address table: one word per imported ordinal, at the end
    /// of the text, in import block order.
    ///
    /// # Errors
    ///
    /// The table does not fit in the code section.
    pub fn iat(&self) -> Result<Vec<u32>, E32Error> {
        let n: usize = self.imports.iter().map(|i| i.ordinals.len()).sum();
        let start = self.header.text_size as usize;
        let bytes = n
            .checked_mul(4)
            .and_then(|len| self.code.get(start..start.checked_add(len)?))
            .ok_or(E32Error::Iat { index: 0 })?;
        Ok(bytes
            .as_chunks::<4>()
            .0
            .iter()
            .map(|w| u32::from_le_bytes(*w))
            .collect())
    }

    /// Checks that the import address table lists the imported ordinals in
    /// order and ends with a zero word.
    ///
    /// # Errors
    ///
    /// The first entry that differs, as [`E32Error::Iat`].
    pub fn check_iat(&self) -> Result<(), E32Error> {
        let iat = self.iat()?;
        let flat = self.imports.iter().flat_map(|i| i.ordinals.iter().copied());
        for (index, (a, b)) in iat.iter().zip(flat).enumerate() {
            if *a != b {
                return Err(E32Error::Iat { index });
            }
        }
        let end = self.header.text_size as usize + 4 * iat.len();
        if rd_u32(&self.code, end) != Some(0) {
            return Err(E32Error::Iat { index: iat.len() });
        }
        Ok(())
    }
}

/// coverage: symbian/e32 section.imports
fn read_imports(bytes: &[u8], h: &Header) -> Result<Vec<Import>, E32Error> {
    let count = h.dll_ref_count as usize;
    if h.import_offset == 0 {
        if count != 0 {
            return Err(E32Error::Import {
                reason: format!("{count} DLL references but no import section"),
            });
        }
        return Ok(Vec::new());
    }
    let size = rd_u32(bytes, h.import_offset as usize).ok_or(E32Error::OutOfBounds {
        what: "import section",
        offset: u64::from(h.import_offset),
        size: 4,
        len: bytes.len(),
    })?;
    let sec = section(bytes, "import section", h.import_offset, size)?;
    if count > MAX_DLLS {
        return Err(E32Error::Import {
            reason: format!("{count} DLL references"),
        });
    }
    let bad = |reason: String| E32Error::Import { reason };
    let mut out = Vec::with_capacity(count);
    let mut p = 4usize;
    for i in 0..count {
        let name_off = rd_u32(sec, p).ok_or_else(|| bad(format!("block {i} past the section")))?;
        let n = rd_u32(sec, p + 4).ok_or_else(|| bad(format!("block {i} past the section")))?;
        if n > i32::MAX as u32 {
            return Err(bad(format!("block {i} has a negative count")));
        }
        let n = n as usize;
        let ords_end = n
            .checked_mul(4)
            .and_then(|l| (p + 8).checked_add(l))
            .filter(|&e| e <= sec.len())
            .ok_or_else(|| bad(format!("block {i}: {n} ordinals run past the section")))?;
        let ordinals = sec[p + 8..ords_end]
            .as_chunks::<4>()
            .0
            .iter()
            .map(|w| u32::from_le_bytes(*w))
            .collect();
        let name_at = name_off as usize;
        let tail = sec
            .get(name_at..)
            .filter(|t| !t.is_empty())
            .ok_or_else(|| bad(format!("block {i}: DLL name at {name_off:#x} outside")))?;
        let nul = tail
            .iter()
            .position(|&c| c == 0)
            .ok_or_else(|| bad(format!("block {i}: DLL name is not terminated")))?;
        let dll = tail[..nul].iter().map(|&c| char::from(c)).collect();
        out.push(Import { dll, ordinals });
        p = ords_end;
    }
    Ok(out)
}

/// coverage: symbian/e32 section.exports
fn read_exports(bytes: &[u8], h: &Header) -> Result<Vec<Export>, E32Error> {
    let count = h.export_count as usize;
    if count == 0 {
        return Ok(Vec::new());
    }
    let bad = |reason: String| E32Error::Exports { reason };
    let code_start = h.code_offset as usize;
    let code_end = code_start + h.code_size as usize;
    let dir = h.export_dir_offset as usize;
    let dir_end = count
        .checked_mul(4)
        .and_then(|l| dir.checked_add(l))
        .ok_or_else(|| bad(format!("{count} exports")))?;
    if dir < code_start || dir_end > code_end {
        return Err(bad(format!(
            "{count} exports at {dir:#x} lie outside the code section"
        )));
    }
    let mut out = Vec::with_capacity(count);
    for (i, w) in bytes[dir..dir_end].as_chunks::<4>().0.iter().enumerate() {
        let offset = u32::from_le_bytes(*w);
        let ordinal = i as u32 + 1;
        if offset >= h.code_size {
            return Err(E32Error::ExportOutsideCode { ordinal, offset });
        }
        out.push(Export {
            ordinal,
            code_offset: offset,
        });
    }
    Ok(out)
}

/// coverage: symbian/e32 section.code-relocs section.data-relocs reloc.0x1000 reloc.0x2000 reloc.0x3000
fn read_relocs(
    bytes: &[u8],
    offset: u32,
    what: &'static str,
    section_len: usize,
) -> Result<Vec<Reloc>, E32Error> {
    if offset == 0 {
        return Ok(Vec::new());
    }
    let size = rd_u32(bytes, offset as usize).ok_or(E32Error::OutOfBounds {
        what,
        offset: u64::from(offset),
        size: 8,
        len: bytes.len(),
    })?;
    let stored = rd_u32(bytes, offset as usize + 4).ok_or(E32Error::OutOfBounds {
        what,
        offset: u64::from(offset),
        size: 8,
        len: bytes.len(),
    })?;
    if size > i32::MAX as u32 {
        return Err(E32Error::Reloc {
            what,
            reason: "negative size".to_string(),
        });
    }
    let body = section(bytes, what, offset.saturating_add(8), size)?;
    let mut out = Vec::new();
    let mut p = 0usize;
    while p < body.len() {
        let page = rd_u32(body, p).ok_or_else(|| E32Error::Reloc {
            what,
            reason: format!("block at {p:#x} is cut short"),
        })?;
        let bsize = rd_u32(body, p + 4).ok_or_else(|| E32Error::Reloc {
            what,
            reason: format!("block at {p:#x} is cut short"),
        })? as usize;
        if bsize < 8 {
            return Err(E32Error::Reloc {
                what,
                reason: format!("block at {p:#x} has size {bsize}"),
            });
        }
        let end = p
            .checked_add(bsize)
            .filter(|&e| e <= body.len())
            .ok_or_else(|| E32Error::Reloc {
                what,
                reason: format!("block at {p:#x} of {bsize:#x} bytes runs past the section"),
            })?;
        for q in (p + 8..end).step_by(2) {
            let Some(e) = rd_u16(body, q) else { break };
            if e == 0 {
                continue;
            }
            let off = page.wrapping_add(u32::from(e & 0xFFF));
            let kind = match e >> 12 {
                1 => RelocKind::Text,
                2 => RelocKind::Data,
                3 => RelocKind::Inferred,
                k => {
                    return Err(E32Error::RelocType {
                        what,
                        offset: off,
                        kind: k as u8,
                    });
                }
            };
            if (off as usize)
                .checked_add(4)
                .is_none_or(|e| e > section_len)
            {
                return Err(E32Error::RelocTarget { what, offset: off });
            }
            out.push(Reloc {
                page,
                offset: off,
                kind,
            });
        }
        p = end;
    }
    if out.len() != stored as usize {
        return Err(E32Error::RelocCount {
            what,
            stored,
            found: out.len() as u32,
        });
    }
    Ok(out)
}

/// A writer of synthetic E32 images for tests and fixtures, in the layout
/// PETRAN and ngage-toolchain's `elf2e32` produce: header, code (text,
/// import address table, export directory), data, imports, code and data
/// relocations, each 4-byte aligned.
#[derive(Clone, Debug)]
pub struct E32Builder {
    pub uids: [u32; 3],
    pub cpu: u32,
    pub flags: u32,
    pub text: Vec<u8>,
    pub data: Vec<u8>,
    pub bss_size: u32,
    pub entry: u32,
    pub code_base: u32,
    pub data_base: u32,
    pub heap_min: i32,
    pub heap_max: i32,
    pub stack: i32,
    pub priority: u32,
    pub version: (i8, i8, i16),
    pub time: u64,
    /// Import blocks: DLL name and ordinals.
    pub imports: Vec<(String, Vec<u32>)>,
    /// Export directory: code offsets, ordinal 1 first.
    pub exports: Vec<u32>,
    /// Offsets in the code section of words to relocate.
    pub code_relocs: Vec<u32>,
    /// Offsets in the data section of words to relocate.
    pub data_relocs: Vec<u32>,
}

fn align4(v: &mut Vec<u8>) {
    while !v.len().is_multiple_of(4) {
        v.push(0);
    }
}

fn reloc_section(offsets: &[u32]) -> Vec<u8> {
    let mut offs = offsets.to_vec();
    offs.sort_unstable();
    offs.dedup();
    if offs.is_empty() {
        return Vec::new();
    }
    let mut body = Vec::new();
    let mut i = 0;
    while i < offs.len() {
        let page = offs[i] & !0xFFF;
        let mut block = Vec::new();
        while i < offs.len() && offs[i] & !0xFFF == page {
            block.extend_from_slice(&(0x3000u16 | (offs[i] & 0xFFF) as u16).to_le_bytes());
            i += 1;
        }
        align4(&mut block);
        body.extend_from_slice(&page.to_le_bytes());
        body.extend_from_slice(&(8 + block.len() as u32).to_le_bytes());
        body.extend_from_slice(&block);
    }
    let mut out = Vec::new();
    out.extend_from_slice(&(body.len() as u32).to_le_bytes());
    out.extend_from_slice(&(offs.len() as u32).to_le_bytes());
    out.extend_from_slice(&body);
    out
}

fn import_section(blocks: &[(String, Vec<u32>)]) -> Vec<u8> {
    if blocks.is_empty() {
        return Vec::new();
    }
    let hdrs: usize = blocks.iter().map(|(_, o)| 8 + 4 * o.len()).sum();
    let mut names = Vec::new();
    let mut body = Vec::new();
    for (dll, ords) in blocks {
        let name_off = (4 + hdrs + names.len()) as u32;
        body.extend_from_slice(&name_off.to_le_bytes());
        body.extend_from_slice(&(ords.len() as u32).to_le_bytes());
        for o in ords {
            body.extend_from_slice(&o.to_le_bytes());
        }
        names.extend(dll.chars().map(|c| u8::try_from(c).unwrap_or(b'?')));
        names.push(0);
    }
    body.extend_from_slice(&names);
    let mut out = Vec::new();
    let total = (4 + body.len()).div_ceil(4) * 4;
    out.extend_from_slice(&(total as u32).to_le_bytes());
    out.extend_from_slice(&body);
    out.resize(total, 0);
    out
}

impl E32Builder {
    /// An ARM image with the given UIDs, empty sections, foreground
    /// priority and the default heap and stack of ngage-toolchain.
    pub fn new(uids: [u32; 3]) -> E32Builder {
        E32Builder {
            uids,
            cpu: 0x2000,
            flags: 0,
            text: Vec::new(),
            data: Vec::new(),
            bss_size: 0,
            entry: 0,
            code_base: 0x0040_0000,
            data_base: 0,
            heap_min: 0x1000,
            heap_max: 0x10_0000,
            stack: 0x2000,
            priority: 350,
            version: (1, 0, 175),
            time: 0,
            imports: Vec::new(),
            exports: Vec::new(),
            code_relocs: Vec::new(),
            data_relocs: Vec::new(),
        }
    }

    /// The image bytes.
    pub fn build(&self) -> Vec<u8> {
        let mut code = self.text.clone();
        align4(&mut code);
        let text_size = code.len() as u32;
        let n_imports: usize = self.imports.iter().map(|(_, o)| o.len()).sum();
        if n_imports > 0 {
            for (_, ords) in &self.imports {
                for o in ords {
                    code.extend_from_slice(&o.to_le_bytes());
                }
            }
            code.extend_from_slice(&0u32.to_le_bytes());
        }
        let export_in_code = code.len();
        for e in &self.exports {
            code.extend_from_slice(&e.to_le_bytes());
        }
        let mut data = self.data.clone();
        align4(&mut data);
        let imp = import_section(&self.imports);
        let crel = reloc_section(&self.code_relocs);
        let drel = reloc_section(&self.data_relocs);
        let code_off = HEADER_SIZE;
        let mut off = code_off + code.len();
        let data_off = if data.is_empty() { 0 } else { off };
        off += data.len();
        let imp_off = if imp.is_empty() { 0 } else { off };
        off += imp.len();
        let crel_off = if crel.is_empty() { 0 } else { off };
        off += crel.len();
        let drel_off = if drel.is_empty() { 0 } else { off };
        let exp_off = if self.exports.is_empty() {
            0
        } else {
            code_off + export_in_code
        };
        let [u1, u2, u3] = self.uids;
        let mut h = Vec::with_capacity(HEADER_SIZE);
        let mut put = |v: u32| h.extend_from_slice(&v.to_le_bytes());
        put(u1);
        put(u2);
        put(u3);
        put(uid_checksum(u1, u2, u3));
        put(SIGNATURE);
        put(self.cpu);
        put(word_sum(&code));
        put(word_sum(&data));
        h.push(self.version.0 as u8);
        h.push(self.version.1 as u8);
        h.extend_from_slice(&(self.version.2 as u16).to_le_bytes());
        h.extend_from_slice(&self.time.to_le_bytes());
        let fields = [
            self.flags,
            code.len() as u32,
            data.len() as u32,
            self.heap_min as u32,
            self.heap_max as u32,
            self.stack as u32,
            self.bss_size,
            self.entry,
            self.code_base,
            self.data_base,
            self.imports.len() as u32,
            exp_off as u32,
            self.exports.len() as u32,
            text_size,
            code_off as u32,
            data_off as u32,
            imp_off as u32,
            crel_off as u32,
            drel_off as u32,
            self.priority,
        ];
        for f in fields {
            h.extend_from_slice(&f.to_le_bytes());
        }
        let mut out = h;
        out.extend_from_slice(&code);
        out.extend_from_slice(&data);
        out.extend_from_slice(&imp);
        out.extend_from_slice(&crel);
        out.extend_from_slice(&drel);
        out
    }
}
