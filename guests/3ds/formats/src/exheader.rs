//! The NCCH extended header: system control info and access control info.

use crate::bytes::{array_at, ascii, slice, u8_at, u16_at, u32_at, u64_at};
use crate::error::{Error, Result};
use crate::ids::TitleId;

/// Bytes of the SCI and ACI together.
pub const SIZE: usize = 0x400;
/// Bytes of the whole extended header with the access descriptor.
pub const FULL_SIZE: usize = 0x800;

/// One code set: where a segment goes and how large it is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct CodeSet {
    /// Virtual address.
    pub address: u32,
    /// Size in pages.
    pub pages: u32,
    /// Size in bytes.
    pub size: u32,
}

/// System control info.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct SystemControl {
    /// The application title, up to 8 characters.
    pub name: String,
    /// Bit 0 of the flag byte: `.code` is reverse-LZ compressed.
    pub compress_code: bool,
    /// Bit 1 of the flag byte: SD application.
    pub sd_application: bool,
    /// Remaster version.
    pub remaster: u16,
    /// Text segment.
    pub text: CodeSet,
    /// Stack size.
    pub stack_size: u32,
    /// Read-only segment.
    pub rodata: CodeSet,
    /// Data segment.
    pub data: CodeSet,
    /// BSS size.
    pub bss_size: u32,
    /// Program IDs of the dependency modules, unused slots dropped.
    pub dependencies: Vec<TitleId>,
    /// Save data size.
    pub save_data_size: u64,
    /// Jump ID.
    pub jump_id: u64,
}

/// The Old3DS system mode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum OldMode {
    /// 64 MB of application memory.
    Prod,
    /// 96 MB.
    Dev1,
    /// 80 MB.
    Dev2,
    /// 72 MB.
    Dev3,
    /// 32 MB.
    Dev4,
    /// Not a defined mode.
    Undefined(u8),
}

/// The New3DS system mode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[non_exhaustive]
pub enum NewMode {
    /// The Old3DS mode applies.
    Legacy,
    /// 124 MB of application memory.
    Prod,
    /// 178 MB.
    Dev1,
    /// 124 MB.
    Dev2,
    /// Not a defined mode.
    Undefined(u8),
}

impl OldMode {
    /// Usable application memory in bytes, when the mode defines it.
    pub fn memory(self) -> Option<u32> {
        let mb = match self {
            OldMode::Prod => 64,
            OldMode::Dev1 => 96,
            OldMode::Dev2 => 80,
            OldMode::Dev3 => 72,
            OldMode::Dev4 => 32,
            OldMode::Undefined(_) => return None,
        };
        Some(mb << 20)
    }
}

impl NewMode {
    /// Usable application memory in bytes, when the mode defines it.
    pub fn memory(self) -> Option<u32> {
        let mb = match self {
            NewMode::Prod | NewMode::Dev2 => 124,
            NewMode::Dev1 => 178,
            NewMode::Legacy | NewMode::Undefined(_) => return None,
        };
        Some(mb << 20)
    }
}

/// Storage info of the local system capabilities.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct StorageInfo {
    /// Extdata ID.
    pub extdata_id: u64,
    /// System savedata IDs.
    pub system_savedata_ids: u64,
    /// Storage accessible unique IDs.
    pub accessible_ids: u64,
    /// The 7 bytes of filesystem access info, as a little-endian word.
    pub fs_access: u64,
    /// Other attributes: bit 0 no RomFS, bit 1 extended savedata access.
    pub attributes: u8,
}

/// An ARM11 local system capability block.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct LocalCaps {
    /// Program ID.
    pub program_id: TitleId,
    /// Title ID low word of the required FIRM.
    pub core_version: u32,
    /// Flag1: bit 0 L2 cache, bit 1 804 MHz.
    pub flag1: u8,
    /// Flag2: bits 0-3 New3DS system mode.
    pub flag2: u8,
    /// Flag0: bits 0-1 ideal processor, 2-3 affinity mask, 4-7 Old3DS mode.
    pub flag0: u8,
    /// Thread priority.
    pub priority: u8,
    /// The 16 resource limit descriptors.
    pub resource_limits: [u16; 16],
    /// Storage info.
    pub storage: StorageInfo,
    /// Names of the services the process may open.
    pub services: Vec<String>,
    /// The extended service access words.
    pub extended_services: [u64; 2],
    /// Resource limit category: 0 application, 1 system applet, 2 library
    /// applet, 3 other.
    pub resource_category: u8,
}

