//! HFS+ and HFSX volumes, read only, over the bytes of a volume or a
//! partition: the volume header at byte 1024, an HFS wrapper's embedded
//! volume, forks with the extents overflow file, the catalog B-tree with
//! its name order, paths, data and resource forks, hard links through the
//! metadata directory, a listing of the attributes file and detection of
//! the journal.
//!
//! The layout facts come from Apple's Technical Note TN1150, "HFS Plus
//! Volume Format". Plain HFS volumes and partition maps belong to
//! `relift-mac68k-formats`; this module reads only the wrapper fields that
//! locate an embedded HFS+ volume.

pub mod attributes;
pub mod btree;
pub mod catalog;
pub mod fork;
pub mod journal;
pub mod unicode;

use std::cmp::Ordering;
use std::collections::HashSet;

use crate::be;
use crate::error::{Error, Result};
use attributes::Attribute;
use btree::BTree;
use catalog::{
    ATTRIBUTES_FILE_ID, CATALOG_FILE_ID, CatalogKey, File, Folder, ROOT_FOLDER_ID, Record,
};
use fork::{Extent, ExtentKey, ForkData, ForkType};
use journal::Journal;
use unicode::{BINARY_COMPARE, CASE_FOLDING, NameOrder};

/// The byte offset of the volume header (and of an HFS master directory
/// block).
pub const HEADER_OFFSET: usize = 1024;
/// The size of the volume header.
pub const HEADER_LEN: usize = 512;
/// `signature` of HFS+: `H+`.
pub const SIGNATURE_HFS_PLUS: u16 = 0x482B;
/// `signature` of HFSX: `HX`.
pub const SIGNATURE_HFSX: u16 = 0x4858;
/// `drSigWord` of an HFS volume: `BD`.
pub const SIGNATURE_HFS: u16 = 0x4244;
/// `version` of an HFS+ volume.
pub const VERSION_HFS_PLUS: u16 = 4;
/// `version` of an HFSX volume.
pub const VERSION_HFSX: u16 = 5;
/// The name of the metadata directory in the root folder that holds the
/// indirect node files of hard links.
pub const METADATA_FOLDER: &str = "\0\0\0\0HFS+ Private Data";
/// The name prefix of an indirect node file.
pub const INODE_PREFIX: &str = "iNode";

/// `attributes` bit 7: the volume is write-protected by hardware.
pub const ATTR_HARDWARE_LOCK: u32 = 1 << 7;
/// `attributes` bit 8: the volume was unmounted cleanly.
pub const ATTR_UNMOUNTED: u32 = 1 << 8;
/// `attributes` bit 9: the bad blocks file holds spared blocks.
pub const ATTR_SPARED_BLOCKS: u32 = 1 << 9;
/// `attributes` bit 10: blocks need not be cached.
pub const ATTR_NO_CACHE_REQUIRED: u32 = 1 << 10;
/// `attributes` bit 11: the boot volume is inconsistent.
pub const ATTR_BOOT_INCONSISTENT: u32 = 1 << 11;
/// `attributes` bit 12: catalog node ids have wrapped and are reused.
pub const ATTR_CATALOG_IDS_REUSED: u32 = 1 << 12;
/// `attributes` bit 13: the volume has a journal.
pub const ATTR_JOURNALED: u32 = 1 << 13;
/// `attributes` bit 15: the volume is write-protected by software.
pub const ATTR_SOFTWARE_LOCK: u32 = 1 << 15;

/// The names of the volume attribute bits, for display.
pub const ATTRIBUTE_NAMES: &[(u32, &str)] = &[
    (ATTR_HARDWARE_LOCK, "hardware-lock"),
    (ATTR_UNMOUNTED, "unmounted"),
    (ATTR_SPARED_BLOCKS, "spared-blocks"),
    (ATTR_NO_CACHE_REQUIRED, "no-cache-required"),
    (ATTR_BOOT_INCONSISTENT, "boot-inconsistent"),
    (ATTR_CATALOG_IDS_REUSED, "catalog-ids-reused"),
    (ATTR_JOURNALED, "journaled"),
    (ATTR_SOFTWARE_LOCK, "software-lock"),
];

/// HFS+ or HFSX.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Flavor {
    /// `H+`, version 4.
    HfsPlus,
    /// `HX`, version 5.
    Hfsx,
}

