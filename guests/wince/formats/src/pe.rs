//! The Windows CE PE32 reader: a CE program or DLL over the `object` PE
//! reader, with the CE-only parts (machine and subsystem checks, ordinal
//! imports, the `.pdata` shape, base relocation kinds per CPU) on top.

use object::LittleEndian as LE;
use object::pe;
use object::read::pe::{
    ImageNtHeaders, ImageOptionalHeader, ImageThunkData, Import, PeFile32, optional_header_magic,
};
use std::fmt;

pub const MACHINE_ARM: u16 = 0x1C0;
pub const MACHINE_THUMB: u16 = 0x1C2;
pub const MACHINE_ARMNT: u16 = 0x1C4;
pub const MACHINE_R3000: u16 = 0x162;
pub const MACHINE_R4000: u16 = 0x166;
pub const MACHINE_WCEMIPSV2: u16 = 0x169;
pub const MACHINE_MIPS16: u16 = 0x266;
pub const MACHINE_MIPSFPU: u16 = 0x366;
pub const MACHINE_MIPSFPU16: u16 = 0x466;
pub const MACHINE_SH3: u16 = 0x1A2;
pub const MACHINE_SH3DSP: u16 = 0x1A3;
pub const MACHINE_SH3E: u16 = 0x1A4;
pub const MACHINE_SH4: u16 = 0x1A6;

pub const SUBSYSTEM_CE_GUI: u16 = 9;
pub const SUBSYSTEM_GUI: u16 = 2;
pub const SUBSYSTEM_CONSOLE: u16 = 3;

const SCN_CNT_CODE: u32 = 0x20;
const SCN_MEM_EXECUTE: u32 = 0x2000_0000;
const SCN_MEM_READ: u32 = 0x4000_0000;
const SCN_MEM_WRITE: u32 = 0x8000_0000;
const FILE_DLL: u16 = 0x2000;
const FILE_RELOCS_STRIPPED: u16 = 0x0001;

pub const MAX_IMAGE_BYTES: u32 = 64 << 20;
const MAX_IMPORT_DLLS: usize = 4096;
const MAX_THUNKS: usize = 1 << 16;
const MAX_EXPORTS: usize = 1 << 16;
const MAX_RELOCS: usize = 1 << 22;
const MAX_PDATA: usize = 1 << 20;
const MAX_RESOURCES: usize = 1 << 16;

/// Why a CE image was refused. Every malformed input maps to one of these.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    Header(&'static str),
    NotPe32 {
        magic: u16,
    },
    NotCe {
        machine: u16,
    },
    UnsupportedMachine {
        machine: u16,
    },
    UnsupportedSubsystem {
        subsystem: u16,
    },
    Directory {
        name: &'static str,
        reason: &'static str,
    },
    Limit {
        what: &'static str,
    },
    Image(&'static str),
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Header(r) => write!(f, "not a PE image: {r}"),
            Self::NotPe32 { magic } => {
                write!(f, "optional header magic {magic:#x} is not PE32 (0x10b)")
            }
            Self::NotCe { machine } => {
                write!(
                    f,
                    "machine {machine:#x} is a desktop Windows machine, not Windows CE"
                )
            }
            Self::UnsupportedMachine { machine } => {
                write!(f, "machine {machine:#x} is not a Windows CE machine")
            }
            Self::UnsupportedSubsystem { subsystem } => {
                write!(
                    f,
                    "subsystem {subsystem} is not the Windows CE GUI subsystem (9)"
                )
            }
            Self::Directory { name, reason } => write!(f, "bad {name}: {reason}"),
            Self::Limit { what } => write!(f, "too many {what}"),
            Self::Image(r) => write!(f, "cannot map the image: {r}"),
        }
    }
}

impl std::error::Error for Error {}

fn dir(name: &'static str, reason: &'static str) -> Error {
    Error::Directory { name, reason }
}

/// The CPU families of Windows CE, by PE machine.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Cpu {
    Arm,
    Thumb,
    MipsR3000,
    MipsR4000,
    MipsV2,
    Mips16,
    MipsFpu,
    MipsFpu16,
    Sh3,
    Sh3Dsp,
    Sh3E,
    Sh4,
}

/// The instruction set family a machine belongs to.
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash)]
pub enum Family {
    Arm,
    Mips,
    Sh,
}

