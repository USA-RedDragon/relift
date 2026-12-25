//! A CE PE32 image as analysis sees it: the memory image at the preferred
//! base with the import address table bound to the HLE import window, the
//! function entries the file names, and the words of data a base
//! relocation marks as pointers.
//!
//! The profile is a field of the program. ARMv5TE decodes every encoding
//! ARMv4T does (the ARMv5TE forms are a superset of the ARMv4T forms,
//! checked by the crate's tests) and adds `CLZ`, `BLX`, the saturating and
//! 16-bit multiply forms and `LDRD` and `STRD`, so code built for ARMv4,
//! ARMv4I or ARMv5TE all lifts on it. What differs is behaviour: ARMv5
//! interworks on a load of the PC and ARMv4T does not, which only shows for
//! an odd value loaded into the PC by code that never expects to leave ARM
//! state; compilers for CE never emit that. [`Program::from_image`] therefore
//! defaults to [`Profile::V5te`], and [`Program::with_profile`] pins
//! another profile for the device the program is run as (ARMv4T for a
//! StrongARM or ARM720T device, ARMv6K for an ARM11 device).
//!
//! Nothing in the PE header or in a CE setup file says whether the device
//! has a VFP: the machine field is ARM or Thumb, and the setup file's CPU
//! type names a core family. An unpinned program is therefore lifted for
//! the core its own code needs: discovery that meets VFP instructions on p10
//! or p11 runs again on [`Profile::V6k`], the ARM11 with its VFP11, which is
//! the only CE core with a VFP ([`crate::lift::discover`]).

use std::collections::BTreeSet;

use relift_cpu_arm32::decode::Profile;
use relift_cpu_arm32_analyze::Loc;
use relift_wince_formats::pe::{self, Cpu, Image, ImportRef, RelocKind};

use crate::reloc::{self, RelocFault};

/// The first address of the import window: the address bound into import
/// slot `id` is `IMPORT_BASE + 4 * id`. Code that calls it leaves guest
/// code for the runtime's coredll layer.
pub const IMPORT_BASE: u32 = 0xFFF0_0000;

/// The most imports a program may have: the window ends below the top of
/// the address space.
pub const MAX_IMPORTS: usize = 0x3_FFFF;

const TLS_CALLBACK_LIMIT: u32 = 256;

/// What an import names.
#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum Symbol {
    /// By ordinal (coredll and most CE DLLs).
    Ordinal(u16),
    /// By name.
    Name(String),
}

/// One import: a slot of the import address table that the loader fills
/// with the address of an export of another module.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The index of the import: its HLE id.
    pub id: u32,
    /// The address of the slot.
    pub slot: u32,
    /// The DLL, as the file spells it.
    pub dll: String,
    /// The export imported.
    pub symbol: Symbol,
}

/// Why a file is not a program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ProgramError {
    /// The image does not parse or map.
    Image(pe::Error),
    /// The CPU is not ARM: MIPS and SH programs are later stages.
    Cpu {
        /// The CPU's name.
        name: &'static str,
        /// The machine value.
        machine: u16,
    },
    /// The image has no bytes.
    Empty,
    /// The entry point is not in a code section.
    Entry(u32),
    /// More imports than the import window holds.
    Imports(usize),
    /// The image has no base relocations and cannot move.
    Stripped {
        /// The base the image is built for.
        preferred: u32,
        /// The base asked for.
        base: u32,
    },
    /// The image does not fit between the base and the import window.
    Base(u32),
    /// A base relocation is malformed.
    Relocation {
        /// The RVA of the fixup.
        rva: u32,
        /// What is wrong.
        fault: RelocFault,
    },
}

