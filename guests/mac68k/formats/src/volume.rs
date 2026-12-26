//! MFS and HFS volumes, read over `fs-mac`: walk the files with their Finder
//! info and read either fork.

use std::collections::HashSet;
use std::io::Cursor;

use disk_core::entry::FileEntry;
use disk_core::filesystem::Filesystem;

use crate::apm;
use crate::error::{Error, Result};
use crate::meta::BootBlocks;
use crate::util::{be16, be32};

/// The kind of volume.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FsKind {
    /// The Macintosh File System of System 1 and 2 floppies.
    Mfs,
    /// The Hierarchical File System.
    Hfs,
}

impl FsKind {
    /// `MFS` or `HFS`.
    pub fn name(self) -> &'static str {
        match self {
            FsKind::Mfs => "MFS",
            FsKind::Hfs => "HFS",
        }
    }
}

/// One file or folder of a volume.
#[derive(Debug, Clone)]
pub struct Item {
    /// The full path from the volume root, `/`-separated.
    pub path: String,
    /// Whether this is a folder.
    pub is_dir: bool,
    /// The file type (files only).
    pub file_type: Option<[u8; 4]>,
    /// The creator (files only).
    pub creator: Option<[u8; 4]>,
    /// The Finder flags.
    pub finder_flags: Option<u16>,
    /// The data fork size in bytes.
    pub data_size: u64,
    /// The resource fork size in bytes.
    pub rsrc_size: u64,
    entry: FileEntry,
}

/// An open volume over borrowed bytes.
pub struct Volume<'a> {
    fs: Box<dyn Filesystem + 'a>,
    kind: FsKind,
    bytes: &'a [u8],
}

const MFS_SIGNATURE: u16 = 0xD2D7;
const HFS_SIGNATURE: u16 = 0x4244;
const HFS_PLUS: [u16; 2] = [0x482B, 0x4858];
const SECTOR: usize = 512;

fn validate_geometry(bytes: &[u8], mdb: &[u8], kind: FsKind) -> Result<()> {
    let read16 = |o| be16(mdb, o, "allocation geometry");
    let read32 = |o| be32(mdb, o, "allocation geometry");
    let block_count = read16(18)?;
    let block_size = read32(20)?;
    let first = u64::from(read16(28)?) * SECTOR as u64;
    let alloc_bytes = u64::from(block_count) * u64::from(block_size);
    if block_count == 0
        || block_size == 0
        || !block_size.is_multiple_of(SECTOR as u32)
        || read16(34)? > block_count
        || first + alloc_bytes > bytes.len() as u64
    {
        return Err(Error::Malformed(
            "invalid volume allocation geometry".into(),
        ));
    }
    match kind {
        FsKind::Hfs => {
            if u64::from(read32(130)?) + u64::from(read32(146)?) > alloc_bytes {
                return Err(Error::Malformed(
                    "HFS metadata exceeds the allocation area".into(),
                ));
            }
        }
        FsKind::Mfs => {
            let dir_start = usize::from(read16(14)?) * SECTOR;
            let dir_len = usize::from(read16(16)?) * SECTOR;
            let map_end = 2 * SECTOR + 64 + (usize::from(block_count) * 12).div_ceil(8);
            if dir_start < map_end || (dir_start + dir_len) as u64 > first {
                return Err(Error::Malformed("invalid MFS directory range".into()));
            }
            for sector in bytes[dir_start..dir_start + dir_len]
                .as_chunks::<SECTOR>()
                .0
            {
                let mut at = 0;
                while at < sector.len() && sector[at] & 0x80 != 0 {
                    let name_len = *sector
                        .get(at + 50)
                        .ok_or(Error::Truncated("MFS file name"))?;
                    let len = (51 + usize::from(name_len)).next_multiple_of(2);
                    if at + len > sector.len() {
                        return Err(Error::Truncated("MFS directory entry"));
                    }
                    for off in [24, 34] {
                        if u64::from(be32(sector, at + off, "MFS fork size")?) > alloc_bytes {
                            return Err(Error::Malformed(
                                "MFS fork exceeds the allocation area".into(),
                            ));
                        }
                    }
                    at += len;
                }
            }
        }
    }
    Ok(())
}

impl<'a> Volume<'a> {
    /// Open the volume that starts `offset` bytes into `bytes`.
    ///
    /// # Errors
    ///
    /// The bytes hold no MFS or HFS volume at that offset.
    pub fn open(bytes: &'a [u8], offset: usize) -> Result<Self> {
        let bytes = bytes.get(offset..).ok_or(Error::Truncated("volume"))?;
        Self::open_volume(bytes)
    }

