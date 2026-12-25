//! Telling what a file is from its content, with the extension only as a
//! fallback.

use format198x_sinclair_zx_spectrum_tap as tap;

use crate::machine::{Family, Machine};
use crate::{disk, rom, snapshot};

/// What a file is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A TAP tape.
    Tap,
    /// A TZX or CDT tape.
    Tzx,
    /// A `.z80` snapshot.
    Z80,
    /// A Spectrum `.sna` snapshot.
    SnaSpectrum,
    /// A CPC `.sna` snapshot.
    SnaCpc,
    /// A CPCEMU DSK disk.
    Dsk,
    /// An Extended DSK disk.
    Edsk,
    /// A ROM image.
    Rom,
}

impl Kind {
    /// A short name.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Kind::Tap => "tap",
            Kind::Tzx => "tzx",
            Kind::Z80 => "z80",
            Kind::SnaSpectrum => "sna-spectrum",
            Kind::SnaCpc => "sna-cpc",
            Kind::Dsk => "dsk",
            Kind::Edsk => "edsk",
            Kind::Rom => "rom",
        }
    }
}

/// How the kind was decided.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Basis {
    /// A signature at the start of the file.
    Magic,
    /// The length alone, as for a 48K or 128K `.sna`.
    Length,
    /// The content checked against the format: a TAP block chain with every
    /// checksum right, a `.z80` that parses, a known ROM hash.
    Structure,
    /// Only the file extension.
    Extension,
}

/// The result of [`detect`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Detection {
    /// The kind.
    pub kind: Kind,
    /// The family the file implies, when it implies one.
    pub family: Option<Family>,
    /// The one machine the file implies, when it implies one.
    pub machine: Option<Machine>,
    /// How it was decided.
    pub basis: Basis,
}

fn at(kind: Kind, machine: Option<Machine>, basis: Basis) -> Detection {
    Detection {
        kind,
        family: machine.map(Machine::family),
        machine,
        basis,
    }
}

fn ext_of(name: &str) -> String {
    name.rsplit_once('.')
        .map(|(_, e)| e.to_ascii_lowercase())
        .unwrap_or_default()
}

/// Whether `bytes` is a TAP file: at least one block, a chain that ends
/// exactly at the end of the file, and a right checksum on every block.
#[must_use]
pub fn is_tap(bytes: &[u8]) -> bool {
    match tap::decode(bytes) {
        Ok(blocks) => {
            !blocks.is_empty() && blocks.iter().all(|b| b.parity_ok()) && !bytes.is_empty()
        }
        Err(_) => false,
    }
}

/// Decide what `bytes` is. `name` is the file name, used only when the
/// content settles nothing.
#[must_use]
pub fn detect(bytes: &[u8], name: &str) -> Option<Detection> {
    let ext = ext_of(name);
    if bytes.starts_with(b"ZXTape!\x1a") {
        let family = if ext == "cdt" {
            Some(Family::Cpc)
        } else {
            None
        };
        return Some(Detection {
            kind: Kind::Tzx,
            family,
            machine: None,
            basis: Basis::Magic,
        });
    }
    if bytes.starts_with(b"MV - SNA") {
        let machine = snapshot::from_cpc_sna(bytes).ok().map(|s| s.machine);
        return Some(Detection {
            kind: Kind::SnaCpc,
            family: Some(Family::Cpc),
            machine,
            basis: Basis::Magic,
        });
    }
    if relift_diskimg::edsk::has_magic(bytes) {
        let kind = if bytes.starts_with(b"EXTENDED") {
            Kind::Edsk
        } else {
            Kind::Dsk
        };
        let family = disk::Disk::parse(bytes)
            .ok()
            .and_then(|d| d.family.machine())
            .map(Machine::family);
        return Some(Detection {
            kind,
            family,
            machine: None,
            basis: Basis::Magic,
        });
    }
    match bytes.len() {
        49179 => return Some(at(Kind::SnaSpectrum, Some(Machine::Zx48), Basis::Length)),
        131_103 | 147_487 => {
            return Some(at(Kind::SnaSpectrum, Some(Machine::Zx128), Basis::Length));
        }
        _ => {}
    }
    if is_tap(bytes) {
        return Some(Detection {
            kind: Kind::Tap,
            family: Some(Family::Spectrum),
            machine: None,
            basis: Basis::Structure,
        });
    }
    if let Ok(s) = snapshot::from_z80(bytes) {
        return Some(at(Kind::Z80, Some(s.machine), Basis::Structure));
    }
    let id = rom::identify(bytes);
    if let Some(k) = id.known {
        return Some(Detection {
            kind: Kind::Rom,
            family: k.machines.first().map(|m| m.family()),
            machine: (k.machines.len() == 1).then(|| k.machines[0]),
            basis: Basis::Structure,
        });
    }
    let kind = match ext.as_str() {
        "tap" => Kind::Tap,
        "tzx" | "cdt" => Kind::Tzx,
        "z80" => Kind::Z80,
        "sna" => Kind::SnaSpectrum,
        "dsk" => Kind::Dsk,
        "rom" | "bin" if rom::plausible_size(bytes.len()) => Kind::Rom,
        _ => return None,
    };
    let family = match ext.as_str() {
        "cdt" => Some(Family::Cpc),
        "tap" | "tzx" | "z80" | "sna" => Some(Family::Spectrum),
        _ => None,
    };
    Some(Detection {
        kind,
        family,
        machine: None,
        basis: Basis::Extension,
    })
}
