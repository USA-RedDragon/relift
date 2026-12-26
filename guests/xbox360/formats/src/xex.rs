//! Parsing an XEX2 container and loading its PE basefile into an [`Image`].
//!
//! Layout (all fields big-endian): magic `XEX2`, module flags, PE data
//! offset, a reserved word, security info offset, the optional header count
//! and a table of (key, value) pairs. The low byte of a key says how the
//! value is used: 0 or 1, the value is the datum; `0xFF`, the value is the
//! offset of a block whose first word is its size including that word; any
//! other byte `n`, the value is the offset of `n` words.
//!
//! Import records: each library lists the addresses of its records inside
//! the image. The word stored at a record address has the record type in
//! its top byte (0 a variable slot, 1 a thunk of four instructions), the
//! library index in bits 16 to 23 and the ordinal in the low 16 bits.

use crate::bytes::{slice, u16_at, u32_at};
use crate::error::{Error, Result, format};
use crate::pe::{Pe, RuntimeFunction};

/// Magic of the container.
pub const MAGIC: &[u8; 4] = b"XEX2";
/// Module flag: the module is a title.
pub const MODULE_TITLE: u32 = 0x0000_0001;
/// Module flag: the module exports to titles.
pub const MODULE_EXPORTS_TO_TITLE: u32 = 0x0000_0002;
/// Module flag: the module is a DLL.
pub const MODULE_DLL: u32 = 0x0000_0008;
/// Module flag: the module is a patch.
pub const MODULE_PATCH: u32 = 0x0000_0010;

/// Image flag: the image uses 4 KiB pages instead of 64 KiB.
pub const IMAGE_SMALL_PAGES: u32 = 0x1000_0000;

/// Key: resource info.
pub const KEY_RESOURCE_INFO: u32 = 0x0000_02FF;
/// Key: base file format (encryption, compression).
pub const KEY_FILE_FORMAT: u32 = 0x0000_03FF;
/// Key: bounding path.
pub const KEY_BOUNDING_PATH: u32 = 0x0000_80FF;
/// Key: original base address.
pub const KEY_ORIGINAL_BASE: u32 = 0x0001_0001;
/// Key: entry point.
pub const KEY_ENTRY_POINT: u32 = 0x0001_0100;
/// Key: image base address.
pub const KEY_IMAGE_BASE: u32 = 0x0001_0201;
/// Key: import libraries.
pub const KEY_IMPORT_LIBRARIES: u32 = 0x0001_03FF;
/// Key: original PE name.
pub const KEY_ORIGINAL_PE_NAME: u32 = 0x0001_83FF;
/// Key: thread-local storage info.
pub const KEY_TLS_INFO: u32 = 0x0002_0104;
/// Key: default stack size.
pub const KEY_STACK_SIZE: u32 = 0x0002_0200;
/// Key: default file system cache size.
pub const KEY_FS_CACHE_SIZE: u32 = 0x0002_0301;
/// Key: default heap size.
pub const KEY_HEAP_SIZE: u32 = 0x0002_0401;
/// Key: system flags.
pub const KEY_SYSTEM_FLAGS: u32 = 0x0003_0000;
/// Key: execution info.
pub const KEY_EXECUTION_INFO: u32 = 0x0004_0006;
/// Key: game ratings.
pub const KEY_GAME_RATINGS: u32 = 0x0004_0310;

/// Size of the thunk stub at a thunk record: four instructions.
pub const THUNK_SIZE: u32 = 16;

const MAX_BASEFILE: usize = 0x2000_0000;
const SECURITY_FIXED: usize = 0x184;
const LIBRARY_FIXED: usize = 40;

/// A packed version word: 4 bits major, 4 minor, 16 build, 8 revision.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Version {
    /// Major.
    pub major: u8,
    /// Minor.
    pub minor: u8,
    /// Build.
    pub build: u16,
    /// Quick-fix revision.
    pub qfe: u8,
}

impl Version {
    /// Unpacks a version word.
    pub fn from_word(w: u32) -> Version {
        Version {
            major: (w >> 28) as u8,
            minor: ((w >> 24) & 0xF) as u8,
            build: ((w >> 8) & 0xFFFF) as u16,
            qfe: w as u8,
        }
    }

    /// Packs the version into a word.
    pub fn to_word(self) -> u32 {
        u32::from(self.major & 0xF) << 28
            | u32::from(self.minor & 0xF) << 24
            | u32::from(self.build) << 8
            | u32::from(self.qfe)
    }
}

