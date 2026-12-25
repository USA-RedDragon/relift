//! SIS installers of the format before Symbian OS 9.1 (EPOC releases 3
//! to 6, which covers Symbian OS 6.0 to 8.x): a header with
//! four UIDs and a CRC, the language records, the file, option and
//! condition lines, the requisites, the component name, the capabilities
//! and certificates records, then the strings and the file data. File data
//! of a release 6 installer is zlib-compressed unless the header says
//! otherwise; a component file is itself a SIS installer.

use crate::{crc16, rd_u16, rd_u32, uid_checksum};
use std::fmt;
use std::io::Read;

/// UID3 of every SIS installer.
pub const UID_SIS: u32 = 0x1000_0419;
/// UID2 of an EPOC release 6 installer (Symbian OS 6.0 to 8.x).
pub const UID2_EPOC6: u32 = 0x1000_3A12;
/// UID2 of an EPOC release 3, 4 or 5 installer.
pub const UID2_EPOC5: u32 = 0x1000_006D;
/// UID1 of a SISX installer (Symbian OS 9.1 and later), a different format
/// that this reader recognises and refuses.
pub const UID1_SISX: u32 = 0x1020_1A7A;

const HEADER5: usize = 0x44;
const HEADER6: usize = 0x64;
const MAX_DEPTH: usize = 64;

/// The format release, from UID2.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Release {
    /// EPOC releases 3 to 5: the short header and records, no compression.
    Epoc5,
    /// EPOC release 6: the extended header and file records.
    Epoc6,
}

/// The header options word.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Options(pub u16);

impl Options {
    /// `IU`: strings are UTF-16LE.
    ///
    /// coverage: symbian/sis option.0x0001
    pub fn unicode(self) -> bool {
        self.0 & 0x0001 != 0
    }

    /// `ID`: the installer may be redistributed.
    ///
    /// coverage: symbian/sis option.0x0002
    pub fn distributable(self) -> bool {
        self.0 & 0x0002 != 0
    }

    /// `NC`: the file data is stored uncompressed.
    ///
    /// coverage: symbian/sis option.0x0008
    pub fn no_compress(self) -> bool {
        self.0 & 0x0008 != 0
    }

    /// `SH`: running applications are shut down before installing.
    ///
    /// coverage: symbian/sis option.0x0010
    pub fn shutdown_apps(self) -> bool {
        self.0 & 0x0010 != 0
    }
}

/// What an installer installs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum SisType {
    App,
    System,
    Option,
    Config,
    Patch,
    Upgrade,
    Other(u16),
}

impl SisType {
    /// The type of a header's raw value.
    ///
    /// coverage: symbian/sis type.0 type.1 type.2 type.3 type.4 type.5
    pub fn from_raw(v: u16) -> SisType {
        match v {
            0 => SisType::App,
            1 => SisType::System,
            2 => SisType::Option,
            3 => SisType::Config,
            4 => SisType::Patch,
            5 => SisType::Upgrade,
            o => SisType::Other(o),
        }
    }
}

/// The SIS header, field for field; the release 6 fields read 0 in an
/// older installer.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Header {
    pub uids: [u32; 4],
    pub release: Release,
    pub checksum: u16,
    pub languages: u16,
    pub files: u16,
    pub requisites: u16,
    pub install_language: u16,
    pub install_files: u16,
    pub install_drive: u16,
    pub capabilities: u16,
    pub installer_version: u32,
    pub options: Options,
    pub kind: SisType,
    pub major: u16,
    pub minor: u16,
    pub variant: u32,
    pub languages_ptr: u32,
    pub files_ptr: u32,
    pub requisites_ptr: u32,
    pub certificates_ptr: u32,
    pub component_name_ptr: u32,
    pub signature_ptr: u32,
    pub capabilities_ptr: u32,
    pub installed_space: u32,
    pub max_installed_space: u32,
}

/// What a file line installs.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileType {
    /// `FF`: a file installed as it is.
    Standard,
    /// `FT`: text shown during installation, with its buttons (details).
    Text,
    /// A component installer, installed in turn; details is its app UID.
    Component,
    /// `FR`: a file installed and run at install or removal (details).
    Run,
    /// `FN`: a file the application creates later; no data.
    Null,
    /// `FM`: a file opened by its MIME type's handler (details).
    Mime,
}

impl FileType {
    /// coverage: symbian/sis file.0 file.1 file.2 file.3 file.4 file.5
    fn from_raw(v: u32) -> Option<FileType> {
        Some(match v {
            0 => FileType::Standard,
            1 => FileType::Text,
            2 => FileType::Component,
            3 => FileType::Run,
            4 => FileType::Null,
            5 => FileType::Mime,
            _ => return None,
        })
    }

    /// The raw file type.
    pub fn raw(self) -> u32 {
        match self {
            FileType::Standard => 0,
            FileType::Text => 1,
            FileType::Component => 2,
            FileType::Run => 3,
            FileType::Null => 4,
            FileType::Mime => 5,
        }
    }
}

