//! The catalog file: keys (parent folder id and UTF-16 name) and the folder,
//! file, folder thread and file thread records of its leaves.

use std::cmp::Ordering;

use crate::be;
use crate::error::{Error, Result};
use crate::hfsplus::fork::{FORK_DATA_LEN, ForkData};
use crate::hfsplus::unicode::NameOrder;

/// The parent id of the root folder.
pub const ROOT_PARENT_ID: u32 = 1;
/// The root folder's id.
pub const ROOT_FOLDER_ID: u32 = 2;
/// The extents overflow file's id.
pub const EXTENTS_FILE_ID: u32 = 3;
/// The catalog file's id.
pub const CATALOG_FILE_ID: u32 = 4;
/// The bad blocks file's id.
pub const BAD_BLOCKS_FILE_ID: u32 = 5;
/// The allocation file's id.
pub const ALLOCATION_FILE_ID: u32 = 6;
/// The startup file's id.
pub const STARTUP_FILE_ID: u32 = 7;
/// The attributes file's id.
pub const ATTRIBUTES_FILE_ID: u32 = 8;
/// The first id given to user files and folders.
pub const FIRST_USER_ID: u32 = 16;
/// The longest name, in UTF-16 code units.
pub const MAX_NAME_LEN: usize = 255;

/// `recordType` of a folder record.
pub const FOLDER_RECORD: u16 = 1;
/// `recordType` of a file record.
pub const FILE_RECORD: u16 = 2;
/// `recordType` of a folder thread record.
pub const FOLDER_THREAD_RECORD: u16 = 3;
/// `recordType` of a file thread record.
pub const FILE_THREAD_RECORD: u16 = 4;
/// The size of a folder record.
pub const FOLDER_RECORD_LEN: usize = 88;
/// The size of a file record.
pub const FILE_RECORD_LEN: usize = 248;
/// `fileType` of a hard link file: `hlnk`.
pub const HARD_LINK_TYPE: [u8; 4] = *b"hlnk";
/// `fileCreator` of a hard link file: `hfs+`.
pub const HFS_PLUS_CREATOR: [u8; 4] = *b"hfs+";

/// A catalog key.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct CatalogKey {
    /// `parentID`.
    pub parent_id: u32,
    /// `nodeName`, UTF-16 code units.
    pub name: Vec<u16>,
}

/// The `HFSUniStr255` at `at`: length, then UTF-16BE code units.
pub(crate) fn uni_str(b: &[u8], at: usize, what: &'static str) -> Result<Vec<u16>> {
    let len = usize::from(be::u16(b, at, what)?);
    if len > MAX_NAME_LEN {
        return Err(Error::Malformed(format!("{what}: {len} characters")));
    }
    let s = be::slice(b, at + 2, 2 * len, what)?;
    Ok(s.as_chunks::<2>()
        .0
        .iter()
        .map(|&c| u16::from_be_bytes(c))
        .collect())
}

/// UTF-16 code units as text; an unpaired surrogate becomes U+FFFD.
pub fn name_string(name: &[u16]) -> String {
    String::from_utf16_lossy(name)
}

impl CatalogKey {
    /// Read a key from its bytes, `keyLength` included.
    ///
    /// # Errors
    ///
    /// The key is shorter than its name, or the name is too long.
    pub fn parse(k: &[u8]) -> Result<CatalogKey> {
        let len = usize::from(be::u16(k, 0, "catalog keyLength")?);
        if len < 6 {
            return Err(Error::Malformed(format!("catalog keyLength {len}")));
        }
        let name = uni_str(k, 6, "catalog key name")?;
        if 6 + 2 * name.len() > len {
            return Err(Error::Malformed(format!(
                "catalog keyLength {len} is shorter than its name"
            )));
        }
        Ok(CatalogKey {
            parent_id: be::u32(k, 2, "catalog key parentID")?,
            name,
        })
    }

    /// The catalog order: `parentID`, then the name in `order`.
    pub fn compare(&self, other: &CatalogKey, order: NameOrder) -> Ordering {
        self.parent_id
            .cmp(&other.parent_id)
            .then_with(|| order.compare(&self.name, &other.name))
    }

    /// The name as text.
    pub fn name_string(&self) -> String {
        name_string(&self.name)
    }
}

/// `HFSPlusBSDInfo`.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct BsdInfo {
    /// `ownerID`.
    pub owner_id: u32,
    /// `groupID`.
    pub group_id: u32,
    /// `adminFlags`.
    pub admin_flags: u8,
    /// `ownerFlags`.
    pub owner_flags: u8,
    /// `fileMode`.
    pub file_mode: u16,
    /// `special`: `iNodeNum` of a hard link file, `linkCount` of an
    /// indirect node file, `rawDevice` of a device file.
    pub special: u32,
}