/// An optional header kept as it stands in the file.
#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct RawHeader {
    /// The key.
    pub key: u32,
    /// The table's value word (the datum, or an offset for block keys).
    pub value: u32,
    /// The block's bytes (empty for a key whose value is the datum). For a
    /// `0xFF` key these are the bytes after the size word.
    pub data: Vec<u8>,
}

/// Compression of the basefile.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Compression {
    /// Stored as is.
    None,
    /// Data blocks separated by zero runs.
    Basic,
}

/// One basic-compression pair: bytes stored in the file, then zeros.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct BlockPair {
    /// Bytes copied from the file.
    pub data_size: u32,
    /// Zero bytes that follow them.
    pub zero_size: u32,
}

/// The base file format header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct FileFormat {
    /// Encryption type; always 0 (none) in a file this crate accepts.
    pub encryption: u16,
    /// Compression.
    pub compression: Compression,
    /// The block list of basic compression (empty for none).
    pub blocks: Vec<BlockPair>,
}

/// One entry of the resource info header.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Resource {
    /// Name, up to eight characters.
    pub name: String,
    /// Address in the image.
    pub address: u32,
    /// Size in bytes.
    pub size: u32,
}

/// Thread-local storage info.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct Tls {
    /// Number of slots.
    pub slot_count: u32,
    /// Address of the initial data.
    pub raw_data_address: u32,
    /// Size of each slot's data.
    pub data_size: u32,
    /// Bytes of initial data.
    pub raw_data_size: u32,
}

/// Execution info.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Default)]
pub struct ExecutionInfo {
    /// Media id.
    pub media_id: u32,
    /// Version.
    pub version: Version,
    /// Base version.
    pub base_version: Version,
    /// Title id.
    pub title_id: u32,
    /// Platform.
    pub platform: u8,
    /// Executable type.
    pub executable_type: u8,
    /// Disc number.
    pub disc_number: u8,
    /// Disc count.
    pub disc_count: u8,
    /// Savegame id.
    pub savegame_id: u32,
}

/// One page descriptor of the security info.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct PageDescriptor {
    /// Number of pages (the word's upper 28 bits).
    pub pages: u32,
    /// Info bits (the word's low 4 bits): 1 code, 2 read-only data, 3 data.
    pub info: u8,
}

/// The security info block, without signatures, digests and keys.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct SecurityInfo {
    /// Size of the block.
    pub header_size: u32,
    /// Size of the image.
    pub image_size: u32,
    /// Image info size field.
    pub info_size: u32,
    /// Image flags.
    pub image_flags: u32,
    /// Load address: the image base.
    pub load_address: u32,
    /// Number of import tables.
    pub import_table_count: u32,
    /// Media id bytes.
    pub media_id: [u8; 16],
    /// Region flags.
    pub region: u32,
    /// Allowed media types.
    pub allowed_media_types: u32,
    /// The page descriptors.
    pub pages: Vec<PageDescriptor>,
}

impl SecurityInfo {
    /// Bytes per page: 4 KiB when [`IMAGE_SMALL_PAGES`] is set, else 64 KiB.
    pub fn page_size(&self) -> u32 {
        if self.image_flags & IMAGE_SMALL_PAGES != 0 {
            0x1000
        } else {
            0x10000
        }
    }
}

/// What an import record is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum ImportKind {
    /// A word the runtime fills with the export's address or value.
    Variable,
    /// A four-instruction stub the runtime patches.
    Thunk,
}

/// An import library.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ImportLibrary {
    /// Name from the string table.
    pub name: String,
    /// Library id word.
    pub id: u32,
    /// Version.
    pub version: Version,
    /// Minimum version.
    pub min_version: Version,
    /// The digest bytes of the record.
    pub digest: [u8; 20],
    /// Addresses of the import records.
    pub records: Vec<u32>,
}

/// One import record resolved against the image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Import {
    /// Library name.
    pub library: String,
    /// Index of the library in the import list.
    pub library_index: usize,
    /// Export ordinal.
    pub ordinal: u16,
    /// Variable or thunk.
    pub kind: ImportKind,
    /// Address of the record.
    pub address: u32,
}

/// What a loaded section holds.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SectionKind {
    /// Code.
    Code,
    /// Initialized data.
    Data,
    /// Zero-filled data.
    Bss,
}