/// Where one language version of a file's data is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Part {
    pub offset: u32,
    pub length: u32,
    /// The length once inflated; the stored length when not compressed.
    pub original_length: u32,
}

/// A simple or multiple-language file line.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FileRecord {
    /// A multiple-language line: one part per language.
    pub multi: bool,
    pub file_type: FileType,
    pub details: u32,
    pub source: String,
    /// The install path, such as `!:\system\apps\x\x.app`.
    pub target: String,
    pub mime: String,
    pub parts: Vec<Part>,
}

impl FileRecord {
    /// The target's drive letter (`!` lets the user choose) and its path
    /// components, lowercased, as a drive tree is searched.
    pub fn target_path(&self) -> (Option<char>, Vec<String>) {
        let t = self.target.as_str();
        let (drive, rest) = match t.as_bytes() {
            [d, b':', ..] => (Some(char::from(*d)), &t[2..]),
            _ => (None, t),
        };
        let parts = rest
            .split(['\\', '/'])
            .filter(|s| !s.is_empty())
            .map(str::to_lowercase)
            .collect();
        (drive, parts)
    }
}

/// A comparison of a condition.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CompareOp {
    Eq,
    Ne,
    Gt,
    Lt,
    Ge,
    Le,
}

/// A condition of an `IF` or `ELSEIF` line.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Expr {
    Compare(CompareOp, Box<Expr>, Box<Expr>),
    And(Box<Expr>, Box<Expr>),
    Or(Box<Expr>, Box<Expr>),
    Exists(Box<Expr>),
    DevCap(Box<Expr>),
    AppCap(Box<Expr>, Box<Expr>),
    Not(Box<Expr>),
    Str(String),
    /// A machine attribute; `0x2000 + n` is option `n`.
    Attribute(u32),
    Number(u32),
}

/// One line of the file records, in the order stored (the reverse of the
/// install order).
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Line {
    File(FileRecord),
    /// The options offered, each with one text per language, and the
    /// selection bitmap.
    Options {
        options: Vec<Vec<String>>,
        selected: [u8; 16],
    },
    If(Expr),
    ElseIf(Expr),
    Else,
    EndIf,
}

/// A component the installer needs installed first.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Requisite {
    pub uid: u32,
    pub major: u16,
    pub minor: u16,
    pub variant: u32,
    /// One display name per language.
    pub names: Vec<String>,
}

/// The certificates record: when the installer was signed and how many
/// certificates it carries. relift never verifies signatures.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Certificates {
    /// Year, month, day, hour, minute, second.
    pub time: [u16; 6],
    pub count: u32,
}

/// A parsed SIS installer.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sis {
    pub header: Header,
    /// Language codes, in the order of each multiple-language list.
    pub languages: Vec<u16>,
    pub lines: Vec<Line>,
    pub requisites: Vec<Requisite>,
    /// One name per language.
    pub component_names: Vec<String>,
    /// Key and value pairs.
    pub capabilities: Vec<(u32, u32)>,
    pub certificates: Option<Certificates>,
    bytes: Vec<u8>,
}

/// Why a SIS installer could not be read.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum SisError {
    /// The file is shorter than its header.
    TooShort { len: usize },
    /// UID3 is not the SIS UID.
    NotSis { uid3: u32 },
    /// A SISX installer (Symbian OS 9.1 and later, UID1 `0x10201A7A`); this
    /// reader reads the earlier format only.
    UnsupportedSisx,
    /// UID2 names no release this reader knows.
    UnknownRelease { uid2: u32 },
    /// UID4 does not match the first three UIDs.
    UidChecksum { stored: u32, computed: u32 },
    /// The CRC of the file does not match the header.
    Checksum { stored: u16, computed: u16 },
    /// A record, string or data block lies outside the file.
    OutOfBounds {
        what: &'static str,
        offset: u64,
        size: u64,
    },
    /// A UTF-16 string has an odd length or is not valid UTF-16.
    BadString { what: &'static str },
    /// A file line names an unknown line type.
    UnknownLine { offset: usize, kind: u32 },
    /// A file line names an unknown file type.
    UnknownFileType { offset: usize, kind: u32 },
    /// A condition is malformed.
    Expression { reason: String },
    /// File data does not inflate.
    Inflate { target: String, reason: String },
    /// File data inflates to a length other than the record's.
    Length {
        target: String,
        expected: u32,
        found: u64,
    },
    /// A language index past the record's parts.
    NoLanguage { index: usize, parts: usize },
    /// A component file read for its installer is not a component.
    NotComponent { target: String },
}