impl std::fmt::Display for ProgramError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProgramError::Image(e) => write!(f, "not a CE program: {e}"),
            ProgramError::Cpu { name, machine } => write!(
                f,
                "the {name} machine ({machine:#x}) is not lifted yet: only ARM and Thumb programs are"
            ),
            ProgramError::Empty => f.write_str("the image is empty"),
            ProgramError::Entry(a) => write!(f, "the entry point {a:#x} is not in code"),
            ProgramError::Imports(n) => write!(f, "{n} imports do not fit the import window"),
            ProgramError::Stripped { preferred, base } => write!(
                f,
                "relocations are stripped: the image loads only at {preferred:#x}, not {base:#x}"
            ),
            ProgramError::Base(base) => {
                write!(f, "the image does not fit at the base {base:#x}")
            }
            ProgramError::Relocation { rva, fault } => {
                write!(f, "relocation at rva {rva:#x}: {fault}")
            }
        }
    }
}

impl std::error::Error for ProgramError {}

/// A function entry the file names.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Entry {
    /// The address and the state (Thumb when the file's address has bit 0
    /// set, or the `.pdata` record says 16-bit instructions).
    pub loc: Loc,
    /// What names it.
    pub name: String,
}

/// A section as mapped.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Region {
    /// The section's name.
    pub name: String,
    /// The address.
    pub addr: u32,
    /// The size in memory.
    pub size: u32,
    /// Whether it holds code.
    pub code: bool,
    /// Whether it is writable.
    pub writable: bool,
}

impl Region {
    fn holds(&self, addr: u32) -> bool {
        addr.wrapping_sub(self.addr) < self.size
    }
}

/// A CE program ready for discovery.
#[derive(Clone, Debug)]
pub struct Program {
    /// The CPU the file names.
    pub cpu: Cpu,
    /// The CPU profile its instructions are lifted for.
    pub profile: Profile,
    /// Whether [`Program::profile`] is pinned for a device, so discovery
    /// keeps it whatever the code needs.
    pub pinned: bool,
    /// Whether the file is a DLL.
    pub is_dll: bool,
    /// The base the image is mapped at.
    pub base: u32,
    /// The base the file is built for.
    pub preferred_base: u32,
    /// The mapped image from `base`, zero filled to its size, with every
    /// import slot holding its address in the import window.
    pub image: Vec<u8>,
    /// The sections.
    pub regions: Vec<Region>,
    /// The entry point (`WinMain` through the C runtime's entry, or the DLL
    /// entry), when the file has one.
    pub entry: Option<Loc>,
    /// The imports by id.
    pub imports: Vec<Import>,
    /// The exports with code addresses.
    pub exports: Vec<Entry>,
    /// The functions `.pdata` names.
    pub pdata: Vec<Loc>,
    /// The TLS callbacks.
    pub tls_callbacks: Vec<Loc>,
    /// The addresses of the words a base relocation of full width marks:
    /// the data pointers of the image.
    pub relocated: Vec<u32>,
}

fn thumb_of(addr: u32) -> Loc {
    Loc::rom(addr & !1, addr & 1 != 0)
}

impl Program {
    /// The program of the CE image in `bytes`.
    ///
    /// # Errors
    ///
    /// The bytes are not a CE ARM program.
    pub fn parse(bytes: &[u8]) -> Result<Program, ProgramError> {
        let image = Image::parse(bytes).map_err(ProgramError::Image)?;
        Program::from_image(&image)
    }

    /// The program of a parsed `image`, mapped at its preferred base.
    ///
    /// # Errors
    ///
    /// The CPU is not ARM or Thumb, the image cannot be mapped or has too
    /// many imports, or the entry is not in code.
    pub fn from_image(image: &Image<'_>) -> Result<Program, ProgramError> {
        Program::from_image_at(image, image.image_base)
    }