impl LocalCaps {
    /// The ideal processor.
    pub fn ideal_processor(&self) -> u8 {
        self.flag0 & 3
    }

    /// The affinity mask.
    pub fn affinity_mask(&self) -> u8 {
        (self.flag0 >> 2) & 3
    }

    /// The Old3DS system mode.
    pub fn old_mode(&self) -> OldMode {
        match self.flag0 >> 4 {
            0 => OldMode::Prod,
            2 => OldMode::Dev1,
            3 => OldMode::Dev2,
            4 => OldMode::Dev3,
            5 => OldMode::Dev4,
            other => OldMode::Undefined(other),
        }
    }

    /// The New3DS system mode.
    pub fn new_mode(&self) -> NewMode {
        match self.flag2 & 15 {
            0 => NewMode::Legacy,
            1 => NewMode::Prod,
            2 => NewMode::Dev1,
            3 => NewMode::Dev2,
            other => NewMode::Undefined(other),
        }
    }

    /// Whether the 804 MHz CPU speed is requested.
    pub fn cpu_804mhz(&self) -> bool {
        self.flag1 & 2 != 0
    }

    /// Whether the L2 cache is requested.
    pub fn l2_cache(&self) -> bool {
        self.flag1 & 1 != 0
    }
}

/// One decoded ARM11 kernel capability descriptor.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum KernelCap {
    /// Up to four interrupt numbers.
    Interrupts(Vec4),
    /// A mask of 24 system calls in table slot `index`.
    SyscallMask {
        /// The slot, 0 to 7.
        index: u8,
        /// The mask; bit `n` allows call `index * 24 + n`.
        mask: u32,
    },
    /// The kernel release version.
    ReleaseVersion {
        /// Major.
        major: u8,
        /// Minor.
        minor: u8,
    },
    /// The handle table size.
    HandleTableSize(u32),
    /// The kernel flags.
    Flags(KernelFlags),
    /// One I/O page.
    MapPage {
        /// Virtual address shifted right by 12.
        page: u32,
        /// Mapped read-only.
        read_only: bool,
    },
    /// An I/O or static range.
    MapRange {
        /// First page.
        start_page: u32,
        /// Page after the last.
        end_page: u32,
        /// Mapped read-only.
        read_only: bool,
        /// Mapped static (cacheable) rather than I/O.
        is_static: bool,
    },
}

/// Up to four interrupt numbers, unused slots dropped.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Vec4 {
    /// The numbers.
    pub ids: [u8; 4],
    /// How many are used.
    pub len: u8,
}

impl Vec4 {
    /// The numbers in use.
    pub fn as_slice(&self) -> &[u8] {
        &self.ids[..usize::from(self.len)]
    }
}

/// The ARM11 kernel flags.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct KernelFlags(pub u32);

impl KernelFlags {
    /// Allow debug.
    pub fn allow_debug(self) -> bool {
        self.0 & 1 != 0
    }
    /// Force debug.
    pub fn force_debug(self) -> bool {
        self.0 & 2 != 0
    }
    /// Allow non-alphanumeric names.
    pub fn allow_non_alphanum(self) -> bool {
        self.0 & 4 != 0
    }
    /// Shared page writing.
    pub fn shared_page_writing(self) -> bool {
        self.0 & 8 != 0
    }
    /// Privilege priority.
    pub fn privilege_priority(self) -> bool {
        self.0 & 0x10 != 0
    }
    /// Allow `main()` arguments.
    pub fn allow_main_args(self) -> bool {
        self.0 & 0x20 != 0
    }
    /// Shared device memory.
    pub fn shared_device_memory(self) -> bool {
        self.0 & 0x40 != 0
    }
    /// Runnable on sleep.
    pub fn runnable_on_sleep(self) -> bool {
        self.0 & 0x80 != 0
    }
    /// Memory type: 1 application, 2 system, 3 base.
    pub fn memory_type(self) -> u8 {
        ((self.0 >> 8) & 15) as u8
    }
    /// Special memory.
    pub fn special_memory(self) -> bool {
        self.0 & 0x1000 != 0
    }
    /// Access to CPU core 2.
    pub fn core2(self) -> bool {
        self.0 & 0x2000 != 0
    }
}

