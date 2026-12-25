//! The inputs: a GEMDOS executable relocated at a chosen address, an
//! executable boot sector, and the boot sector and `AUTO` programs of a
//! FAT12 volume.

use std::fmt;
use std::ops::Range;

use relift_atarist_formats::boot::BootSector;
use relift_atarist_formats::{Fat, Image, Kind, Program, Volume, detect};

/// Where the units load.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Config {
    /// The base page of a GEMDOS program; its text starts `$100` above.
    pub basepage: u32,
    /// Where TOS loads an executable boot sector.
    pub boot_base: u32,
    /// The most rounds of seeding installed handlers as roots.
    pub rounds: u32,
}

impl Default for Config {
    fn default() -> Config {
        Config {
            basepage: 0x1_0000,
            boot_base: 0x1_0000,
            rounds: 4,
        }
    }
}

/// What a unit is.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum UnitKind {
    /// A GEMDOS executable.
    Program,
    /// An executable boot sector.
    Boot,
}

impl UnitKind {
    /// The name in the report.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            UnitKind::Program => "program",
            UnitKind::Boot => "boot sector",
        }
    }
}

/// One piece of code as loaded: its bytes at their address.
#[derive(Clone, Debug)]
pub struct Unit {
    /// The file path on the volume, or the input name.
    pub name: String,
    /// What it is.
    pub kind: UnitKind,
    /// The address of `image[0]`.
    pub base: u32,
    /// The loaded bytes with every fixup applied.
    pub image: Vec<u8>,
    /// The addresses of the text segment.
    pub text: Range<u32>,
    /// The addresses of the data segment, after the text.
    pub data: Range<u32>,
    /// The entry address.
    pub entry: u32,
    /// The relocated longs that point into the text, as addresses.
    pub pointers: Vec<u32>,
    /// Whether the unit runs in supervisor mode when it starts.
    pub supervisor: bool,
}

/// Why an input gives no units.
#[derive(Debug, PartialEq, Eq)]
pub enum Error {
    /// The input does not parse.
    Format(relift_atarist_formats::Error),
    /// A kind of input the discovery does not read.
    Unsupported(&'static str),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Format(e) => e.fmt(f),
            Error::Unsupported(s) => write!(f, "{s}"),
        }
    }
}

impl std::error::Error for Error {}

impl From<relift_atarist_formats::Error> for Error {
    fn from(e: relift_atarist_formats::Error) -> Error {
        Error::Format(e)
    }
}

fn be32(b: &[u8], at: usize) -> u32 {
    u32::from_be_bytes([b[at], b[at + 1], b[at + 2], b[at + 3]])
}

fn program(name: &str, p: &Program, basepage: u32, supervisor: bool) -> Unit {
    let start = basepage.wrapping_add(0x100);
    let image = p.relocate(start);
    let text = start..start.wrapping_add(p.text_len);
    let data = text.end..text.end.wrapping_add(p.data_len);
    let mut pointers: Vec<u32> = p
        .relocations
        .iter()
        .map(|&at| be32(&image, at as usize))
        .filter(|v| text.contains(v) && v % 2 == 0)
        .collect();
    pointers.sort_unstable();
    pointers.dedup();
    Unit {
        name: name.to_string(),
        kind: UnitKind::Program,
        base: start,
        image,
        text: text.clone(),
        data,
        entry: text.start,
        pointers,
        supervisor,
    }
}

fn boot(sector: &[u8], base: u32) -> Option<Unit> {
    let b = BootSector::parse(sector).ok()?;
    if !b.executable {
        return None;
    }
    let image = sector[..512].to_vec();
    let entry = match (image[0], image[1]) {
        (0x60, 0) => {
            let d = i16::from_be_bytes([image[2], image[3]]);
            2i64 + i64::from(d)
        }
        (0x60, 0xFF) => return None,
        (0x60, d) => 2 + i64::from(d as i8),
        _ => return None,
    };
    let entry = u32::try_from(entry)
        .ok()
        .filter(|e| *e < 512 && e % 2 == 0)?;
    Some(Unit {
        name: "boot sector".into(),
        kind: UnitKind::Boot,
        base,
        image,
        text: base + 0x1E..base + 512,
        data: base + 512..base + 512,
        entry: base + entry,
        pointers: Vec::new(),
        supervisor: true,
    })
}

fn is_auto_program(path: &str) -> bool {
    let up = path.to_ascii_uppercase();
    up.starts_with("AUTO/") && up.ends_with(".PRG") && !up[5..].contains('/')
}

/// The units of an input: the program of a GEMDOS executable; the boot
/// sector, when TOS would run it, and every `AUTO/*.PRG` of a volume.
///
/// # Errors
///
/// The input does not parse, or is a cartridge or a TOS ROM.
pub fn units(bytes: &[u8], config: Config) -> Result<Vec<Unit>, Error> {
    match detect::parse(bytes, None)? {
        Image::Program(p) => Ok(vec![program("program", &p, config.basepage, false)]),
        Image::Volume(v) => volume(&v, bytes, config),
        Image::Cartridge(_) => Err(Error::Unsupported("cartridges are not analysed yet")),
        Image::Tos(_) => Err(Error::Unsupported("TOS ROMs are not analysed")),
    }
}

fn volume(v: &Volume<'_>, bytes: &[u8], config: Config) -> Result<Vec<Unit>, Error> {
    let mut out = Vec::new();
    if let Some(u) = boot(bytes, config.boot_base) {
        out.push(u);
    }
    let fat = Fat::open(v, v.geometry.tracks)?;
    for (path, e) in fat.walk()? {
        if e.is_dir() || !is_auto_program(&path) {
            continue;
        }
        let file = fat.read(&path)?;
        if let Image::Program(p) = detect::parse(&file, Some(Kind::Program))? {
            out.push(program(&path, &p, config.basepage, false));
        }
    }
    Ok(out)
}
