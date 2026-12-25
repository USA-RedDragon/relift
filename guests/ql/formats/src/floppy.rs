//! QDOS level-2 floppy images (`QL5A` double density, `QL5B` high
//! density): raw 512-byte sectors, track by track with the two sides
//! interleaved. Sector 0 starts the map: the id, the medium name, the
//! counts, the geometry, the logical-to-physical sector table and then one
//! three-byte entry per allocation group (12 bits of file number, 12 bits
//! of the group's index in that file). File 0 is the directory; file 0xf80
//! is the map itself. A logical sector `l` lies on cylinder `l / scyl`,
//! at table byte `t = lgph[l % scyl]` (bit 7 the side, the rest the sector
//! on the track before the per-cylinder skew `soff`).

use crate::error::{Error, Result};
use crate::header::HEADER_LEN;
use crate::mdv::{Entry, directory, find};

/// The bytes of a sector.
pub const SECTOR_LEN: usize = 512;
/// The offset of the first map entry.
pub const MAP_START: usize = 0x60;
/// The map file number.
pub const FILE_MAP: u16 = 0xf80;

/// Which id the first sector carries.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Variant {
    /// `QL5A`: a physical-to-logical table follows the logical one.
    Ql5a,
    /// `QL5B`: the logical table alone, up to 36 entries.
    Ql5b,
}

/// What a map entry says about a group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Group {
    /// Group `block` of file `file`.
    File {
        /// The file number (0 the directory).
        file: u16,
        /// The group's index in the file.
        block: u16,
    },
    /// The map.
    Map(u16),
    /// Free.
    Free,
    /// Bad or absent.
    Unusable(u8),
}

/// A QL5A or QL5B floppy image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Floppy {
    /// The id.
    pub variant: Variant,
    /// The medium name, ten bytes, space padded.
    pub name: [u8; 10],
    /// The medium's random word.
    pub random: u16,
    /// The update count.
    pub updates: u32,
    /// Free sectors.
    pub free: u16,
    /// Good sectors.
    pub good: u16,
    /// Total sectors.
    pub total: u16,
    /// Sectors per track.
    pub per_track: u16,
    /// Sectors per cylinder (both sides).
    pub per_cylinder: u16,
    /// Cylinders.
    pub cylinders: u16,
    /// Sectors per allocation group.
    pub per_group: u16,
    /// The end of the directory (sector in its high word, byte in its low).
    pub end_of_dir: u32,
    /// The skew in sectors from one cylinder to the next.
    pub skew: u16,
    /// The logical-to-physical sector table of one cylinder.
    pub lgph: Vec<u8>,
    /// The map entries by group.
    pub groups: Vec<Group>,
    bytes: Vec<u8>,
}

fn be16(b: &[u8], at: usize) -> u16 {
    u16::from_be_bytes([b[at], b[at + 1]])
}