impl Flavor {
    /// A short name.
    pub fn name(self) -> &'static str {
        match self {
            Flavor::HfsPlus => "hfsplus",
            Flavor::Hfsx => "hfsx",
        }
    }
}

/// The volume header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct VolumeHeader {
    /// HFS+ or HFSX, from `signature` and `version`.
    pub flavor: Flavor,
    /// `version`.
    pub version: u16,
    /// `attributes`.
    pub attributes: u32,
    /// `lastMountedVersion`.
    pub last_mounted_version: [u8; 4],
    /// `journalInfoBlock`.
    pub journal_info_block: u32,
    /// `createDate`, seconds since 1904 local time.
    pub create_date: u32,
    /// `modifyDate`, seconds since 1904 UTC.
    pub modify_date: u32,
    /// `backupDate`.
    pub backup_date: u32,
    /// `checkedDate`.
    pub checked_date: u32,
    /// `fileCount`.
    pub file_count: u32,
    /// `folderCount`, the root folder not included.
    pub folder_count: u32,
    /// `blockSize`: the allocation block size, a power of two of at least
    /// 512.
    pub block_size: u32,
    /// `totalBlocks`.
    pub total_blocks: u32,
    /// `freeBlocks`.
    pub free_blocks: u32,
    /// `nextAllocation`.
    pub next_allocation: u32,
    /// `rsrcClumpSize`.
    pub rsrc_clump_size: u32,
    /// `dataClumpSize`.
    pub data_clump_size: u32,
    /// `nextCatalogID`.
    pub next_catalog_id: u32,
    /// `writeCount`.
    pub write_count: u32,
    /// `encodingsBitmap`.
    pub encodings_bitmap: u64,
    /// `finderInfo`: word 0 is the blessed folder's id.
    pub finder_info: [u32; 8],
    /// `allocationFile`.
    pub allocation_file: ForkData,
    /// `extentsFile`.
    pub extents_file: ForkData,
    /// `catalogFile`.
    pub catalog_file: ForkData,
    /// `attributesFile`.
    pub attributes_file: ForkData,
    /// `startupFile`.
    pub startup_file: ForkData,
}

impl VolumeHeader {
    /// Read the volume header from the 512 bytes `b`.
    ///
    /// # Errors
    ///
    /// The signature is not `H+` or `HX`, the version does not match it,
    /// or the block size is not a power of two of at least 512.
    pub fn parse(b: &[u8]) -> Result<VolumeHeader> {
        be::slice(b, 0, HEADER_LEN, "volume header")?;
        let signature = be::u16(b, 0, "signature")?;
        let version = be::u16(b, 2, "version")?;
        let flavor = match (signature, version) {
            (SIGNATURE_HFS_PLUS, VERSION_HFS_PLUS) => Flavor::HfsPlus,
            (SIGNATURE_HFSX, VERSION_HFSX) => Flavor::Hfsx,
            (SIGNATURE_HFS_PLUS | SIGNATURE_HFSX, v) => {
                return Err(Error::Unsupported(format!(
                    "volume signature {} version {v}",
                    be::text(&signature.to_be_bytes())
                )));
            }
            _ => {
                return Err(Error::Unsupported(format!(
                    "volume signature {signature:#06x} is not H+ or HX"
                )));
            }
        };
        let block_size = be::u32(b, 40, "blockSize")?;
        if block_size < 512 || !block_size.is_power_of_two() {
            return Err(Error::Malformed(format!("blockSize {block_size}")));
        }
        let mut finder_info = [0u32; 8];
        for (i, w) in finder_info.iter_mut().enumerate() {
            *w = be::u32(b, 80 + 4 * i, "finderInfo")?;
        }
        let hi = be::u32(b, 72, "encodingsBitmap")?;
        let lo = be::u32(b, 76, "encodingsBitmap")?;
        Ok(VolumeHeader {
            flavor,
            version,
            attributes: be::u32(b, 4, "attributes")?,
            last_mounted_version: be::tag(b, 8, "lastMountedVersion")?,
            journal_info_block: be::u32(b, 12, "journalInfoBlock")?,
            create_date: be::u32(b, 16, "createDate")?,
            modify_date: be::u32(b, 20, "modifyDate")?,
            backup_date: be::u32(b, 24, "backupDate")?,
            checked_date: be::u32(b, 28, "checkedDate")?,
            file_count: be::u32(b, 32, "fileCount")?,
            folder_count: be::u32(b, 36, "folderCount")?,
            block_size,
            total_blocks: be::u32(b, 44, "totalBlocks")?,
            free_blocks: be::u32(b, 48, "freeBlocks")?,
            next_allocation: be::u32(b, 52, "nextAllocation")?,
            rsrc_clump_size: be::u32(b, 56, "rsrcClumpSize")?,
            data_clump_size: be::u32(b, 60, "dataClumpSize")?,
            next_catalog_id: be::u32(b, 64, "nextCatalogID")?,
            write_count: be::u32(b, 68, "writeCount")?,
            encodings_bitmap: (u64::from(hi) << 32) | u64::from(lo),
            finder_info,
            allocation_file: ForkData::parse(b, 112)?,
            extents_file: ForkData::parse(b, 192)?,
            catalog_file: ForkData::parse(b, 272)?,
            attributes_file: ForkData::parse(b, 352)?,
            startup_file: ForkData::parse(b, 432)?,
        })
    }

