//! The XBE, the executable of the original Xbox (xboxdevwiki "Xbe"). The
//! file starts with the image header (`XBEH`, a 256-byte signature that is
//! skipped, then addresses that are valid once the headers are loaded at
//! the base address); the certificate, section headers, section names,
//! library versions and debug names live in that header region. Each
//! section's raw bytes load at its virtual address, zero-filled to its
//! virtual size. The entry point and the kernel thunk table address are
//! stored XORed with a key that tells a retail from a debug build.
//!
//! The signature, the section digests and the certificate's keys are never
//! verified; the keys are not even read.

use std::fmt;

/// The magic at the start of every XBE.
pub const MAGIC: [u8; 4] = *b"XBEH";
/// The smallest image header: up to and including the logo bitmap size.
pub const IMAGE_HEADER_MIN: usize = 0x178;
/// Size of one section header.
pub const SECTION_HEADER_SIZE: usize = 0x38;
/// Size of one library version entry.
pub const LIBRARY_VERSION_SIZE: usize = 16;
/// Size of the TLS directory.
pub const TLS_SIZE: usize = 24;
/// Bytes of the certificate this reader uses: up to and including the
/// version field. The keys after it are skipped.
pub const CERTIFICATE_READ: usize = 0xB0;
/// Characters in the certificate's title name.
pub const TITLE_NAME_CHARS: usize = 40;
/// The entry-point XOR key of a retail build.
pub const ENTRY_RETAIL: u32 = 0xA8FC_57AB;
/// The entry-point XOR key of a debug build.
pub const ENTRY_DEBUG: u32 = 0x9485_9D4B;
/// The entry-point XOR key of a beta build.
pub const ENTRY_BETA: u32 = 0xE682_F45B;
/// The kernel-thunk XOR key of a retail build.
pub const THUNK_RETAIL: u32 = 0x5B6D_40B6;
/// The kernel-thunk XOR key of a debug build.
pub const THUNK_DEBUG: u32 = 0xEFB1_F152;
/// The kernel-thunk XOR key of a beta build.
pub const THUNK_BETA: u32 = 0x4643_7DCD;
/// Most entries read from a zero-terminated table (thunks, TLS callbacks).
pub const TABLE_LIMIT: usize = 4096;
/// Longest debug name read.
pub const NAME_LIMIT: usize = 1024;
/// Largest logo bitmap [`Xbe::logo`] returns.
pub const LOGO_LIMIT: usize = 1 << 20;

/// Which XOR keys decode the entry point and the kernel thunk address.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Build {
    /// Retail keys.
    Retail,
    /// Debug keys.
    Debug,
    /// Beta keys.
    Beta,
}

impl Build {
    /// The entry-point key.
    pub fn entry_key(self) -> u32 {
        match self {
            Build::Retail => ENTRY_RETAIL,
            Build::Debug => ENTRY_DEBUG,
            Build::Beta => ENTRY_BETA,
        }
    }

    /// The kernel-thunk key.
    pub fn thunk_key(self) -> u32 {
        match self {
            Build::Retail => THUNK_RETAIL,
            Build::Debug => THUNK_DEBUG,
            Build::Beta => THUNK_BETA,
        }
    }
}

/// The initialization flags of the image header.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, Default)]
pub struct InitFlags(pub u32);

impl InitFlags {
    /// Mount the utility drive.
    pub fn mount_utility_drive(self) -> bool {
        self.0 & 1 != 0
    }
    /// Format the utility drive.
    pub fn format_utility_drive(self) -> bool {
        self.0 & 2 != 0
    }
    /// Limit the title to 64 MiB of memory.
    pub fn limit_64_megabytes(self) -> bool {
        self.0 & 4 != 0
    }
    /// Do not set up the hard disk.
    pub fn dont_setup_harddisk(self) -> bool {
        self.0 & 8 != 0
    }
}

/// The flags of a section header.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, Default)]
pub struct SectionFlags(pub u32);

