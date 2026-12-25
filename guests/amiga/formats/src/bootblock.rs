//! The bootblock: the first two sectors of a floppy (1024 bytes). An
//! AmigaDOS disk starts with `DOS` and a flags byte, then the checksum
//! (the end-around-carry sum of all 256 longwords must be `$FFFFFFFF`),
//! the root block number and, on a bootable disk, the 68000 code the
//! Kickstart runs at offset 12 with `a1` pointing at the trackdisk I/O
//! request.

use crate::be::{carry_sum, put_u32, u32_at};
use crate::error::{Error, Result};

/// The bootblock's size.
pub const SIZE: usize = 1024;
/// Where the code starts.
pub const ENTRY: usize = 12;

/// The filesystem a `DOS` flags byte names.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct DosType {
    /// The flags byte, 0 to 7.
    pub flags: u8,
}

impl DosType {
    /// The Old File System.
    pub const OFS: DosType = DosType { flags: 0 };
    /// The Fast File System.
    pub const FFS: DosType = DosType { flags: 1 };

    /// Whether data blocks are bare (FFS) rather than OFS blocks with a
    /// header.
    #[must_use]
    pub fn ffs(self) -> bool {
        self.flags & 1 != 0
    }

    /// Whether names hash with international upper-casing (also implied
    /// by the directory cache).
    #[must_use]
    pub fn intl(self) -> bool {
        self.flags & 6 != 0
    }

    /// Whether the volume keeps directory cache blocks.
    #[must_use]
    pub fn dircache(self) -> bool {
        self.flags & 6 == 4
    }

    /// Whether it is a long-name filesystem (flags 6 and 7), which this
    /// crate does not read.
    #[must_use]
    pub fn long_names(self) -> bool {
        self.flags & 6 == 6
    }

    /// The usual name: `DOS0` to `DOS7`.
    #[must_use]
    pub fn name(self) -> String {
        format!("DOS{}", self.flags)
    }

    /// The four-byte DOS type longword.
    #[must_use]
    pub fn longword(self) -> u32 {
        0x444F_5300 | u32::from(self.flags)
    }

    /// Read a DOS type longword (`DOS\x`).
    #[must_use]
    pub fn from_longword(v: u32) -> Option<DosType> {
        (v & 0xFFFF_FF00 == 0x444F_5300 && v & 0xFF <= 7).then_some(DosType {
            flags: (v & 0xFF) as u8,
        })
    }
}

/// A parsed bootblock.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Bootblock {
    /// The DOS type, or `None` for a disk that is not AmigaDOS.
    pub dos: Option<DosType>,
    /// The first longword as stored.
    pub magic: u32,
    /// The stored checksum.
    pub checksum: u32,
    /// Whether the checksum is right; the Kickstart boots only then.
    pub checksum_ok: bool,
    /// The root block field.
    pub root: u32,
    /// Whether the Kickstart would run the code: `DOS` magic and a right
    /// checksum.
    pub bootable: bool,
    /// The 1024 bytes.
    pub bytes: Vec<u8>,
}

/// The checksum the bootblock `b` (1024 bytes) should store at offset 4.
#[must_use]
pub fn checksum(b: &[u8]) -> u32 {
    !carry_sum(&b[..SIZE], 4)
}

/// Write the right checksum into `b`.
pub fn fix_checksum(b: &mut [u8]) {
    let c = checksum(b);
    put_u32(b, 4, c);
}

impl Bootblock {
    /// Read the first 1024 bytes of `disk`.
    pub fn parse(disk: &[u8]) -> Result<Bootblock> {
        let b = disk.get(..SIZE).ok_or_else(|| {
            Error::Malformed(format!(
                "{} bytes is shorter than a 1024-byte bootblock",
                disk.len()
            ))
        })?;
        let magic = u32_at(b, 0);
        let dos = DosType::from_longword(magic);
        let stored = u32_at(b, 4);
        let checksum_ok = stored == checksum(b);
        Ok(Bootblock {
            dos,
            magic,
            checksum: stored,
            checksum_ok,
            root: u32_at(b, 8),
            bootable: dos.is_some() && checksum_ok,
            bytes: b.to_vec(),
        })
    }

    /// The code the Kickstart runs, from offset 12.
    #[must_use]
    pub fn code(&self) -> &[u8] {
        &self.bytes[ENTRY..]
    }
}