impl fmt::Display for SisError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            SisError::TooShort { len } => write!(f, "{len} bytes is too short for a SIS header"),
            SisError::UnsupportedSisx => f.write_str(
                "a SISX installer (Symbian OS 9.1 or later): only the earlier SIS format is read",
            ),
            SisError::NotSis { uid3 } => write!(f, "UID3 {uid3:#010x} is not a SIS installer"),
            SisError::UnknownRelease { uid2 } => {
                write!(f, "UID2 {uid2:#010x} names no EKA1 SIS release")
            }
            SisError::UidChecksum { stored, computed } => write!(
                f,
                "UID4 {stored:#010x} does not match the UIDs ({computed:#010x})"
            ),
            SisError::Checksum { stored, computed } => write!(
                f,
                "checksum {stored:#06x} does not match the file ({computed:#06x})"
            ),
            SisError::OutOfBounds { what, offset, size } => {
                write!(
                    f,
                    "{what} at {offset:#x}, {size:#x} bytes, lies outside the file"
                )
            }
            SisError::BadString { what } => write!(f, "{what} is not valid UTF-16"),
            SisError::UnknownLine { offset, kind } => {
                write!(f, "line at {offset:#x} has unknown type {kind}")
            }
            SisError::UnknownFileType { offset, kind } => {
                write!(f, "file line at {offset:#x} has unknown file type {kind}")
            }
            SisError::Expression { reason } => write!(f, "condition: {reason}"),
            SisError::Inflate { target, reason } => {
                write!(f, "{target}: file data does not inflate: {reason}")
            }
            SisError::Length {
                target,
                expected,
                found,
            } => write!(
                f,
                "{target}: file data is {found} bytes, the record says {expected}"
            ),
            SisError::NoLanguage { index, parts } => {
                write!(f, "language {index} but the file has {parts} versions")
            }
            SisError::NotComponent { target } => write!(f, "{target} is not a component SIS"),
        }
    }
}

impl std::error::Error for SisError {}

struct Reader<'a> {
    b: &'a [u8],
    unicode: bool,
}

impl Reader<'_> {
    fn u16(&self, what: &'static str, at: usize) -> Result<u16, SisError> {
        rd_u16(self.b, at).ok_or(SisError::OutOfBounds {
            what,
            offset: at as u64,
            size: 2,
        })
    }

    fn u32(&self, what: &'static str, at: usize) -> Result<u32, SisError> {
        rd_u32(self.b, at).ok_or(SisError::OutOfBounds {
            what,
            offset: at as u64,
            size: 4,
        })
    }

    fn slice(&self, what: &'static str, at: u32, len: u32) -> Result<&[u8], SisError> {
        let start = at as usize;
        start
            .checked_add(len as usize)
            .and_then(|end| self.b.get(start..end))
            .ok_or(SisError::OutOfBounds {
                what,
                offset: u64::from(at),
                size: u64::from(len),
            })
    }

    fn string(&self, what: &'static str, len: u32, at: u32) -> Result<String, SisError> {
        if len == 0 {
            return Ok(String::new());
        }
        let s = self.slice(what, at, len)?;
        if self.unicode {
            if !s.len().is_multiple_of(2) {
                return Err(SisError::BadString { what });
            }
            let units: Vec<u16> = s
                .as_chunks::<2>()
                .0
                .iter()
                .map(|c| u16::from_le_bytes(*c))
                .collect();
            String::from_utf16(&units).map_err(|_| SisError::BadString { what })
        } else {
            Ok(s.iter().map(|&c| char::from(c)).collect())
        }
    }

    fn strings(&self, what: &'static str, at: usize, n: usize) -> Result<Vec<String>, SisError> {
        (0..n)
            .map(|i| {
                let len = self.u32(what, at + 4 * i)?;
                let ptr = self.u32(what, at + 4 * (n + i))?;
                self.string(what, len, ptr)
            })
            .collect()
    }
}

fn count_bytes(n: usize, each: usize) -> usize {
    n.saturating_mul(each)
}

impl Header {
    /// Reads the header fields and checks the UIDs.
    ///
    /// coverage: symbian/sis header.uid2.0x10003A12 header.uid2.0x1000006D header.uid4
    pub fn read(b: &[u8]) -> Result<Header, SisError> {
        if rd_u32(b, 0) == Some(UID1_SISX) {
            return Err(SisError::UnsupportedSisx);
        }
        if b.len() < HEADER5 {
            return Err(SisError::TooShort { len: b.len() });
        }
        let w = |at| rd_u32(b, at).unwrap_or(0);
        let h = |at| rd_u16(b, at).unwrap_or(0);
        let uids = [w(0), w(4), w(8), w(12)];
        if uids[2] != UID_SIS {
            return Err(SisError::NotSis { uid3: uids[2] });
        }
        let release = match uids[1] {
            UID2_EPOC6 => Release::Epoc6,
            UID2_EPOC5 => Release::Epoc5,
            uid2 => return Err(SisError::UnknownRelease { uid2 }),
        };
        let computed = uid_checksum(uids[0], uids[1], uids[2]);
        if computed != uids[3] {
            return Err(SisError::UidChecksum {
                stored: uids[3],
                computed,
            });
        }
        if release == Release::Epoc6 && b.len() < HEADER6 {
            return Err(SisError::TooShort { len: b.len() });
        }
        let ext = |at| {
            if release == Release::Epoc6 { w(at) } else { 0 }
        };
        Ok(Header {
            uids,
            release,
            checksum: h(0x10),
            languages: h(0x12),
            files: h(0x14),
            requisites: h(0x16),
            install_language: h(0x18),
            install_files: h(0x1A),
            install_drive: h(0x1C),
            capabilities: h(0x1E),
            installer_version: w(0x20),
            options: Options(h(0x24)),
            kind: SisType::from_raw(h(0x26)),
            major: h(0x28),
            minor: h(0x2A),
            variant: w(0x2C),
            languages_ptr: w(0x30),
            files_ptr: w(0x34),
            requisites_ptr: w(0x38),
            certificates_ptr: w(0x3C),
            component_name_ptr: w(0x40),
            signature_ptr: ext(0x44),
            capabilities_ptr: ext(0x48),
            installed_space: ext(0x4C),
            max_installed_space: ext(0x50),
        })
    }