impl SectionFlags {
    /// Writable.
    pub fn writable(self) -> bool {
        self.0 & 0x1 != 0
    }
    /// Loaded at launch.
    pub fn preload(self) -> bool {
        self.0 & 0x2 != 0
    }
    /// Executable.
    pub fn executable(self) -> bool {
        self.0 & 0x4 != 0
    }
    /// An inserted file.
    pub fn inserted_file(self) -> bool {
        self.0 & 0x8 != 0
    }
    /// The head page is read-only.
    pub fn head_page_read_only(self) -> bool {
        self.0 & 0x10 != 0
    }
    /// The tail page is read-only.
    pub fn tail_page_read_only(self) -> bool {
        self.0 & 0x20 != 0
    }
}

/// One section header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Section {
    /// Its flags.
    pub flags: SectionFlags,
    /// Address it loads at.
    pub virtual_addr: u32,
    /// Bytes it takes in memory.
    pub virtual_size: u32,
    /// Offset of its bytes in the file.
    pub raw_addr: u32,
    /// Bytes it takes in the file.
    pub raw_size: u32,
    /// Address of its zero-terminated name.
    pub name_addr: u32,
    /// Its name (lossy ASCII).
    pub name: String,
    /// The name's reference count.
    pub name_ref_count: u32,
    /// Address of the head shared page's reference count.
    pub head_shared_ref_addr: u32,
    /// Address of the tail shared page's reference count.
    pub tail_shared_ref_addr: u32,
    /// The section digest, kept as opaque bytes and never checked.
    pub digest: [u8; 20],
}

impl Section {
    /// Whether `addr` is inside its virtual range.
    pub fn contains(&self, addr: u32) -> bool {
        addr >= self.virtual_addr
            && u64::from(addr) < u64::from(self.virtual_addr) + u64::from(self.virtual_size)
    }
}

/// One library version entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct LibraryVersion {
    /// The name, zero-padded to 8 bytes.
    pub name: [u8; 8],
    /// Major version.
    pub major: u16,
    /// Minor version.
    pub minor: u16,
    /// Build number.
    pub build: u16,
    /// Flags: QFE version in bits 0-12, approval in bits 13-14, debug
    /// build in bit 15.
    pub flags: u16,
}

impl LibraryVersion {
    /// The name without padding (lossy ASCII).
    pub fn name(&self) -> String {
        let end = self.name.iter().position(|&b| b == 0).unwrap_or(8);
        String::from_utf8_lossy(&self.name[..end]).into_owned()
    }
    /// The QFE version.
    pub fn qfe(&self) -> u16 {
        self.flags & 0x1FFF
    }
    /// The approval state (0 none, 1 possibly, 2 approved).
    pub fn approved(&self) -> u16 {
        (self.flags >> 13) & 3
    }
    /// Whether it is a debug build of the library.
    pub fn debug_build(&self) -> bool {
        self.flags & 0x8000 != 0
    }
}

/// The certificate, without its keys: the LAN key, signature key and
/// alternate signature keys are skipped and never read.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Certificate {
    /// Address of the certificate.
    pub addr: u32,
    /// Its size field.
    pub size: u32,
    /// Its time stamp (UNIX time).
    pub timestamp: u32,
    /// The title id.
    pub title_id: u32,
    /// The title name as stored: 40 UTF-16 code units.
    pub title_name_raw: [u16; TITLE_NAME_CHARS],
    /// The title name up to the first zero, decoded lossily.
    pub title_name: String,
    /// The alternate title ids.
    pub alt_title_ids: [u32; 16],
    /// Allowed media flags.
    pub allowed_media: u32,
    /// Game region flags.
    pub game_region: u32,
    /// Game ratings.
    pub game_ratings: u32,
    /// Disk number.
    pub disk_number: u32,
    /// Certificate version.
    pub version: u32,
}

/// The TLS directory, read from the mapped image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Tls {
    /// Address of the directory.
    pub addr: u32,
    /// Start of the TLS template data.
    pub raw_data_start: u32,
    /// End of the TLS template data.
    pub raw_data_end: u32,
    /// Address of the TLS index variable.
    pub index_addr: u32,
    /// Address of the zero-terminated callback table (0: none).
    pub callbacks_addr: u32,
    /// The callbacks, in table order.
    pub callbacks: Vec<u32>,
    /// Bytes zero-filled after the template data.
    pub zero_fill_size: u32,
    /// Characteristics.
    pub characteristics: u32,
}

