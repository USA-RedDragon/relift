//! The replay of a Windows CE install: which file goes where in the object
//! store, which registry values and shortcuts the setup file adds, and the
//! checks of the target CPU and OS version, then the object store written
//! into a host folder.

use crate::cab::{self, Archive};
use crate::pe::{Cpu, Family};
use crate::setup::{self, CpuFamily, FileSource, Kind, Platform, RegEntry, RegValue, Setup};
use std::collections::BTreeMap;
use std::fmt;
use std::path::{Path, PathBuf};

const MAX_TREE_FILES: usize = 1 << 16;
const MAX_TREE_MEMBER: u64 = 256 << 20;

/// Why an install could not be planned or written.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    Cab(cab::Error),
    Setup(setup::Error),
    NoSetupFile,
    MissingMember { what: String },
    DuplicateNumber { number: u16 },
    CpuMismatch { setup: u32, target: &'static str },
    OsTooOld { need: (u32, u32), have: (u32, u32) },
    OsTooNew { limit: (u32, u32), have: (u32, u32) },
    BuildOutOfRange { min: u32, max: u32, have: u32 },
    PlatformUnsupported { name: String },
    Collision { first: String, second: String },
    BadPath { path: String },
    Io(String),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Cab(e) => e.fmt(f),
            Self::Setup(e) => e.fmt(f),
            Self::NoSetupFile => write!(f, "no _setup.xml or .000 setup file in the installer"),
            Self::MissingMember { what } => write!(f, "the installer has no member for {what}"),
            Self::DuplicateNumber { number } => {
                write!(f, "two members carry the file number {number:03}")
            }
            Self::CpuMismatch { setup, target } => {
                write!(
                    f,
                    "the installer is for CPU type {setup}, the target is {target}"
                )
            }
            Self::OsTooOld { need, have } => write!(
                f,
                "the installer needs Windows CE {}.{} or later, the target is {}.{}",
                need.0, need.1, have.0, have.1
            ),
            Self::OsTooNew { limit, have } => write!(
                f,
                "the installer supports Windows CE up to {}.{}, the target is {}.{}",
                limit.0, limit.1, have.0, have.1
            ),
            Self::BuildOutOfRange { min, max, have } => write!(
                f,
                "build {have} is outside the installer's range {min} to {max}"
            ),
            Self::PlatformUnsupported { name } => {
                write!(f, "the installer lists the platform {name} as unsupported")
            }
            Self::Collision { first, second } => {
                write!(f, "{first} and {second} differ only in letter case")
            }
            Self::BadPath { path } => write!(f, "the object store path {path:?} is not valid"),
            Self::Io(m) => write!(f, "cannot write the object store: {m}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<cab::Error> for Error {
    fn from(e: cab::Error) -> Self {
        Self::Cab(e)
    }
}

impl From<setup::Error> for Error {
    fn from(e: setup::Error) -> Self {
        Self::Setup(e)
    }
}

/// The device an install is checked against. A `None` field is not checked.
#[derive(Debug, Clone, Default)]
pub struct Target {
    pub cpu: Option<Cpu>,
    pub os: Option<(u32, u32, u32)>,
    pub platform_name: Option<String>,
}

#[derive(Debug, Clone, Default)]
pub struct Options {
    pub install_dir: Option<String>,
    pub platform: Platform,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct InstallFile {
    pub path: String,
    pub member: String,
    pub flags: u32,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Shortcut {
    pub path: String,
    pub target: String,
    pub target_is_dir: bool,
}

/// What an installer puts on a device, with every macro expanded.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Install {
    pub app_name: String,
    pub provider: String,
    pub install_dir: String,
    pub dirs: Vec<String>,
    pub files: Vec<InstallFile>,
    pub registry: Vec<RegEntry>,
    pub shortcuts: Vec<Shortcut>,
    pub setup_dll: Option<String>,
    pub ignored: Vec<String>,
}

/// Where the bytes of an install come from.
pub trait Source {
    fn names(&self) -> Vec<String>;

    /// # Errors
    /// When the member is missing, too large or unreadable.
    fn read(&mut self, name: &str) -> Result<Vec<u8>, Error>;
}

impl Source for Archive<'_> {
    fn names(&self) -> Vec<String> {
        self.members().iter().map(|m| m.name.clone()).collect()
    }

    fn read(&mut self, name: &str) -> Result<Vec<u8>, Error> {
        Ok(self.extract(name)?)
    }
}

/// An extracted installer folder; member names are relative paths with `/`.
pub struct Tree {
    root: PathBuf,
    files: Vec<String>,
}

impl Tree {
    /// Lists the regular files under `root`, without following links.
    ///
    /// # Errors
    /// [`Error::Io`] when the folder cannot be read or holds too many files.
    pub fn open(root: &Path) -> Result<Self, Error> {
        let mut files = Vec::new();
        let mut stack = vec![PathBuf::new()];
        while let Some(rel) = stack.pop() {
            let rd = std::fs::read_dir(root.join(&rel)).map_err(|e| Error::Io(e.to_string()))?;
            for entry in rd {
                let entry = entry.map_err(|e| Error::Io(e.to_string()))?;
                let kind = entry.file_type().map_err(|e| Error::Io(e.to_string()))?;
                let path = rel.join(entry.file_name());
                if kind.is_dir() {
                    stack.push(path);
                } else if kind.is_file() {
                    if files.len() >= MAX_TREE_FILES {
                        return Err(Error::Io("too many files".into()));
                    }
                    let name = path
                        .components()
                        .map(|c| c.as_os_str().to_string_lossy().into_owned())
                        .collect::<Vec<_>>()
                        .join("/");
                    files.push(name);
                }
            }
        }
        files.sort();
        Ok(Self {
            root: root.to_path_buf(),
            files,
        })
    }
}

impl Source for Tree {
    fn names(&self) -> Vec<String> {
        self.files.clone()
    }

    fn read(&mut self, name: &str) -> Result<Vec<u8>, Error> {
        if !self.files.iter().any(|f| f == name) {
            return Err(Error::Cab(cab::Error::NoSuchMember(name.to_string())));
        }
        let path = self.root.join(name);
        let meta = std::fs::metadata(&path).map_err(|e| Error::Io(e.to_string()))?;
        if meta.len() > MAX_TREE_MEMBER {
            return Err(Error::Cab(cab::Error::MemberTooLarge {
                name: name.to_string(),
                size: meta.len(),
                limit: MAX_TREE_MEMBER,
            }));
        }
        std::fs::read(&path).map_err(|e| Error::Io(e.to_string()))
    }
}

fn number_of(name: &str) -> Option<u16> {
    let ext = name.rsplit_once('.')?.1;
    if ext.len() == 3 && ext.bytes().all(|b| b.is_ascii_digit()) {
        ext.parse().ok()
    } else {
        None
    }
}

/// Normalizes an object store path: a leading backslash, no empty,
/// `.` or `..` parts and no characters a host folder name cannot hold.
///
/// # Errors
/// [`Error::BadPath`] for anything else.
pub fn clean_path(path: &str) -> Result<String, Error> {
    let bad = || Error::BadPath {
        path: path.to_string(),
    };
    let mut out = String::new();
    for part in path.split(['\\', '/']).filter(|p| !p.is_empty()) {
        if part == "." || part == ".." || part.chars().any(invalid_char) {
            return Err(bad());
        }
        out.push('\\');
        out.push_str(part);
    }
    if out.is_empty() {
        return Err(bad());
    }
    Ok(out)
}

fn invalid_char(c: char) -> bool {
    c.is_control() || matches!(c, ':' | '*' | '?' | '"' | '<' | '>' | '|')
}

fn check_target(s: &Setup, t: &Target) -> Result<(), Error> {
    if let Some(cpu) = t.cpu {
        let ok = matches!(
            (setup::cpu_family(s.cpu_type), cpu.family()),
            (CpuFamily::Any, _)
                | (CpuFamily::Arm, Family::Arm)
                | (CpuFamily::Mips, Family::Mips)
                | (CpuFamily::Sh, Family::Sh)
        );
        if !ok {
            return Err(Error::CpuMismatch {
                setup: s.cpu_type,
                target: cpu.name(),
            });
        }
    }
    if let Some((major, minor, build)) = t.os {
        let have = (major, minor);
        if s.os_min != (0, 0) && have < s.os_min {
            return Err(Error::OsTooOld {
                need: s.os_min,
                have,
            });
        }
        if s.os_max != (0, 0) && have > s.os_max {
            return Err(Error::OsTooNew {
                limit: s.os_max,
                have,
            });
        }
        let below = s.build_min != 0 && build < s.build_min;
        let above = s.build_max != 0 && build > s.build_max;
        if below || above {
            return Err(Error::BuildOutOfRange {
                min: s.build_min,
                max: s.build_max,
                have: build,
            });
        }
    }
    if let Some(name) = &t.platform_name
        && s.unsupported.iter().any(|u| u.eq_ignore_ascii_case(name))
    {
        return Err(Error::PlatformUnsupported { name: name.clone() });
    }
    Ok(())
}

fn default_install_dir(app: &str) -> String {
    let clean: String = app
        .chars()
        .filter(|&c| !invalid_char(c) && c != '\\' && c != '/')
        .collect();
    let clean = clean.trim();
    if clean.is_empty() || clean == "." || clean == ".." {
        "\\Program Files\\App".to_string()
    } else {
        format!("\\Program Files\\{clean}")
    }
}

fn expand_value(v: &RegValue, dir: &str, platform: Platform) -> Result<RegValue, Error> {
    Ok(match v {
        RegValue::Sz(s) => RegValue::Sz(setup::expand(s, dir, platform)?),
        RegValue::MultiSz(l) => RegValue::MultiSz(
            l.iter()
                .map(|s| setup::expand(s, dir, platform))
                .collect::<Result<_, _>>()?,
        ),
        other => other.clone(),
    })
}

fn register(seen: &mut BTreeMap<String, String>, path: &str) -> Result<(), Error> {
    if let Some(first) = seen.insert(path.to_ascii_lowercase(), path.to_string()) {
        return Err(Error::Collision {
            first,
            second: path.to_string(),
        });
    }
    Ok(())
}

impl Install {
    /// Plans an install from a read setup file and the member names of the
    /// installer.
    ///
    /// # Errors
    /// The named mismatches of CPU, OS version, build and platform; a file
    /// with no member; paths that collide in a case-insensitive file system
    /// or are not valid.
    pub fn plan(
        setup: &Setup,
        members: &[String],
        target: &Target,
        options: &Options,
    ) -> Result<Self, Error> {
        check_target(setup, target)?;
        let platform = options.platform;
        let dir = match &options.install_dir {
            Some(d) => clean_path(d)?,
            None => default_install_dir(&setup.app_name),
        };
        let mut by_number: BTreeMap<u16, &String> = BTreeMap::new();
        for m in members {
            if let Some(n) = number_of(m)
                && by_number.insert(n, m).is_some()
            {
                return Err(Error::DuplicateNumber { number: n });
            }
        }
        let mut out = Install {
            app_name: setup.app_name.clone(),
            provider: setup.provider.clone(),
            install_dir: dir.clone(),
            dirs: Vec::new(),
            files: Vec::new(),
            registry: Vec::new(),
            shortcuts: Vec::new(),
            setup_dll: None,
            ignored: setup.ignored_operations.clone(),
        };
        if setup.kind == Kind::Binary {
            out.setup_dll = by_number.get(&999).map(|m| (*m).clone());
        }
        let mut seen = BTreeMap::new();
        for d in &setup.dirs {
            let p = clean_path(&setup::expand(d, &dir, platform)?)?;
            if !out.dirs.contains(&p) {
                out.dirs.push(p);
            }
        }
        for f in &setup.files {
            let path = clean_path(&setup::expand(&f.path, &dir, platform)?)?;
            register(&mut seen, &path)?;
            let member = match &f.source {
                FileSource::Number(n) => {
                    by_number
                        .get(n)
                        .map(|m| (*m).clone())
                        .ok_or_else(|| Error::MissingMember {
                            what: format!("file number {n:03}"),
                        })?
                }
                FileSource::Name(name) => members
                    .iter()
                    .find(|m| m.eq_ignore_ascii_case(name))
                    .cloned()
                    .ok_or_else(|| Error::MissingMember { what: name.clone() })?,
            };
            if let Some((parent, _)) = path.rsplit_once('\\')
                && !parent.is_empty()
                && !out.dirs.contains(&parent.to_string())
            {
                out.dirs.push(parent.to_string());
            }
            out.files.push(InstallFile {
                path,
                member,
                flags: f.flags,
            });
        }
        for r in &setup.registry {
            let mut e = r.clone();
            e.key = setup::expand(&r.key, &dir, platform)?;
            if r.substitute {
                e.value = expand_value(&r.value, &dir, platform)?;
            }
            out.registry.push(e);
        }
        for l in &setup.links {
            let path = clean_path(&setup::expand(&l.path, &dir, platform)?)?;
            register(&mut seen, &path)?;
            out.shortcuts.push(Shortcut {
                path,
                target: setup::expand(&l.target, &dir, platform)?,
                target_is_dir: l.target_is_dir,
            });
        }
        Ok(out)
    }

    /// Finds and reads the setup file of a source, then plans the install.
    ///
    /// # Errors
    /// [`Error::NoSetupFile`] when neither `_setup.xml` nor a `.000` member
    /// exists, plus everything [`Install::plan`] reports.
    pub fn from_source(
        source: &mut dyn Source,
        target: &Target,
        options: &Options,
    ) -> Result<Self, Error> {
        let names = source.names();
        let setup = if let Some(x) = names.iter().find(|n| {
            n.rsplit('/')
                .next()
                .unwrap_or(n)
                .eq_ignore_ascii_case("_setup.xml")
        }) {
            let bytes = source.read(x)?;
            let text = String::from_utf8_lossy(&bytes)
                .trim_start_matches('\u{feff}')
                .to_string();
            setup::parse_xml(&text)?
        } else if let Some(n) = names.iter().find(|n| number_of(n) == Some(0)) {
            setup::parse_binary(&source.read(n)?)?
        } else {
            return Err(Error::NoSetupFile);
        };
        Self::plan(&setup, &names, target, options)
    }

    /// Writes the object store into `dir`: its folders, then every file
    /// from the source. Nothing is written outside `dir`.
    ///
    /// # Errors
    /// [`Error::Io`] for a host failure and the errors of the source.
    pub fn write_to(&self, dir: &Path, source: &mut dyn Source) -> Result<(), Error> {
        let host = |p: &str| {
            p.split('\\')
                .filter(|c| !c.is_empty())
                .fold(dir.to_path_buf(), |acc, c| acc.join(c))
        };
        std::fs::create_dir_all(dir).map_err(|e| Error::Io(e.to_string()))?;
        for d in &self.dirs {
            std::fs::create_dir_all(host(d)).map_err(|e| Error::Io(e.to_string()))?;
        }
        for f in &self.files {
            let bytes = source.read(&f.member)?;
            let path = host(&f.path);
            if let Some(parent) = path.parent() {
                std::fs::create_dir_all(parent).map_err(|e| Error::Io(e.to_string()))?;
            }
            relift_cache::write_if_changed(&path, &bytes).map_err(|e| Error::Io(e.to_string()))?;
        }
        Ok(())
    }
}
