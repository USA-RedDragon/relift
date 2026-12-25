//! The Windows CE setup file of an installer CAB: the binary `.000` file
//! (`MSCE`) and the provisioning `_setup.xml` of Windows Mobile 5 and later,
//! both read into one [`Setup`], plus the CE path macros.

use std::fmt;

const HEADER_LEN: usize = 100;
const MAX_ENTRIES: usize = 1 << 15;
const MAX_XML_NODES: u32 = 1 << 18;

/// Why a setup file was refused.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    BadSignature,
    Truncated { what: &'static str },
    BadOffset { section: &'static str },
    BadCount { section: &'static str },
    UnknownString { id: u16 },
    UnknownDir { id: u16 },
    UnknownHive { id: u16 },
    UnknownFile { id: u16 },
    UnknownBaseDir { id: u16 },
    UnterminatedList { section: &'static str },
    BadRegistryData { key: String },
    Xml(String),
    BadXml { what: &'static str },
    BadValue { name: String },
    UndefinedMacro { name: String },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::BadSignature => write!(f, "the setup file does not start with MSCE"),
            Self::Truncated { what } => write!(f, "the setup file ends inside {what}"),
            Self::BadOffset { section } => {
                write!(f, "the {section} offset points outside the setup file")
            }
            Self::BadCount { section } => write!(f, "the {section} count cannot fit the file"),
            Self::UnknownString { id } => write!(f, "string id {id} is not in the string table"),
            Self::UnknownDir { id } => write!(f, "directory id {id} is not in the DIRS section"),
            Self::UnknownHive { id } => write!(f, "hive id {id} is not in the REGHIVES section"),
            Self::UnknownFile { id } => write!(f, "file id {id} is not in the FILES section"),
            Self::UnknownBaseDir { id } => write!(f, "link base directory {id} is not 0 to 17"),
            Self::UnterminatedList { section } => {
                write!(f, "a string id list of {section} has no terminating zero")
            }
            Self::BadRegistryData { key } => write!(f, "the registry data of {key} is malformed"),
            Self::Xml(m) => write!(f, "the setup XML cannot be parsed: {m}"),
            Self::BadXml { what } => write!(f, "the setup XML is malformed: {what}"),
            Self::BadValue { name } => write!(f, "the value of {name} is malformed"),
            Self::UndefinedMacro { name } => {
                write!(f, "the path macro {name} is not defined on this platform")
            }
        }
    }
}

impl std::error::Error for Error {}

/// Which standard directory table applies.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub enum Platform {
    HandheldPc,
    PocketPc2000,
    #[default]
    PocketPc2002AndLater,
}

/// The path of `%CEn%`, for the platform, or `None` where it is undefined.
#[must_use]
pub fn standard_dir(n: u8, platform: Platform) -> Option<&'static str> {
    let hpc = match n {
        1 => "\\Program Files",
        2 => "\\Windows",
        3 => "\\Windows\\Desktop",
        4 => "\\Windows\\StartUp",
        5 => "\\My Documents",
        6 => "\\Program Files\\Accessories",
        7 => "\\Program Files\\Communications",
        8 => "\\Program Files\\Games",
        9 => "\\Program Files\\Pocket Outlook",
        10 => "\\Program Files\\Office",
        11 => "\\Windows\\Programs",
        12 => "\\Windows\\Programs\\Accessories",
        13 => "\\Windows\\Programs\\Communications",
        14 => "\\Windows\\Programs\\Games",
        15 => "\\Windows\\Fonts",
        16 => "\\Windows\\Recent",
        17 => "\\Windows\\Favorites",
        _ => return None,
    };
    match platform {
        Platform::HandheldPc => Some(hpc),
        Platform::PocketPc2000 | Platform::PocketPc2002AndLater => {
            let ppc = match n {
                3 | 9 | 10 | 16 => return None,
                11 => "\\Windows\\Start Menu\\Programs",
                12 => "\\Windows\\Start Menu\\Accessories",
                13 => "\\Windows\\Start Menu\\Communications",
                14 => "\\Windows\\Start Menu\\Games",
                17 => "\\Windows\\Start Menu",
                _ => hpc,
            };
            if platform == Platform::PocketPc2002AndLater && matches!(n, 6..=8 | 12 | 13) {
                return None;
            }
            Some(ppc)
        }
    }
}