/// A section of the loaded image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ImageSection {
    /// Name.
    pub name: String,
    /// Absolute address.
    pub addr: u32,
    /// Size in memory.
    pub size: u32,
    /// Kind.
    pub kind: SectionKind,
    /// Readable.
    pub read: bool,
    /// Writable.
    pub write: bool,
    /// Executable.
    pub exec: bool,
}

/// The loaded image.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Image {
    /// Load address.
    pub base: u32,
    /// Size in bytes.
    pub size: u32,
    /// Absolute entry point.
    pub entry: u32,
    /// The bytes at `base..base + size`.
    pub memory: Vec<u8>,
    /// Sections in table order.
    pub sections: Vec<ImageSection>,
    /// The `.pdata` function table in file order.
    pub functions: Vec<RuntimeFunction>,
    /// Every import record, library by library.
    pub imports: Vec<Import>,
    /// Default stack size from the optional header (0 when absent).
    pub stack_size: u32,
    /// Default heap size from the optional header (0 when absent).
    pub heap_size: u32,
    /// Thread-local storage info.
    pub tls: Option<Tls>,
    /// Execution info.
    pub execution: Option<ExecutionInfo>,
}

impl Image {
    /// Whether the address lies in the image.
    pub fn contains(&self, addr: u32) -> bool {
        addr >= self.base && (addr - self.base) < self.size
    }

    /// `len` bytes at `addr`, if they lie in the image.
    pub fn bytes(&self, addr: u32, len: usize) -> Option<&[u8]> {
        let off = addr.checked_sub(self.base)? as usize;
        self.memory.get(off..off.checked_add(len)?)
    }