    /// The names of the set attribute bits this crate knows.
    pub fn attribute_names(&self) -> Vec<&'static str> {
        ATTRIBUTE_NAMES
            .iter()
            .filter(|&&(bit, _)| self.attributes & bit != 0)
            .map(|&(_, name)| name)
            .collect()
    }
}

/// The HFS wrapper around an embedded HFS+ volume: the fields of its master
/// directory block that locate the volume.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Wrapper {
    /// `drAlBlkSiz`: the HFS allocation block size.
    pub block_size: u32,
    /// `drAlBlSt`: the first HFS allocation block, in 512-byte sectors.
    pub first_block: u16,
    /// `drEmbedExtent.startBlock`.
    pub embed_start: u16,
    /// `drEmbedExtent.blockCount`.
    pub embed_count: u16,
    /// The embedded volume's byte offset in the image.
    pub offset: usize,
    /// The embedded volume's bytes.
    pub len: usize,
}

impl Wrapper {
    /// The wrapper of image `b`, `None` when `b` has no HFS master
    /// directory block.
    ///
    /// # Errors
    ///
    /// The HFS volume embeds no HFS+ volume (a plain HFS volume), or the
    /// embedded extent is outside `b`.
    pub fn parse(b: &[u8]) -> Result<Option<Wrapper>> {
        if be::u16(b, HEADER_OFFSET, "master directory block").ok() != Some(SIGNATURE_HFS) {
            return Ok(None);
        }
        let embed_sig = be::u16(b, HEADER_OFFSET + 0x7C, "drEmbedSigWord")?;
        if embed_sig != SIGNATURE_HFS_PLUS {
            return Err(Error::Unsupported(
                "an HFS volume with no embedded HFS+ volume; relift-mac68k-formats reads HFS"
                    .into(),
            ));
        }
        let block_size = be::u32(b, HEADER_OFFSET + 0x14, "drAlBlkSiz")?;
        if block_size == 0 || block_size % 512 != 0 {
            return Err(Error::Malformed(format!("drAlBlkSiz {block_size}")));
        }
        let first_block = be::u16(b, HEADER_OFFSET + 0x1C, "drAlBlSt")?;
        let embed_start = be::u16(b, HEADER_OFFSET + 0x7E, "drEmbedExtent")?;
        let embed_count = be::u16(b, HEADER_OFFSET + 0x80, "drEmbedExtent")?;
        let offset =
            usize::from(first_block) * 512 + usize::from(embed_start) * block_size as usize;
        let len = usize::from(embed_count) * block_size as usize;
        be::slice(b, offset, len, "embedded HFS+ volume")?;
        Ok(Some(Wrapper {
            block_size,
            first_block,
            embed_start,
            embed_count,
            offset,
            len,
        }))
    }
}

/// Whether `b` starts an HFS+ or HFSX volume, bare or in an HFS wrapper.
pub fn detect(b: &[u8]) -> bool {
    match be::u16(b, HEADER_OFFSET, "signature") {
        Ok(SIGNATURE_HFS_PLUS | SIGNATURE_HFSX) => true,
        Ok(SIGNATURE_HFS) => {
            be::u16(b, HEADER_OFFSET + 0x7C, "drEmbedSigWord").ok() == Some(SIGNATURE_HFS_PLUS)
        }
        _ => false,
    }
}