    /// Whether file data is zlib-compressed: a release 6 installer without
    /// the `NC` option.
    pub fn compressed(&self) -> bool {
        self.release == Release::Epoc6 && !self.options.no_compress()
    }
}

/// The CRC the header's checksum field holds: every byte of the file but
/// the field itself and the signature block (from the signature pointer
/// to the end).
pub fn file_checksum(b: &[u8], signature_ptr: u32) -> u16 {
    let end = if signature_ptr != 0 && (signature_ptr as usize) <= b.len() {
        signature_ptr as usize
    } else {
        b.len()
    };
    let head = b.get(..0x10.min(end)).unwrap_or(&[]);
    let tail = b.get(0x12.min(end)..end).unwrap_or(&[]);
    crc16(head.iter().chain(tail).copied())
}

impl Sis {
    /// Parses and checks an installer: UIDs, the file checksum and every
    /// record; file data is read on demand by [`Sis::file_data`].
    ///
    /// coverage: symbian/sis header.checksum record.languages record.requisites record.component-name record.capabilities record.certificates
    pub fn parse(bytes: &[u8]) -> Result<Sis, SisError> {
        let header = Header::read(bytes)?;
        let computed = file_checksum(bytes, header.signature_ptr);
        if computed != header.checksum {
            return Err(SisError::Checksum {
                stored: header.checksum,
                computed,
            });
        }
        let r = Reader {
            b: bytes,
            unicode: header.options.unicode(),
        };
        let nl = usize::from(header.languages);
        let languages = (0..nl)
            .map(|i| r.u16("languages", header.languages_ptr as usize + 2 * i))
            .collect::<Result<Vec<_>, _>>()?;
        let lines = read_lines(&r, &header, nl)?;
        let mut requisites = Vec::new();
        let mut p = header.requisites_ptr as usize;
        for _ in 0..header.requisites {
            let names = r.strings("requisite name", p + 12, nl)?;
            requisites.push(Requisite {
                uid: r.u32("requisite", p)?,
                major: r.u16("requisite", p + 4)?,
                minor: r.u16("requisite", p + 6)?,
                variant: r.u32("requisite", p + 8)?,
                names,
            });
            p += 12 + count_bytes(nl, 8);
        }
        let component_names = if header.component_name_ptr == 0 {
            Vec::new()
        } else {
            r.strings("component name", header.component_name_ptr as usize, nl)?
        };
        let nc = usize::from(header.capabilities);
        let capabilities = if nc == 0 {
            Vec::new()
        } else {
            let at = header.capabilities_ptr as usize;
            (0..nc)
                .map(|i| {
                    Ok((
                        r.u32("capabilities", at + 4 * i)?,
                        r.u32("capabilities", at + 4 * (nc + i))?,
                    ))
                })
                .collect::<Result<Vec<_>, SisError>>()?
        };
        let certificates = if header.certificates_ptr == 0 {
            None
        } else {
            let at = header.certificates_ptr as usize;
            let mut time = [0u16; 6];
            for (i, t) in time.iter_mut().enumerate() {
                *t = r.u16("certificates", at + 2 * i)?;
            }
            Some(Certificates {
                time,
                count: r.u32("certificates", at + 12)?,
            })
        };
        Ok(Sis {
            header,
            languages,
            lines,
            requisites,
            component_names,
            capabilities,
            certificates,
            bytes: bytes.to_vec(),
        })
    }

    /// The file lines, in stored order.
    pub fn files(&self) -> impl Iterator<Item = &FileRecord> {
        self.lines.iter().filter_map(|l| match l {
            Line::File(f) => Some(f),
            _ => None,
        })
    }

    /// The lines in install order: the reverse of the stored order.
    pub fn install_order(&self) -> impl Iterator<Item = &Line> {
        self.lines.iter().rev()
    }

