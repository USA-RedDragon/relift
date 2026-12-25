//! What the three disk image readers share: a sector with its address,
//! density, data address mark and CRC state.

/// The data address mark of a sector.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Dam {
    /// `0xFB`: normal data.
    Normal,
    /// `0xFA`: user-defined (single density only).
    Fa,
    /// `0xF9`: user-defined (single density only).
    F9,
    /// `0xF8`: deleted data; TRS-80 DOSes mark the directory this way.
    Deleted,
}

impl Dam {
    /// The mark byte.
    pub fn byte(self) -> u8 {
        match self {
            Dam::Normal => 0xFB,
            Dam::Fa => 0xFA,
            Dam::F9 => 0xF9,
            Dam::Deleted => 0xF8,
        }
    }

    /// The mark of a byte, when it is one.
    pub fn from_byte(b: u8) -> Option<Dam> {
        match b {
            0xFB => Some(Dam::Normal),
            0xFA => Some(Dam::Fa),
            0xF9 => Some(Dam::F9),
            0xF8 => Some(Dam::Deleted),
            _ => None,
        }
    }
}

/// One sector of a disk image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Sector {
    /// The physical track the sector is on.
    pub track: u8,
    /// The side, 0 or 1.
    pub side: u8,
    /// The track number in the sector's ID field.
    pub id_track: u8,
    /// The side number in the sector's ID field.
    pub id_side: u8,
    /// The sector number in the ID field.
    pub sector: u8,
    /// The size code of the ID field.
    pub size_code: u8,
    /// Double density (MFM) when set, single density (FM) when not.
    pub double_density: bool,
    /// The data address mark.
    pub dam: Dam,
    /// The ID field's CRC is right (always for formats without one).
    pub id_crc_ok: bool,
    /// The data field's CRC is right; JV3 stores its own error flag.
    pub data_crc_ok: bool,
    /// The offset of the data in the image.
    pub offset: usize,
    /// The data bytes.
    pub data: Vec<u8>,
}

/// The sector of `sectors` at `(track, side, sector)`, by the physical
/// track and side and the ID field's sector number.
pub fn find(sectors: &[Sector], track: u8, side: u8, sector: u8) -> Option<&Sector> {
    sectors
        .iter()
        .find(|s| s.track == track && s.side == side && s.sector == sector)
}

/// Counts over the sectors of an image.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Summary {
    /// Sectors.
    pub sectors: usize,
    /// Single density sectors.
    pub single_density: usize,
    /// Double density sectors.
    pub double_density: usize,
    /// Sectors with a bad ID or data CRC.
    pub crc_errors: usize,
    /// Sectors with the deleted data mark.
    pub deleted: usize,
    /// The highest physical track plus one.
    pub tracks: usize,
    /// The highest side plus one.
    pub sides: usize,
}

/// The counts of `sectors`.
pub fn summary(sectors: &[Sector]) -> Summary {
    let mut s = Summary::default();
    for x in sectors {
        s.sectors += 1;
        if x.double_density {
            s.double_density += 1;
        } else {
            s.single_density += 1;
        }
        if !x.id_crc_ok || !x.data_crc_ok {
            s.crc_errors += 1;
        }
        if x.dam == Dam::Deleted {
            s.deleted += 1;
        }
        s.tracks = s.tracks.max(usize::from(x.track) + 1);
        s.sides = s.sides.max(usize::from(x.side) + 1);
    }
    s
}