/// Replaces `%CEn%` and `%InstallDir%` in a path or value.
///
/// # Errors
/// [`Error::UndefinedMacro`] for an unknown macro or one the platform lacks.
pub fn expand(text: &str, install_dir: &str, platform: Platform) -> Result<String, Error> {
    let mut out = String::new();
    let mut rest = text;
    while let Some(start) = rest.find('%') {
        out.push_str(&rest[..start]);
        let tail = &rest[start + 1..];
        let Some(end) = tail.find('%') else {
            out.push_str(&rest[start..]);
            return Ok(out);
        };
        let name = &tail[..end];
        let replacement = if name.eq_ignore_ascii_case("InstallDir") {
            Some(install_dir)
        } else if let Some(n) = name
            .get(..2)
            .filter(|p| p.eq_ignore_ascii_case("CE"))
            .and_then(|_| name[2..].parse::<u8>().ok())
        {
            Some(
                standard_dir(n, platform).ok_or_else(|| Error::UndefinedMacro {
                    name: format!("%{name}%"),
                })?,
            )
        } else {
            None
        };
        match replacement {
            Some(r) => {
                out.push_str(r);
                rest = &tail[end + 1..];
            }
            None => {
                out.push('%');
                rest = tail;
            }
        }
    }
    out.push_str(rest);
    Ok(out)
}

/// The processor families a setup CPU type can name.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CpuFamily {
    Any,
    Sh,
    X86,
    PowerPc,
    Motorola,
    Arm,
    Mips,
    Alpha,
    Unknown,
}