    /// The program of a parsed `image`, mapped at `base` with every base
    /// relocation applied; every address the program keeps is `base` plus
    /// its offset in the image.
    ///
    /// # Errors
    ///
    /// As [`Program::from_image`]; the image is built without relocations
    /// and `base` is not its preferred base, the image does not fit between
    /// `base` and the import window, or a relocation is malformed.
    pub fn from_image_at(image: &Image<'_>, base: u32) -> Result<Program, ProgramError> {
        if !matches!(image.cpu, Cpu::Arm | Cpu::Thumb) {
            return Err(ProgramError::Cpu {
                name: image.cpu.name(),
                machine: image.cpu.machine(),
            });
        }
        let mut bytes = image.load().map_err(ProgramError::Image)?;
        if bytes.is_empty() {
            return Err(ProgramError::Empty);
        }
        let delta = base.wrapping_sub(image.image_base);
        if delta != 0 && image.relocs_stripped {
            return Err(ProgramError::Stripped {
                preferred: image.image_base,
                base,
            });
        }
        let fits = u32::try_from(bytes.len())
            .ok()
            .and_then(|n| base.checked_add(n))
            .is_some_and(|end| end <= IMPORT_BASE);
        if !fits {
            return Err(ProgramError::Base(base));
        }
        reloc::apply(image, &mut bytes, delta)
            .map_err(|(rva, fault)| ProgramError::Relocation { rva, fault })?;
        let regions: Vec<Region> = image
            .sections
            .iter()
            .map(|s| Region {
                name: s.name.clone(),
                addr: base.wrapping_add(s.virtual_address),
                size: if s.virtual_size == 0 {
                    s.raw_size
                } else {
                    s.virtual_size
                },
                code: s.is_code(),
                writable: s.is_writable(),
            })
            .collect();
        let mut imports = Vec::new();
        for dll in &image.imports {
            for (i, e) in dll.entries.iter().enumerate() {
                let id = imports.len() as u32;
                let off = dll.iat_rva as usize + 4 * i;
                if let Some(w) = bytes.get_mut(off..off + 4) {
                    w.copy_from_slice(&(IMPORT_BASE + 4 * id).to_le_bytes());
                }
                imports.push(Import {
                    id,
                    slot: base.wrapping_add(dll.iat_rva).wrapping_add(4 * i as u32),
                    dll: dll.name.clone(),
                    symbol: match e {
                        ImportRef::Ordinal(o) => Symbol::Ordinal(*o),
                        ImportRef::Name { name, .. } => Symbol::Name(name.clone()),
                    },
                });
                if imports.len() > MAX_IMPORTS {
                    return Err(ProgramError::Imports(imports.len()));
                }
            }
        }
        let mut p = Program {
            cpu: image.cpu,
            profile: Profile::V5te,
            pinned: false,
            is_dll: image.is_dll,
            base,
            preferred_base: image.image_base,
            image: bytes,
            regions,
            entry: None,
            imports,
            exports: Vec::new(),
            pdata: Vec::new(),
            tls_callbacks: Vec::new(),
            relocated: Vec::new(),
        };
        if image.entry != 0 {
            let loc = thumb_of(base.wrapping_add(image.entry));
            if !p.is_code(loc.addr) {
                return Err(ProgramError::Entry(loc.addr));
            }
            p.entry = Some(loc);
        }
        if let Some(ex) = &image.exports {
            for e in &ex.entries {
                let Some(rva) = e.rva.filter(|_| e.forwarder.is_none()) else {
                    continue;
                };
                let loc = thumb_of(base.wrapping_add(rva));
                if p.is_code(loc.addr) {
                    p.exports.push(Entry {
                        loc,
                        name: e.name.clone().unwrap_or_else(|| format!("#{}", e.ordinal)),
                    });
                }
            }
        }
        for d in &image.pdata {
            let begin = d.begin.wrapping_add(delta);
            let thumb = !d.is_32bit || begin & 1 != 0;
            let addr = begin & !1;
            if p.is_code(addr) {
                p.pdata.push(Loc::rom(addr, thumb));
            }
        }
        if let Some(tls) = &image.tls {
            let mut at = tls.callbacks_addr.wrapping_add(delta);
            for _ in 0..TLS_CALLBACK_LIMIT {
                let Some(v) = p.word(at).filter(|&v| v != 0) else {
                    break;
                };
                let loc = thumb_of(v);
                if p.is_code(loc.addr) {
                    p.tls_callbacks.push(loc);
                }
                at = at.wrapping_add(4);
            }
        }
        for block in &image.relocs {
            for r in &block.entries {
                if r.kind == RelocKind::HighLow {
                    p.relocated.push(
                        base.wrapping_add(block.page)
                            .wrapping_add(u32::from(r.offset & 0xFFF)),
                    );
                }
            }
        }
        Ok(p)
    }