    /// The data of one language version of a file (index 0 for a simple
    /// line), inflated when the installer is compressed.
    ///
    /// # Errors
    ///
    /// The data lies outside the file, does not inflate, or inflates to a
    /// length other than the record's.
    ///
    /// coverage: symbian/sis data.stored data.deflate
    pub fn file_data(&self, file: &FileRecord, language: usize) -> Result<Vec<u8>, SisError> {
        let part = file.parts.get(language).ok_or(SisError::NoLanguage {
            index: language,
            parts: file.parts.len(),
        })?;
        let r = Reader {
            b: &self.bytes,
            unicode: false,
        };
        let raw = r.slice("file data", part.offset, part.length)?;
        if !self.header.compressed() || file.file_type == FileType::Null {
            return Ok(raw.to_vec());
        }
        let mut out = Vec::new();
        let limit = u64::from(part.original_length) + 1;
        flate2::read::ZlibDecoder::new(raw)
            .take(limit)
            .read_to_end(&mut out)
            .map_err(|e| SisError::Inflate {
                target: file.target.clone(),
                reason: e.to_string(),
            })?;
        if out.len() as u64 != u64::from(part.original_length) {
            return Err(SisError::Length {
                target: file.target.clone(),
                expected: part.original_length,
                found: out.len() as u64,
            });
        }
        Ok(out)
    }

    /// The installer embedded as a component file.
    ///
    /// # Errors
    ///
    /// The file is not a component, its data cannot be read, or it is not a
    /// well-formed installer.
    pub fn component(&self, file: &FileRecord, language: usize) -> Result<Sis, SisError> {
        if file.file_type != FileType::Component {
            return Err(SisError::NotComponent {
                target: file.target.clone(),
            });
        }
        Sis::parse(&self.file_data(file, language)?)
    }
}

/// coverage: symbian/sis line.0 line.1 line.2 line.3 line.4 line.5 line.6
fn read_lines(r: &Reader<'_>, h: &Header, nl: usize) -> Result<Vec<Line>, SisError> {
    let mut out = Vec::new();
    let mut p = h.files_ptr as usize;
    for _ in 0..h.files {
        let kind = r.u32("file line", p)?;
        match kind {
            0 | 1 => {
                let (rec, size) = read_file(r, h, p, if kind == 1 { nl } else { 1 })?;
                out.push(Line::File(rec));
                p += size;
            }
            2 => {
                let n = r.u32("options line", p + 4)? as usize;
                if n > 128 {
                    return Err(SisError::OutOfBounds {
                        what: "options line",
                        offset: p as u64,
                        size: n as u64,
                    });
                }
                let mut options = Vec::with_capacity(n);
                let mut q = p + 8;
                for _ in 0..n {
                    options.push(r.strings("option", q, nl)?);
                    q += count_bytes(nl, 8);
                }
                let sel = r.slice("options line", q as u32, 16)?;
                let mut selected = [0u8; 16];
                selected.copy_from_slice(sel);
                out.push(Line::Options { options, selected });
                p = q + 16;
            }
            3 | 4 => {
                let size = r.u32("condition", p + 4)?;
                let body = r.slice("condition", (p + 8) as u32, size)?;
                let mut c = Cursor {
                    r,
                    body,
                    at: 0,
                    base: p + 8,
                };
                let e = c.expr(0)?;
                if c.at != body.len() {
                    return Err(SisError::Expression {
                        reason: format!("{} bytes left after the condition", body.len() - c.at),
                    });
                }
                out.push(if kind == 3 {
                    Line::If(e)
                } else {
                    Line::ElseIf(e)
                });
                p += 8 + size as usize;
            }
            5 => {
                out.push(Line::Else);
                p += 4;
            }
            6 => {
                out.push(Line::EndIf);
                p += 4;
            }
            kind => return Err(SisError::UnknownLine { offset: p, kind }),
        }
    }
    Ok(out)
}

fn read_file(
    r: &Reader<'_>,
    h: &Header,
    p: usize,
    n: usize,
) -> Result<(FileRecord, usize), SisError> {
    let raw = r.u32("file line", p + 4)?;
    let file_type = FileType::from_raw(raw).ok_or(SisError::UnknownFileType {
        offset: p,
        kind: raw,
    })?;
    let details = r.u32("file line", p + 8)?;
    let source = r.string(
        "source name",
        r.u32("file line", p + 12)?,
        r.u32("file line", p + 16)?,
    )?;
    let target = r.string(
        "target name",
        r.u32("file line", p + 20)?,
        r.u32("file line", p + 24)?,
    )?;
    let lens = p + 28;
    let ptrs = lens + count_bytes(n, 4);
    let origs = ptrs + count_bytes(n, 4);
    let mut parts = Vec::with_capacity(n.min(256));
    for i in 0..n {
        let length = r.u32("file line", lens + 4 * i)?;
        let original_length = if h.release == Release::Epoc6 {
            r.u32("file line", origs + 4 * i)?
        } else {
            length
        };
        parts.push(Part {
            offset: r.u32("file line", ptrs + 4 * i)?,
            length,
            original_length,
        });
    }
    let (mime, size) = if h.release == Release::Epoc6 {
        let m = origs + count_bytes(n, 4);
        let mime = r.string(
            "MIME type",
            r.u32("file line", m)?,
            r.u32("file line", m + 4)?,
        )?;
        (mime, m + 8 - p)
    } else {
        (String::new(), origs - p)
    };
    Ok((
        FileRecord {
            multi: n != 1 || r.u32("file line", p)? == 1,
            file_type,
            details,
            source,
            target,
            mime,
            parts,
        },
        size,
    ))
}

