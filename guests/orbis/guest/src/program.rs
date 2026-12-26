//! A Sony ELF as analysis sees it: the loaded segments at the address the
//! loader maps them (a relocatable file at [`LOAD_BASE`]), relative and
//! absolute relocations applied, the function entries the file names
//! (entry point, `DT_INIT`, `DT_FINI`, the init and fini arrays, defined
//! exports, unwind-table starts), the words relocations store that point
//! into code, the landing pads of its unwind table, and the system library
//! imports bound by NID through the PLT slots.

use std::collections::{BTreeMap, BTreeSet};

use relift_guest::{Module, Pad, Root, RootKind, Section, SectionKind};
use relift_objfile::unwind;
use relift_orbis_formats::elf::{PT_GNU_EH_FRAME, PT_LOAD, PT_SCE_RELRO, dt, r};
use relift_orbis_formats::{Container, NidName, SonyElf, container, to_elf};

/// Where a relocatable executable or module is loaded for analysis.
pub const LOAD_BASE: u64 = 0x40_0000;

/// The largest flat memory image taken.
const IMAGE_LIMIT: u64 = 1 << 30;

/// One system library import: a PLT slot the loader fills with the
/// address of the export of this NID before the program runs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The address of the slot, after loading.
    pub slot: u64,
    /// The NID, library id and module id of the symbol.
    pub nid: NidName,
    /// The library's name, when the file names it.
    pub library: Option<String>,
    /// The module's name, when the file names it.
    pub module: Option<String>,
}

/// Why a file is not a program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ProgramError {
    /// The file is neither a decrypted Sony ELF nor a fake SELF.
    Format(String),
    /// No loadable segment, or the image is too large.
    Image,
    /// The entry point is not in an executable segment.
    Entry(u64),
}

impl std::fmt::Display for ProgramError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProgramError::Format(e) => write!(f, "{e}"),
            ProgramError::Image => f.write_str("no loadable segment, or the image is too large"),
            ProgramError::Entry(a) => write!(f, "the entry point {a:#x} is not in code"),
        }
    }
}

impl std::error::Error for ProgramError {}

/// A Sony ELF ready for discovery.
#[derive(Clone, Debug)]
pub struct Program {
    /// Whether to target the PS5's Zen 2 rather than the PS4's Jaguar.
    pub ps5: bool,
    /// The parsed file.
    pub elf: SonyElf,
    /// What is added to every file address: [`LOAD_BASE`] for a
    /// relocatable file, 0 otherwise.
    pub bias: u64,
    /// The lowest loaded address.
    pub base: u64,
    /// The flat memory image from `base`, relocations applied, gaps and
    /// zero fill included.
    pub image: Vec<u8>,
    /// The system library imports, by slot.
    pub imports: Vec<Import>,
    /// The code addresses relocations store in data.
    pub pointers: BTreeSet<u64>,
}

fn segment_kind(flags: u32) -> SectionKind {
    if flags & 1 != 0 {
        SectionKind::Code
    } else if flags & 2 != 0 {
        SectionKind::Data
    } else {
        SectionKind::ReadOnly
    }
}

impl Program {
    /// Reads `bytes`: a decrypted Sony ELF, or a PS4 or PS5 fake SELF around one.
    /// A container identifies the console even without dynamic tags.
    ///
    /// # Errors
    ///
    /// The bytes are not such a file, have nothing to load, or the entry is
    /// not in code.
    pub fn parse(bytes: &[u8]) -> Result<Program, ProgramError> {
        let raw = to_elf(bytes).map_err(|e| ProgramError::Format(e.to_string()))?;
        let elf = SonyElf::parse(&raw).map_err(|e| ProgramError::Format(e.to_string()))?;
        let mut p = Program::load(elf, &raw)?;
        match container(bytes) {
            Container::SelfPs5 => p.ps5 = true,
            Container::SelfPs4 => p.ps5 = false,
            _ => {}
        }
        Ok(p)
    }