    /// The program with its instructions lifted for `profile`, pinned.
    #[must_use]
    pub fn with_profile(mut self, profile: Profile) -> Program {
        self.profile = profile;
        self.pinned = true;
        self
    }

    /// Whether `addr` is in a code section.
    #[must_use]
    pub fn is_code(&self, addr: u32) -> bool {
        self.regions.iter().any(|r| r.code && r.holds(addr))
    }

    /// Whether `addr` is in a writable section.
    #[must_use]
    pub fn is_writable(&self, addr: u32) -> bool {
        self.regions.iter().any(|r| r.writable && r.holds(addr))
    }

    /// Whether `addr` is in the mapped image.
    #[must_use]
    pub fn in_image(&self, addr: u32) -> bool {
        addr.wrapping_sub(self.base) < self.image.len() as u32
    }

    /// The code sections as `(address, size)`.
    #[must_use]
    pub fn code_ranges(&self) -> Vec<(u32, u32)> {
        self.regions
            .iter()
            .filter(|r| r.code)
            .map(|r| (r.addr, r.size))
            .collect()
    }

    /// The little-endian word at `addr`, when the image holds it.
    #[must_use]
    pub fn word(&self, addr: u32) -> Option<u32> {
        let o = usize::try_from(addr.checked_sub(self.base)?).ok()?;
        let b = self.image.get(o..o.checked_add(4)?)?;
        Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// The address bound into the slot of import `id`.
    #[must_use]
    pub fn import_address(id: u32) -> u32 {
        IMPORT_BASE + 4 * id
    }

    /// Whether `addr` is in the import window.
    #[must_use]
    pub fn in_import_window(&self, addr: u32) -> bool {
        addr >= IMPORT_BASE && ((addr - IMPORT_BASE) / 4) < self.imports.len() as u32
    }

    /// The import whose slot is at `addr`.
    #[must_use]
    pub fn import_at(&self, addr: u32) -> Option<&Import> {
        self.imports.iter().find(|i| i.slot == addr)
    }

    /// The import a transfer to the window address `addr` calls.
    #[must_use]
    pub fn import_by_address(&self, addr: u32) -> Option<&Import> {
        if !addr.is_multiple_of(4) || !self.in_import_window(addr) {
            return None;
        }
        self.imports.get(((addr - IMPORT_BASE) / 4) as usize)
    }

    /// The import slot addresses.
    #[must_use]
    pub fn import_slots(&self) -> BTreeSet<u32> {
        self.imports.iter().map(|i| i.slot).collect()
    }

    /// The entries the file names: entry point, exports, `.pdata` and TLS
    /// callbacks.
    #[must_use]
    pub fn roots(&self) -> Vec<Loc> {
        let mut out: BTreeSet<Loc> = BTreeSet::new();
        out.extend(self.entry);
        out.extend(self.exports.iter().map(|e| e.loc));
        out.extend(self.pdata.iter().copied());
        out.extend(self.tls_callbacks.iter().copied());
        out.into_iter().collect()
    }

    /// The code addresses the data words marked by base relocations hold,
    /// with the state from bit 0: candidate function pointers (callback
    /// tables, vtables, literal pool words). A candidate whose code does not
    /// lift is data and is dropped by discovery.
    #[must_use]
    pub fn pointer_candidates(&self) -> BTreeSet<Loc> {
        self.relocated
            .iter()
            .filter_map(|&a| {
                let v = self.word(a)?;
                let loc = thumb_of(v);
                (self.is_code(loc.addr) && (loc.thumb || loc.addr & 3 == 0)).then_some(loc)
            })
            .collect()
    }
}