struct Cursor<'a, 'b> {
    r: &'a Reader<'b>,
    body: &'a [u8],
    at: usize,
    base: usize,
}

impl Cursor<'_, '_> {
    fn word(&mut self) -> Result<u32, SisError> {
        let v = rd_u32(self.body, self.at).ok_or_else(|| SisError::Expression {
            reason: format!("cut short at {:#x}", self.base + self.at),
        })?;
        self.at += 4;
        Ok(v)
    }

    fn sub(&mut self, depth: usize) -> Result<Box<Expr>, SisError> {
        self.expr(depth + 1).map(Box::new)
    }

    /// coverage: symbian/sis expr.0 expr.1 expr.2 expr.3 expr.4 expr.5 expr.6 expr.7 expr.8 expr.9 expr.10 expr.11 expr.12 expr.13 expr.14
    fn expr(&mut self, depth: usize) -> Result<Expr, SisError> {
        if depth > MAX_DEPTH {
            return Err(SisError::Expression {
                reason: format!("nested deeper than {MAX_DEPTH}"),
            });
        }
        let kind = self.word()?;
        let op = match kind {
            0 => Some(CompareOp::Eq),
            1 => Some(CompareOp::Ne),
            2 => Some(CompareOp::Gt),
            3 => Some(CompareOp::Lt),
            4 => Some(CompareOp::Ge),
            5 => Some(CompareOp::Le),
            _ => None,
        };
        if op.is_some() || matches!(kind, 6 | 7 | 10) {
            let l = self.sub(depth)?;
            let r = self.sub(depth)?;
            return Ok(match (op, kind) {
                (Some(op), _) => Expr::Compare(op, l, r),
                (None, 6) => Expr::And(l, r),
                (None, 7) => Expr::Or(l, r),
                _ => Expr::AppCap(l, r),
            });
        }
        Ok(match kind {
            8 => Expr::Exists(self.sub(depth)?),
            9 => Expr::DevCap(self.sub(depth)?),
            11 => Expr::Not(self.sub(depth)?),
            12 => {
                let len = self.word()?;
                let ptr = self.word()?;
                Expr::Str(self.r.string("condition string", len, ptr)?)
            }
            13 => {
                let a = self.word()?;
                self.word()?;
                Expr::Attribute(a)
            }
            14 => {
                let n = self.word()?;
                self.word()?;
                Expr::Number(n)
            }
            k => {
                return Err(SisError::Expression {
                    reason: format!("unknown type {k} at {:#x}", self.base + self.at - 4),
                });
            }
        })
    }
}

/// A file line for [`SisBuilder`].
#[derive(Clone, Debug)]
pub struct BuildFile {
    pub file_type: FileType,
    pub details: u32,
    pub source: String,
    pub target: String,
    pub mime: String,
    /// One data block per language for a multiple-language line, else one.
    pub data: Vec<Vec<u8>>,
    pub multi: bool,
}

impl BuildFile {
    /// A standard file with one data block.
    pub fn standard(target: &str, data: &[u8]) -> BuildFile {
        BuildFile {
            file_type: FileType::Standard,
            details: 0,
            source: String::new(),
            target: target.to_string(),
            mime: String::new(),
            data: vec![data.to_vec()],
            multi: false,
        }
    }
}

/// A line for [`SisBuilder`].
#[derive(Clone, Debug)]
pub enum BuildLine {
    File(BuildFile),
    Options(Vec<Vec<String>>),
    If(Expr),
    ElseIf(Expr),
    Else,
    EndIf,
}

/// A writer of synthetic SIS installers for tests and fixtures.
#[derive(Clone, Debug)]
pub struct SisBuilder {
    pub uid1: u32,
    pub release: Release,
    pub languages: Vec<u16>,
    pub options: u16,
    pub kind: u16,
    pub version: (u16, u16),
    pub variant: u32,
    pub installer_version: u32,
    pub lines: Vec<BuildLine>,
    pub requisites: Vec<Requisite>,
    pub component_names: Vec<String>,
    pub capabilities: Vec<(u32, u32)>,
    pub certificates: Option<Certificates>,
}