    /// The big-endian word at `addr`.
    pub fn word(&self, addr: u32) -> Option<u32> {
        let b = self.bytes(addr, 4)?;
        Some(u32::from_be_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// The section that holds `addr`.
    pub fn section_at(&self, addr: u32) -> Option<&ImageSection> {
        self.sections
            .iter()
            .find(|s| addr >= s.addr && addr - s.addr < s.size)
    }

    /// The addresses of the thunk stubs, in import order.
    pub fn thunk_addresses(&self) -> Vec<u32> {
        self.imports
            .iter()
            .filter(|i| i.kind == ImportKind::Thunk)
            .map(|i| i.address)
            .collect()
    }

    /// The addresses of the variable slots, in import order.
    pub fn variable_slots(&self) -> Vec<u32> {
        self.imports
            .iter()
            .filter(|i| i.kind == ImportKind::Variable)
            .map(|i| i.address)
            .collect()
    }

    /// The import whose record is at `addr`.
    pub fn import_at(&self, addr: u32) -> Option<&Import> {
        self.imports.iter().find(|i| i.address == addr)
    }

    /// The thunk import whose stub contains `addr`.
    pub fn thunk_containing(&self, addr: u32) -> Option<&Import> {
        self.imports.iter().find(|i| {
            i.kind == ImportKind::Thunk && addr >= i.address && addr - i.address < THUNK_SIZE
        })
    }
}

/// A parsed XEX2 file with its basefile.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Xex {
    /// Module flags.
    pub module_flags: u32,
    /// Offset of the PE data in the file.
    pub pe_offset: u32,
    /// Offset of the security info in the file.
    pub security_offset: u32,
    /// The security info.
    pub security: SecurityInfo,
    /// Every optional header as stored.
    pub headers: Vec<RawHeader>,
    /// The optional headers this crate does not decode.
    pub unknown: Vec<RawHeader>,
    /// Base file format.
    pub file_format: FileFormat,
    /// Entry point.
    pub entry_point: Option<u32>,
    /// Image base address.
    pub image_base: Option<u32>,
    /// Original base address.
    pub original_base: Option<u32>,
    /// Default stack size.
    pub default_stack_size: Option<u32>,
    /// Default heap size.
    pub default_heap_size: Option<u32>,
    /// Default file system cache size.
    pub default_fs_cache_size: Option<u32>,
    /// System flags.
    pub system_flags: Option<u32>,
    /// Thread-local storage info.
    pub tls: Option<Tls>,
    /// Execution info.
    pub execution: Option<ExecutionInfo>,
    /// Import libraries.
    pub libraries: Vec<ImportLibrary>,
    /// Resources.
    pub resources: Vec<Resource>,
    /// Bounding path.
    pub bounding_path: Option<String>,
    /// Original PE name.
    pub original_pe_name: Option<String>,
    /// Raw game ratings.
    pub game_ratings: Option<Vec<u8>>,
    /// The PE basefile, decompressed.
    pub basefile: Vec<u8>,
}

fn word_of(h: &RawHeader, i: usize) -> Result<u32> {
    u32_at(&h.data, i * 4, "optional header words")
}

fn nul_string(d: &[u8]) -> String {
    let n = d.iter().position(|&c| c == 0).unwrap_or(d.len());
    String::from_utf8_lossy(&d[..n]).into_owned()
}

fn parse_file_format(h: &RawHeader) -> Result<FileFormat> {
    let encryption = u16_at(&h.data, 0, "encryption type")?;
    let compression = u16_at(&h.data, 2, "compression type")?;
    if encryption != 0 {
        return Err(Error::Encrypted { kind: encryption });
    }
    match compression {
        0 => Ok(FileFormat {
            encryption,
            compression: Compression::None,
            blocks: Vec::new(),
        }),
        1 => {
            let rest = &h.data[4..];
            if !rest.len().is_multiple_of(8) {
                return format("basic compression block list is not a whole number of pairs");
            }
            let blocks = rest
                .as_chunks::<8>()
                .0
                .iter()
                .map(|c| BlockPair {
                    data_size: u32::from_be_bytes([c[0], c[1], c[2], c[3]]),
                    zero_size: u32::from_be_bytes([c[4], c[5], c[6], c[7]]),
                })
                .collect();
            Ok(FileFormat {
                encryption,
                compression: Compression::Basic,
                blocks,
            })
        }
        kind => Err(Error::Compressed { kind }),
    }
}

fn parse_libraries(h: &RawHeader) -> Result<Vec<ImportLibrary>> {
    let d = &h.data;
    let table = u32_at(d, 0, "string table size")? as usize;
    let strings: Vec<String> = slice(d, 8, table, "import string table")?
        .split(|&c| c == 0)
        .filter(|s| !s.is_empty())
        .map(|s| String::from_utf8_lossy(s).into_owned())
        .collect();
    let mut at = (8 + table).next_multiple_of(4);
    let mut out = Vec::new();
    while at < d.len() {
        let size = u32_at(d, at, "library record size")? as usize;
        let rec = slice(d, at, size, "library record")?;
        if size < LIBRARY_FIXED {
            return format("import library record is too small");
        }
        let n = u16_at(rec, 38, "record count")? as usize;
        if size < LIBRARY_FIXED + 4 * n {
            return format("import library record is smaller than its record list");
        }
        let name_index = u16_at(rec, 36, "name index")? as usize;
        let name = strings.get(name_index).cloned().ok_or_else(|| {
            Error::Format(format!("library name index {name_index} is out of range"))
        })?;
        let mut digest = [0u8; 20];
        digest.copy_from_slice(&rec[4..24]);
        let records = (0..n)
            .map(|i| u32_at(rec, LIBRARY_FIXED + 4 * i, "import record"))
            .collect::<Result<Vec<u32>>>()?;
        out.push(ImportLibrary {
            name,
            id: u32_at(rec, 24, "library id")?,
            version: Version::from_word(u32_at(rec, 28, "library version")?),
            min_version: Version::from_word(u32_at(rec, 32, "library minimum version")?),
            digest,
            records,
        });
        at += size;
    }
    Ok(out)
}

fn parse_security(b: &[u8], at: usize) -> Result<SecurityInfo> {
    slice(b, at, SECURITY_FIXED, "security info")?;
    let n = u32_at(b, at + 0x180, "page descriptor count")? as usize;
    let mut pages = Vec::new();
    for i in 0..n {
        let w = u32_at(b, at + SECURITY_FIXED + 24 * i, "page descriptor")?;
        slice(b, at + SECURITY_FIXED + 24 * i, 24, "page descriptor")?;
        pages.push(PageDescriptor {
            pages: w >> 4,
            info: (w & 0xF) as u8,
        });
    }
    let mut media_id = [0u8; 16];
    media_id.copy_from_slice(slice(b, at + 0x140, 16, "media id")?);
    Ok(SecurityInfo {
        header_size: u32_at(b, at, "security header size")?,
        image_size: u32_at(b, at + 4, "image size")?,
        info_size: u32_at(b, at + 0x108, "image info size")?,
        image_flags: u32_at(b, at + 0x10C, "image flags")?,
        load_address: u32_at(b, at + 0x110, "load address")?,
        import_table_count: u32_at(b, at + 0x128, "import table count")?,
        media_id,
        region: u32_at(b, at + 0x178, "region")?,
        allowed_media_types: u32_at(b, at + 0x17C, "allowed media types")?,
        pages,
    })
}

fn expand_basic(tail: &[u8], blocks: &[BlockPair]) -> Result<Vec<u8>> {
    let mut out: Vec<u8> = Vec::new();
    let mut at = 0usize;
    for p in blocks {
        let data = slice(tail, at, p.data_size as usize, "compressed block")?;
        let total = out
            .len()
            .saturating_add(data.len())
            .saturating_add(p.zero_size as usize);
        if total > MAX_BASEFILE {
            return format("decompressed basefile is too large");
        }
        out.extend_from_slice(data);
        out.resize(total, 0);
        at += data.len();
    }
    Ok(out)
}

impl Xex {
    /// Parses the container and produces the basefile. Refuses encrypted
    /// files and compression other than none and basic.
    pub fn parse(b: &[u8]) -> Result<Xex> {
        if slice(b, 0, 4, "magic")? != MAGIC {
            return format("the magic is not XEX2");
        }
        let module_flags = u32_at(b, 4, "module flags")?;
        let pe_offset = u32_at(b, 8, "PE data offset")?;
        let security_offset = u32_at(b, 0x10, "security info offset")?;
        let count = u32_at(b, 0x14, "optional header count")? as usize;
        slice(b, 0x18, count.saturating_mul(8), "optional header table")?;
        let mut headers = Vec::with_capacity(count);
        for i in 0..count {
            let key = u32_at(b, 0x18 + 8 * i, "optional header key")?;
            let value = u32_at(b, 0x1C + 8 * i, "optional header value")?;
            let at = value as usize;
            let data = match key & 0xFF {
                0 | 1 => Vec::new(),
                0xFF => {
                    let size = u32_at(b, at, "optional header size")? as usize;
                    if size < 4 {
                        return format("optional header block is smaller than its size word");
                    }
                    slice(b, at.saturating_add(4), size - 4, "optional header block")?.to_vec()
                }
                n => slice(b, at, n as usize * 4, "optional header words")?.to_vec(),
            };
            headers.push(RawHeader { key, value, data });
        }
        let find = |k: u32| headers.iter().find(|h| h.key == k);
        let inline = |k: u32| find(k).map(|h| h.value);

        let ff = find(KEY_FILE_FORMAT)
            .ok_or_else(|| Error::Format("no base file format header".into()))?;
        let file_format = parse_file_format(ff)?;

        let libraries = match find(KEY_IMPORT_LIBRARIES) {
            Some(h) => parse_libraries(h)?,
            None => Vec::new(),
        };
        let resources = match find(KEY_RESOURCE_INFO) {
            Some(h) => h
                .data
                .as_chunks::<16>()
                .0
                .iter()
                .map(|c| {
                    Ok(Resource {
                        name: nul_string(&c[..8]),
                        address: u32_at(c, 8, "resource address")?,
                        size: u32_at(c, 12, "resource size")?,
                    })
                })
                .collect::<Result<Vec<_>>>()?,
            None => Vec::new(),
        };
        let tls = match find(KEY_TLS_INFO) {
            Some(h) => Some(Tls {
                slot_count: word_of(h, 0)?,
                raw_data_address: word_of(h, 1)?,
                data_size: word_of(h, 2)?,
                raw_data_size: word_of(h, 3)?,
            }),
            None => None,
        };
        let execution = match find(KEY_EXECUTION_INFO) {
            Some(h) => {
                let w = word_of(h, 4)?;
                Some(ExecutionInfo {
                    media_id: word_of(h, 0)?,
                    version: Version::from_word(word_of(h, 1)?),
                    base_version: Version::from_word(word_of(h, 2)?),
                    title_id: word_of(h, 3)?,
                    platform: (w >> 24) as u8,
                    executable_type: (w >> 16) as u8,
                    disc_number: (w >> 8) as u8,
                    disc_count: w as u8,
                    savegame_id: word_of(h, 5)?,
                })
            }
            None => None,
        };
        let known = [
            KEY_RESOURCE_INFO,
            KEY_FILE_FORMAT,
            KEY_BOUNDING_PATH,
            KEY_ORIGINAL_BASE,
            KEY_ENTRY_POINT,
            KEY_IMAGE_BASE,
            KEY_IMPORT_LIBRARIES,
            KEY_ORIGINAL_PE_NAME,
            KEY_TLS_INFO,
            KEY_STACK_SIZE,
            KEY_FS_CACHE_SIZE,
            KEY_HEAP_SIZE,
            KEY_SYSTEM_FLAGS,
            KEY_EXECUTION_INFO,
            KEY_GAME_RATINGS,
        ];
        let unknown = headers
            .iter()
            .filter(|h| !known.contains(&h.key))
            .cloned()
            .collect();

        let security = parse_security(b, security_offset as usize)?;
        let tail = b.get(pe_offset as usize..).ok_or(Error::Range {
            what: "PE data",
            offset: u64::from(pe_offset),
            len: 1,
        })?;
        let basefile = match file_format.compression {
            Compression::None => tail.to_vec(),
            Compression::Basic => expand_basic(tail, &file_format.blocks)?,
        };

        Ok(Xex {
            module_flags,
            pe_offset,
            security_offset,
            security,
            file_format,
            entry_point: inline(KEY_ENTRY_POINT),
            image_base: inline(KEY_IMAGE_BASE),
            original_base: inline(KEY_ORIGINAL_BASE),
            default_stack_size: inline(KEY_STACK_SIZE),
            default_heap_size: inline(KEY_HEAP_SIZE),
            default_fs_cache_size: inline(KEY_FS_CACHE_SIZE),
            system_flags: inline(KEY_SYSTEM_FLAGS),
            tls,
            execution,
            libraries,
            resources,
            bounding_path: find(KEY_BOUNDING_PATH).map(|h| nul_string(&h.data)),
            original_pe_name: find(KEY_ORIGINAL_PE_NAME).map(|h| nul_string(&h.data)),
            game_ratings: find(KEY_GAME_RATINGS).map(|h| h.data.clone()),
            unknown,
            headers,
            basefile,
        })
    }

