//! EXDOS disks: FAT12 volumes in the MS-DOS layout. The boot sector's BIOS
//! parameter block gives the geometry; a disk without one is sized by its
//! length and media byte (the first FAT byte).

use crate::error::{Error, Result};

/// Bytes in a directory entry.
pub const DIR_ENTRY: usize = 32;

/// The geometry and layout of a volume.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Bpb {
    /// Bytes per sector.
    pub sector_size: u16,
    /// Sectors per cluster.
    pub cluster_sectors: u8,
    /// Sectors before the first FAT.
    pub reserved: u16,
    /// Copies of the FAT.
    pub fats: u8,
    /// Root directory entries.
    pub root_entries: u16,
    /// Sectors in the volume.
    pub sectors: u16,
    /// The media descriptor.
    pub media: u8,
    /// Sectors per FAT.
    pub fat_sectors: u16,
    /// Sectors per track.
    pub track_sectors: u16,
    /// Sides.
    pub heads: u16,
    /// Whether the values came from the boot sector rather than the size.
    pub from_boot_sector: bool,
}

impl Bpb {
    fn standard(len: usize, media: u8) -> Option<Bpb> {
        let (sectors, track, heads, cluster, root, fat) = match (len, media) {
            (368_640, 0xfd) => (720, 9, 2, 2, 112, 2),
            (737_280, 0xf9) => (1440, 9, 2, 2, 112, 3),
            (1_474_560, 0xf0) => (2880, 18, 2, 1, 224, 9),
            (163_840, 0xfe) => (320, 8, 1, 1, 64, 1),
            (327_680, 0xff) => (640, 8, 2, 2, 112, 1),
            (184_320, 0xfc) => (360, 9, 1, 1, 64, 2),
            _ => return None,
        };
        Some(Bpb {
            sector_size: 512,
            cluster_sectors: cluster,
            reserved: 1,
            fats: 2,
            root_entries: root,
            sectors,
            media,
            fat_sectors: fat,
            track_sectors: track,
            heads,
            from_boot_sector: false,
        })
    }

    fn parse(b: &[u8]) -> Option<Bpb> {
        let w = |o: usize| u16::from_le_bytes([b[o], b[o + 1]]);
        let bpb = Bpb {
            sector_size: w(11),
            cluster_sectors: b[13],
            reserved: w(14),
            fats: b[16],
            root_entries: w(17),
            sectors: w(19),
            media: b[21],
            fat_sectors: w(22),
            track_sectors: w(24),
            heads: w(26),
            from_boot_sector: true,
        };
        let sane = matches!(bpb.sector_size, 128 | 256 | 512 | 1024)
            && bpb.cluster_sectors.is_power_of_two()
            && bpb.reserved >= 1
            && (1..=2).contains(&bpb.fats)
            && bpb.root_entries > 0
            && bpb.sectors > 0
            && bpb.media >= 0xf0
            && bpb.fat_sectors > 0;
        sane.then_some(bpb)
    }

    fn root_sector(&self) -> usize {
        usize::from(self.reserved) + usize::from(self.fats) * usize::from(self.fat_sectors)
    }

    fn data_sector(&self) -> usize {
        self.root_sector()
            + (usize::from(self.root_entries) * DIR_ENTRY).div_ceil(usize::from(self.sector_size))
    }
}

/// One used root directory entry.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct DirEntry {
    /// `NAME.EXT`, or `NAME` when the extension is blank.
    pub name: String,
    /// The attribute byte.
    pub attributes: u8,
    /// The first cluster.
    pub cluster: u16,
    /// The size in bytes.
    pub size: u32,
}

impl DirEntry {
    /// Whether the entry is a subdirectory.
    pub fn is_dir(&self) -> bool {
        self.attributes & 0x10 != 0
    }
}

/// A read FAT12 volume.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Volume<'a> {
    /// The geometry.
    pub bpb: Bpb,
    /// The volume label from the root directory, if any.
    pub label: Option<String>,
    /// Whether the boot sector ends with 0x55 0xAA.
    pub boot_signature: bool,
    data: &'a [u8],
}