impl Cpu {
    /// Maps a PE machine value.
    ///
    /// coverage: wince/machines pe.0x1c0 pe.0x1c2 pe.0x162 pe.0x166 pe.0x169 pe.0x266 pe.0x366 pe.0x466 pe.0x1a2 pe.0x1a3 pe.0x1a4 pe.0x1a6
    pub fn from_machine(machine: u16) -> Result<Self, Error> {
        match machine {
            MACHINE_ARM => Ok(Self::Arm),
            MACHINE_THUMB => Ok(Self::Thumb),
            MACHINE_R3000 => Ok(Self::MipsR3000),
            MACHINE_R4000 => Ok(Self::MipsR4000),
            MACHINE_WCEMIPSV2 => Ok(Self::MipsV2),
            MACHINE_MIPS16 => Ok(Self::Mips16),
            MACHINE_MIPSFPU => Ok(Self::MipsFpu),
            MACHINE_MIPSFPU16 => Ok(Self::MipsFpu16),
            MACHINE_SH3 => Ok(Self::Sh3),
            MACHINE_SH3DSP => Ok(Self::Sh3Dsp),
            MACHINE_SH3E => Ok(Self::Sh3E),
            MACHINE_SH4 => Ok(Self::Sh4),
            MACHINE_ARMNT => Err(Error::NotCe { machine }),
            _ => Err(Error::UnsupportedMachine { machine }),
        }
    }

    #[must_use]
    pub fn machine(self) -> u16 {
        match self {
            Self::Arm => MACHINE_ARM,
            Self::Thumb => MACHINE_THUMB,
            Self::MipsR3000 => MACHINE_R3000,
            Self::MipsR4000 => MACHINE_R4000,
            Self::MipsV2 => MACHINE_WCEMIPSV2,
            Self::Mips16 => MACHINE_MIPS16,
            Self::MipsFpu => MACHINE_MIPSFPU,
            Self::MipsFpu16 => MACHINE_MIPSFPU16,
            Self::Sh3 => MACHINE_SH3,
            Self::Sh3Dsp => MACHINE_SH3DSP,
            Self::Sh3E => MACHINE_SH3E,
            Self::Sh4 => MACHINE_SH4,
        }
    }

    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Self::Arm => "ARM",
            Self::Thumb => "ARM Thumb",
            Self::MipsR3000 => "MIPS R3000",
            Self::MipsR4000 => "MIPS R4000",
            Self::MipsV2 => "MIPS WCE v2",
            Self::Mips16 => "MIPS16",
            Self::MipsFpu => "MIPS FPU",
            Self::MipsFpu16 => "MIPS16 FPU",
            Self::Sh3 => "SH-3",
            Self::Sh3Dsp => "SH-3 DSP",
            Self::Sh3E => "SH-3E",
            Self::Sh4 => "SH-4",
        }
    }

    #[must_use]
    pub fn family(self) -> Family {
        match self {
            Self::Arm | Self::Thumb => Family::Arm,
            Self::MipsR3000
            | Self::MipsR4000
            | Self::MipsV2
            | Self::Mips16
            | Self::MipsFpu
            | Self::MipsFpu16 => Family::Mips,
            Self::Sh3 | Self::Sh3Dsp | Self::Sh3E | Self::Sh4 => Family::Sh,
        }
    }
}

/// How an image's subsystem field is judged.
#[derive(Debug, Clone, Copy, Default)]
pub struct Options {
    pub allow_desktop_subsystems: bool,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Section {
    pub name: String,
    pub virtual_address: u32,
    pub virtual_size: u32,
    pub raw_offset: u32,
    pub raw_size: u32,
    pub flags: u32,
}

impl Section {
    #[must_use]
    pub fn is_code(&self) -> bool {
        self.flags & (SCN_CNT_CODE | SCN_MEM_EXECUTE) != 0
    }

    #[must_use]
    pub fn is_writable(&self) -> bool {
        self.flags & SCN_MEM_WRITE != 0
    }

    #[must_use]
    pub fn is_readable(&self) -> bool {
        self.flags & SCN_MEM_READ != 0
    }