/// The ARM11 kernel capabilities.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct KernelCaps {
    /// The raw 28 descriptor words.
    pub raw: [u32; 28],
    /// The decoded descriptors in order; unused words and descriptors of
    /// unknown type are left out.
    pub caps: Vec<KernelCap>,
}

impl KernelCaps {
    /// Decode 28 descriptor words.
    pub fn decode(raw: [u32; 28]) -> Self {
        let mut caps = Vec::new();
        let mut pending: Option<(u32, bool)> = None;
        for w in raw {
            match w.leading_ones() {
                3 => {
                    let mut ids = [0u8; 4];
                    let mut len = 0u8;
                    for i in 0..4 {
                        let v = ((w >> (7 * i)) & 0x7F) as u8;
                        if v != 0x7F {
                            ids[usize::from(len)] = v;
                            len += 1;
                        }
                    }
                    caps.push(KernelCap::Interrupts(Vec4 { ids, len }));
                }
                4 => caps.push(KernelCap::SyscallMask {
                    index: ((w >> 24) & 7) as u8,
                    mask: w & 0x00FF_FFFF,
                }),
                6 => caps.push(KernelCap::ReleaseVersion {
                    major: (w >> 8) as u8,
                    minor: w as u8,
                }),
                7 => caps.push(KernelCap::HandleTableSize(w & 0x7_FFFF)),
                8 => caps.push(KernelCap::Flags(KernelFlags(w & 0xFFFF))),
                9 => {
                    let page = w & 0xF_FFFF;
                    let bit = w & 0x10_0000 != 0;
                    match pending.take() {
                        None => pending = Some((page, bit)),
                        Some((start, read_only)) => caps.push(KernelCap::MapRange {
                            start_page: start,
                            end_page: page,
                            read_only,
                            is_static: bit,
                        }),
                    }
                }
                11 | 12 => caps.push(KernelCap::MapPage {
                    page: w & 0xF_FFFF,
                    read_only: w & 0x10_0000 != 0,
                }),
                _ => {}
            }
        }
        KernelCaps { raw, caps }
    }

    /// The kernel flags, when present.
    pub fn flags(&self) -> Option<KernelFlags> {
        self.caps.iter().find_map(|c| match c {
            KernelCap::Flags(f) => Some(*f),
            _ => None,
        })
    }

    /// The release version as `(major, minor)`, when present.
    pub fn release_version(&self) -> Option<(u8, u8)> {
        self.caps.iter().find_map(|c| match c {
            KernelCap::ReleaseVersion { major, minor } => Some((*major, *minor)),
            _ => None,
        })
    }

    /// The handle table size, when present.
    pub fn handle_table_size(&self) -> Option<u32> {
        self.caps.iter().find_map(|c| match c {
            KernelCap::HandleTableSize(n) => Some(*n),
            _ => None,
        })
    }

    /// Whether system call `number` is allowed by the masks.
    pub fn allows_svc(&self, number: u32) -> bool {
        self.caps.iter().any(|c| match c {
            KernelCap::SyscallMask { index, mask } => {
                number / 24 == u32::from(*index) && mask >> (number % 24) & 1 != 0
            }
            _ => false,
        })
    }

    /// The allowed system calls in ascending order.
    pub fn allowed_svcs(&self) -> Vec<u32> {
        (0..192).filter(|n| self.allows_svc(*n)).collect()
    }
}

/// Access control info.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct AccessControl {
    /// ARM11 local system capabilities.
    pub local: LocalCaps,
    /// ARM11 kernel capabilities.
    pub kernel: KernelCaps,
    /// ARM9 access descriptors.
    pub arm9_descriptors: [u8; 15],
    /// ARM9 descriptor version.
    pub arm9_version: u8,
}

/// A parsed extended header.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ExHeader {
    /// System control info.
    pub system: SystemControl,
    /// Access control info.
    pub access: AccessControl,
}