/// A folder or file of the catalog, by name.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Entry {
    /// The parent folder's id.
    pub parent_id: u32,
    /// The name as stored, UTF-16 code units.
    pub raw_name: Vec<u16>,
    /// The name as text.
    pub name: String,
    /// The folder or file.
    pub item: Item,
}

/// What an [`Entry`] is.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Item {
    /// A folder.
    Folder(Folder),
    /// A file. A hard link file also carries its indirect node file, or
    /// `None` when that is missing.
    File {
        /// The file's own record.
        file: File,
        /// The indirect node file of a hard link.
        target: Option<Box<File>>,
    },
}

impl Entry {
    /// The folder's or file's catalog id.
    pub fn id(&self) -> u32 {
        match &self.item {
            Item::Folder(f) => f.folder_id,
            Item::File { file, .. } => file.file_id,
        }
    }

    /// The record whose forks hold the content: the indirect node file of a
    /// hard link, the file itself otherwise; `None` for a folder.
    pub fn content(&self) -> Option<&File> {
        match &self.item {
            Item::Folder(_) => None,
            Item::File {
                target: Some(t), ..
            } => Some(t),
            Item::File { file, .. } => Some(file),
        }
    }
}

/// A path in the volume and what it names.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct WalkEntry {
    /// The path from the root, `/` separated; a `/` in a name shows as `:`.
    pub path: String,
    /// The entry.
    pub entry: Entry,
}

/// A name as a path component: a `/` in the name shows as `:`.
pub fn path_component(name: &str) -> String {
    name.replace('/', ":")
}

/// A path component as a catalog name: a `:` is a `/` in the name.
pub fn catalog_name(component: &str) -> Vec<u16> {
    component.replace(':', "/").encode_utf16().collect()
}

/// An HFS+ or HFSX volume.
#[derive(Debug, Clone)]
pub struct Volume<'a> {
    bytes: &'a [u8],
    /// The HFS wrapper, when the volume is embedded in one.
    pub wrapper: Option<Wrapper>,
    /// The volume header.
    pub header: VolumeHeader,
    /// The catalog's name order.
    pub order: NameOrder,
    extents: BTree,
    catalog: BTree,
    attributes: Option<BTree>,
}

impl<'a> Volume<'a> {
    /// Open the volume in `b`: the bytes of a volume or partition, its
    /// header at byte 1024, or of an HFS wrapper holding one.
    ///
    /// # Errors
    ///
    /// The header or a special file's B-tree is malformed, a fork lies
    /// outside the volume, or an HFSX catalog has an unknown
    /// `keyCompareType`.
    pub fn open(b: &'a [u8]) -> Result<Volume<'a>> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        let wrapper = Wrapper::parse(b)?;
        let bytes = match wrapper {
            Some(w) => &b[w.offset..w.offset + w.len],
            None => b,
        };
        let header = VolumeHeader::parse(be::slice(
            bytes,
            HEADER_OFFSET,
            HEADER_LEN,
            "volume header",
        )?)?;
        let extents_bytes = read_extents(
            bytes,
            &header,
            &header.extents_file.extents,
            &header.extents_file,
        )?;
        let extents = BTree::parse(extents_bytes)?;
        let mut v = Volume {
            bytes,
            wrapper,
            header,
            order: NameOrder::CaseFolding,
            catalog: extents.clone(),
            extents,
            attributes: None,
        };
        let cat = v.header.catalog_file.clone();
        v.catalog = BTree::parse(v.read_fork(CATALOG_FILE_ID, ForkType::Data, &cat)?)?;
        v.order = match (v.header.flavor, v.catalog.header.key_compare_type) {
            (Flavor::HfsPlus, _) | (Flavor::Hfsx, CASE_FOLDING) => NameOrder::CaseFolding,
            (Flavor::Hfsx, BINARY_COMPARE) => NameOrder::Binary,
            (Flavor::Hfsx, t) => {
                return Err(Error::Malformed(format!(
                    "HFSX catalog keyCompareType {t:#04x}"
                )));
            }
        };
        let attr = v.header.attributes_file.clone();
        if attr.logical_size > 0 {
            v.attributes = Some(BTree::parse(v.read_fork(
                ATTRIBUTES_FILE_ID,
                ForkType::Data,
                &attr,
            )?)?);
        }
        Ok(v)
    }

