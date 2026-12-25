//! One entry point for every TRS-80 file: the kind from the extension or
//! the bytes, the parsed file, and a guess at the machine it was made for.

use crate::cas::{Cas, Content, Speed};
use crate::cmd::Cmd;
use crate::disk::{self, Sector};
use crate::dmk::{self, Dmk};
use crate::error::{Error, Result};
use crate::jv1::{self, Jv1};
use crate::jv3::{self, Jv3};

/// The file kinds this crate reads.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// A DOS `/CMD` load module.
    Cmd,
    /// A `.cas` cassette image.
    Cas,
    /// A JV1 disk image.
    Jv1,
    /// A JV3 disk image.
    Jv3,
    /// A DMK disk image.
    Dmk,
}

impl Kind {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Kind::Cmd => "cmd",
            Kind::Cas => "cas",
            Kind::Jv1 => "jv1",
            Kind::Jv3 => "jv3",
            Kind::Dmk => "dmk",
        }
    }
}

/// The machine a file was most likely made for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Machine {
    /// The Model I.
    Model1,
    /// The Model III or the Model 4 in Model III mode.
    Model3,
    /// The Model 4 in its own mode.
    Model4,
    /// Nothing in the file tells.
    Unknown,
}

impl Machine {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Machine::Model1 => "model1",
            Machine::Model3 => "model3",
            Machine::Model4 => "model4",
            Machine::Unknown => "unknown",
        }
    }
}

/// A parsed file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum File {
    /// A load module.
    Cmd(Cmd),
    /// A cassette image.
    Cas(Cas),
    /// A JV1 disk image.
    Jv1(Jv1),
    /// A JV3 disk image.
    Jv3(Jv3),
    /// A DMK disk image.
    Dmk(Dmk),
}

impl File {
    /// The kind.
    pub fn kind(&self) -> Kind {
        match self {
            File::Cmd(_) => Kind::Cmd,
            File::Cas(_) => Kind::Cas,
            File::Jv1(_) => Kind::Jv1,
            File::Jv3(_) => Kind::Jv3,
            File::Dmk(_) => Kind::Dmk,
        }
    }

    /// The sectors of a disk image; none for other files.
    pub fn sectors(&self) -> &[Sector] {
        match self {
            File::Jv1(d) => &d.sectors,
            File::Jv3(d) => &d.sectors,
            File::Dmk(d) => &d.sectors,
            File::Cmd(_) | File::Cas(_) => &[],
        }
    }

    /// The sector at `(track, side, sector)` of a disk image.
    pub fn sector(&self, track: u8, side: u8, sector: u8) -> Option<&Sector> {
        disk::find(self.sectors(), track, side, sector)
    }

    /// A guess at the machine: 1500 baud tapes are Model III or 4, Level I
    /// and JV1 are Model I, a disk whose track 0 is double density is a
    /// Model III or 4 disk and a single density one a Model I disk, and a
    /// load module with a block below `0x3800` (ROM on the Model I and III)
    /// is a Model 4 program.
    pub fn machine(&self) -> Machine {
        match self {
            File::Cas(c) => match (c.speed, c.content) {
                (Speed::High, _) => Machine::Model3,
                (Speed::Low, Content::LevelOne) => Machine::Model1,
                (Speed::Low, _) => Machine::Unknown,
            },
            File::Jv1(_) => Machine::Model1,
            File::Jv3(_) | File::Dmk(_) => {
                match self.sectors().iter().find(|s| s.track == 0 && s.side == 0) {
                    Some(s) if s.double_density => Machine::Model3,
                    Some(_) => Machine::Model1,
                    None => Machine::Unknown,
                }
            }
            File::Cmd(c) => {
                if c.blocks.iter().any(|b| b.address < 0x3800) {
                    Machine::Model4
                } else {
                    Machine::Unknown
                }
            }
        }
    }

    /// Parse `bytes` as the kind `ext` names (`cmd`, `cas`, `jv1`, `jv3`,
    /// `dmk`), or, for any other or no extension (`dsk` included), as the
    /// kind the bytes look like.
    ///
    /// # Errors
    ///
    /// The bytes are empty, match no kind, or break the rules of the kind.
    pub fn parse(bytes: &[u8], ext: Option<&str>) -> Result<File> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        match ext {
            Some("cmd") => return Cmd::parse(bytes).map(File::Cmd),
            Some("cas") => return Cas::parse(bytes).map(File::Cas),
            Some("jv1") => return Jv1::parse(bytes).map(File::Jv1),
            Some("jv3") => return Jv3::parse(bytes).map(File::Jv3),
            Some("dmk") => return Dmk::parse(bytes).map(File::Dmk),
            _ => {}
        }
        match sniff(bytes) {
            Some(Kind::Dmk) => Dmk::parse(bytes).map(File::Dmk),
            Some(Kind::Jv3) => Jv3::parse(bytes).map(File::Jv3),
            Some(Kind::Cmd) => Cmd::parse(bytes).map(File::Cmd),
            Some(Kind::Cas) => Cas::parse(bytes).map(File::Cas),
            Some(Kind::Jv1) => Jv1::parse(bytes).map(File::Jv1),
            None => Err(Error::Unsupported(
                "not a CMD, CAS, JV1, JV3 or DMK file".into(),
            )),
        }
    }
}

/// The kind the bytes look like, tried in the order DMK, JV3, CMD, CAS
/// (a cassette leader at the start), JV1 (a whole number of tracks).
pub fn sniff(bytes: &[u8]) -> Option<Kind> {
    if looks_dmk(bytes) {
        return Some(Kind::Dmk);
    }
    if looks_jv3(bytes) {
        return Some(Kind::Jv3);
    }
    if looks_cmd(bytes) {
        return Some(Kind::Cmd);
    }
    let jv1 = !bytes.is_empty() && bytes.len().is_multiple_of(jv1::TRACK_LEN);
    if let Some((_, _, leader)) = crate::cas::detect(bytes)
        && (!jv1 || leader >= 64)
    {
        return Some(Kind::Cas);
    }
    jv1.then_some(Kind::Jv1)
}

fn looks_dmk(bytes: &[u8]) -> bool {
    let Ok(h) = dmk::Header::parse(bytes) else {
        return false;
    };
    let len = usize::from(h.track_len);
    (h.write_protect == 0 || h.write_protect == dmk::WRITE_PROTECTED)
        && h.tracks > 0
        && len > dmk::TABLE_LEN
        && len <= 0x4000
        && bytes[5..12].iter().all(|&b| b == 0)
        && dmk::HEADER_LEN + usize::from(h.tracks) * h.sides() * len <= bytes.len()
}

fn looks_jv3(bytes: &[u8]) -> bool {
    if bytes.len() < jv3::HEADER_LEN {
        return false;
    }
    let wp = bytes[jv3::WRITE_PROTECT];
    if wp != 0 && wp != 0xFF {
        return false;
    }
    let mut used = 0;
    let mut seen = std::collections::BTreeSet::new();
    for e in bytes[..jv3::WRITE_PROTECT].as_chunks::<3>().0 {
        if e[0] == jv3::FREE {
            continue;
        }
        if e[0] >= 96 || !seen.insert((e[0], e[2] & jv3::FLAG_SIDE, e[1])) {
            return false;
        }
        used += 1;
    }
    used > 0 && Jv3::parse(bytes).is_ok()
}

fn looks_cmd(bytes: &[u8]) -> bool {
    matches!(bytes.first(), Some(0x01 | 0x05 | 0x1F))
        && Cmd::parse(bytes).is_ok_and(|c| c.transfer.is_some() && !c.blocks.is_empty())
}