fn code_set(bytes: &[u8], at: u64) -> Result<CodeSet> {
    Ok(CodeSet {
        address: u32_at(bytes, "exheader code set", at)?,
        pages: u32_at(bytes, "exheader code set", at + 4)?,
        size: u32_at(bytes, "exheader code set", at + 8)?,
    })
}

impl ExHeader {
    /// Parse the SCI and ACI from at least [`SIZE`] bytes.
    ///
    /// # Errors
    ///
    /// The bytes are shorter than [`SIZE`].
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        if bytes.len() < SIZE {
            return Err(Error::TooShort {
                what: "extended header",
                len: bytes.len(),
            });
        }
        let flag = u8_at(bytes, "exheader flags", 0xD)?;
        let mut dependencies = Vec::new();
        for i in 0..48u64 {
            let id = u64_at(bytes, "exheader dependencies", 0x40 + 8 * i)?;
            if id != 0 {
                dependencies.push(TitleId(id));
            }
        }
        let system = SystemControl {
            name: ascii(slice(bytes, "exheader name", 0, 8)?),
            compress_code: flag & 1 != 0,
            sd_application: flag & 2 != 0,
            remaster: u16_at(bytes, "exheader remaster", 0xE)?,
            text: code_set(bytes, 0x10)?,
            stack_size: u32_at(bytes, "exheader stack", 0x1C)?,
            rodata: code_set(bytes, 0x20)?,
            data: code_set(bytes, 0x30)?,
            bss_size: u32_at(bytes, "exheader bss", 0x3C)?,
            dependencies,
            save_data_size: u64_at(bytes, "exheader system info", 0x1C0)?,
            jump_id: u64_at(bytes, "exheader system info", 0x1C8)?,
        };
        let a = 0x200u64;
        let mut resource_limits = [0u16; 16];
        for (i, r) in resource_limits.iter_mut().enumerate() {
            *r = u16_at(bytes, "exheader resource limits", a + 0x10 + 2 * i as u64)?;
        }
        let mut fs = [0u8; 8];
        fs[..7].copy_from_slice(slice(bytes, "exheader fs access", a + 0x48, 7)?);
        let storage = StorageInfo {
            extdata_id: u64_at(bytes, "exheader storage", a + 0x30)?,
            system_savedata_ids: u64_at(bytes, "exheader storage", a + 0x38)?,
            accessible_ids: u64_at(bytes, "exheader storage", a + 0x40)?,
            fs_access: u64::from_le_bytes(fs),
            attributes: u8_at(bytes, "exheader storage", a + 0x4F)?,
        };
        let mut services = Vec::new();
        for i in 0..32u64 {
            let raw: [u8; 8] = array_at(bytes, "exheader services", a + 0x50 + 8 * i)?;
            if raw[0] != 0 {
                services.push(ascii(&raw));
            }
        }
        let local = LocalCaps {
            program_id: TitleId(u64_at(bytes, "exheader program id", a)?),
            core_version: u32_at(bytes, "exheader core version", a + 8)?,
            flag1: u8_at(bytes, "exheader flags", a + 0xC)?,
            flag2: u8_at(bytes, "exheader flags", a + 0xD)?,
            flag0: u8_at(bytes, "exheader flags", a + 0xE)?,
            priority: u8_at(bytes, "exheader priority", a + 0xF)?,
            resource_limits,
            storage,
            services,
            extended_services: [
                u64_at(bytes, "exheader services", a + 0x150)?,
                u64_at(bytes, "exheader services", a + 0x158)?,
            ],
            resource_category: u8_at(bytes, "exheader category", a + 0x16F)?,
        };
        let mut raw = [0u32; 28];
        for (i, w) in raw.iter_mut().enumerate() {
            *w = u32_at(bytes, "exheader kernel caps", a + 0x170 + 4 * i as u64)?;
        }
        let access = AccessControl {
            local,
            kernel: KernelCaps::decode(raw),
            arm9_descriptors: array_at(bytes, "exheader arm9 access", a + 0x1F0)?,
            arm9_version: u8_at(bytes, "exheader arm9 access", a + 0x1FF)?,
        };
        Ok(ExHeader { system, access })
    }
}