    /// The bytes of the HFS+ volume itself.
    pub fn bytes(&self) -> &'a [u8] {
        self.bytes
    }

    /// The extents overflow B-tree.
    pub fn extents_tree(&self) -> &BTree {
        &self.extents
    }

    /// The catalog B-tree.
    pub fn catalog_tree(&self) -> &BTree {
        &self.catalog
    }

    /// The attributes B-tree, if the volume has one.
    pub fn attributes_tree(&self) -> Option<&BTree> {
        self.attributes.as_ref()
    }

    /// Every extent of fork `fork` of file `file_id`: the eight of its fork
    /// data record, then those of its extents overflow records.
    ///
    /// # Errors
    ///
    /// An overflow record is missing or malformed.
    pub fn fork_extents(&self, file_id: u32, fork: ForkType, fd: &ForkData) -> Result<Vec<Extent>> {
        let mut out = fd.extents.clone();
        let mut have = fd.record_blocks();
        let total = u64::from(fd.total_blocks);
        while have < total {
            let target = ExtentKey {
                fork_type: fork.byte(),
                file_id,
                start_block: u32::try_from(have)
                    .map_err(|_| Error::Malformed(format!("file {file_id} extents overflow")))?,
            };
            let found = self
                .extents
                .seek(|k| Ok(ExtentKey::parse(k)?.compare(&target)))?;
            let mut more = None;
            if let Some(c) = found {
                self.extents.walk(c, |r| {
                    let key = ExtentKey::parse(self.extents.key(r)?)?;
                    if key == target {
                        more = Some(fork::extents(self.extents.data(r)?, 0)?);
                    }
                    Ok(false)
                })?;
            }
            let more = more.filter(|m| !m.is_empty()).ok_or_else(|| {
                Error::Malformed(format!(
                    "file {file_id} {} fork: extents cover {have} of {total} blocks",
                    fork.name()
                ))
            })?;
            have += more.iter().map(|e| u64::from(e.block_count)).sum::<u64>();
            out.extend(more);
        }
        if have != total {
            return Err(Error::Malformed(format!(
                "file {file_id} {} fork: extents cover {have} blocks, totalBlocks is {total}",
                fork.name()
            )));
        }
        Ok(out)
    }

    /// The bytes of fork `fork` of file `file_id`, its record `fd`.
    ///
    /// # Errors
    ///
    /// The extents are incomplete, outside the volume, or shorter than the
    /// logical size.
    pub fn read_fork(&self, file_id: u32, fork: ForkType, fd: &ForkData) -> Result<Vec<u8>> {
        let ext = self.fork_extents(file_id, fork, fd)?;
        read_extents(self.bytes, &self.header, &ext, fd)
    }

    fn catalog_record(&self, parent_id: u32, name: &[u16]) -> Result<Option<(CatalogKey, Record)>> {
        let target = CatalogKey {
            parent_id,
            name: name.to_vec(),
        };
        let order = self.order;
        let Some(c) = self
            .catalog
            .seek(|k| Ok(CatalogKey::parse(k)?.compare(&target, order)))?
        else {
            return Ok(None);
        };
        let mut out = None;
        self.catalog.walk(c, |r| {
            let key = CatalogKey::parse(self.catalog.key(r)?)?;
            if key.compare(&target, order) == Ordering::Equal {
                out = Some((key, Record::parse(self.catalog.data(r)?)?));
            }
            Ok(false)
        })?;
        Ok(out)
    }

    /// The thread record of catalog id `id`.
    ///
    /// # Errors
    ///
    /// The catalog is malformed.
    pub fn thread(&self, id: u32) -> Result<Option<catalog::Thread>> {
        Ok(match self.catalog_record(id, &[])? {
            Some((_, Record::FolderThread(t) | Record::FileThread(t))) => Some(t),
            _ => None,
        })
    }

    /// The volume name: the root folder's name in its thread record.
    ///
    /// # Errors
    ///
    /// The catalog is malformed or has no root folder thread.
    pub fn volume_name(&self) -> Result<String> {
        let t = self
            .thread(ROOT_FOLDER_ID)?
            .ok_or_else(|| Error::Malformed("no root folder thread".into()))?;
        Ok(catalog::name_string(&t.name))
    }

    fn entry(&self, key: CatalogKey, record: Record) -> Result<Option<Entry>> {
        let item = match record {
            Record::Folder(f) => Item::Folder(f),
            Record::File(file) => {
                let target = self.link_target(&file)?.map(Box::new);
                Item::File { file, target }
            }
            Record::FolderThread(_) | Record::FileThread(_) => return Ok(None),
        };
        Ok(Some(Entry {
            parent_id: key.parent_id,
            name: key.name_string(),
            raw_name: key.name,
            item,
        }))
    }

    /// The entry named `name` in folder `parent_id`, compared in the
    /// volume's name order.
    ///
    /// # Errors
    ///
    /// The catalog is malformed.
    pub fn lookup(&self, parent_id: u32, name: &[u16]) -> Result<Option<Entry>> {
        match self.catalog_record(parent_id, name)? {
            Some((k, r)) => self.entry(k, r),
            None => Ok(None),
        }
    }

    /// The metadata directory's id, if the volume has one.
    ///
    /// # Errors
    ///
    /// The catalog is malformed.
    pub fn metadata_folder_id(&self) -> Result<Option<u32>> {
        let name: Vec<u16> = METADATA_FOLDER.encode_utf16().collect();
        Ok(match self.catalog_record(ROOT_FOLDER_ID, &name)? {
            Some((_, Record::Folder(f))) => Some(f.folder_id),
            _ => None,
        })
    }

    /// The indirect node file `iNode<n>` a hard link file refers to; `None`
    /// when `file` is no hard link or the node is missing.
    ///
    /// # Errors
    ///
    /// The catalog is malformed.
    pub fn link_target(&self, file: &File) -> Result<Option<File>> {
        let Some(reference) = file.link_reference() else {
            return Ok(None);
        };
        let Some(meta) = self.metadata_folder_id()? else {
            return Ok(None);
        };
        let name: Vec<u16> = format!("{INODE_PREFIX}{reference}")
            .encode_utf16()
            .collect();
        Ok(match self.catalog_record(meta, &name)? {
            Some((_, Record::File(f))) => Some(f),
            _ => None,
        })
    }

    /// The entries of folder `folder_id` in catalog order. The metadata
    /// directory is left out of the root folder.
    ///
    /// # Errors
    ///
    /// The catalog is malformed.
    pub fn list(&self, folder_id: u32) -> Result<Vec<Entry>> {
        let target = CatalogKey {
            parent_id: folder_id,
            name: Vec::new(),
        };
        let order = self.order;
        let meta: Vec<u16> = METADATA_FOLDER.encode_utf16().collect();
        let mut found = Vec::new();
        if let Some(c) = self
            .catalog
            .seek(|k| Ok(CatalogKey::parse(k)?.compare(&target, order)))?
        {
            self.catalog.walk(c, |r| {
                let key = CatalogKey::parse(self.catalog.key(r)?)?;
                if key.parent_id != folder_id {
                    return Ok(false);
                }
                if !(folder_id == ROOT_FOLDER_ID && key.name == meta) {
                    found.push((key, Record::parse(self.catalog.data(r)?)?));
                }
                Ok(true)
            })?;
        }
        let mut out = Vec::with_capacity(found.len());
        for (k, r) in found {
            if let Some(e) = self.entry(k, r)? {
                out.push(e);
            }
        }
        Ok(out)
    }

    /// The root folder as an entry.
    ///
    /// # Errors
    ///
    /// The catalog has no root folder.
    pub fn root(&self) -> Result<Entry> {
        let t = self
            .thread(ROOT_FOLDER_ID)?
            .ok_or_else(|| Error::Malformed("no root folder thread".into()))?;
        self.lookup(t.parent_id, &t.name)?
            .ok_or_else(|| Error::Malformed("no root folder record".into()))
    }

    /// The entry at `path`: `/`-separated names from the root, where `:`
    /// stands for a `/` in a name. Names are compared in the volume's name
    /// order; non-ASCII names must be given decomposed, as HFS+ stores
    /// them.
    ///
    /// # Errors
    ///
    /// [`Error::NotFound`] when a component is missing or a non-final
    /// component is a file; the catalog is malformed.
    pub fn resolve(&self, path: &str) -> Result<Entry> {
        let mut at = self.root()?;
        for part in path.split('/').filter(|p| !p.is_empty()) {
            let Item::Folder(f) = &at.item else {
                return Err(Error::NotFound(path.to_string()));
            };
            at = self
                .lookup(f.folder_id, &catalog_name(part))?
                .ok_or_else(|| Error::NotFound(path.to_string()))?;
        }
        Ok(at)
    }

    /// The bytes of fork `fork` of the file `entry`; a hard link reads its
    /// indirect node file.
    ///
    /// # Errors
    ///
    /// The entry is a folder or a hard link with no node, or the fork is
    /// malformed.
    pub fn read(&self, entry: &Entry, fork: ForkType) -> Result<Vec<u8>> {
        if let Item::File {
            file, target: None, ..
        } = &entry.item
            && let Some(n) = file.link_reference()
        {
            return Err(Error::NotFound(format!(
                "{}: hard link to {INODE_PREFIX}{n}",
                entry.name
            )));
        }
        let f = entry
            .content()
            .ok_or_else(|| Error::Unsupported(format!("{} is a folder", entry.name)))?;
        let fd = match fork {
            ForkType::Data => &f.data_fork,
            ForkType::Resource => &f.resource_fork,
        };
        self.read_fork(f.file_id, fork, fd)
    }

    /// Every folder and file under the root, depth first in catalog order,
    /// the metadata directory left out.
    ///
    /// # Errors
    ///
    /// The catalog is malformed or a folder appears twice.
    pub fn walk(&self) -> Result<Vec<WalkEntry>> {
        let mut out = Vec::new();
        let mut seen = HashSet::from([ROOT_FOLDER_ID]);
        let mut stack = vec![(ROOT_FOLDER_ID, String::new())];
        while let Some((id, prefix)) = stack.pop() {
            let mut folders = Vec::new();
            for e in self.list(id)? {
                let path = format!("{prefix}/{}", path_component(&e.name));
                if let Item::Folder(f) = &e.item {
                    if !seen.insert(f.folder_id) {
                        return Err(Error::Malformed(format!(
                            "folder {} appears twice",
                            f.folder_id
                        )));
                    }
                    folders.push((f.folder_id, path.clone()));
                }
                out.push(WalkEntry { path, entry: e });
            }
            stack.extend(folders.into_iter().rev());
        }
        out.sort_by(|a, b| a.path.cmp(&b.path));
        Ok(out)
    }

    /// Every record of the attributes file, in key order; empty when the
    /// volume has none.
    ///
    /// # Errors
    ///
    /// The attributes B-tree is malformed.
    pub fn attributes(&self) -> Result<Vec<Attribute>> {
        let Some(t) = &self.attributes else {
            return Ok(Vec::new());
        };
        t.leaf_records()?
            .into_iter()
            .map(|r| Attribute::parse(t.key(r)?, t.data(r)?))
            .collect()
    }

    /// The journal, when the volume header says it has one.
    ///
    /// # Errors
    ///
    /// The journal info block or header is outside the volume.
    pub fn journal(&self) -> Result<Option<Journal>> {
        let h = &self.header;
        if h.attributes & ATTR_JOURNALED == 0 || h.journal_info_block == 0 {
            return Ok(None);
        }
        let at = h.journal_info_block as usize * h.block_size as usize;
        Journal::parse(self.bytes, h.journal_info_block, at).map(Some)
    }
}

