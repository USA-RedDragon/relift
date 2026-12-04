//! A PE module as analysis sees it: its image at its preferred base, the
//! function entries the file names (entry point, exports, the exception
//! table, TLS callbacks, language handlers, relocated code pointers) and
//! the landing pads of its exception handlers.

use std::collections::BTreeSet;

use relift_guest::{Module, Pad, Root, RootKind, Section, SectionKind};
use relift_objfile::pe::{self, Pe};

/// `IMAGE_REL_BASED_DIR64`.
const REL_DIR64: u8 = 10;

/// One module of the program: the `.exe` or one of its own DLLs.
#[derive(Clone, Debug)]
pub struct Image {
    /// The file name (`game.exe`).
    pub name: String,
    /// The file's bytes.
    pub file: Vec<u8>,
    /// The file read.
    pub pe: Pe,
}

impl Image {
    /// Reads `file` named `name`.
    ///
    /// # Errors
    ///
    /// Not a PE32+ image, or not x86-64 code.
    pub fn parse(name: &str, file: Vec<u8>) -> Result<Image, String> {
        let pe = Pe::parse(&file).map_err(|e| format!("{name}: {e}"))?;
        if pe.machine != pe::MACHINE_AMD64 {
            return Err(format!(
                "{name}: machine {:#06x}, relift lifts x86-64 (0x8664) PE images",
                pe.machine
            ));
        }
        Ok(Image {
            name: name.to_string(),
            file,
            pe,
        })
    }

    /// Moves the image to `base` as the loader would: every 64-bit base
    /// relocation gets the difference, and the headers name the new base.
    ///
    /// # Errors
    ///
    /// The image has no relocations and must stay where it is.
    pub fn rebase(&mut self, base: u64) -> Result<(), String> {
        let delta = base.wrapping_sub(self.pe.image_base);
        if delta == 0 {
            return Ok(());
        }
        let relocs = self.pe.relocations();
        if relocs.is_empty() {
            return Err(format!(
                "{}: no relocations, cannot move it to {base:#x}",
                self.name
            ));
        }
        for (rva, ty) in relocs {
            if ty != REL_DIR64 {
                continue;
            }
            for s in &mut self.pe.sections {
                let Some(off) = rva.checked_sub(s.rva) else {
                    continue;
                };
                if off >= s.mem_size() {
                    continue;
                }
                let o = off as usize;
                if let Some(w) = s.raw.get_mut(o..o + 8) {
                    let v = u64::from_le_bytes(w.try_into().unwrap_or([0; 8]));
                    w.copy_from_slice(&v.wrapping_add(delta).to_le_bytes());
                    break;
                }
            }
        }
        let at = self.pe.opt_offset + 24;
        self.pe.headers[at..at + 8].copy_from_slice(&base.to_le_bytes());
        self.pe.image_base = base;
        Ok(())
    }

    /// The preferred base.
    pub fn base(&self) -> u64 {
        self.pe.image_base
    }

    /// Whether `va` lies in an executable section.
    pub fn is_code(&self, va: u64) -> bool {
        let rva = va.wrapping_sub(self.base());
        self.pe.sections.iter().any(|s| {
            s.exec() && rva >= u64::from(s.rva) && rva < u64::from(s.rva) + u64::from(s.mem_size())
        })
    }

    /// The language handlers the exception table names: `(UNWIND_INFO RVA,
    /// handler RVA, handler data RVA)` for every entry that has one.
    pub fn handlers(&self) -> Vec<(u32, u32, u32)> {
        let mut seen = BTreeSet::new();
        let mut out = Vec::new();
        for f in self.pe.runtime_functions() {
            if !seen.insert(f.unwind & !1) {
                continue;
            }
            if let Some(u) = self.pe.unwind_info(f.unwind)
                && let (Some(h), Some(d)) = (u.handler, u.handler_data)
            {
                out.push((f.unwind & !1, h, d));
            }
        }
        out
    }
}

