//! An XBE as analysis sees it: the memory image at the addresses the
//! kernel loads it, its sections with their rights, the function entries
//! the file names (entry point, TLS callbacks), the words of data that
//! point into code, and the kernel import slots by ordinal.

use std::collections::BTreeSet;

use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_xbox_formats::Xbe;

/// The largest flat memory image taken (the console has 64 MiB).
const IMAGE_LIMIT: usize = 128 << 20;

/// One kernel import: a slot of the thunk table the kernel fills with the
/// address of the export of this ordinal before the title runs.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub struct Import {
    /// The address of the slot.
    pub slot: u32,
    /// The kernel export ordinal.
    pub ordinal: u32,
}

/// Why a file is not a program.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ProgramError {
    /// The XBE does not parse.
    Xbe(String),
    /// The image is empty or larger than the console's memory.
    Image,
    /// The entry point is not in an executable section.
    Entry(u32),
}

impl std::fmt::Display for ProgramError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            ProgramError::Xbe(e) => write!(f, "not an XBE: {e}"),
            ProgramError::Image => f.write_str("the image is empty or too large"),
            ProgramError::Entry(a) => write!(f, "the entry point {a:#x} is not in code"),
        }
    }
}

impl std::error::Error for ProgramError {}

/// An XBE ready for discovery.
#[derive(Clone, Debug)]
pub struct Program {
    /// The parsed file.
    pub xbe: Xbe,
    /// The lowest address of the image.
    pub base: u32,
    /// The flat memory image from `base`, gaps and zero fill included.
    pub image: Vec<u8>,
    /// The kernel imports, in table order.
    pub imports: Vec<Import>,
}

impl Program {
    /// Reads the XBE `bytes`.
    ///
    /// # Errors
    ///
    /// The bytes are not an XBE, or its entry is not in code.
    pub fn parse(bytes: &[u8]) -> Result<Program, ProgramError> {
        let xbe = Xbe::parse(bytes).map_err(|e| ProgramError::Xbe(format!("{e:?}")))?;
        Program::from_xbe(xbe)
    }

    /// The program of a parsed `xbe`.
    ///
    /// # Errors
    ///
    /// The image cannot be mapped or the entry is not in code.
    pub fn from_xbe(xbe: Xbe) -> Result<Program, ProgramError> {
        let (base, image) = xbe
            .map()
            .flatten(IMAGE_LIMIT)
            .filter(|(_, b)| !b.is_empty())
            .ok_or(ProgramError::Image)?;
        let imports = xbe
            .thunks
            .slots
            .iter()
            .zip(&xbe.thunks.ordinals)
            .map(|(&slot, &ordinal)| Import { slot, ordinal })
            .collect();
        let p = Program {
            xbe,
            base,
            image,
            imports,
        };
        if !p.is_code(p.xbe.entry) {
            return Err(ProgramError::Entry(p.xbe.entry));
        }
        Ok(p)
    }

    /// Whether `addr` is in an executable section.
    pub fn is_code(&self, addr: u32) -> bool {
        self.xbe
            .section_at(addr)
            .is_some_and(|s| s.flags.executable())
    }

    /// The executable sections as `(address, size)`.
    pub fn code_ranges(&self) -> Vec<(u32, u32)> {
        self.xbe
            .sections
            .iter()
            .filter(|s| s.flags.executable())
            .map(|s| (s.virtual_addr, s.virtual_size))
            .collect()
    }

    /// The import of the thunk slot at `addr`.
    pub fn import_at(&self, addr: u32) -> Option<Import> {
        self.imports.iter().copied().find(|i| i.slot == addr)
    }

    /// The thunk slot addresses.
    pub fn import_slots(&self) -> BTreeSet<u64> {
        self.imports.iter().map(|i| u64::from(i.slot)).collect()
    }

    fn word(&self, addr: u32) -> Option<u32> {
        let o = (addr.checked_sub(self.base)?) as usize;
        let b = self.image.get(o..o + 4)?;
        Some(u32::from_le_bytes([b[0], b[1], b[2], b[3]]))
    }

    /// The known entries: the entry point and the TLS callbacks.
    pub fn named_roots(&self) -> Vec<Root> {
        let mut roots = vec![Root {
            addr: u64::from(self.xbe.entry),
            kind: RootKind::Entry,
            name: Some("entry".into()),
        }];
        if let Some(tls) = &self.xbe.tls {
            for (i, &cb) in tls.callbacks.iter().enumerate() {
                if self.is_code(cb) {
                    roots.push(Root {
                        addr: u64::from(cb),
                        kind: RootKind::Pointer,
                        name: Some(format!("tls_callback_{i}")),
                    });
                }
            }
        }
        roots
    }

    /// Every aligned word of the non-executable sections that is an
    /// address in an executable section: candidate function pointers
    /// (callback tables, vtables, constructor lists). A candidate that
    /// does not lift is data and is dropped by [`crate::lift`].
    pub fn pointer_candidates(&self) -> BTreeSet<u32> {
        let mut out = BTreeSet::new();
        for s in &self.xbe.sections {
            if s.flags.executable() {
                continue;
            }
            let mut a = s.virtual_addr;
            let end = s.virtual_addr.saturating_add(s.virtual_size);
            while a.saturating_add(4) <= end {
                if let Some(w) = self.word(a)
                    && self.is_code(w)
                {
                    out.insert(w);
                }
                a += 4;
            }
        }
        out
    }

    /// The module for discovery with `roots`.
    pub fn module(&self, roots: Vec<Root>) -> Module {
        let sections = self
            .xbe
            .sections
            .iter()
            .map(|s| Section {
                addr: u64::from(s.virtual_addr),
                size: u64::from(s.virtual_size),
                kind: if s.flags.executable() {
                    SectionKind::Code
                } else if s.flags.writable() {
                    SectionKind::Data
                } else {
                    SectionKind::ReadOnly
                },
            })
            .collect();
        Module {
            name: "xbe".into(),
            base: u64::from(self.base),
            image: self.image.clone(),
            sections,
            roots,
            pads: Vec::new(),
            entry_regs: Default::default(),
        }
    }
}