struct Out {
    unicode: bool,
    strings_base: u32,
    data_base: u32,
    recs: Vec<u8>,
    strings: Vec<u8>,
    data: Vec<u8>,
}

impl Out {
    fn w(&mut self, v: u32) {
        self.recs.extend_from_slice(&v.to_le_bytes());
    }

    fn string(&mut self, s: &str) -> (u32, u32) {
        let at = self.strings_base + self.strings.len() as u32;
        let start = self.strings.len();
        if self.unicode {
            for u in s.encode_utf16() {
                self.strings.extend_from_slice(&u.to_le_bytes());
            }
        } else {
            self.strings
                .extend(s.chars().map(|c| u8::try_from(c).unwrap_or(b'?')));
        }
        ((self.strings.len() - start) as u32, at)
    }

    fn strings(&mut self, list: &[String]) {
        let pairs: Vec<_> = list.iter().map(|s| self.string(s)).collect();
        for (l, _) in &pairs {
            self.w(*l);
        }
        for (_, p) in &pairs {
            self.w(*p);
        }
    }

    fn data(&mut self, d: &[u8]) -> u32 {
        let at = self.data_base + self.data.len() as u32;
        self.data.extend_from_slice(d);
        at
    }

    fn expr(&mut self, e: &Expr) {
        let bin = |op: CompareOp| match op {
            CompareOp::Eq => 0,
            CompareOp::Ne => 1,
            CompareOp::Gt => 2,
            CompareOp::Lt => 3,
            CompareOp::Ge => 4,
            CompareOp::Le => 5,
        };
        match e {
            Expr::Compare(op, l, r) => {
                self.w(bin(*op));
                self.expr(l);
                self.expr(r);
            }
            Expr::And(l, r) | Expr::Or(l, r) | Expr::AppCap(l, r) => {
                self.w(match e {
                    Expr::And(..) => 6,
                    Expr::Or(..) => 7,
                    _ => 10,
                });
                self.expr(l);
                self.expr(r);
            }
            Expr::Exists(x) | Expr::DevCap(x) | Expr::Not(x) => {
                self.w(match e {
                    Expr::Exists(_) => 8,
                    Expr::DevCap(_) => 9,
                    _ => 11,
                });
                self.expr(x);
            }
            Expr::Str(s) => {
                self.w(12);
                let (l, p) = self.string(s);
                self.w(l);
                self.w(p);
            }
            Expr::Attribute(a) => {
                self.w(13);
                self.w(*a);
                self.w(0);
            }
            Expr::Number(n) => {
                self.w(14);
                self.w(*n);
                self.w(0);
            }
        }
    }
}

fn deflate(d: &[u8]) -> Vec<u8> {
    use std::io::Write;
    let mut e = flate2::write::ZlibEncoder::new(Vec::new(), flate2::Compression::default());
    e.write_all(d).unwrap_or_default();
    e.finish().unwrap_or_default()
}

impl SisBuilder {
    /// A release 6 application installer in UTF-16, English only.
    pub fn new(uid1: u32) -> SisBuilder {
        SisBuilder {
            uid1,
            release: Release::Epoc6,
            languages: vec![1],
            options: 0x0001,
            kind: 0,
            version: (1, 0),
            variant: 0,
            installer_version: 200,
            lines: Vec::new(),
            requisites: Vec::new(),
            component_names: vec!["Fixture".to_string()],
            capabilities: Vec::new(),
            certificates: None,
        }
    }

    fn compressed(&self) -> bool {
        self.release == Release::Epoc6 && self.options & 0x0008 == 0
    }