/// The family of a setup `.000` CPU type value.
///
/// coverage: wince/machines setup.0 setup.103 setup.104 setup.386 setup.486 setup.586 setup.601 setup.603 setup.604 setup.620 setup.821 setup.1824 setup.2080 setup.2336 setup.2577 setup.4000 setup.10003 setup.10004 setup.10005 setup.21064 setup.70001
#[must_use]
pub fn cpu_family(cpu_type: u32) -> CpuFamily {
    match cpu_type {
        0 => CpuFamily::Any,
        103 | 104 | 10003 | 10004 | 10005 => CpuFamily::Sh,
        386 | 486 | 586 => CpuFamily::X86,
        601 | 603 | 604 | 620 => CpuFamily::PowerPc,
        821 => CpuFamily::Motorola,
        1824 | 2080 | 2336 | 2577 | 70001 => CpuFamily::Arm,
        4000 => CpuFamily::Mips,
        21064 => CpuFamily::Alpha,
        _ => CpuFamily::Unknown,
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Hive {
    ClassesRoot,
    CurrentUser,
    LocalMachine,
    Users,
}

impl Hive {
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Self::ClassesRoot => "HKCR",
            Self::CurrentUser => "HKCU",
            Self::LocalMachine => "HKLM",
            Self::Users => "HKU",
        }
    }

    #[must_use]
    pub fn parse(text: &str) -> Option<Self> {
        match text.to_ascii_uppercase().as_str() {
            "HKCR" | "HKEY_CLASSES_ROOT" => Some(Self::ClassesRoot),
            "HKCU" | "HKEY_CURRENT_USER" => Some(Self::CurrentUser),
            "HKLM" | "HKEY_LOCAL_MACHINE" => Some(Self::LocalMachine),
            "HKU" | "HKEY_USERS" => Some(Self::Users),
            _ => None,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RegValue {
    Dword(u32),
    Sz(String),
    MultiSz(Vec<String>),
    Binary(Vec<u8>),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RegEntry {
    pub hive: Hive,
    pub key: String,
    pub name: String,
    pub value: RegValue,
    pub no_clobber: bool,
    pub substitute: bool,
}

/// Where a file's bytes are in the installer.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum FileSource {
    Number(u16),
    Name(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileEntry {
    pub path: String,
    pub source: FileSource,
    pub flags: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Link {
    pub path: String,
    pub target: String,
    pub target_is_dir: bool,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Kind {
    Binary,
    Xml,
}

/// A setup file read into one shape. Paths still carry `%CEn%` and
/// `%InstallDir%`; [`expand`] resolves them.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Setup {
    pub kind: Kind,
    pub app_name: String,
    pub provider: String,
    pub unsupported: Vec<String>,
    pub cpu_type: u32,
    pub os_min: (u32, u32),
    pub os_max: (u32, u32),
    pub build_min: u32,
    pub build_max: u32,
    pub dirs: Vec<String>,
    pub files: Vec<FileEntry>,
    pub registry: Vec<RegEntry>,
    pub links: Vec<Link>,
    pub ignored_operations: Vec<String>,
}

impl Setup {
    fn empty(kind: Kind) -> Self {
        Self {
            kind,
            app_name: String::new(),
            provider: String::new(),
            unsupported: Vec::new(),
            cpu_type: 0,
            os_min: (0, 0),
            os_max: (0, 0),
            build_min: 0,
            build_max: 0,
            dirs: Vec::new(),
            files: Vec::new(),
            registry: Vec::new(),
            links: Vec::new(),
            ignored_operations: Vec::new(),
        }
    }
}

fn latin1(b: &[u8]) -> String {
    b.iter().map(|&c| c as char).collect()
}

fn c_string(b: &[u8]) -> String {
    let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
    latin1(&b[..end])
}

struct Reader<'a> {
    d: &'a [u8],
    at: usize,
    what: &'static str,
}

impl<'a> Reader<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8], Error> {
        let end = self
            .at
            .checked_add(n)
            .filter(|&e| e <= self.d.len())
            .ok_or(Error::Truncated { what: self.what })?;
        let s = &self.d[self.at..end];
        self.at = end;
        Ok(s)
    }

    fn u16(&mut self) -> Result<u16, Error> {
        let b = self.take(2)?;
        Ok(u16::from_le_bytes([b[0], b[1]]))
    }

    fn u32(&mut self) -> Result<u32, Error> {
        let b = self.take(4)?;
        Ok(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }
}

fn le16(d: &[u8], at: usize) -> usize {
    usize::from(u16::from_le_bytes([d[at], d[at + 1]]))
}

fn le32(d: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([d[at], d[at + 1], d[at + 2], d[at + 3]])
}

fn blob<'a>(d: &'a [u8], off: usize, len: usize, section: &'static str) -> Result<&'a [u8], Error> {
    off.checked_add(len)
        .and_then(|e| d.get(off..e))
        .ok_or(Error::BadOffset { section })
}

struct Strings(Vec<(u16, String)>);

impl Strings {
    fn get(&self, id: u16) -> Result<&str, Error> {
        self.0
            .iter()
            .find(|(i, _)| *i == id)
            .map(|(_, s)| s.as_str())
            .ok_or(Error::UnknownString { id })
    }

    fn join(&self, ids: &[u16]) -> Result<String, Error> {
        let mut parts = Vec::new();
        for &i in ids {
            parts.push(self.get(i)?);
        }
        Ok(parts.join("\\"))
    }
}

fn id_list(r: &mut Reader<'_>, len: usize, section: &'static str) -> Result<Vec<u16>, Error> {
    let raw = r.take(len)?;
    let mut out = Vec::new();
    for c in raw.as_chunks::<2>().0 {
        let v = u16::from_le_bytes([c[0], c[1]]);
        if v == 0 {
            return Ok(out);
        }
        out.push(v);
    }
    Err(Error::UnterminatedList { section })
}

fn section<'a>(
    d: &'a [u8],
    count: usize,
    off: usize,
    min_entry: usize,
    name: &'static str,
) -> Result<Reader<'a>, Error> {
    if count > MAX_ENTRIES || count.saturating_mul(min_entry) > d.len() {
        return Err(Error::BadCount { section: name });
    }
    if count > 0 && off > d.len() {
        return Err(Error::BadOffset { section: name });
    }
    Ok(Reader {
        d,
        at: off.min(d.len()),
        what: name,
    })
}

/// Reads the binary `.000` setup file.
///
/// # Errors
/// A named [`Error`] for a missing signature, a section offset or count that
/// does not fit the file, a dangling string, directory, hive or file id and
/// malformed registry data.
pub fn parse_binary(d: &[u8]) -> Result<Setup, Error> {
    if d.len() < 4 || &d[..4] != b"MSCE" {
        return Err(Error::BadSignature);
    }
    if d.len() < HEADER_LEN {
        return Err(Error::Truncated { what: "the header" });
    }
    let mut s = Setup::empty(Kind::Binary);
    s.cpu_type = le32(d, 20);
    s.os_min = (le32(d, 24), le32(d, 28));
    s.os_max = (le32(d, 32), le32(d, 36));
    s.build_min = le32(d, 40);
    s.build_max = le32(d, 44);
    let (n_str, n_dir, n_file, n_hive, n_key, n_link) = (
        le16(d, 48),
        le16(d, 50),
        le16(d, 52),
        le16(d, 54),
        le16(d, 56),
        le16(d, 58),
    );
    let off = |at: usize| le32(d, at) as usize;
    s.app_name = c_string(blob(d, le16(d, 84), le16(d, 86), "APPNAME")?);
    s.provider = c_string(blob(d, le16(d, 88), le16(d, 90), "PROVIDER")?);
    let unsupported = blob(d, le16(d, 92), le16(d, 94), "UNSUPPORTED")?;
    for part in unsupported.split(|&b| b == 0) {
        if part.is_empty() {
            break;
        }
        s.unsupported.push(latin1(part));
    }

    let mut r = section(d, n_str, off(60), 4, "STRINGS")?;
    r.what = "the STRINGS section";
    let mut strings = Strings(Vec::new());
    for _ in 0..n_str {
        let id = r.u16()?;
        let len = usize::from(r.u16()?);
        strings.0.push((id, c_string(r.take(len)?)));
    }

    let mut r = section(d, n_dir, off(64), 4, "DIRS")?;
    r.what = "the DIRS section";
    let mut dirs: Vec<(u16, String)> = Vec::new();
    for _ in 0..n_dir {
        let id = r.u16()?;
        let len = usize::from(r.u16()?);
        let ids = id_list(&mut r, len, "DIRS")?;
        dirs.push((id, strings.join(&ids)?));
    }
    let dir_path = |id: u16| -> Result<String, Error> {
        if id == 0 {
            return Ok("%InstallDir%".to_string());
        }
        dirs.iter()
            .find(|(i, _)| *i == id)
            .map(|(_, p)| p.clone())
            .ok_or(Error::UnknownDir { id })
    };
    s.dirs = dirs.iter().map(|(_, p)| p.clone()).collect();

    let mut r = section(d, n_file, off(68), 12, "FILES")?;
    r.what = "the FILES section";
    let mut ids: Vec<(u16, String)> = Vec::new();
    for _ in 0..n_file {
        let id = r.u16()?;
        let dir = r.u16()?;
        let _again = r.u16()?;
        let flags = r.u32()?;
        let len = usize::from(r.u16()?);
        let name = c_string(r.take(len)?);
        let path = format!("{}\\{}", dir_path(dir)?, name);
        ids.push((id, path.clone()));
        s.files.push(FileEntry {
            path,
            source: FileSource::Number(id),
            flags,
        });
    }

    let mut r = section(d, n_hive, off(72), 8, "REGHIVES")?;
    r.what = "the REGHIVES section";
    let mut hives: Vec<(u16, Hive, String)> = Vec::new();
    for _ in 0..n_hive {
        let id = r.u16()?;
        let root = r.u16()?;
        let _unknown = r.u16()?;
        let len = usize::from(r.u16()?);
        let list = id_list(&mut r, len, "REGHIVES")?;
        let hive = match root {
            1 => Hive::ClassesRoot,
            2 => Hive::CurrentUser,
            3 => Hive::LocalMachine,
            4 => Hive::Users,
            _ => return Err(Error::UnknownHive { id }),
        };
        hives.push((id, hive, strings.join(&list)?));
    }

    let mut r = section(d, n_key, off(76), 10, "REGKEYS")?;
    r.what = "the REGKEYS section";
    for _ in 0..n_key {
        let _id = r.u16()?;
        let hive_id = r.u16()?;
        let substitute = r.u16()? != 0;
        let flags = r.u32()?;
        let len = usize::from(r.u16()?);
        let data = r.take(len)?;
        let (_, hive, key) = hives
            .iter()
            .find(|(i, _, _)| *i == hive_id)
            .ok_or(Error::UnknownHive { id: hive_id })?;
        let nul = data
            .iter()
            .position(|&b| b == 0)
            .ok_or_else(|| Error::BadRegistryData { key: key.clone() })?;
        let name = latin1(&data[..nul]);
        let payload = &data[nul + 1..];
        let value = match flags & 0x0001_0001 {
            0x0001_0001 => {
                let b: [u8; 4] = payload
                    .get(..4)
                    .and_then(|p| p.try_into().ok())
                    .ok_or_else(|| Error::BadRegistryData { key: key.clone() })?;
                RegValue::Dword(u32::from_le_bytes(b))
            }
            0 => RegValue::Sz(c_string(payload)),
            0x0001_0000 => {
                let mut list = Vec::new();
                for part in payload.split(|&b| b == 0) {
                    if part.is_empty() {
                        break;
                    }
                    list.push(latin1(part));
                }
                RegValue::MultiSz(list)
            }
            _ => RegValue::Binary(payload.to_vec()),
        };
        s.registry.push(RegEntry {
            hive: *hive,
            key: key.clone(),
            name,
            value,
            no_clobber: flags & 2 != 0,
            substitute,
        });
    }

    let mut r = section(d, n_link, off(80), 12, "LINKS")?;
    r.what = "the LINKS section";
    for _ in 0..n_link {
        let _id = r.u16()?;
        let _unknown = r.u16()?;
        let base = r.u16()?;
        let target = r.u16()?;
        let kind = r.u16()?;
        let len = usize::from(r.u16()?);
        let list = id_list(&mut r, len, "LINKS")?;
        let base_path = match base {
            0 => "%InstallDir%".to_string(),
            1..=17 => format!("%CE{base}%"),
            _ => return Err(Error::UnknownBaseDir { id: base }),
        };
        let target_is_dir = kind == 0;
        let target_path = if target_is_dir {
            dir_path(target)?
        } else {
            ids.iter()
                .find(|(i, _)| *i == target)
                .map(|(_, p)| p.clone())
                .ok_or(Error::UnknownFile { id: target })?
        };
        s.links.push(Link {
            path: format!("{}\\{}", base_path, strings.join(&list)?),
            target: target_path,
            target_is_dir,
        });
    }
    Ok(s)
}

fn parse_version(text: &str, name: &str) -> Result<(u32, u32), Error> {
    let bad = || Error::BadValue {
        name: name.to_string(),
    };
    let t = text.trim();
    let (a, b) = t.split_once('.').unwrap_or((t, "0"));
    Ok((
        a.trim().parse().map_err(|_| bad())?,
        b.trim().parse().map_err(|_| bad())?,
    ))
}

fn parse_number(text: &str, name: &str) -> Result<u32, Error> {
    let t = text.trim();
    let r = match t.strip_prefix("0x").or_else(|| t.strip_prefix("0X")) {
        Some(h) => u32::from_str_radix(h, 16),
        None => t.parse(),
    };
    r.map_err(|_| Error::BadValue {
        name: name.to_string(),
    })
}

fn parse_hex_bytes(text: &str, name: &str) -> Result<Vec<u8>, Error> {
    let bad = || Error::BadValue {
        name: name.to_string(),
    };
    let clean: Vec<u8> = text
        .bytes()
        .filter(|b| !b.is_ascii_whitespace() && *b != b',')
        .collect();
    if !clean.len().is_multiple_of(2) {
        return Err(bad());
    }
    clean
        .as_chunks::<2>()
        .0
        .iter()
        .map(|p| {
            let s = std::str::from_utf8(p).map_err(|_| bad())?;
            u8::from_str_radix(s, 16).map_err(|_| bad())
        })
        .collect()
}

type Node<'a, 'b> = roxmltree::Node<'a, 'b>;

fn kind_of<'a>(n: Node<'a, '_>) -> &'a str {
    n.attribute("type").unwrap_or("")
}

fn parms<'a, 'b>(
    n: Node<'a, 'b>,
) -> impl Iterator<Item = (&'a str, &'a str, Option<&'a str>)> + use<'a, 'b> {
    n.children().filter(|c| c.has_tag_name("parm")).map(|c| {
        (
            c.attribute("name").unwrap_or(""),
            c.attribute("value").unwrap_or(""),
            c.attribute("datatype"),
        )
    })
}

fn parm<'a>(n: Node<'a, '_>, name: &str) -> Option<&'a str> {
    parms(n)
        .find(|(k, _, _)| k.eq_ignore_ascii_case(name))
        .map(|(_, v, _)| v)
}

fn chars<'a, 'b>(n: Node<'a, 'b>) -> impl Iterator<Item = Node<'a, 'b>> {
    n.children().filter(|c| c.has_tag_name("characteristic"))
}

fn xml_value(value: &str, datatype: Option<&str>, name: &str) -> Result<RegValue, Error> {
    let dt = datatype.unwrap_or("string").to_ascii_lowercase();
    match dt.as_str() {
        "string" => Ok(RegValue::Sz(value.to_string())),
        "integer" => Ok(RegValue::Dword(parse_number(value, name)?)),
        "boolean" => Ok(RegValue::Dword(u32::from(
            value.eq_ignore_ascii_case("true") || value == "1",
        ))),
        "multiplestring" => Ok(RegValue::MultiSz(
            value
                .split('\u{F000}')
                .filter(|p| !p.is_empty())
                .map(str::to_string)
                .collect(),
        )),
        "binary" => Ok(RegValue::Binary(parse_hex_bytes(value, name)?)),
        _ => Err(Error::BadValue {
            name: name.to_string(),
        }),
    }
}

/// Reads the provisioning `_setup.xml` of Windows Mobile 5 and later.
///
/// # Errors
/// [`Error::Xml`] for text that is not bounded well-formed XML (no DTD, a
/// node limit), [`Error::BadXml`] and [`Error::BadValue`] for the setup
/// elements it understands but cannot read.
pub fn parse_xml(text: &str) -> Result<Setup, Error> {
    let options = roxmltree::ParsingOptions {
        allow_dtd: false,
        nodes_limit: MAX_XML_NODES,
        entity_resolver: None,
    };
    let doc = roxmltree::Document::parse_with_options(text, options)
        .map_err(|e| Error::Xml(e.to_string()))?;
    let root = doc.root_element();
    if !root.has_tag_name("wap-provisioningdoc") {
        return Err(Error::BadXml {
            what: "the root element is not wap-provisioningdoc",
        });
    }
    let mut s = Setup::empty(Kind::Xml);
    for top in chars(root) {
        match kind_of(top) {
            "Install" => {
                for (k, v, _) in parms(top) {
                    match k.to_ascii_lowercase().as_str() {
                        "osversionmin" => s.os_min = parse_version(v, k)?,
                        "osversionmax" => s.os_max = parse_version(v, k)?,
                        "buildnumbermin" => s.build_min = parse_number(v, k)?,
                        "buildnumbermax" => s.build_max = parse_number(v, k)?,
                        "appname" => s.app_name = v.to_string(),
                        "provider" => s.provider = v.to_string(),
                        _ => {}
                    }
                }
            }
            "FileOperation" => file_operations(top, &mut s)?,
            "Registry" => {
                for key in chars(top) {
                    registry_key(key, &mut s)?;
                }
            }
            other => s.ignored_operations.push(other.to_string()),
        }
    }
    Ok(s)
}

fn file_operations(top: Node<'_, '_>, s: &mut Setup) -> Result<(), Error> {
    for dir in chars(top) {
        let dir_path = kind_of(dir).trim_end_matches('\\').to_string();
        if dir_path.is_empty() {
            return Err(Error::BadXml {
                what: "a FileOperation directory has no path",
            });
        }
        for op in chars(dir) {
            let name = kind_of(op);
            if name == "MakeDir" {
                if !s.dirs.contains(&dir_path) {
                    s.dirs.push(dir_path.clone());
                }
                continue;
            }
            let target = format!("{dir_path}\\{name}");
            for sub in chars(op) {
                match kind_of(sub) {
                    "Extract" => {
                        let source = parm(sub, "Source").ok_or(Error::BadXml {
                            what: "an Extract has no Source",
                        })?;
                        s.files.push(FileEntry {
                            path: target.clone(),
                            source: FileSource::Name(source.to_string()),
                            flags: 0,
                        });
                    }
                    "Shortcut" => {
                        let to = parm(sub, "Source").or_else(|| parm(sub, "Target")).ok_or(
                            Error::BadXml {
                                what: "a Shortcut has no Source",
                            },
                        )?;
                        s.links.push(Link {
                            path: target.clone(),
                            target: to.to_string(),
                            target_is_dir: false,
                        });
                    }
                    other => s.ignored_operations.push(format!("FileOperation:{other}")),
                }
            }
        }
    }
    Ok(())
}

fn registry_key(key: Node<'_, '_>, s: &mut Setup) -> Result<(), Error> {
    let path = kind_of(key);
    let (root, rest) = path.split_once('\\').unwrap_or((path, ""));
    let hive = Hive::parse(root).ok_or(Error::BadXml {
        what: "a registry key does not start with a hive",
    })?;
    for (k, v, dt) in parms(key) {
        let name = if k == "@" { "" } else { k };
        s.registry.push(RegEntry {
            hive,
            key: rest.to_string(),
            name: name.to_string(),
            value: xml_value(v, dt, k)?,
            no_clobber: false,
            substitute: true,
        });
    }
    Ok(())
}