fn read_extents(bytes: &[u8], h: &VolumeHeader, ext: &[Extent], fd: &ForkData) -> Result<Vec<u8>> {
    let bs = u64::from(h.block_size);
    let blocks: u64 = ext.iter().map(|e| u64::from(e.block_count)).sum();
    if fd.logical_size > blocks * bs {
        return Err(Error::Malformed(format!(
            "fork of {} bytes in {blocks} blocks of {bs}",
            fd.logical_size
        )));
    }
    if blocks < u64::from(fd.total_blocks) {
        return Err(Error::Malformed(format!(
            "fork extents cover {blocks} of {} blocks",
            fd.total_blocks
        )));
    }
    let want = usize::try_from(fd.logical_size).map_err(|_| Error::Truncated("fork"))?;
    let mut out = Vec::with_capacity(want.min(bytes.len()));
    for e in ext {
        if out.len() >= want {
            break;
        }
        if u64::from(e.start_block) + u64::from(e.block_count) > u64::from(h.total_blocks) {
            return Err(Error::Malformed(format!(
                "extent {}+{} past totalBlocks {}",
                e.start_block, e.block_count, h.total_blocks
            )));
        }
        let at = e.start_block as usize * bs as usize;
        let len = (e.block_count as usize * bs as usize).min(want - out.len());
        out.extend_from_slice(be::slice(bytes, at, len, "fork extent")?);
    }
    Ok(out)
}
