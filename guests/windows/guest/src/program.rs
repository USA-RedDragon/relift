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
/// GCC-style LSDA in the data itself (LLVM's MinGW targets) or one the data
/// points at (a 32-bit RVA), or a `C_SCOPE_TABLE`
/// (a count, then begin, end, handler and target RVAs), whichever reads
/// cleanly with every site and pad inside the function.
// coverage: windows/runtime exc.cxx-lsda exc.cxx-msvc
fn pads_of(pe: &Pe, img: &[u8], f: &pe::RuntimeFunction, data: u32) -> Vec<Pad> {
    let base = pe.image_base;
    let inside = |a: u64| a >= u64::from(f.begin) && a < u64::from(f.end);
    let word = |rva: u32| -> Option<u32> {
        let o = rva as usize;
        Some(u32::from_le_bytes(img.get(o..o + 4)?.try_into().ok()?))
    };
    let lsda_at = |at: u32| {
        relift_objfile::unwind::lsda_call_sites(img, at as usize, u64::from(f.begin))
            .filter(|s| !s.is_empty() && s.iter().all(|&(s, _, p)| inside(s) && inside(p)))
    };
    let sites = lsda_at(data).or_else(|| {
        word(data)
            .filter(|&r| (r as usize) < img.len())
            .and_then(lsda_at)
    });
    if let Some(sites) = sites {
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

/// The filter and termination handlers of the `C_SCOPE_TABLE`s in `img`'s
/// exception data, which the system's `__C_specific_handler` calls: each as
/// the RVA of its field and the guest function. A scope entry's handler
/// field holds a filter or `__finally` function, or a constant
/// (`EXCEPTION_EXECUTE_HANDLER`) that is no code address.
// coverage: windows/runtime exc.cspecific-system
pub fn scope_handlers(img: &Image) -> Vec<(u32, u64)> {
    scope_fields(img, 8)
}

/// The `__except` targets of the `C_SCOPE_TABLE`s in `img`'s exception data,
/// where the system's unwind jumps with the target frame's registers: each
/// as the RVA of its field and the guest address.
pub fn scope_targets(img: &Image) -> Vec<(u32, u64)> {
    scope_fields(img, 12)
}

/// The code addresses in field `field` (8 the handler, 12 the target) of
/// every `C_SCOPE_TABLE` entry, as (field RVA, address).
fn scope_fields(img: &Image, field: u32) -> Vec<(u32, u64)> {
    let pe = &img.pe;
    let bytes = pe.image();
    let word = |rva: u32| -> Option<u32> {
        let o = rva as usize;
        Some(u32::from_le_bytes(bytes.get(o..o + 4)?.try_into().ok()?))
    };
    let mut seen = BTreeSet::new();
    let mut out = Vec::new();
    for f in pe.runtime_functions() {
        let Some(u) = pe.unwind_info(f.unwind) else {
            continue;
        };
        let Some(data) = u.handler_data else { continue };
        if !seen.insert(data) {
            continue;
        }
        let inside = |a: u64| a >= u64::from(f.begin) && a < u64::from(f.end);
        let is_lsda =
            relift_objfile::unwind::lsda_call_sites(&bytes, data as usize, u64::from(f.begin))
                .is_some_and(|s| {
                    !s.is_empty() && s.iter().all(|&(s, _, p)| inside(s) && inside(p))
                });
        if is_lsda {
            continue;
        }
        let Some(n) = word(data).filter(|&n| n > 0 && n <= 4096) else {
            continue;
        };
        let mut entries = Vec::new();
        let mut ok = true;
        for i in 0..n {
            let at = data + 4 + 16 * i;
            let (Some(b), Some(e), Some(h)) = (word(at), word(at + 4), word(at + field)) else {
                ok = false;
                break;
            };
            if b < f.begin || b >= f.end || e < b {
                ok = false;
                break;
            }
            let va = pe.image_base + u64::from(h);
            if h > 1 && img.is_code(va) {
                entries.push((at + field, va));
            }
        }
        if ok {
            out.extend(entries);
        }
    }
    out
}

/// The code addresses `img` hands out as values: its entry point, its
/// exports, its TLS callbacks, the language handlers of its exception table
/// with the filters and termination handlers of their scope tables, and the
/// code pointers in its relocated data.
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
    out.extend(scope_handlers(img).into_iter().map(|(_, va)| va));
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

/// The chained `.pdata` fragments of `img` (unwind info with
/// UNW_FLAG_CHAININFO): pieces of a parent function, which [`module`] does
/// not root. Each as (start, end, the start of the function it chains to).
// coverage: windows/runtime exc.unwind-codes
pub fn chained_fragments(img: &Image) -> Vec<(u64, u64, u64)> {
    let pe = &img.pe;
    let b = pe.image_base;
    pe.runtime_functions()
        .iter()
        .filter_map(|f| {
            let p = pe.unwind_info(f.unwind)?.chained?;
            Some((
                b + u64::from(f.begin),
                b + u64::from(f.end),
                b + u64::from(p.begin),
            ))
        })
        .filter(|&(a, _, _)| img.is_code(a))
        .collect()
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
        // A chained entry (UNW_FLAG_CHAININFO) describes a fragment of its
        // parent function: MSVC's hot/cold and shrink-wrap splitting. It is
        // no entry: the parent's code reaches it, and rooting it cuts the
        // parent apart (Unity's Mono has 8485 of 19004 entries chained; one
        // split a jump table from its bounds check).
        if pe
            .unwind_info(f.unwind)
            .is_some_and(|u| u.chained.is_some())
        {
            continue;
        }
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

#[cfg(test)]
pub(crate) mod tests {
    use super::*;

    #[test]
    fn an_lsda_in_the_handler_data_gives_its_landing_pads() {
        let mut img = vec![0u8; 0x200];
        let lsda = [0xFF, 0xFF, 0x01, 0x04, 0x10, 0x05, 0x20, 0x00];
        img[0x100..0x108].copy_from_slice(&lsda);
        let f = pe::RuntimeFunction {
            begin: 0x10,
            end: 0x40,
            unwind: 0,
        };
        let pe = Pe::parse(&relift_objfile_tiny()).expect("pe");
        let pads = pads_of(&pe, &img, &f, 0x100);
        assert_eq!(
            pads,
            vec![Pad {
                site: pe.image_base + 0x20,
                len: 5,
                addr: pe.image_base + 0x30,
            }]
        );
    }

    /// A PE with one code section at RVA 0x1000 and two exception entries:
    /// a function at 0x1000 and a fragment of it at 0x1010 whose unwind
    /// information is chained to the function's (UNW_FLAG_CHAININFO).
    pub(crate) fn chained_pe() -> Vec<u8> {
        chained_pe_with(true)
    }

    /// [`chained_pe`], with the function ending in `ret` instead of a jump
    /// to the fragment when `reach` is false, so no code reaches it.
    pub(crate) fn chained_pe_with(reach: bool) -> Vec<u8> {
        chained_pe_holding(reach, false)
    }

    /// [`chained_pe_with`]; with `table`, the fragment holds 8 bytes of a
    /// table the function loads from (bytes that also decode as code)
    /// instead of a `ret`.
    pub(crate) fn chained_pe_holding(reach: bool, table: bool) -> Vec<u8> {
        let mut f = vec![0u8; 0x600];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        f[fh..fh + 2].copy_from_slice(&pe::MACHINE_AMD64.to_le_bytes());
        f[fh + 2..fh + 4].copy_from_slice(&1u16.to_le_bytes());
        f[fh + 16..fh + 18].copy_from_slice(&240u16.to_le_bytes());
        f[fh + 18..fh + 20].copy_from_slice(&0x22u16.to_le_bytes());
        let o = fh + 20;
        f[o..o + 2].copy_from_slice(&0x20Bu16.to_le_bytes());
        f[o + 24..o + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        f[o + 32..o + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 36..o + 40].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 56..o + 60].copy_from_slice(&0x2000u32.to_le_bytes());
        f[o + 60..o + 64].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 108..o + 112].copy_from_slice(&16u32.to_le_bytes());
        // the exception directory (index 3): two entries at RVA 0x1200
        f[o + 112 + 24..o + 116 + 24].copy_from_slice(&0x1200u32.to_le_bytes());
        f[o + 116 + 24..o + 120 + 24].copy_from_slice(&24u32.to_le_bytes());
        let s = o + 240;
        f[s..s + 5].copy_from_slice(b".text");
        f[s + 8..s + 12].copy_from_slice(&0x400u32.to_le_bytes());
        f[s + 12..s + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        f[s + 16..s + 20].copy_from_slice(&0x400u32.to_le_bytes());
        f[s + 20..s + 24].copy_from_slice(&0x200u32.to_le_bytes());
        f[s + 36..s + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes());
        let at = |rva: u32| 0x200 + (rva - 0x1000) as usize;
        // code: the function (nops, a jump to the fragment), the fragment (ret)
        for b in &mut f[at(0x1000)..at(0x1010)] {
            *b = 0x90;
        }
        if reach {
            f[at(0x100B)..at(0x1010)].copy_from_slice(&[0xE9, 0, 0, 0, 0]);
        } else {
            f[at(0x100F)] = 0xC3;
        }
        if table {
            // mov eax, [rcx*4 + 0x1010]: the function reads the fragment as
            // its table, whose bytes (small numbers) also decode as code
            f[at(0x1000)..at(0x1007)].copy_from_slice(&[0x8B, 0x04, 0x8D, 0x10, 0x10, 0, 0]);
            f[at(0x1010)..at(0x1018)].copy_from_slice(&[0, 0, 1, 0, 1, 1, 0, 0]);
        } else {
            f[at(0x1010)] = 0xC3;
        }
        // unwind info: version 1, no flags, no codes; the chained one has
        // flags 4 and the parent's RUNTIME_FUNCTION after its (empty) codes
        f[at(0x1100)] = 0x01;
        f[at(0x1110)] = 0x01 | (4 << 3);
        let rf = |f: &mut Vec<u8>, a: usize, b: u32, e: u32, u: u32| {
            f[a..a + 4].copy_from_slice(&b.to_le_bytes());
            f[a + 4..a + 8].copy_from_slice(&e.to_le_bytes());
            f[a + 8..a + 12].copy_from_slice(&u.to_le_bytes());
        };
        rf(&mut f, at(0x1114), 0x1000, 0x1010, 0x1100);
        rf(&mut f, at(0x1200), 0x1000, 0x1010, 0x1100);
        rf(
            &mut f,
            at(0x1200) + 12,
            0x1010,
            if table { 0x1018 } else { 0x1011 },
            0x1110,
        );
        f
    }

    #[test]
    fn a_chained_exception_entry_is_no_function_root() {
        let img = Image::parse("chained.dll", chained_pe()).expect("parses");
        let rf = img.pe.runtime_functions();
        assert_eq!(rf.len(), 2, "the fixture has two exception entries");
        assert!(
            img.pe
                .unwind_info(rf[1].unwind)
                .and_then(|u| u.chained)
                .is_some(),
            "the second entry is chained"
        );
        let roots: Vec<u64> = module(&img).roots.iter().map(|r| r.addr).collect();
        assert!(
            roots.contains(&0x1_4000_1000),
            "the function is a root: {roots:x?}"
        );
        assert!(
            !roots.contains(&0x1_4000_1010),
            "the fragment is not: {roots:x?}"
        );
        assert_eq!(
            chained_fragments(&img),
            [(0x1_4000_1010, 0x1_4000_1011, 0x1_4000_1000)]
        );
    }

    fn relift_objfile_tiny() -> Vec<u8> {
        let mut f = vec![0u8; 0x400];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        f[0x84..0x86].copy_from_slice(&pe::MACHINE_AMD64.to_le_bytes());
        f[0x94..0x96].copy_from_slice(&240u16.to_le_bytes());
        let o = 0x98;
        f[o..o + 2].copy_from_slice(&0x20Bu16.to_le_bytes());
        f[o + 24..o + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        f[o + 56..o + 60].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 60..o + 64].copy_from_slice(&0x200u32.to_le_bytes());
        f
    }
}