/// The kernel thunk table.
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct Thunks {
    /// Decoded address of the table.
    pub addr: u32,
    /// Address of each slot, in table order.
    pub slots: Vec<u32>,
    /// Kernel ordinal each slot imports.
    pub ordinals: Vec<u32>,
}

/// One mapped region: the header region or a section.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Region {
    /// Name: `"headers"` for the header region, else the section name.
    pub name: String,
    /// Its address.
    pub addr: u32,
    /// Bytes it takes in memory; past `data` they read as zero.
    pub size: u32,
    /// The bytes from the file.
    pub data: Vec<u8>,
    /// The section flags (none for the header region).
    pub flags: SectionFlags,
}

impl Region {
    fn end(&self) -> u64 {
        u64::from(self.addr) + u64::from(self.size)
    }
}

/// The memory image an XBE loads as: the header region at the base address
/// and every section at its virtual address. Regions never overlap.
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct Image {
    /// The regions, in address order.
    pub regions: Vec<Region>,
}

impl Image {
    /// The region that holds `addr`.
    pub fn region(&self, addr: u32) -> Option<&Region> {
        self.regions
            .iter()
            .find(|r| addr >= r.addr && u64::from(addr) < r.end())
    }

    /// The `len` bytes at `addr`, across adjacent regions; `None` if any
    /// byte is unmapped.
    pub fn read(&self, addr: u32, len: usize) -> Option<Vec<u8>> {
        let mut out = Vec::with_capacity(len.min(1 << 20));
        let mut at = u64::from(addr);
        let end = at.checked_add(len as u64)?;
        while at < end {
            let a = u32::try_from(at).ok()?;
            let r = self.region(a)?;
            let take = (r.end().min(end) - at) as usize;
            let off = (a - r.addr) as usize;
            for i in off..off + take {
                out.push(r.data.get(i).copied().unwrap_or(0));
            }
            at += take as u64;
        }
        Some(out)
    }