    /// The address the image loads at: the image base header, else the
    /// security info's load address.
    pub fn load_base(&self) -> u32 {
        self.image_base.unwrap_or(self.security.load_address)
    }

    /// Parses the PE basefile and builds the loaded image.
    pub fn load(&self) -> Result<Image> {
        let pe = Pe::parse(&self.basefile)?;
        let base = self.load_base();
        let memory = pe.memory(&self.basefile)?;
        let size = pe.size_of_image;
        let entry = self
            .entry_point
            .unwrap_or_else(|| base.wrapping_add(pe.entry_rva));
        if entry < base || entry - base >= size {
            return format(format!("entry point {entry:#010x} is outside the image"));
        }
        let sections = pe
            .sections
            .iter()
            .map(|s| ImageSection {
                name: s.name.clone(),
                addr: base.wrapping_add(s.virtual_address),
                size: s.extent(),
                kind: if s.is_code() {
                    SectionKind::Code
                } else if s.is_bss() {
                    SectionKind::Bss
                } else {
                    SectionKind::Data
                },
                read: s.readable(),
                write: s.writable(),
                exec: s.executable(),
            })
            .collect();
        let functions = pe.runtime_functions(&memory)?;
        let mut imports = Vec::new();
        for (li, lib) in self.libraries.iter().enumerate() {
            for &addr in &lib.records {
                let off = addr
                    .checked_sub(base)
                    .filter(|o| (*o as usize).saturating_add(4) <= memory.len())
                    .ok_or_else(|| {
                        Error::Format(format!("import record {addr:#010x} is outside the image"))
                    })? as usize;
                let w = u32::from_be_bytes([
                    memory[off],
                    memory[off + 1],
                    memory[off + 2],
                    memory[off + 3],
                ]);
                let kind = match w >> 24 {
                    0 => ImportKind::Variable,
                    1 => ImportKind::Thunk,
                    t => {
                        return format(format!("import record {addr:#010x} has unknown type {t}"));
                    }
                };
                imports.push(Import {
                    library: lib.name.clone(),
                    library_index: li,
                    ordinal: w as u16,
                    kind,
                    address: addr,
                });
            }
        }
        Ok(Image {
            base,
            size,
            entry,
            memory,
            sections,
            functions,
            imports,
            stack_size: self.default_stack_size.unwrap_or(0),
            heap_size: self.default_heap_size.unwrap_or(0),
            tls: self.tls,
            execution: self.execution,
        })
    }
}