/// The landing pads of function `f` whose handler data is at `data`: a
/// GCC-style LSDA the data points at (a 32-bit RVA), or a `C_SCOPE_TABLE`
/// (a count, then begin, end, handler and target RVAs), whichever reads
/// cleanly with every site and pad inside the function.
fn pads_of(pe: &Pe, img: &[u8], f: &pe::RuntimeFunction, data: u32) -> Vec<Pad> {
    let base = pe.image_base;
    let inside = |a: u64| a >= u64::from(f.begin) && a < u64::from(f.end);
    let word = |rva: u32| -> Option<u32> {
        let o = rva as usize;
        Some(u32::from_le_bytes(img.get(o..o + 4)?.try_into().ok()?))
    };
    if let Some(lsda) = word(data)
        && (lsda as usize) < img.len()
        && let Some(sites) =
            relift_objfile::unwind::lsda_call_sites(img, lsda as usize, u64::from(f.begin))
        && !sites.is_empty()
        && sites.iter().all(|&(s, _, p)| inside(s) && inside(p))
    {
        return sites
            .into_iter()
            .map(|(s, len, p)| Pad {
                site: base + s,
                len,
                addr: base + p,
            })
            .collect();
    }
    let Some(n) = word(data) else {
        return Vec::new();
    };
    if n == 0 || n > 4096 {
        return Vec::new();
    }
    let mut out = Vec::new();
    for i in 0..n {
        let at = data + 4 + 16 * i;
        let (Some(b), Some(e), Some(_h), Some(t)) =
            (word(at), word(at + 4), word(at + 8), word(at + 12))
        else {
            return Vec::new();
        };
        if !inside(u64::from(b)) || e < b {
            return Vec::new();
        }
        if t != 0 {
            if !inside(u64::from(t)) {
                return Vec::new();
            }
            out.push(Pad {
                site: base + u64::from(b),
                len: u64::from(e - b),
                addr: base + u64::from(t),
            });
        }
    }
    out
}

/// The code addresses `img` hands out as values: its entry point, its
/// exports, its TLS callbacks, the language handlers of its exception table
/// and the code pointers in its relocated data.
pub fn escapes(img: &Image) -> BTreeSet<u64> {
    let pe = &img.pe;
    let base = pe.image_base;
    let bytes = pe.image();
    let mut out = BTreeSet::new();
    if pe.entry != 0 {
        out.insert(base + u64::from(pe.entry));
    }
    for e in pe.exports().1 {
        if e.rva != 0 {
            out.insert(base + u64::from(e.rva));
        }
    }
    if let Some(t) = pe.tls() {
        out.extend(t.callbacks);
    }
    for (_, h, _) in img.handlers() {
        out.insert(base + u64::from(h));
    }
    for (rva, ty) in pe.relocations() {
        let o = rva as usize;
        if ty == REL_DIR64
            && let Some(w) = bytes.get(o..o + 8)
        {
            out.insert(u64::from_le_bytes(w.try_into().unwrap_or([0; 8])));
        }
    }
    out.retain(|&a| img.is_code(a));
    out
}

/// The module analysis reads for `img`.
pub fn module(img: &Image) -> Module {
    let pe = &img.pe;
    let base = pe.image_base;
    let bytes = pe.image();
    let sections = pe
        .sections
        .iter()
        .map(|s| Section {
            addr: base + u64::from(s.rva),
            size: u64::from(s.mem_size()),
            kind: if s.exec() {
                SectionKind::Code
            } else if s.write() {
                SectionKind::Data
            } else {
                SectionKind::ReadOnly
            },
        })
        .collect();
    let mut roots = Vec::new();
    let mut add = |addr: u64, kind: RootKind, name: Option<String>| {
        if img.is_code(addr) {
            roots.push(Root { addr, kind, name });
        }
    };
    if pe.entry != 0 {
        add(base + u64::from(pe.entry), RootKind::Entry, None);
    }
    for e in pe.exports().1 {
        if e.rva != 0 {
            add(base + u64::from(e.rva), RootKind::Symbol, e.name.clone());
        }
    }
    let functions = pe.runtime_functions();
    for f in &functions {
        add(base + u64::from(f.begin), RootKind::Unwind, None);
    }
    if let Some(t) = pe.tls() {
        for cb in t.callbacks {
            add(cb, RootKind::Pointer, None);
        }
    }
    for (_, h, _) in img.handlers() {
        add(base + u64::from(h), RootKind::Pointer, None);
    }
    for (rva, ty) in pe.relocations() {
        if ty != REL_DIR64 {
            continue;
        }
        let o = rva as usize;
        if let Some(w) = bytes.get(o..o + 8) {
            let v = u64::from_le_bytes(w.try_into().unwrap_or([0; 8]));
            add(v, RootKind::Pointer, None);
        }
    }
    roots.sort_by_key(|r| (r.addr, r.kind));
    roots.dedup_by_key(|r| r.addr);
    let mut pads = Vec::new();
    for f in &functions {
        if let Some(u) = pe.unwind_info(f.unwind)
            && let Some(d) = u.handler_data
        {
            pads.extend(pads_of(pe, &bytes, f, d));
        }
    }
    pads.sort();
    pads.dedup();
    Module {
        name: img.name.clone(),
        base,
        image: bytes,
        sections,
        roots,
        pads,
    }
}

/// The C name of the lifted function at guest address `addr`.
pub fn host_name(addr: u64) -> String {
    format!("win_{addr:012x}")
}