impl Floppy {
    /// Read an image.
    ///
    /// coverage: ql/formats flp.id flp.header flp.geometry flp.map
    ///
    /// # Errors
    ///
    /// No id, geometry that does not fit the image, or a map past it.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() < SECTOR_LEN || !bytes.len().is_multiple_of(SECTOR_LEN) {
            return Err(Error::BadSize {
                what: "floppy image of 512-byte sectors",
                len: bytes.len(),
            });
        }
        let variant = match &bytes[0..4] {
            b"QL5A" => Variant::Ql5a,
            b"QL5B" => Variant::Ql5b,
            _ => return Err(Error::NotQl5),
        };
        let mut name = [0u8; 10];
        name.copy_from_slice(&bytes[4..14]);
        let per_track = be16(bytes, 0x1a);
        let per_cylinder = be16(bytes, 0x1c);
        let cylinders = be16(bytes, 0x1e);
        let per_group = be16(bytes, 0x20);
        let total = be16(bytes, 0x18);
        let max_table = match variant {
            Variant::Ql5a => 18,
            Variant::Ql5b => 36,
        };
        if per_track == 0
            || per_cylinder == 0
            || !per_cylinder.is_multiple_of(per_track)
            || usize::from(per_cylinder) > max_table
            || per_group == 0
            || cylinders == 0
        {
            return Err(Error::BadGeometry(format!(
                "{per_track} per track, {per_cylinder} per cylinder, {cylinders} cylinders, {per_group} per group"
            )));
        }
        let sectors = usize::from(per_cylinder) * usize::from(cylinders);
        if usize::from(total) > sectors || sectors * SECTOR_LEN != bytes.len() {
            return Err(Error::BadGeometry(format!(
                "{sectors} sectors ({total} in use) in {} bytes",
                bytes.len()
            )));
        }
        let lgph = bytes[0x28..0x28 + usize::from(per_cylinder)].to_vec();
        let sides = per_cylinder / per_track;
        for &t in &lgph {
            if u16::from(t & 0x7f) >= per_track || u16::from(t >> 7) >= sides {
                return Err(Error::BadGeometry(format!("table byte {t:#04x}")));
            }
        }
        let mut f = Floppy {
            variant,
            name,
            random: be16(bytes, 0x0e),
            updates: u32::from_be_bytes([bytes[0x10], bytes[0x11], bytes[0x12], bytes[0x13]]),
            free: be16(bytes, 0x14),
            good: be16(bytes, 0x16),
            total,
            per_track,
            per_cylinder,
            cylinders,
            per_group,
            end_of_dir: u32::from_be_bytes([bytes[0x22], bytes[0x23], bytes[0x24], bytes[0x25]]),
            skew: be16(bytes, 0x26),
            lgph,
            groups: Vec::new(),
            bytes: bytes.to_vec(),
        };
        let count = usize::from(total) / usize::from(per_group);
        let map_len = MAP_START + count * 3;
        let mut map = Vec::with_capacity(map_len);
        let mut l = 0;
        while map.len() < map_len {
            map.extend_from_slice(f.logical(l)?);
            l += 1;
        }
        f.groups = map[MAP_START..map_len]
            .as_chunks::<3>()
            .0
            .iter()
            .map(|e| {
                let file = (u16::from(e[0]) << 4) | u16::from(e[1] >> 4);
                let block = (u16::from(e[1] & 0x0f) << 8) | u16::from(e[2]);
                match e[0] {
                    0xf8 => Group::Map(block),
                    0xfd => Group::Free,
                    0xf9..=0xff => Group::Unusable(e[0]),
                    _ => Group::File { file, block },
                }
            })
            .collect();
        Ok(f)
    }

    /// The image offset of logical sector `l`.
    ///
    /// coverage: ql/formats flp.translate
    #[must_use]
    pub fn offset(&self, l: usize) -> usize {
        let scyl = usize::from(self.per_cylinder);
        let strk = usize::from(self.per_track);
        let cyl = l / scyl;
        let t = self.lgph[l % scyl];
        let side = usize::from(t >> 7);
        let sec = (usize::from(t & 0x7f) + cyl * usize::from(self.skew)) % strk;
        ((cyl * (scyl / strk) + side) * strk + sec) * SECTOR_LEN
    }

    /// Logical sector `l`.
    ///
    /// # Errors
    ///
    /// `l` past the medium.
    pub fn logical(&self, l: usize) -> Result<&[u8]> {
        let n = usize::from(self.per_cylinder) * usize::from(self.cylinders);
        if l >= n {
            return Err(Error::BadGeometry(format!("logical sector {l} of {n}")));
        }
        let o = self.offset(l);
        Ok(&self.bytes[o..o + SECTOR_LEN])
    }

    /// The medium name with trailing spaces removed.
    #[must_use]
    pub fn name_text(&self) -> String {
        String::from_utf8_lossy(&self.name).trim_end().to_string()
    }

    /// The directory length in bytes, from the end-of-directory field.
    #[must_use]
    pub fn directory_len(&self) -> usize {
        (self.end_of_dir >> 16) as usize * SECTOR_LEN + (self.end_of_dir & 0xffff) as usize
    }

    fn file_raw(&self, file: u16) -> Result<Vec<u8>> {
        let mut gs: Vec<(u16, usize)> = self
            .groups
            .iter()
            .enumerate()
            .filter_map(|(g, e)| match *e {
                Group::File { file: f, block } if f == file => Some((block, g)),
                _ => None,
            })
            .collect();
        if gs.is_empty() {
            return Err(Error::BadFile {
                file,
                why: "no group in the map".into(),
            });
        }
        gs.sort_unstable();
        let per = usize::from(self.per_group);
        let mut out = Vec::with_capacity(gs.len() * per * SECTOR_LEN);
        for (i, &(b, g)) in gs.iter().enumerate() {
            if usize::from(b) != i {
                return Err(Error::BadFile {
                    file,
                    why: format!("group {i} missing"),
                });
            }
            for s in 0..per {
                out.extend_from_slice(self.logical(g * per + s)?);
            }
        }
        Ok(out)
    }

    /// The bytes of file `file` (header included) cut to `len`.
    fn file_cut(&self, file: u16, len: usize) -> Result<Vec<u8>> {
        let mut b = self.file_raw(file)?;
        if len > b.len() {
            return Err(Error::BadFile {
                file,
                why: format!("length {len} past its {} bytes of groups", b.len()),
            });
        }
        b.truncate(len);
        Ok(b)
    }

    /// The directory entries in use.
    ///
    /// coverage: ql/formats flp.directory
    ///
    /// # Errors
    ///
    /// The directory does not read.
    pub fn entries(&self) -> Result<Vec<Entry>> {
        let dir = self.file_cut(0, self.directory_len())?;
        directory(&dir)
    }

    /// The data of the file named `name` (ASCII case ignored), without
    /// its header, and its entry.
    ///
    /// coverage: ql/formats flp.file
    ///
    /// # Errors
    ///
    /// No such file, or it does not read.
    pub fn read(&self, name: &str) -> Result<(Entry, Vec<u8>)> {
        let e = find(&self.entries()?, name)?;
        let b = self.file_cut(e.file, e.header.length as usize)?;
        Ok((e, b[HEADER_LEN.min(b.len())..].to_vec()))
    }
}