    fn emit(&self, header: usize, strings_base: u32, data_base: u32) -> (Out, [u32; 6]) {
        let nl = self.languages.len();
        let mut o = Out {
            unicode: self.options & 1 != 0,
            strings_base,
            data_base,
            recs: Vec::new(),
            strings: Vec::new(),
            data: Vec::new(),
        };
        let at = |o: &Out| (header + o.recs.len()) as u32;
        let languages_ptr = at(&o);
        for l in &self.languages {
            o.recs.extend_from_slice(&l.to_le_bytes());
        }
        let files_ptr = at(&o);
        for line in &self.lines {
            match line {
                BuildLine::File(f) => {
                    o.w(u32::from(f.multi));
                    o.w(f.file_type.raw());
                    o.w(f.details);
                    let (sl, sp) = o.string(&f.source);
                    o.w(sl);
                    o.w(sp);
                    let (tl, tp) = o.string(&f.target);
                    o.w(tl);
                    o.w(tp);
                    let blocks: Vec<Vec<u8>> = f
                        .data
                        .iter()
                        .map(|d| {
                            if self.compressed() && f.file_type != FileType::Null {
                                deflate(d)
                            } else {
                                d.clone()
                            }
                        })
                        .collect();
                    for b in &blocks {
                        o.w(b.len() as u32);
                    }
                    let ptrs: Vec<u32> = blocks.iter().map(|b| o.data(b)).collect();
                    for p in ptrs {
                        o.w(p);
                    }
                    if self.release == Release::Epoc6 {
                        for d in &f.data {
                            o.w(d.len() as u32);
                        }
                        let (ml, mp) = o.string(&f.mime);
                        o.w(ml);
                        o.w(mp);
                    }
                }
                BuildLine::Options(opts) => {
                    o.w(2);
                    o.w(opts.len() as u32);
                    for opt in opts {
                        o.strings(opt);
                    }
                    o.recs.extend_from_slice(&[0xFF; 16]);
                }
                BuildLine::If(e) | BuildLine::ElseIf(e) => {
                    o.w(if matches!(line, BuildLine::If(_)) {
                        3
                    } else {
                        4
                    });
                    let size_at = o.recs.len();
                    o.w(0);
                    o.expr(e);
                    let size = (o.recs.len() - size_at - 4) as u32;
                    o.recs[size_at..size_at + 4].copy_from_slice(&size.to_le_bytes());
                }
                BuildLine::Else => o.w(5),
                BuildLine::EndIf => o.w(6),
            }
        }
        let requisites_ptr = at(&o);
        for q in &self.requisites {
            o.w(q.uid);
            o.recs.extend_from_slice(&q.major.to_le_bytes());
            o.recs.extend_from_slice(&q.minor.to_le_bytes());
            o.w(q.variant);
            let mut names = q.names.clone();
            names.resize(nl, String::new());
            o.strings(&names);
        }
        let component_ptr = at(&o);
        let mut names = self.component_names.clone();
        names.resize(nl, String::new());
        o.strings(&names);
        let caps_ptr = if self.capabilities.is_empty() {
            0
        } else {
            at(&o)
        };
        for (k, _) in &self.capabilities {
            o.w(*k);
        }
        for (_, v) in &self.capabilities {
            o.w(*v);
        }
        let certs_ptr = match &self.certificates {
            None => 0,
            Some(c) => {
                let p = at(&o);
                for t in c.time {
                    o.recs.extend_from_slice(&t.to_le_bytes());
                }
                o.w(c.count);
                p
            }
        };
        (
            o,
            [
                languages_ptr,
                files_ptr,
                requisites_ptr,
                component_ptr,
                caps_ptr,
                certs_ptr,
            ],
        )
    }

    /// The installer bytes, with UID4 and the checksum filled in.
    pub fn build(&self) -> Vec<u8> {
        let header = match self.release {
            Release::Epoc6 => HEADER6,
            Release::Epoc5 => HEADER5,
        };
        let (probe, _) = self.emit(header, 0, 0);
        let strings_base = (header + probe.recs.len()) as u32;
        let data_base = strings_base + probe.strings.len() as u32;
        let (o, [lp, fp, rp, cp, kp, sp]) = self.emit(header, strings_base, data_base);
        let uid2 = match self.release {
            Release::Epoc6 => UID2_EPOC6,
            Release::Epoc5 => UID2_EPOC5,
        };
        let mut b = Vec::new();
        let w = |b: &mut Vec<u8>, v: u32| b.extend_from_slice(&v.to_le_bytes());
        let h = |b: &mut Vec<u8>, v: u16| b.extend_from_slice(&v.to_le_bytes());
        w(&mut b, self.uid1);
        w(&mut b, uid2);
        w(&mut b, UID_SIS);
        w(&mut b, uid_checksum(self.uid1, uid2, UID_SIS));
        h(&mut b, 0);
        h(&mut b, self.languages.len() as u16);
        h(&mut b, self.lines.len() as u16);
        h(&mut b, self.requisites.len() as u16);
        h(&mut b, 0);
        h(&mut b, 0);
        h(
            &mut b,
            if self.release == Release::Epoc6 {
                0x21
            } else {
                0
            },
        );
        h(&mut b, self.capabilities.len() as u16);
        w(&mut b, self.installer_version);
        h(&mut b, self.options);
        h(&mut b, self.kind);
        h(&mut b, self.version.0);
        h(&mut b, self.version.1);
        w(&mut b, self.variant);
        for p in [lp, fp, rp, sp, cp] {
            w(&mut b, p);
        }
        if self.release == Release::Epoc6 {
            w(&mut b, 0);
            w(&mut b, kp);
            w(&mut b, 0);
            let max: usize = self
                .lines
                .iter()
                .filter_map(|l| match l {
                    BuildLine::File(f) => f.data.iter().map(Vec::len).max(),
                    _ => None,
                })
                .sum();
            w(&mut b, max as u32);
            b.extend_from_slice(&[0; 16]);
        }
        b.extend_from_slice(&o.recs);
        b.extend_from_slice(&o.strings);
        b.extend_from_slice(&o.data);
        let crc = file_checksum(&b, 0);
        b[0x10..0x12].copy_from_slice(&crc.to_le_bytes());
        b
    }
}