    /// The program of a parsed `elf` whose file bytes are `raw`.
    ///
    /// # Errors
    ///
    /// Nothing to load, or the entry is not in code.
    pub fn load(elf: SonyElf, raw: &[u8]) -> Result<Program, ProgramError> {
        let bias = if elf.e_type == relift_orbis_formats::elf::ET_SCE_EXEC {
            0
        } else {
            LOAD_BASE
        };
        let loads: Vec<_> = elf
            .segments
            .iter()
            .filter(|s| matches!(s.kind, PT_LOAD | PT_SCE_RELRO) && s.memsz > 0)
            .copied()
            .collect();
        let lo = loads
            .iter()
            .map(|s| s.vaddr)
            .min()
            .ok_or(ProgramError::Image)?;
        let hi = loads
            .iter()
            .map(|s| s.vaddr.saturating_add(s.memsz))
            .max()
            .ok_or(ProgramError::Image)?;
        if hi - lo > IMAGE_LIMIT {
            return Err(ProgramError::Image);
        }
        let mut image = vec![0u8; (hi - lo) as usize];
        for s in &loads {
            let n = s.filesz.min(s.memsz) as usize;
            let src = raw
                .get(s.offset as usize..)
                .and_then(|b| b.get(..n))
                .ok_or(ProgramError::Image)?;
            let at = (s.vaddr - lo) as usize;
            image[at..at + n].copy_from_slice(src);
        }
        let ps5 = elf.dynamic.as_ref().is_some_and(|d| {
            d.entries.iter().any(|&(tag, _)| {
                matches!(
                    tag,
                    dt::SCE_ORIGINAL_FILENAME_PS5
                        | dt::SCE_MODULE_INFO_PS5
                        | dt::SCE_NEEDED_MODULE_PS5
                        | dt::SCE_EXPORT_LIB_PS5
                        | dt::SCE_IMPORT_LIB_PS5
                )
            })
        });
        let mut p = Program {
            ps5,
            elf,
            bias,
            base: lo + bias,
            image,
            imports: Vec::new(),
            pointers: BTreeSet::new(),
        };
        p.relocate();
        let entry = p.entry();
        if !p.is_code(entry) {
            return Err(ProgramError::Entry(entry));
        }
        Ok(p)
    }

    fn put(&mut self, addr: u64, v: u64) {
        if let Some(o) = addr.checked_sub(self.base).map(|o| o as usize)
            && let Some(w) = self.image.get_mut(o..o + 8)
        {
            w.copy_from_slice(&v.to_le_bytes());
        }
    }

    fn word(&self, addr: u64) -> Option<u64> {
        let o = addr.checked_sub(self.base)? as usize;
        let b = self.image.get(o..o.checked_add(8)?)?;
        Some(u64::from_le_bytes(b.try_into().ok()?))
    }

    fn relocate(&mut self) {
        let Some(d) = self.elf.dynamic.clone() else {
            return;
        };
        let defined: BTreeMap<usize, u64> = d
            .symbols
            .iter()
            .enumerate()
            .filter(|(_, s)| s.defined())
            .map(|(i, s)| (i, s.value + self.bias))
            .collect();
        for rel in d.rela.iter().chain(&d.jmprel) {
            let at = rel.offset + self.bias;
            let value = match rel.kind {
                r::RELATIVE => Some(self.bias.wrapping_add_signed(rel.addend)),
                r::X86_64_64 | r::GLOB_DAT | r::JUMP_SLOT => defined
                    .get(&(rel.sym as usize))
                    .map(|v| v.wrapping_add_signed(rel.addend)),
                _ => None,
            };
            match value {
                Some(v) => {
                    self.put(at, v);
                    if self.is_code(v) {
                        self.pointers.insert(v);
                    }
                }
                None if rel.kind == r::JUMP_SLOT || rel.kind == r::GLOB_DAT => {
                    if let Some(s) = d.symbols.get(rel.sym as usize)
                        && let Some(nid) = s.nid
                    {
                        let library = d
                            .import_libs
                            .iter()
                            .find(|l| l.id == nid.library)
                            .map(|l| l.name.clone());
                        let module = d
                            .needed_modules
                            .iter()
                            .find(|m| m.id == nid.module)
                            .map(|m| m.name.clone());
                        self.imports.push(Import {
                            slot: at,
                            nid,
                            library,
                            module,
                        });
                    }
                }
                None => {}
            }
        }
        self.imports.sort_by_key(|i| i.slot);
    }

    /// The entry point after loading.
    pub fn entry(&self) -> u64 {
        self.elf.entry + self.bias
    }