impl BsdInfo {
    fn parse(b: &[u8], at: usize) -> Result<BsdInfo> {
        let s = be::slice(b, at, 16, "BSD info")?;
        Ok(BsdInfo {
            owner_id: be::u32(s, 0, "ownerID")?,
            group_id: be::u32(s, 4, "groupID")?,
            admin_flags: s[8],
            owner_flags: s[9],
            file_mode: be::u16(s, 10, "fileMode")?,
            special: be::u32(s, 12, "special")?,
        })
    }
}

/// A folder record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Folder {
    /// `flags`.
    pub flags: u16,
    /// `valence`: the items directly inside.
    pub valence: u32,
    /// `folderID`.
    pub folder_id: u32,
    /// `createDate`, seconds since 1904 UTC.
    pub create_date: u32,
    /// `contentModDate`.
    pub content_mod_date: u32,
    /// `permissions`.
    pub bsd: BsdInfo,
    /// `textEncoding`.
    pub text_encoding: u32,
}

/// A file record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct File {
    /// `flags`.
    pub flags: u16,
    /// `fileID`.
    pub file_id: u32,
    /// `createDate`, seconds since 1904 UTC.
    pub create_date: u32,
    /// `contentModDate`.
    pub content_mod_date: u32,
    /// `permissions`.
    pub bsd: BsdInfo,
    /// `userInfo.fdType`.
    pub file_type: [u8; 4],
    /// `userInfo.fdCreator`.
    pub creator: [u8; 4],
    /// `userInfo.fdFlags`.
    pub finder_flags: u16,
    /// `textEncoding`.
    pub text_encoding: u32,
    /// `dataFork`.
    pub data_fork: ForkData,
    /// `resourceFork`.
    pub resource_fork: ForkData,
}

impl File {
    /// The link reference of a hard link file (type `hlnk`, creator
    /// `hfs+`): the `iNodeNum` naming its indirect node file `iNode<n>`.
    pub fn link_reference(&self) -> Option<u32> {
        (self.file_type == HARD_LINK_TYPE && self.creator == HFS_PLUS_CREATOR)
            .then_some(self.bsd.special)
    }
}

/// A thread record: the parent and name of the folder or file whose id is
/// the key's `parentID`.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Thread {
    /// `parentID`.
    pub parent_id: u32,
    /// `nodeName`.
    pub name: Vec<u16>,
}

/// A catalog leaf record.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Record {
    /// A folder.
    Folder(Folder),
    /// A file.
    File(File),
    /// A folder thread.
    FolderThread(Thread),
    /// A file thread.
    FileThread(Thread),
}

impl Record {
    /// Read the data of a catalog leaf record.
    ///
    /// # Errors
    ///
    /// The record is short, or its `recordType` is not 1 to 4.
    pub fn parse(d: &[u8]) -> Result<Record> {
        let t = be::u16(d, 0, "catalog recordType")?;
        match t {
            FOLDER_RECORD => {
                be::slice(d, 0, FOLDER_RECORD_LEN, "folder record")?;
                Ok(Record::Folder(Folder {
                    flags: be::u16(d, 2, "folder flags")?,
                    valence: be::u32(d, 4, "valence")?,
                    folder_id: be::u32(d, 8, "folderID")?,
                    create_date: be::u32(d, 12, "createDate")?,
                    content_mod_date: be::u32(d, 16, "contentModDate")?,
                    bsd: BsdInfo::parse(d, 32)?,
                    text_encoding: be::u32(d, 80, "textEncoding")?,
                }))
            }
            FILE_RECORD => {
                be::slice(d, 0, FILE_RECORD_LEN, "file record")?;
                Ok(Record::File(File {
                    flags: be::u16(d, 2, "file flags")?,
                    file_id: be::u32(d, 8, "fileID")?,
                    create_date: be::u32(d, 12, "createDate")?,
                    content_mod_date: be::u32(d, 16, "contentModDate")?,
                    bsd: BsdInfo::parse(d, 32)?,
                    file_type: be::tag(d, 48, "fdType")?,
                    creator: be::tag(d, 52, "fdCreator")?,
                    finder_flags: be::u16(d, 56, "fdFlags")?,
                    text_encoding: be::u32(d, 80, "textEncoding")?,
                    data_fork: ForkData::parse(d, 88)?,
                    resource_fork: ForkData::parse(d, 88 + FORK_DATA_LEN)?,
                }))
            }
            FOLDER_THREAD_RECORD | FILE_THREAD_RECORD => {
                let th = Thread {
                    parent_id: be::u32(d, 4, "thread parentID")?,
                    name: uni_str(d, 8, "thread name")?,
                };
                Ok(if t == FOLDER_THREAD_RECORD {
                    Record::FolderThread(th)
                } else {
                    Record::FileThread(th)
                })
            }
            t => Err(Error::Malformed(format!("catalog recordType {t}"))),
        }
    }
}