    /// The little-endian word at `addr`.
    pub fn u32_at(&self, addr: u32) -> Option<u32> {
        let b = self.read(addr, 4)?;
        Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// The zero-terminated byte string at `addr`, at most `limit` bytes.
    pub fn c_string(&self, addr: u32, limit: usize) -> Option<Vec<u8>> {
        let mut out = Vec::new();
        for i in 0..limit {
            let a = addr.checked_add(u32::try_from(i).ok()?)?;
            let r = self.region(a)?;
            let b = r.data.get((a - r.addr) as usize).copied().unwrap_or(0);
            if b == 0 {
                return Some(out);
            }
            out.push(b);
        }
        Some(out)
    }

    /// The lowest address and one past the highest of all regions.
    pub fn span(&self) -> Option<(u32, u64)> {
        let lo = self.regions.iter().map(|r| r.addr).min()?;
        let hi = self.regions.iter().map(Region::end).max()?;
        Some((lo, hi))
    }

    /// The image as one flat buffer from its lowest address, gaps zero;
    /// `None` if it would be longer than `limit` bytes.
    pub fn flatten(&self, limit: usize) -> Option<(u32, Vec<u8>)> {
        let (lo, hi) = self.span()?;
        let len = usize::try_from(hi - u64::from(lo)).ok()?;
        if len > limit {
            return None;
        }
        let mut buf = vec![0u8; len];
        for r in &self.regions {
            let off = (r.addr - lo) as usize;
            let n = r.data.len().min(r.size as usize);
            buf[off..off + n].copy_from_slice(&r.data[..n]);
        }
        Some((lo, buf))
    }
}

/// A parsed XBE.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Xbe {
    /// Address the headers load at (normally 0x10000).
    pub base: u32,
    /// Bytes of the header region.
    pub size_of_headers: u32,
    /// Bytes the whole image takes.
    pub size_of_image: u32,
    /// Bytes of the image header.
    pub size_of_image_header: u32,
    /// Time stamp (UNIX time).
    pub timestamp: u32,
    /// Address of the certificate.
    pub certificate_addr: u32,
    /// Number of sections.
    pub section_count: u32,
    /// Address of the section headers.
    pub section_headers_addr: u32,
    /// Initialization flags.
    pub init_flags: InitFlags,
    /// The entry point as stored (XORed).
    pub entry_raw: u32,
    /// The decoded entry point.
    pub entry: u32,
    /// Which keys decoded the entry point.
    pub build: Build,
    /// Address of the TLS directory (0: none).
    pub tls_addr: u32,
    /// Stack size (commit).
    pub stack_size: u32,
    /// PE heap reserve.
    pub pe_heap_reserve: u32,
    /// PE heap commit.
    pub pe_heap_commit: u32,
    /// PE base address.
    pub pe_base: u32,
    /// PE size of image.
    pub pe_size_of_image: u32,
    /// PE checksum.
    pub pe_checksum: u32,
    /// PE time stamp.
    pub pe_timestamp: u32,
    /// Address of the debug path name.
    pub debug_path_addr: u32,
    /// Address of the debug file name.
    pub debug_file_addr: u32,
    /// Address of the UTF-16 debug file name.
    pub debug_file_utf16_addr: u32,
    /// The debug path name.
    pub debug_path: Option<String>,
    /// The debug file name.
    pub debug_file: Option<String>,
    /// The UTF-16 debug file name.
    pub debug_file_utf16: Option<String>,
    /// The kernel thunk address as stored (XORed).
    pub thunk_raw: u32,
    /// Address of the non-kernel import directory.
    pub non_kernel_import_addr: u32,
    /// Number of library versions.
    pub library_count: u32,
    /// Address of the library versions.
    pub library_versions_addr: u32,
    /// Address of the kernel's library version.
    pub kernel_library_addr: u32,
    /// Address of XAPI's library version.
    pub xapi_library_addr: u32,
    /// Address of the logo bitmap.
    pub logo_addr: u32,
    /// Size of the logo bitmap.
    pub logo_size: u32,
    /// The library versions.
    pub libraries: Vec<LibraryVersion>,
    /// The kernel's library version.
    pub kernel_library: Option<LibraryVersion>,
    /// XAPI's library version.
    pub xapi_library: Option<LibraryVersion>,
    /// The section headers.
    pub sections: Vec<Section>,
    /// The certificate.
    pub certificate: Certificate,
    /// The TLS directory.
    pub tls: Option<Tls>,
    /// The kernel thunk table.
    pub thunks: Thunks,
    /// The memory image.
    pub image: Image,
}

/// Why a file is not a readable XBE.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// The file is shorter than the image header.
    Short(usize),
    /// The file does not start with `XBEH`.
    Magic,
    /// The image header size field is below the minimum.
    ImageHeaderSize(u32),
    /// The header region is larger than the file or smaller than the
    /// image header.
    HeadersSize(u32),
    /// A section's raw bytes lie outside the file.
    SectionOutside(usize),
    /// A region's address range wraps past 4 GiB.
    Wraps(usize),
    /// Two regions overlap (indexes into the regions, headers first).
    Overlap(usize, usize),
    /// A structure is not mapped in the image.
    Unmapped {
        /// What was read.
        what: &'static str,
        /// Its address.
        addr: u32,
    },
    /// No key decodes the entry point into a section.
    Entry(u32),
    /// A zero-terminated table has no terminator within the limit.
    Unterminated {
        /// Which table.
        what: &'static str,
        /// Its address.
        addr: u32,
    },
    /// A kernel thunk slot does not import by ordinal.
    Thunk {
        /// The slot's address.
        slot: u32,
        /// Its value.
        value: u32,
    },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Error::Short(n) => write!(f, "XBE of {n} bytes is shorter than its image header"),
            Error::Magic => f.write_str("not an XBE: no XBEH magic"),
            Error::ImageHeaderSize(n) => write!(f, "XBE image header size {n:#x} is too small"),
            Error::HeadersSize(n) => {
                write!(f, "XBE header region size {n:#x} does not fit the file")
            }
            Error::SectionOutside(i) => write!(f, "XBE section {i} lies outside the file"),
            Error::Wraps(i) => write!(f, "XBE region {i} wraps past 4 GiB"),
            Error::Overlap(a, b) => write!(f, "XBE regions {a} and {b} overlap"),
            Error::Unmapped { what, addr } => write!(f, "XBE {what} at {addr:#x} is not mapped"),
            Error::Entry(raw) => write!(f, "no key decodes XBE entry {raw:#x} into a section"),
            Error::Unterminated { what, addr } => {
                write!(f, "XBE {what} at {addr:#x} has no terminator")
            }
            Error::Thunk { slot, value } => write!(
                f,
                "XBE kernel thunk at {slot:#x} holds {value:#x}, not an ordinal"
            ),
        }
    }
}