    fn mapped_len(&self) -> u32 {
        if self.virtual_size == 0 {
            self.raw_size
        } else {
            self.virtual_size
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ImportRef {
    Ordinal(u16),
    Name { hint: u16, name: String },
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ImportDll {
    pub name: String,
    pub iat_rva: u32,
    pub int_rva: u32,
    pub entries: Vec<ImportRef>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Export {
    pub ordinal: u16,
    pub name: Option<String>,
    pub rva: Option<u32>,
    pub forwarder: Option<String>,
}

#[derive(Debug, Clone, PartialEq, Eq, Default)]
pub struct Exports {
    pub dll_name: Option<String>,
    pub ordinal_base: u16,
    pub entries: Vec<Export>,
}

/// The kind of a base relocation, decided by the machine for the numbers the
/// CPUs share.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum RelocKind {
    Absolute,
    High,
    Low,
    HighLow,
    HighAdj,
    ArmMov32,
    ThumbMov32,
    MipsJmpAddr,
    Mips16JmpAddr,
    Other(u8),
}

impl RelocKind {
    #[must_use]
    pub fn from_raw(raw: u8, family: Family) -> Self {
        match (raw, family) {
            (0, _) => Self::Absolute,
            (1, _) => Self::High,
            (2, _) => Self::Low,
            (3, _) => Self::HighLow,
            (4, _) => Self::HighAdj,
            (5, Family::Arm) => Self::ArmMov32,
            (7, Family::Arm) => Self::ThumbMov32,
            (5, Family::Mips) => Self::MipsJmpAddr,
            (9, Family::Mips) => Self::Mips16JmpAddr,
            (n, _) => Self::Other(n),
        }
    }

    #[must_use]
    pub fn raw(self) -> u8 {
        match self {
            Self::Absolute => 0,
            Self::High => 1,
            Self::Low => 2,
            Self::HighLow => 3,
            Self::HighAdj => 4,
            Self::ArmMov32 | Self::MipsJmpAddr => 5,
            Self::ThumbMov32 => 7,
            Self::Mips16JmpAddr => 9,
            Self::Other(n) => n,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Reloc {
    pub offset: u16,
    pub kind: RelocKind,
    pub param: Option<u16>,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct RelocBlock {
    pub page: u32,
    pub entries: Vec<Reloc>,
}

/// One `.pdata` record in the CE shape.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Pdata {
    pub begin: u32,
    pub prolog_len: u8,
    pub func_len: u32,
    pub is_32bit: bool,
    pub exception: bool,
}

impl Pdata {
    /// The end virtual address of the function, from its length in
    /// instructions and the instruction size of the machine.
    #[must_use]
    pub fn end(&self, cpu: Cpu) -> Option<u32> {
        let size = match cpu.family() {
            Family::Sh => 2,
            Family::Arm | Family::Mips => {
                if self.is_32bit {
                    4
                } else {
                    2
                }
            }
        };
        self.func_len.checked_mul(size)?.checked_add(self.begin)
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ResId {
    Id(u16),
    Name(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Resource {
    pub kind: ResId,
    pub name: ResId,
    pub lang: ResId,
    pub rva: u32,
    pub size: u32,
    pub codepage: u32,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Tls {
    pub start: u32,
    pub end: u32,
    pub index_addr: u32,
    pub callbacks_addr: u32,
    pub zero_fill: u32,
    pub characteristics: u32,
}

/// A parsed Windows CE image. Everything is read and bounds-checked by
/// [`Image::parse`]; no accessor can fail afterwards.
#[derive(Debug, Clone)]
pub struct Image<'a> {
    data: &'a [u8],
    pub cpu: Cpu,
    pub subsystem: u16,
    pub subsystem_version: (u16, u16),
    pub is_dll: bool,
    pub relocs_stripped: bool,
    pub image_base: u32,
    pub entry: u32,
    pub size_of_image: u32,
    pub size_of_headers: u32,
    pub section_alignment: u32,
    pub file_alignment: u32,
    pub time_date_stamp: u32,
    pub sections: Vec<Section>,
    pub imports: Vec<ImportDll>,
    pub exports: Option<Exports>,
    pub relocs: Vec<RelocBlock>,
    pub pdata: Vec<Pdata>,
    pub resources: Vec<Resource>,
    pub tls: Option<Tls>,
}

fn le32(d: &[u8], at: usize) -> Option<u32> {
    let b = d.get(at..at.checked_add(4)?)?;
    Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
}

fn text(bytes: &[u8]) -> String {
    bytes.iter().map(|&b| b as char).collect()
}

impl<'a> Image<'a> {
    /// Reads a CE image: PE32 only, a CE machine, subsystem 9.
    ///
    /// # Errors
    /// A named [`Error`] for every malformed or non-CE input.
    pub fn parse(data: &'a [u8]) -> Result<Self, Error> {
        Self::parse_with(data, Options::default())
    }

    /// Like [`Image::parse`], with the subsystem rule chosen by the caller.
    ///
    /// # Errors
    /// A named [`Error`] for every malformed or non-CE input.
    pub fn parse_with(data: &'a [u8], options: Options) -> Result<Self, Error> {
        let magic = optional_header_magic(data).map_err(|e| Error::Header(e_str(&e)))?;
        if magic != pe::IMAGE_NT_OPTIONAL_HDR32_MAGIC {
            return Err(Error::NotPe32 { magic });
        }
        let file = PeFile32::parse(data).map_err(|e| Error::Header(e_str(&e)))?;
        let nt = file.nt_headers();
        let fh = nt.file_header();
        let machine = fh.machine.get(LE).0;
        let cpu = Cpu::from_machine(machine)?;
        let oh = nt.optional_header();
        let subsystem = oh.subsystem().0;
        let allowed = subsystem == SUBSYSTEM_CE_GUI
            || (options.allow_desktop_subsystems
                && (subsystem == SUBSYSTEM_GUI || subsystem == SUBSYSTEM_CONSOLE));
        if !allowed {
            return Err(Error::UnsupportedSubsystem { subsystem });
        }
        let size_of_image = oh.size_of_image();
        if size_of_image > MAX_IMAGE_BYTES {
            return Err(Error::Limit {
                what: "image bytes",
            });
        }
        let image_base =
            u32::try_from(oh.image_base()).map_err(|_| Error::Header("image base above 4 GiB"))?;
        let sections_table = file.section_table();
        let mut sections = Vec::new();
        for s in sections_table.iter() {
            let name_len = s.name.iter().position(|&b| b == 0).unwrap_or(s.name.len());
            sections.push(Section {
                name: text(&s.name[..name_len]),
                virtual_address: s.virtual_address.get(LE),
                virtual_size: s.virtual_size.get(LE),
                raw_offset: s.pointer_to_raw_data.get(LE),
                raw_size: s.size_of_raw_data.get(LE),
                flags: s.characteristics.get(LE).0,
            });
        }
        let mut image = Self {
            data,
            cpu,
            subsystem,
            subsystem_version: (oh.major_subsystem_version(), oh.minor_subsystem_version()),
            is_dll: fh.characteristics.get(LE).0 & FILE_DLL != 0,
            relocs_stripped: fh.characteristics.get(LE).0 & FILE_RELOCS_STRIPPED != 0,
            image_base,
            entry: oh.address_of_entry_point(),
            size_of_image,
            size_of_headers: oh.size_of_headers(),
            section_alignment: oh.section_alignment(),
            file_alignment: oh.file_alignment(),
            time_date_stamp: fh.time_date_stamp.get(LE),
            sections,
            imports: Vec::new(),
            exports: None,
            relocs: Vec::new(),
            pdata: Vec::new(),
            resources: Vec::new(),
            tls: None,
        };
        image.imports = read_imports(&file)?;
        image.exports = read_exports(&file)?;
        image.relocs = image.read_relocs(&file)?;
        image.pdata = image.read_pdata(&file)?;
        image.resources = image.read_resources(&file)?;
        image.tls = image.read_tls(&file)?;
        Ok(image)
    }

    /// Whether the machine, subsystem and version identify Windows CE.
    #[must_use]
    pub fn ce_version(&self) -> (u16, u16) {
        self.subsystem_version
    }

    #[must_use]
    pub fn section_at(&self, rva: u32) -> Option<&Section> {
        self.sections.iter().find(|s| {
            let len = s.mapped_len();
            rva >= s.virtual_address && rva - s.virtual_address < len
        })
    }

    /// The file offset of an RVA inside a section's raw data.
    #[must_use]
    pub fn rva_to_offset(&self, rva: u32) -> Option<usize> {
        let s = self.section_at(rva)?;
        let delta = rva - s.virtual_address;
        if delta >= s.raw_size {
            return None;
        }
        let off = s.raw_offset.checked_add(delta)?;
        let off = usize::try_from(off).ok()?;
        (off < self.data.len()).then_some(off)
    }

    /// The bytes at an RVA up to the end of the section's raw data.
    #[must_use]
    pub fn bytes_at(&self, rva: u32, len: usize) -> Option<&'a [u8]> {
        let start = self.rva_to_offset(rva)?;
        let s = self.section_at(rva)?;
        let room = (s.raw_size - (rva - s.virtual_address)) as usize;
        if len > room {
            return None;
        }
        self.data.get(start..start.checked_add(len)?)
    }

    /// Maps the image at its preferred base: headers, then each section at
    /// its RVA, zero filled up to `size_of_image`. No relocation is applied.
    ///
    /// # Errors
    /// [`Error::Image`] when a section does not fit the image or the file.
    pub fn load(&self) -> Result<Vec<u8>, Error> {
        let total = self.size_of_image as usize;
        let mut out = vec![0u8; total];
        let headers = (self.size_of_headers as usize)
            .min(self.data.len())
            .min(total);
        out[..headers].copy_from_slice(&self.data[..headers]);
        for s in &self.sections {
            let len = s.raw_size.min(s.mapped_len()) as usize;
            if len == 0 {
                continue;
            }
            let src = self
                .data
                .get(s.raw_offset as usize..(s.raw_offset as usize).saturating_add(len))
                .ok_or(Error::Image("section data is past the end of the file"))?;
            let dst = (s.virtual_address as usize)
                .checked_add(len)
                .filter(|&end| end <= total)
                .ok_or(Error::Image("section is past the end of the image"))?;
            out[s.virtual_address as usize..dst].copy_from_slice(src);
        }
        Ok(out)
    }

    fn directory(
        &self,
        file: &PeFile32<'a>,
        index: usize,
        name: &'static str,
    ) -> Result<Option<&'a [u8]>, Error> {
        let Some(d) = file.data_directory(index) else {
            return Ok(None);
        };
        if d.virtual_address.get(LE) == 0 && d.size.get(LE) == 0 {
            return Ok(None);
        }
        d.data(self.data, &file.section_table())
            .map(Some)
            .map_err(|_| dir(name, "directory is outside its section"))
    }

    fn read_relocs(&self, file: &PeFile32<'a>) -> Result<Vec<RelocBlock>, Error> {
        let Some(mut rest) =
            self.directory(file, pe::IMAGE_DIRECTORY_ENTRY_BASERELOC, "relocations")?
        else {
            return Ok(Vec::new());
        };
        let family = self.cpu.family();
        let mut blocks = Vec::new();
        let mut count = 0usize;
        while !rest.is_empty() {
            let (page, size) = match (le32(rest, 0), le32(rest, 4)) {
                (Some(p), Some(s)) => (p, s as usize),
                _ => return Err(dir("relocations", "block header is cut short")),
            };
            if size < 8 || size > rest.len() || size % 2 != 0 {
                return Err(dir("relocations", "block size is wrong"));
            }
            let raw = &rest[8..size];
            let mut entries = Vec::new();
            let mut i = 0;
            while i + 1 < raw.len() {
                let v = u16::from_le_bytes([raw[i], raw[i + 1]]);
                i += 2;
                let kind = RelocKind::from_raw((v >> 12) as u8, family);
                let offset = v & 0xFFF;
                let mut param = None;
                if kind == RelocKind::HighAdj {
                    if i + 1 >= raw.len() {
                        return Err(dir("relocations", "HIGHADJ lacks its parameter"));
                    }
                    param = Some(u16::from_le_bytes([raw[i], raw[i + 1]]));
                    i += 2;
                }
                count += 1;
                if count > MAX_RELOCS {
                    return Err(Error::Limit {
                        what: "relocations",
                    });
                }
                if kind != RelocKind::Absolute {
                    let at = page.checked_add(u32::from(offset));
                    if at.is_none_or(|a| a >= self.size_of_image) {
                        return Err(dir("relocations", "entry is outside the image"));
                    }
                }
                entries.push(Reloc {
                    offset,
                    kind,
                    param,
                });
            }
            blocks.push(RelocBlock { page, entries });
            rest = &rest[size..];
        }
        Ok(blocks)
    }

    fn read_pdata(&self, file: &PeFile32<'a>) -> Result<Vec<Pdata>, Error> {
        let Some(raw) = self.directory(file, pe::IMAGE_DIRECTORY_ENTRY_EXCEPTION, "pdata")? else {
            return Ok(Vec::new());
        };
        if raw.len() % 8 != 0 {
            return Err(dir("pdata", "size is not a multiple of 8"));
        }
        if raw.len() / 8 > MAX_PDATA {
            return Err(Error::Limit {
                what: "pdata entries",
            });
        }
        let top = self.image_base.checked_add(self.size_of_image);
        let mut out = Vec::with_capacity(raw.len() / 8);
        for chunk in raw.as_chunks::<8>().0 {
            let begin = u32::from_le_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
            let packed = u32::from_le_bytes([chunk[4], chunk[5], chunk[6], chunk[7]]);
            if begin < self.image_base || top.is_some_and(|t| begin >= t) {
                return Err(dir("pdata", "function begins outside the image"));
            }
            out.push(Pdata {
                begin,
                prolog_len: (packed & 0xFF) as u8,
                func_len: (packed >> 8) & 0x3F_FFFF,
                is_32bit: packed & (1 << 30) != 0,
                exception: packed & (1 << 31) != 0,
            });
        }
        Ok(out)
    }

    fn read_tls(&self, file: &PeFile32<'a>) -> Result<Option<Tls>, Error> {
        let Some(raw) = self.directory(file, pe::IMAGE_DIRECTORY_ENTRY_TLS, "tls")? else {
            return Ok(None);
        };
        let get = |i: usize| le32(raw, i * 4).ok_or_else(|| dir("tls", "directory is cut short"));
        Ok(Some(Tls {
            start: get(0)?,
            end: get(1)?,
            index_addr: get(2)?,
            callbacks_addr: get(3)?,
            zero_fill: get(4)?,
            characteristics: get(5)?,
        }))
    }

    fn read_resources(&self, file: &PeFile32<'a>) -> Result<Vec<Resource>, Error> {
        let Some(section) = file
            .data_directories()
            .resource_directory(self.data, &file.section_table())
            .map_err(|_| dir("resources", "directory is outside its section"))?
        else {
            return Ok(Vec::new());
        };
        let root = section
            .root()
            .map_err(|_| dir("resources", "root table is cut short"))?;
        let mut out = Vec::new();
        let mut visited = 0usize;
        for t in root.entries {
            let kind = res_id(&section, t)?;
            let Some(tn) = table_of(&section, t)? else {
                return Err(dir("resources", "type entry is not a table"));
            };
            for n in tn.entries {
                let name = res_id(&section, n)?;
                let Some(tl) = table_of(&section, n)? else {
                    return Err(dir("resources", "name entry is not a table"));
                };
                for l in tl.entries {
                    visited += 1;
                    if visited > MAX_RESOURCES {
                        return Err(Error::Limit { what: "resources" });
                    }
                    let lang = res_id(&section, l)?;
                    let entry = l
                        .data(section)
                        .map_err(|_| dir("resources", "data entry is cut short"))?;
                    let Some(d) = entry.data() else {
                        return Err(dir("resources", "language entry is a table"));
                    };
                    let rva = d.offset_to_data.get(LE);
                    let size = d.size.get(LE);
                    let end = u64::from(rva) + u64::from(size);
                    if end > u64::from(self.size_of_image) {
                        return Err(dir("resources", "data is outside the image"));
                    }
                    out.push(Resource {
                        kind: kind.clone(),
                        name: name.clone(),
                        lang,
                        rva,
                        size,
                        codepage: d.code_page.get(LE),
                    });
                }
            }
        }
        Ok(out)
    }
}

fn e_str(e: &object::Error) -> &'static str {
    let s = e.to_string();
    match s.as_str() {
        "Invalid DOS magic" | "Invalid DOS header size or alignment" => "bad DOS header",
        "Invalid PE magic" | "Invalid PE headers offset" => "bad PE signature",
        _ if s.contains("section") => "bad section table",
        _ if s.contains("optional header") => "bad optional header",
        _ => "bad headers",
    }
}

fn res_id<'d>(
    section: &object::read::pe::ResourceDirectory<'d>,
    entry: &pe::ImageResourceDirectoryEntry,
) -> Result<ResId, Error> {
    match entry.name_or_id() {
        object::read::pe::ResourceNameOrId::Id(id) => Ok(ResId::Id(id)),
        object::read::pe::ResourceNameOrId::Name(n) => n
            .to_string_lossy(*section)
            .map(ResId::Name)
            .map_err(|_| dir("resources", "name is outside the directory")),
    }
}

fn table_of<'d>(
    section: &object::read::pe::ResourceDirectory<'d>,
    entry: &pe::ImageResourceDirectoryEntry,
) -> Result<Option<object::read::pe::ResourceDirectoryTable<'d>>, Error> {
    if !entry.is_table() {
        return Ok(None);
    }
    entry
        .data(*section)
        .map(object::read::pe::ResourceDirectoryEntryData::table)
        .map_err(|_| dir("resources", "table is cut short"))
}

fn read_imports(file: &PeFile32<'_>) -> Result<Vec<ImportDll>, Error> {
    let Some(table) = file
        .import_table()
        .map_err(|_| dir("imports", "table is outside its section"))?
    else {
        return Ok(Vec::new());
    };
    let mut descriptors = table
        .descriptors()
        .map_err(|_| dir("imports", "descriptors are cut short"))?;
    let mut out = Vec::new();
    while let Some(d) = descriptors
        .next()
        .map_err(|_| dir("imports", "descriptor is cut short"))?
    {
        if out.len() >= MAX_IMPORT_DLLS {
            return Err(Error::Limit {
                what: "imported DLLs",
            });
        }
        let name = table
            .name(d.name.get(LE))
            .map_err(|_| dir("imports", "DLL name is outside the table"))?;
        let iat_rva = d.first_thunk.get(LE);
        let int_rva = d.original_first_thunk.get(LE);
        let start = if int_rva != 0 { int_rva } else { iat_rva };
        let mut thunks = table
            .thunks(start)
            .map_err(|_| dir("imports", "thunk list is outside the table"))?;
        let mut entries = Vec::new();
        while let Some(t) = thunks
            .next::<pe::ImageNtHeaders32>()
            .map_err(|_| dir("imports", "thunk list is cut short"))?
        {
            if entries.len() >= MAX_THUNKS {
                return Err(Error::Limit {
                    what: "import thunks",
                });
            }
            if t.is_ordinal() {
                entries.push(ImportRef::Ordinal(t.ordinal()));
                continue;
            }
            match table
                .import::<pe::ImageNtHeaders32>(t)
                .map_err(|_| dir("imports", "hint/name entry is outside the table"))?
            {
                Import::Ordinal(o) => entries.push(ImportRef::Ordinal(o)),
                Import::Name(hint, n) => entries.push(ImportRef::Name {
                    hint,
                    name: text(n),
                }),
            }
        }
        out.push(ImportDll {
            name: text(name),
            iat_rva,
            int_rva,
            entries,
        });
    }
    Ok(out)
}

fn read_exports(file: &PeFile32<'_>) -> Result<Option<Exports>, Error> {
    let Some(table) = file
        .export_table()
        .map_err(|_| dir("exports", "directory is outside its section"))?
    else {
        return Ok(None);
    };
    if table.addresses().len() > MAX_EXPORTS {
        return Err(Error::Limit { what: "exports" });
    }
    let list = table
        .exports()
        .map_err(|_| dir("exports", "tables are outside the directory"))?;
    let dll_name = table
        .name_from_pointer(table.directory().name.get(LE))
        .ok()
        .map(text);
    let mut entries = Vec::with_capacity(list.len());
    for e in list {
        let (rva, forwarder) = match e.target {
            object::read::pe::ExportTarget::Address(a) => (Some(a), None),
            object::read::pe::ExportTarget::ForwardByOrdinal(lib, o) => {
                (None, Some(format!("{}.#{}", text(lib), o.0)))
            }
            object::read::pe::ExportTarget::ForwardByName(lib, n) => {
                (None, Some(format!("{}.{}", text(lib), text(n))))
            }
        };
        entries.push(Export {
            ordinal: e.ordinal.0,
            name: e.name.map(text),
            rva,
            forwarder,
        });
    }
    Ok(Some(Exports {
        dll_name,
        ordinal_base: table.ordinal_base(),
        entries,
    }))
}