    fn open_volume(bytes: &'a [u8]) -> Result<Self> {
        let mdb = bytes
            .get(2 * SECTOR..3 * SECTOR)
            .ok_or(Error::Truncated("volume header"))?;
        let sig = be16(mdb, 0, "volume signature")?;
        let kind = match sig {
            MFS_SIGNATURE => FsKind::Mfs,
            HFS_SIGNATURE => FsKind::Hfs,
            s if HFS_PLUS.contains(&s) => {
                return Err(Error::Unsupported(
                    "HFS+ is read by the PowerPC Mac crates".into(),
                ));
            }
            s => {
                return Err(Error::Unsupported(format!(
                    "no MFS or HFS volume signature (found {s:#06x})"
                )));
            }
        };
        validate_geometry(bytes, mdb, kind)?;
        let cur = Cursor::new(bytes);
        let fs: Box<dyn Filesystem + 'a> = match kind {
            FsKind::Mfs => Box::new(fs_mac::mfs::MfsFilesystem::open(cur, 0)?),
            FsKind::Hfs => Box::new(fs_mac::hfs::HfsFilesystem::open(cur, 0)?),
        };
        Ok(Volume { fs, kind, bytes })
    }

    /// Open the first MFS or HFS volume of a block device: a bare volume, or
    /// the first `Apple_HFS` or `Apple_MFS` partition of a partitioned disk.
    ///
    /// # Errors
    ///
    /// No partition holds a volume.
    pub fn open_disk(bytes: &'a [u8]) -> Result<Self> {
        if apm::has_driver_descriptor(bytes) {
            let map = apm::read(bytes)?;
            let p = map
                .partitions
                .iter()
                .find(|p| p.kind == "Apple_HFS" || p.kind == "Apple_MFS")
                .ok_or_else(|| Error::NotFound("an Apple_HFS partition".into()))?;
            let start = p.start as usize;
            let end = (p.start + p.size) as usize;
            return Self::open_volume(&bytes[start..end]);
        }
        Self::open_volume(bytes)
    }

    /// The kind of volume.
    pub fn kind(&self) -> FsKind {
        self.kind
    }

    /// The volume name.
    pub fn name(&self) -> String {
        self.fs.volume_label().unwrap_or_default().to_string()
    }

    /// The volume size in bytes the filesystem states.
    pub fn total_size(&self) -> u64 {
        self.fs.total_size()
    }

    /// The bytes in use.
    pub fn used_size(&self) -> u64 {
        self.fs.used_size()
    }

    /// The boot blocks, when the volume has the `LK` signature.
    ///
    /// # Errors
    ///
    /// The volume has no boot blocks.
    pub fn boot_blocks(&self) -> Result<BootBlocks> {
        BootBlocks::parse(&self.bytes[..2 * SECTOR])
    }

    /// Every file and folder, depth first, folders before their contents.
    ///
    /// # Errors
    ///
    /// The catalog or directory cannot be read.
    pub fn walk(&mut self) -> Result<Vec<Item>> {
        let root = self.fs.root()?;
        let mut out = Vec::new();
        let mut ids = HashSet::from([root.location]);
        let mut stack = vec![(0, self.children(&root)?)];
        let mut path = String::new();
        while let Some((depth, siblings)) = stack.last_mut() {
            let Some(e) = siblings.next() else {
                stack.pop();
                continue;
            };
            if !ids.insert(e.location) {
                return Err(Error::Malformed("duplicate file or folder ID".into()));
            }
            path.truncate(*depth);
            path.push('/');
            path.push_str(&e.name);
            let is_dir = e.is_directory();
            let data_size = if is_dir { 0 } else { e.size };
            let rsrc_size = if is_dir {
                0
            } else {
                e.resource_fork_size
                    .unwrap_or_else(|| self.fs.resource_fork_size(&e))
            };
            if data_size.saturating_add(rsrc_size) > self.total_size() {
                return Err(Error::Malformed(
                    "file forks exceed the allocation area".into(),
                ));
            }
            let children = is_dir.then(|| self.children(&e)).transpose()?;
            out.push(Item {
                path: path.clone(),
                is_dir,
                file_type: e.type_code,
                creator: e.creator_code,
                finder_flags: e.finder_flags,
                data_size,
                rsrc_size,
                entry: e,
            });
            if let Some(children) = children {
                stack.push((path.len(), children));
            }
        }
        Ok(out)
    }

    fn children(&mut self, dir: &FileEntry) -> Result<std::vec::IntoIter<FileEntry>> {
        let mut children = self.fs.list_directory(dir)?;
        children.sort_by(|a, b| a.name.cmp(&b.name));
        Ok(children.into_iter())
    }

    /// Find one item by path, compared without case as the File Manager does.
    ///
    /// # Errors
    ///
    /// The path does not exist or the catalog cannot be read.
    pub fn find(&mut self, path: &str) -> Result<Item> {
        let want = path.trim_matches('/').to_ascii_lowercase();
        let all = self.walk()?;
        all.into_iter()
            .find(|i| i.path.trim_matches('/').to_ascii_lowercase() == want)
            .ok_or_else(|| Error::NotFound(path.to_string()))
    }

    /// The data fork of a file.
    ///
    /// # Errors
    ///
    /// The fork cannot be read.
    pub fn read_data(&mut self, item: &Item) -> Result<Vec<u8>> {
        Ok(self.fs.read_file(&item.entry, usize::MAX)?)
    }

    /// The resource fork of a file, empty when it has none.
    ///
    /// # Errors
    ///
    /// The fork cannot be read.
    pub fn read_resource(&mut self, item: &Item) -> Result<Vec<u8>> {
        let mut v = Vec::new();
        self.fs.write_resource_fork_to(&item.entry, &mut v)?;
        Ok(v)
    }
}