impl std::error::Error for Error {}

fn le32(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

fn le16(b: &[u8], off: usize) -> u16 {
    u16::from_le_bytes([b[off], b[off + 1]])
}

fn read(image: &Image, what: &'static str, addr: u32, len: usize) -> Result<Vec<u8>, Error> {
    image.read(addr, len).ok_or(Error::Unmapped { what, addr })
}

fn library(image: &Image, addr: u32) -> Result<LibraryVersion, Error> {
    let b = read(image, "library version", addr, LIBRARY_VERSION_SIZE)?;
    let mut name = [0u8; 8];
    name.copy_from_slice(&b[..8]);
    Ok(LibraryVersion {
        name,
        major: le16(&b, 8),
        minor: le16(&b, 10),
        build: le16(&b, 12),
        flags: le16(&b, 14),
    })
}

fn table(image: &Image, what: &'static str, addr: u32) -> Result<Vec<(u32, u32)>, Error> {
    let mut out = Vec::new();
    let mut at = addr;
    for _ in 0..TABLE_LIMIT {
        let v = image.u32_at(at).ok_or(Error::Unmapped { what, addr: at })?;
        if v == 0 {
            return Ok(out);
        }
        out.push((at, v));
        at = at
            .checked_add(4)
            .ok_or(Error::Unterminated { what, addr })?;
    }
    Err(Error::Unterminated { what, addr })
}

fn name_at(image: &Image, what: &'static str, addr: u32) -> Result<Option<String>, Error> {
    if addr == 0 {
        return Ok(None);
    }
    let b = image
        .c_string(addr, NAME_LIMIT)
        .ok_or(Error::Unmapped { what, addr })?;
    Ok(Some(String::from_utf8_lossy(&b).into_owned()))
}

fn utf16_at(image: &Image, addr: u32) -> Result<Option<String>, Error> {
    if addr == 0 {
        return Ok(None);
    }
    let mut units = Vec::new();
    let mut at = addr;
    for _ in 0..NAME_LIMIT {
        let b = read(image, "UTF-16 debug file name", at, 2)?;
        let u = u16::from_le_bytes([b[0], b[1]]);
        if u == 0 {
            return Ok(Some(String::from_utf16_lossy(&units)));
        }
        units.push(u);
        at = at.checked_add(2).ok_or(Error::Unmapped {
            what: "UTF-16 debug file name",
            addr,
        })?;
    }
    Ok(Some(String::from_utf16_lossy(&units)))
}

impl Xbe {
    /// Parses an XBE file.
    pub fn parse(file: &[u8]) -> Result<Xbe, Error> {
        if file.len() < IMAGE_HEADER_MIN {
            return Err(Error::Short(file.len()));
        }
        if file[..4] != MAGIC {
            return Err(Error::Magic);
        }
        let h = |off: usize| le32(file, off);
        let base = h(0x104);
        let size_of_headers = h(0x108);
        let size_of_image_header = h(0x110);
        if (size_of_image_header as usize) < IMAGE_HEADER_MIN {
            return Err(Error::ImageHeaderSize(size_of_image_header));
        }
        if (size_of_headers as usize) > file.len() || size_of_headers < size_of_image_header {
            return Err(Error::HeadersSize(size_of_headers));
        }
        let headers = Region {
            name: "headers".to_string(),
            addr: base,
            size: size_of_headers,
            data: file[..size_of_headers as usize].to_vec(),
            flags: SectionFlags(0),
        };
        if headers.end() > 1 << 32 {
            return Err(Error::Wraps(0));
        }
        let mut image = Image {
            regions: vec![headers],
        };
        let section_count = h(0x11C);
        let section_headers_addr = h(0x120);
        let mut sections = Vec::new();
        for i in 0..section_count {
            let at = u64::from(section_headers_addr) + u64::from(i) * SECTION_HEADER_SIZE as u64;
            let at = u32::try_from(at).map_err(|_| Error::Unmapped {
                what: "section header",
                addr: section_headers_addr,
            })?;
            let b = read(&image, "section header", at, SECTION_HEADER_SIZE)?;
            let name_addr = le32(&b, 0x14);
            let name = image
                .c_string(name_addr, 64)
                .map(|n| String::from_utf8_lossy(&n).into_owned())
                .ok_or(Error::Unmapped {
                    what: "section name",
                    addr: name_addr,
                })?;
            let mut digest = [0u8; 20];
            digest.copy_from_slice(&b[0x24..0x38]);
            sections.push(Section {
                flags: SectionFlags(le32(&b, 0)),
                virtual_addr: le32(&b, 4),
                virtual_size: le32(&b, 8),
                raw_addr: le32(&b, 0xC),
                raw_size: le32(&b, 0x10),
                name_addr,
                name,
                name_ref_count: le32(&b, 0x18),
                head_shared_ref_addr: le32(&b, 0x1C),
                tail_shared_ref_addr: le32(&b, 0x20),
                digest,
            });
        }
        for (i, s) in sections.iter().enumerate() {
            let start = s.raw_addr as usize;
            let end = start
                .checked_add(s.raw_size as usize)
                .ok_or(Error::SectionOutside(i))?;
            if end > file.len() {
                return Err(Error::SectionOutside(i));
            }
            let r = Region {
                name: s.name.clone(),
                addr: s.virtual_addr,
                size: s.virtual_size.max(s.raw_size),
                data: file[start..end].to_vec(),
                flags: s.flags,
            };
            if r.end() > 1 << 32 {
                return Err(Error::Wraps(i + 1));
            }
            image.regions.push(r);
        }
        for a in 0..image.regions.len() {
            for b in a + 1..image.regions.len() {
                let (ra, rb) = (&image.regions[a], &image.regions[b]);
                if ra.size != 0
                    && rb.size != 0
                    && u64::from(ra.addr) < rb.end()
                    && u64::from(rb.addr) < ra.end()
                {
                    return Err(Error::Overlap(a, b));
                }
            }
        }
        image.regions.sort_by_key(|r| r.addr);

        let entry_raw = h(0x128);
        let build = [Build::Retail, Build::Debug, Build::Beta]
            .into_iter()
            .find(|b| {
                let e = entry_raw ^ b.entry_key();
                sections.iter().any(|s| s.contains(e))
            })
            .ok_or(Error::Entry(entry_raw))?;
        let entry = entry_raw ^ build.entry_key();
        let thunk_raw = h(0x158);
        let thunk_addr = thunk_raw ^ build.thunk_key();
        let mut thunks = Thunks {
            addr: thunk_addr,
            ..Thunks::default()
        };
        for (slot, value) in table(&image, "kernel thunk table", thunk_addr)? {
            if value & 0x8000_0000 == 0 {
                return Err(Error::Thunk { slot, value });
            }
            thunks.slots.push(slot);
            thunks.ordinals.push(value & 0x7FFF_FFFF);
        }

        let certificate_addr = h(0x118);
        let c = read(&image, "certificate", certificate_addr, CERTIFICATE_READ)?;
        let mut title_name_raw = [0u16; TITLE_NAME_CHARS];
        for (i, u) in title_name_raw.iter_mut().enumerate() {
            *u = le16(&c, 0xC + 2 * i);
        }
        let name_end = title_name_raw
            .iter()
            .position(|&u| u == 0)
            .unwrap_or(TITLE_NAME_CHARS);
        let mut alt_title_ids = [0u32; 16];
        for (i, id) in alt_title_ids.iter_mut().enumerate() {
            *id = le32(&c, 0x5C + 4 * i);
        }
        let certificate = Certificate {
            addr: certificate_addr,
            size: le32(&c, 0),
            timestamp: le32(&c, 4),
            title_id: le32(&c, 8),
            title_name_raw,
            title_name: String::from_utf16_lossy(&title_name_raw[..name_end]),
            alt_title_ids,
            allowed_media: le32(&c, 0x9C),
            game_region: le32(&c, 0xA0),
            game_ratings: le32(&c, 0xA4),
            disk_number: le32(&c, 0xA8),
            version: le32(&c, 0xAC),
        };

        let tls_addr = h(0x12C);
        let tls = if tls_addr == 0 {
            None
        } else {
            let t = read(&image, "TLS directory", tls_addr, TLS_SIZE)?;
            let callbacks_addr = le32(&t, 0xC);
            let callbacks = if callbacks_addr == 0 {
                Vec::new()
            } else {
                table(&image, "TLS callback table", callbacks_addr)?
                    .into_iter()
                    .map(|(_, v)| v)
                    .collect()
            };
            Some(Tls {
                addr: tls_addr,
                raw_data_start: le32(&t, 0),
                raw_data_end: le32(&t, 4),
                index_addr: le32(&t, 8),
                callbacks_addr,
                callbacks,
                zero_fill_size: le32(&t, 0x10),
                characteristics: le32(&t, 0x14),
            })
        };

        let library_count = h(0x160);
        let library_versions_addr = h(0x164);
        let mut libraries = Vec::new();
        for i in 0..library_count {
            let at = u64::from(library_versions_addr) + u64::from(i) * LIBRARY_VERSION_SIZE as u64;
            let at = u32::try_from(at).map_err(|_| Error::Unmapped {
                what: "library version",
                addr: library_versions_addr,
            })?;
            libraries.push(library(&image, at)?);
        }
        let kernel_library_addr = h(0x168);
        let xapi_library_addr = h(0x16C);
        let kernel_library = if kernel_library_addr == 0 {
            None
        } else {
            Some(library(&image, kernel_library_addr)?)
        };
        let xapi_library = if xapi_library_addr == 0 {
            None
        } else {
            Some(library(&image, xapi_library_addr)?)
        };

        let debug_path_addr = h(0x14C);
        let debug_file_addr = h(0x150);
        let debug_file_utf16_addr = h(0x154);
        Ok(Xbe {
            base,
            size_of_headers,
            size_of_image: h(0x10C),
            size_of_image_header,
            timestamp: h(0x114),
            certificate_addr,
            section_count,
            section_headers_addr,
            init_flags: InitFlags(h(0x124)),
            entry_raw,
            entry,
            build,
            tls_addr,
            stack_size: h(0x130),
            pe_heap_reserve: h(0x134),
            pe_heap_commit: h(0x138),
            pe_base: h(0x13C),
            pe_size_of_image: h(0x140),
            pe_checksum: h(0x144),
            pe_timestamp: h(0x148),
            debug_path_addr,
            debug_file_addr,
            debug_file_utf16_addr,
            debug_path: name_at(&image, "debug path name", debug_path_addr)?,
            debug_file: name_at(&image, "debug file name", debug_file_addr)?,
            debug_file_utf16: utf16_at(&image, debug_file_utf16_addr)?,
            thunk_raw,
            non_kernel_import_addr: h(0x15C),
            library_count,
            library_versions_addr,
            kernel_library_addr,
            xapi_library_addr,
            logo_addr: h(0x170),
            logo_size: h(0x174),
            libraries,
            kernel_library,
            xapi_library,
            sections,
            certificate,
            tls,
            thunks,
            image,
        })
    }

    /// The memory image: headers at the base, sections at their addresses.
    pub fn map(&self) -> &Image {
        &self.image
    }

    /// The `len` bytes at virtual address `addr`.
    pub fn read(&self, addr: u32, len: usize) -> Option<Vec<u8>> {
        self.image.read(addr, len)
    }

    /// The logo bitmap's bytes, if mapped.
    pub fn logo(&self) -> Option<Vec<u8>> {
        if self.logo_addr == 0 || self.logo_size as usize > LOGO_LIMIT {
            return None;
        }
        self.image.read(self.logo_addr, self.logo_size as usize)
    }

    /// The section that holds `addr`.
    pub fn section_at(&self, addr: u32) -> Option<&Section> {
        self.sections.iter().find(|s| s.contains(addr))
    }
}
