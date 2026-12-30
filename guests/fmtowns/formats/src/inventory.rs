//! The executable inventory of a disc: every file of the ISO 9660 tree
//! classified by its header as DOS MZ, Phar Lap MP or P3, `.COM` or other.

use crate::error::Result;
use crate::exe::Executable;
use crate::iso9660::{Entry, Volume};

/// What a file is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Class {
    /// A DOS MZ executable.
    Mz,
    /// A Phar Lap simple-format (`MP`) executable.
    Mp,
    /// A Phar Lap extended-format (`P3`) executable.
    P3,
    /// A `.COM` file.
    Com,
    /// Anything else, or a file whose executable header is malformed.
    Other,
}

impl Class {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Class::Mz => "mz",
            Class::Mp => "mp",
            Class::P3 => "p3",
            Class::Com => "com",
            Class::Other => "other",
        }
    }
}

/// One file of the inventory.
#[derive(Clone, Debug, PartialEq)]
pub struct Item {
    /// The `/`-separated path from the root.
    pub path: String,
    /// The size in bytes.
    pub size: u32,
    /// The class.
    pub class: Class,
    /// Whether the Phar Lap header follows a DOS stub in an MZ file.
    pub bound: bool,
    /// The parsed header, for the executable classes.
    pub exe: Option<Executable>,
    /// Why the header could not be read, for a file with an executable
    /// signature whose header is malformed.
    pub problem: Option<String>,
}

fn classify(e: &Executable) -> (Class, bool) {
    match e {
        Executable::Mz(m) => match m.extender.as_deref() {
            Some(Executable::P3(_)) => (Class::P3, true),
            Some(Executable::Mp(_)) => (Class::Mp, true),
            _ => (Class::Mz, false),
        },
        Executable::Mp(_) => (Class::Mp, false),
        Executable::P3(_) => (Class::P3, false),
        Executable::Com(_) => (Class::Com, false),
    }
}

/// Identify one file of a volume.
///
/// # Errors
///
/// Only a failure to read the disc; a malformed header is reported in the
/// item.
pub fn inspect(vol: &Volume<'_>, entry: &Entry) -> Result<Item> {
    let mut item = Item {
        path: entry.path.clone(),
        size: entry.size,
        class: Class::Other,
        bound: false,
        exe: None,
        problem: None,
    };
    let found = Executable::identify(u64::from(entry.size), &entry.name, |o, n| {
        vol.read_range(entry, o, n)
    });
    match found {
        Ok(Some(e)) => {
            (item.class, item.bound) = classify(&e);
            item.exe = Some(e);
        }
        Ok(None) => {}
        Err(crate::Error::Io(k, m)) => return Err(crate::Error::Io(k, m)),
        Err(e) => item.problem = Some(e.to_string()),
    }
    Ok(item)
}

/// Classify every file of the volume, in tree order.
///
/// # Errors
///
/// The tree cannot be walked or a sector cannot be read.
pub fn inventory(vol: &Volume<'_>) -> Result<Vec<Item>> {
    let mut out = Vec::new();
    for (_, e) in vol.walk()? {
        if !e.directory {
            out.push(inspect(vol, &e)?);
        }
    }
    Ok(out)
}