    /// Whether `addr` is in an executable loaded segment.
    pub fn is_code(&self, addr: u64) -> bool {
        self.elf.segments.iter().any(|s| {
            s.kind == PT_LOAD
                && s.flags & 1 != 0
                && (s.vaddr + self.bias..s.vaddr + self.bias + s.memsz).contains(&addr)
        })
    }

    /// The import of the PLT slot at `addr`.
    pub fn import_at(&self, addr: u64) -> Option<&Import> {
        self.imports.iter().find(|i| i.slot == addr)
    }

    /// The PLT slot addresses.
    pub fn import_slots(&self) -> BTreeSet<u64> {
        self.imports.iter().map(|i| i.slot).collect()
    }

    fn array(&self, range: Option<(u64, u64)>) -> Vec<u64> {
        let Some((at, size)) = range else {
            return Vec::new();
        };
        (0..size / 8)
            .filter_map(|i| self.word(at + self.bias + i * 8))
            .filter(|&a| self.is_code(a))
            .collect()
    }

    /// The known entries: the entry point, `DT_INIT` and `DT_FINI`, the
    /// preinit, init and fini arrays, and the defined function exports.
    pub fn named_roots(&self) -> Vec<Root> {
        let mut roots = vec![Root {
            addr: self.entry(),
            kind: RootKind::Entry,
            name: Some("entry".into()),
        }];
        let push = |roots: &mut Vec<Root>, addr: u64, kind: RootKind, name: Option<String>| {
            if self.is_code(addr) && roots.iter().all(|r| r.addr != addr) {
                roots.push(Root { addr, kind, name });
            }
        };
        if let Some(d) = &self.elf.dynamic {
            if let Some(a) = d.init {
                push(
                    &mut roots,
                    a + self.bias,
                    RootKind::Symbol,
                    Some("init".into()),
                );
            }
            if let Some(a) = d.fini {
                push(
                    &mut roots,
                    a + self.bias,
                    RootKind::Symbol,
                    Some("fini".into()),
                );
            }
            for range in [d.preinit_array, d.init_array, d.fini_array] {
                for a in self.array(range) {
                    push(&mut roots, a, RootKind::Pointer, None);
                }
            }
            for s in d.symbols.iter().filter(|s| s.defined() && s.kind == 2) {
                push(
                    &mut roots,
                    s.value + self.bias,
                    RootKind::Symbol,
                    Some(s.name.clone()),
                );
            }
        }
        roots
    }

    fn unwind_table(&self) -> Option<usize> {
        let s = self.elf.segment(PT_GNU_EH_FRAME)?;
        (s.vaddr + self.bias)
            .checked_sub(self.base)
            .map(|o| o as usize)
    }

    fn unwind_format(&self) -> unwind::Format {
        unwind::Format {
            big_endian: false,
            address_bytes: 8,
            image_base: self.base,
        }
    }

    /// The function starts the unwind table names, after loading.
    pub fn unwind_roots(&self) -> Vec<u64> {
        let Some(at) = self.unwind_table() else {
            return Vec::new();
        };
        unwind::fde_starts(&self.image, at, self.unwind_format())
            .into_iter()
            .map(|o| o + self.base)
            .filter(|&a| self.is_code(a))
            .collect()
    }

    /// The landing pads of the unwind table.
    pub fn pads(&self) -> Vec<Pad> {
        let Some(at) = self.unwind_table() else {
            return Vec::new();
        };
        unwind::landing_pads(&self.image, at, self.base, self.unwind_format())
            .into_iter()
            .map(|p| Pad {
                site: p.site,
                len: p.len,
                addr: p.addr,
            })
            .collect()
    }

    /// The module for discovery with `roots`.
    pub fn module(&self, roots: Vec<Root>) -> Module {
        let sections = self
            .elf
            .segments
            .iter()
            .filter(|s| s.kind == PT_LOAD && s.memsz > 0)
            .map(|s| Section {
                addr: s.vaddr + self.bias,
                size: s.memsz,
                kind: segment_kind(s.flags),
            })
            .collect();
        Module {
            name: "orbis".into(),
            base: self.base,
            image: self.image.clone(),
            sections,
            roots,
            pads: self.pads(),
            entry_regs: Default::default(),
        }
    }
}