impl<'a> Volume<'a> {
    /// Read `bytes` as a volume.
    ///
    /// # Errors
    ///
    /// The bytes are empty, too short for their geometry, or neither carry a
    /// boot sector nor match a standard floppy size and media byte.
    pub fn parse(bytes: &'a [u8]) -> Result<Volume<'a>> {
        if bytes.is_empty() {
            return Err(Error::Empty);
        }
        if bytes.len() < 512 {
            return Err(Error::Truncated("boot sector"));
        }
        let bpb = Bpb::parse(bytes)
            .or_else(|| Bpb::standard(bytes.len(), bytes[512]))
            .ok_or_else(|| {
                Error::Unsupported(format!(
                    "{} bytes with no boot sector parameters",
                    bytes.len()
                ))
            })?;
        if bytes.len() < usize::from(bpb.sectors) * usize::from(bpb.sector_size) {
            return Err(Error::Truncated("volume"));
        }
        let mut v = Volume {
            bpb,
            label: None,
            boot_signature: bytes[510..512] == [0x55, 0xaa],
            data: bytes,
        };
        let label = v
            .raw_root()
            .find(|e| e[11] & 0x08 != 0 && e[11] != 0x0f)
            .map(|e| String::from_utf8_lossy(&e[..11]).trim_end().to_string());
        v.label = label;
        Ok(v)
    }

    fn sector(&self, n: usize) -> &'a [u8] {
        let s = usize::from(self.bpb.sector_size);
        &self.data[n * s..(n + 1) * s]
    }

    fn raw_root(&self) -> impl Iterator<Item = &'a [u8]> + '_ {
        let first = self.bpb.root_sector() * usize::from(self.bpb.sector_size);
        let len = usize::from(self.bpb.root_entries) * DIR_ENTRY;
        self.data[first..first + len]
            .chunks(DIR_ENTRY)
            .take_while(|e| e[0] != 0)
    }

    /// The used files and directories of the root directory.
    pub fn root(&self) -> Vec<DirEntry> {
        self.raw_root()
            .filter(|e| e[0] != 0xe5 && e[11] & 0x08 == 0 && e[11] != 0x0f)
            .map(|e| {
                let base = String::from_utf8_lossy(&e[..8]).trim_end().to_string();
                let ext = String::from_utf8_lossy(&e[8..11]).trim_end().to_string();
                DirEntry {
                    name: if ext.is_empty() {
                        base
                    } else {
                        format!("{base}.{ext}")
                    },
                    attributes: e[11],
                    cluster: u16::from_le_bytes([e[26], e[27]]),
                    size: u32::from_le_bytes([e[28], e[29], e[30], e[31]]),
                }
            })
            .collect()
    }

    /// The FAT entry of `cluster`.
    pub fn next(&self, cluster: u16) -> u16 {
        let fat = self.bpb.reserved as usize * usize::from(self.bpb.sector_size);
        let at = fat + usize::from(cluster) * 3 / 2;
        let w = u16::from_le_bytes([self.data[at], self.data[at + 1]]);
        if cluster & 1 == 0 { w & 0xfff } else { w >> 4 }
    }

    /// The bytes of `entry`, read along its cluster chain.
    ///
    /// # Errors
    ///
    /// The chain leaves the volume, loops, or ends before the size.
    pub fn read(&self, entry: &DirEntry) -> Result<Vec<u8>> {
        let per = usize::from(self.bpb.cluster_sectors);
        let clusters = (usize::from(self.bpb.sectors) - self.bpb.data_sector()) / per;
        let want = entry.size as usize;
        let mut out = Vec::with_capacity(want);
        let mut c = entry.cluster;
        let mut steps = 0;
        while out.len() < want {
            if !(2..clusters as u16 + 2).contains(&c) {
                return Err(Error::Truncated("cluster chain"));
            }
            steps += 1;
            if steps > clusters {
                return Err(Error::Unsupported("cluster chain loops".into()));
            }
            let first = self.bpb.data_sector() + (usize::from(c) - 2) * per;
            for s in first..first + per {
                out.extend_from_slice(self.sector(s));
            }
            c = self.next(c);
        }
        out.truncate(want);
        Ok(out)
    }
}
