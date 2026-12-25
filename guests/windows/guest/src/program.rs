//! A PE module as analysis sees it: its image at its preferred base, the
//! function entries the file names (entry point, exports, the exception
//! table, TLS callbacks, language handlers, relocated code pointers) and
//! the landing pads of its exception handlers.

use std::collections::BTreeSet;

use relift_guest::{Module, Pad, Root, RootKind, Section, SectionKind};
use relift_objfile::pe::{self, Pe};

/// The address a base relocation of type `ty` at offset `o` of `bytes`
/// holds, with its size in bytes: 8 for `IMAGE_REL_BASED_DIR64`, 4 for
/// `IMAGE_REL_BASED_HIGHLOW` (a 32-bit image's).
fn reloc_value(bytes: &[u8], o: usize, ty: u8) -> Option<(u64, usize)> {
    let n = match ty {
        pe::REL_DIR64 => 8,
        pe::REL_HIGHLOW => 4,
        _ => return None,
    };
    let mut w = [0u8; 8];
    w[..n].copy_from_slice(bytes.get(o..o.checked_add(n)?)?);
    Some((u64::from_le_bytes(w), n))
}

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

/// The instruction set of an image's code.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Isa {
    /// x86-64 (`IMAGE_FILE_MACHINE_AMD64`).
    X64,
    /// A64 (`IMAGE_FILE_MACHINE_ARM64`), Windows on Arm.
    Arm64,
    /// IA-32 (`IMAGE_FILE_MACHINE_I386`), a 32-bit program that runs under
    /// WoW64.
    X86,
}

impl Image {
    /// Reads `file` named `name`.
    ///
    /// # Errors
    ///
    /// Not a PE image, or neither x86-64 nor ARM64 code in a PE32+ image
    /// nor i386 code in a PE32 image.
    pub fn parse(name: &str, file: Vec<u8>) -> Result<Image, String> {
        let pe = Pe::parse(&file).map_err(|e| format!("{name}: {e}"))?;
        let fits = match pe.machine {
            pe::MACHINE_AMD64 | pe::MACHINE_ARM64 => !pe.pe32,
            pe::MACHINE_I386 => pe.pe32,
            _ => false,
        };
        if !fits {
            return Err(format!(
                "{name}: machine {:#06x} in a {} image, relift lifts x86-64 (0x8664) and ARM64 (0xaa64) PE32+ images and i386 (0x014c) PE32 images",
                pe.machine,
                if pe.pe32 { "PE32" } else { "PE32+" }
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
        if self.pe.pe32 && u32::try_from(base).is_err() {
            return Err(format!(
                "{}: a 32-bit image cannot move to {base:#x}",
                self.name
            ));
        }
        for (rva, ty) in relocs {
            for s in &mut self.pe.sections {
                let Some(off) = rva.checked_sub(s.rva) else {
                    continue;
                };
                if off >= s.mem_size() {
                    continue;
                }
                let o = off as usize;
                if let Some((v, n)) = reloc_value(&s.raw, o, ty) {
                    s.raw[o..o + n].copy_from_slice(&v.wrapping_add(delta).to_le_bytes()[..n]);
                    break;
                }
            }
        }
        let at = self.pe.image_base_offset();
        let n = self.pe.ptr_size() as usize;
        self.pe.headers[at..at + n].copy_from_slice(&base.to_le_bytes()[..n]);
        self.pe.image_base = base;
        Ok(())
    }

    /// The instruction set of the image's code.
    pub fn isa(&self) -> Isa {
        match self.pe.machine {
            pe::MACHINE_ARM64 => Isa::Arm64,
            pe::MACHINE_I386 => Isa::X86,
            _ => Isa::X64,
        }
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

    /// The x64 exception table: the entries whose `UNWIND_INFO` this
    /// image's handlers, chains and landing pads are read from. An ARM64
    /// image's table has another format and a 32-bit image has none (its
    /// handlers are registered at run time on the FS:\[0\] chain), so
    /// neither gives any here.
    fn x64_functions(&self) -> Vec<pe::RuntimeFunction> {
        match self.isa() {
            Isa::X64 => self.pe.runtime_functions(),
            Isa::Arm64 | Isa::X86 => Vec::new(),
        }
    }

    /// The handlers a 32-bit image's `/SAFESEH` table names, as virtual
    /// addresses: the only functions of the image the system's dispatcher
    /// calls as handlers of FS:\[0\] frames.
    pub fn safe_seh_handlers(&self) -> Vec<u64> {
        self.pe
            .safe_seh_handlers()
            .unwrap_or_default()
            .into_iter()
            .map(|rva| self.base() + u64::from(rva))
            .collect()
    }

    /// The values the image's base relocations patch in `bytes` (the
    /// image as laid out): the addresses its relocated data holds.
    fn relocated_values(&self, bytes: &[u8]) -> Vec<u64> {
        self.pe
            .relocations()
            .into_iter()
            .filter_map(|(rva, ty)| reloc_value(bytes, rva as usize, ty).map(|(v, _)| v))
            .collect()
    }

    /// The language handlers the exception table names: `(UNWIND_INFO RVA,
    /// handler RVA, handler data RVA)` for every entry that has one.
    pub fn handlers(&self) -> Vec<(u32, u32, u32)> {
        let mut seen = BTreeSet::new();
        let mut out = Vec::new();
        for f in self.x64_functions() {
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
    for f in img.x64_functions() {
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

struct EhBytes<'a>(&'a [u8]);

impl<'a> EhBytes<'a> {
    fn at(image: &'a [u8], rva: u32) -> Option<Self> {
        (rva != 0).then_some(Self(image.get(rva as usize..)?))
    }

    fn take<const N: usize>(&mut self) -> Option<[u8; N]> {
        let (value, rest) = self.0.split_first_chunk()?;
        self.0 = rest;
        Some(*value)
    }

    fn byte(&mut self) -> Option<u8> {
        Some(self.take::<1>()?[0])
    }

    fn rva(&mut self) -> Option<u32> {
        Some(u32::from_le_bytes(self.take()?))
    }

    fn compressed(&mut self) -> Option<u32> {
        let tag = self.byte()?;
        let extra = tag.trailing_ones();
        if extra >= 4 {
            return self.rva();
        }
        let mut bits = u32::from(tag);
        for i in 1..=extra {
            bits |= u32::from(self.byte()?) << (i * 8);
        }
        Some(bits >> (extra + 1))
    }
}

fn fh4_funclets(bytes: &[u8], info: u32) -> Option<Vec<u32>> {
    let mut header = EhBytes::at(bytes, info)?;
    let flags = header.byte()?;
    if flags & 0x80 != 0 || flags & 0x18 == 0 {
        return None;
    }
    if flags & 4 != 0 {
        header.compressed()?;
    }
    let mut remaining = 65_536u32;
    let mut count = |src: &mut EhBytes<'_>| {
        let count = src.compressed()?;
        remaining = remaining.checked_sub(count)?;
        Some(count)
    };
    let mut roots = Vec::new();
    if flags & 8 != 0 {
        let mut unwind = EhBytes::at(bytes, header.rva()?)?;
        for _ in 0..count(&mut unwind)? {
            match unwind.compressed()? & 3 {
                0 => (),
                3 => roots.push(unwind.rva()?),
                _ => {
                    roots.push(unwind.rva()?);
                    unwind.compressed()?;
                }
            }
        }
    }
    if flags & 16 != 0 {
        let mut tries = EhBytes::at(bytes, header.rva()?)?;
        for _ in 0..count(&mut tries)? {
            for _ in 0..3 {
                tries.compressed()?;
            }
            let mut catches = EhBytes::at(bytes, tries.rva()?)?;
            for _ in 0..count(&mut catches)? {
                let fields = catches.byte()?;
                let continuations = (fields >> 4) & 3;
                if fields & 0xc0 != 0 || continuations == 3 {
                    return None;
                }
                if fields & 1 != 0 {
                    catches.compressed()?;
                }
                if fields & 2 != 0 {
                    catches.rva()?;
                }
                if fields & 4 != 0 {
                    catches.compressed()?;
                }
                roots.push(catches.rva()?);
                for _ in 0..continuations {
                    if fields & 8 != 0 {
                        catches.rva()?;
                    } else {
                        catches.compressed()?;
                    }
                }
            }
        }
    }
    header.rva()?;
    Some(roots)
}

fn cpp_funclets(img: &Image, bytes: &[u8]) -> BTreeSet<u64> {
    let base = img.pe.image_base;
    let mut seen = BTreeSet::new();
    let mut out = BTreeSet::new();
    let word = |bytes: &[u8], offset: usize| -> Option<u32> {
        let raw = bytes.get(offset..offset.checked_add(4)?)?;
        Some(u32::from_le_bytes(raw.try_into().ok()?))
    };
    let table = |rva: u32, count: u32, stride: usize| {
        let offset = rva as usize;
        (rva != 0 && count <= 4096)
            .then(|| bytes.get(offset..offset.checked_add(count as usize * stride)?))
            .flatten()
    };
    let mut add = |rva: u32| {
        if rva != 0
            && let Some(addr) = base.checked_add(u64::from(rva))
            && img.is_code(addr)
        {
            out.insert(addr);
        }
    };
    for (_, _, data) in img.handlers() {
        let Some(info) = word(bytes, data as usize).filter(|rva| *rva >= 4096 && seen.insert(*rva))
        else {
            continue;
        };
        if !matches!(
            word(bytes, info as usize).map(|v| v & 0x1fff_ffff),
            Some(0x1993_0520..=0x1993_0522)
        ) {
            if let Some(roots) = fh4_funclets(bytes, info)
                && roots.iter().all(|&rva| {
                    rva != 0
                        && base
                            .checked_add(u64::from(rva))
                            .is_some_and(|addr| img.is_code(addr))
                })
            {
                roots.into_iter().for_each(&mut add);
            }
            continue;
        }
        let Some(header) = table(info, 1, 40) else {
            continue;
        };
        if let Some(entries) = table(
            word(header, 8).unwrap_or(0),
            word(header, 4).unwrap_or(0),
            8,
        ) {
            for entry in entries.as_chunks::<8>().0 {
                add(word(entry, 4).unwrap_or(0));
            }
        }
        if let Some(tries) = table(
            word(header, 16).unwrap_or(0),
            word(header, 12).unwrap_or(0),
            20,
        ) {
            for entry in tries.as_chunks::<20>().0 {
                if let Some(catches) = table(
                    word(entry, 16).unwrap_or(0),
                    word(entry, 12).unwrap_or(0),
                    20,
                ) {
                    for catch in catches.as_chunks::<20>().0 {
                        add(word(catch, 12).unwrap_or(0));
                    }
                }
            }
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
    out.extend(cpp_funclets(img, &bytes));
    out.extend(img.safe_seh_handlers());
    out.extend(img.relocated_values(&bytes));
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
    img.x64_functions()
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
    for f in &pe.runtime_functions() {
        if img.isa() == Isa::Arm64 {
            add(base + u64::from(f.begin), RootKind::Unwind, None);
            continue;
        }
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
    for (_, addr) in scope_handlers(img) {
        add(addr, RootKind::Pointer, None);
    }
    for addr in cpp_funclets(img, &bytes) {
        add(addr, RootKind::Pointer, None);
    }
    for addr in img.safe_seh_handlers() {
        add(addr, RootKind::Pointer, None);
    }
    for v in img.relocated_values(&bytes) {
        add(v, RootKind::Pointer, None);
    }
    roots.sort_by_key(|r| (r.addr, r.kind));
    roots.dedup_by_key(|r| r.addr);
    let mut pads = Vec::new();
    for f in &img.x64_functions() {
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
        entry_regs: Default::default(),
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

    /// An ARM64 PE (base 0x1_4000_0000) whose one code section at RVA
    /// 0x1000 holds `code` and whose entry point is its first word.
    pub(crate) fn arm64_pe(code: &[u32]) -> Vec<u8> {
        let mut f = vec![0u8; 0x400];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        f[fh..fh + 2].copy_from_slice(&pe::MACHINE_ARM64.to_le_bytes());
        f[fh + 2..fh + 4].copy_from_slice(&1u16.to_le_bytes());
        f[fh + 16..fh + 18].copy_from_slice(&240u16.to_le_bytes());
        f[fh + 18..fh + 20].copy_from_slice(&0x22u16.to_le_bytes());
        let o = fh + 20;
        f[o..o + 2].copy_from_slice(&0x20Bu16.to_le_bytes());
        f[o + 16..o + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 24..o + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        f[o + 32..o + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 36..o + 40].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 56..o + 60].copy_from_slice(&0x2000u32.to_le_bytes());
        f[o + 60..o + 64].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 108..o + 112].copy_from_slice(&16u32.to_le_bytes());
        let s = o + 240;
        f[s..s + 5].copy_from_slice(b".text");
        f[s + 8..s + 12].copy_from_slice(&0x200u32.to_le_bytes());
        f[s + 12..s + 16].copy_from_slice(&0x1000u32.to_le_bytes());
        f[s + 16..s + 20].copy_from_slice(&0x200u32.to_le_bytes());
        f[s + 20..s + 24].copy_from_slice(&0x200u32.to_le_bytes());
        f[s + 36..s + 40].copy_from_slice(&0x6000_0020u32.to_le_bytes());
        for (i, w) in code.iter().enumerate() {
            f[0x200 + 4 * i..0x204 + 4 * i].copy_from_slice(&w.to_le_bytes());
        }
        f
    }

    #[test]
    fn an_arm64_image_is_read_as_arm64_and_its_entry_is_a_root() {
        let img = Image::parse("a.exe", arm64_pe(&[0xD280_0020, 0xD65F_03C0])).expect("parses");
        assert_eq!(img.isa(), Isa::Arm64);
        let m = module(&img);
        assert_eq!(m.roots.first().map(|r| r.addr), Some(0x1_4000_1000));
        assert!(img.handlers().is_empty());
        assert!(chained_fragments(&img).is_empty());
    }

    /// An i386 PE32 (base 0x40_0000) whose code section at RVA 0x1000
    /// holds `code` with the entry point at its start, a data section at
    /// RVA 0x2000 whose first word is the address of the code at
    /// `0x1000 + pointer` (a `HIGHLOW` relocation), and a `/SAFESEH` table
    /// naming the code at `0x1000 + handler`.
    pub(crate) fn i386_pe(code: &[u8], pointer: u32, handler: u32) -> Vec<u8> {
        let mut f = vec![0u8; 0x600];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        f[fh..fh + 2].copy_from_slice(&pe::MACHINE_I386.to_le_bytes());
        f[fh + 2..fh + 4].copy_from_slice(&2u16.to_le_bytes());
        f[fh + 16..fh + 18].copy_from_slice(&224u16.to_le_bytes());
        f[fh + 18..fh + 20].copy_from_slice(&0x0102u16.to_le_bytes());
        let o = fh + 20;
        let put =
            |f: &mut Vec<u8>, at: usize, v: u32| f[at..at + 4].copy_from_slice(&v.to_le_bytes());
        f[o..o + 2].copy_from_slice(&0x10Bu16.to_le_bytes());
        put(&mut f, o + 16, 0x1000);
        put(&mut f, o + 28, 0x40_0000);
        put(&mut f, o + 32, 0x1000);
        put(&mut f, o + 36, 0x200);
        put(&mut f, o + 56, 0x3000);
        put(&mut f, o + 60, 0x200);
        put(&mut f, o + 92, 16);
        put(&mut f, o + 96 + 8 * pe::dir::BASERELOC, 0x2100);
        put(&mut f, o + 100 + 8 * pe::dir::BASERELOC, 12);
        put(&mut f, o + 96 + 8 * pe::dir::LOAD_CONFIG, 0x2140);
        put(&mut f, o + 100 + 8 * pe::dir::LOAD_CONFIG, 0x48);
        let st = o + 224;
        for (i, (name, rva, off, ch)) in [
            (&b".text"[..], 0x1000u32, 0x200u32, 0x6000_0020u32),
            (&b".data"[..], 0x2000, 0x400, 0xC000_0040),
        ]
        .into_iter()
        .enumerate()
        {
            let s = st + 40 * i;
            f[s..s + name.len()].copy_from_slice(name);
            put(&mut f, s + 8, 0x200);
            put(&mut f, s + 12, rva);
            put(&mut f, s + 16, 0x200);
            put(&mut f, s + 20, off);
            put(&mut f, s + 36, ch);
        }
        f[0x200..0x200 + code.len()].copy_from_slice(code);
        let data = |rva: u32| 0x400 + (rva - 0x2000) as usize;
        put(&mut f, data(0x2000), 0x40_1000 + pointer);
        put(&mut f, data(0x2100), 0x2000);
        put(&mut f, data(0x2104), 12);
        put(&mut f, data(0x2108), 0x3000);
        put(&mut f, data(0x2140), 0x48);
        put(&mut f, data(0x2180), 0x40_2190);
        put(&mut f, data(0x2184), 1);
        put(&mut f, data(0x2190), 0x1000 + handler);
        f
    }

    /// `mov eax, 1; ret`, then `xor eax, eax; ret` and `ret`.
    pub(crate) const I386_CODE: [u8; 10] = [0xB8, 1, 0, 0, 0, 0xC3, 0x31, 0xC0, 0xC3, 0xC3];

    #[test]
    fn an_i386_image_is_read_as_x86_with_its_pointers_and_safeseh_handlers_as_roots() {
        let img = Image::parse("a.exe", i386_pe(&I386_CODE, 6, 9)).expect("parses");
        assert_eq!(img.isa(), Isa::X86);
        assert_eq!(img.base(), 0x40_0000);
        assert_eq!(img.safe_seh_handlers(), [0x40_1009]);
        let roots: Vec<u64> = module(&img).roots.iter().map(|r| r.addr).collect();
        assert_eq!(roots, [0x40_1000, 0x40_1006, 0x40_1009]);
        assert_eq!(
            escapes(&img).into_iter().collect::<Vec<_>>(),
            [0x40_1000, 0x40_1006, 0x40_1009]
        );
        assert!(img.handlers().is_empty());
        assert!(chained_fragments(&img).is_empty());
    }

    #[test]
    fn rebasing_an_i386_image_moves_its_highlow_relocations_and_base() {
        let mut img = Image::parse("a.dll", i386_pe(&I386_CODE, 6, 9)).expect("parses");
        img.rebase(0x1000_0000).expect("moves");
        let data = img.pe.sections[1].raw[..4].try_into().expect("word");
        assert_eq!(u32::from_le_bytes(data), 0x1000_1006);
        let at = img.pe.image_base_offset();
        assert_eq!(img.pe.headers[at..at + 4], 0x1000_0000u32.to_le_bytes());
        assert_eq!(img.pe.headers[at + 4..at + 8], [0x00, 0x10, 0, 0]);
        assert_eq!(module(&img).roots[1].addr, 0x1000_1006);
        assert!(img.rebase(0x1_0000_0000).is_err());
    }

    #[test]
    fn an_x64_machine_in_a_pe32_image_is_refused() {
        let mut f = i386_pe(&I386_CODE, 0, 0);
        f[0x84..0x86].copy_from_slice(&pe::MACHINE_AMD64.to_le_bytes());
        let e = Image::parse("t.exe", f).expect_err("x64 code needs PE32+");
        assert!(e.contains("0x8664 in a PE32 image"), "{e}");
    }

    #[test]
    fn a_machine_other_than_x64_and_arm64_is_refused() {
        let mut f = arm64_pe(&[0xD65F_03C0]);
        f[0x84..0x86].copy_from_slice(&0x01C4u16.to_le_bytes());
        let e = Image::parse("t.exe", f).expect_err("ARMNT is refused");
        assert!(e.contains("0x01c4"), "{e}");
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

    #[test]
    fn seh_filter_without_pdata_is_a_module_root() {
        let mut data = chained_pe_with(false);
        let put = |data: &mut [u8], rva: usize, word: u32| {
            let offset = rva - 0xe00;
            data[offset..offset + 4].copy_from_slice(&word.to_le_bytes());
        };
        data[0x320] = 0x01 | (1 << 3);
        data[0x260] = 0xc3;
        for (rva, word) in [
            (0x1208, 0x1120),
            (0x1124, 0x1040),
            (0x1128, 1),
            (0x112c, 0x1000),
            (0x1130, 0x1010),
            (0x1134, 0x1060),
            (0x1138, 0x100f),
        ] {
            put(&mut data, rva, word);
        }
        let img = Image::parse("leaf.dll", data).expect("valid PE");
        let addr = img.pe.image_base + 0x1060;
        assert!(escapes(&img).contains(&addr));
        assert!(module(&img).roots.iter().any(|root| root.addr == addr));
    }

    #[test]
    fn fh3_catch_and_cleanup_without_pdata_are_roots() {
        let mut data = chained_pe_with(false);
        data[0x320] = 0x01 | (3 << 3);
        data[0x260] = 0xc3;
        data[0x270] = 0xc3;
        let put = |data: &mut [u8], rva: usize, word: u32| {
            let offset = rva - 0xe00;
            data[offset..offset + 4].copy_from_slice(&word.to_le_bytes());
        };
        for (rva, word) in [
            (0x1208, 0x1120),
            (0x1124, 0x1040),
            (0x1128, 0x1240),
            (0x1240, 0x1993_0522),
            (0x1244, 1),
            (0x1248, 0x1280),
            (0x124c, 1),
            (0x1250, 0x1290),
            (0x1280, u32::MAX),
            (0x1284, 0x1070),
            (0x129c, 1),
            (0x12a0, 0x12b0),
            (0x12bc, 0x1060),
        ] {
            put(&mut data, rva, word);
        }
        let img = Image::parse("catch.dll", data.clone()).expect("valid PE");
        for rva in [0x1060, 0x1070] {
            let addr = img.pe.image_base + rva;
            assert!(escapes(&img).contains(&addr));
            assert!(module(&img).roots.iter().any(|root| root.addr == addr));
        }
        put(&mut data, 0x129c, u32::MAX);
        let invalid = Image::parse("invalid.dll", data).expect("valid PE");
        assert!(!escapes(&invalid).contains(&(invalid.pe.image_base + 0x1060)));
    }

    #[test]
    fn fh4_catches_and_cleanups_are_roots_but_continuations_are_not() {
        let mut data = chained_pe_with(false);
        data[0x320] = 0x01 | (3 << 3);
        for offset in [0x260, 0x270, 0x280] {
            data[offset] = 0xc3;
        }
        for (offset, bytes) in [
            (0x408, &[0x20, 0x11, 0, 0][..]),
            (0x324, &[0x40, 0x10, 0, 0]),
            (0x328, &[0x40, 0x12, 0, 0]),
            (0x440, &[0x18, 0x80, 0x12, 0, 0, 0x90, 0x12, 0, 0]),
            (0x480, &[2, 6, 0x70, 0x10, 0, 0]),
            (0x490, &[2, 0, 0, 0, 0xb0, 0x12, 0, 0]),
            (0x4b0, &[2, 0x18, 0x60, 0x10, 0, 0, 0x80, 0x10, 0, 0]),
        ] {
            data[offset..offset + bytes.len()].copy_from_slice(bytes);
        }
        let img = Image::parse("compressed.dll", data.clone()).expect("valid PE");
        let roots = module(&img).roots;
        for (rva, expected) in [(0x1060, true), (0x1070, true), (0x1080, false)] {
            let addr = img.pe.image_base + rva;
            assert_eq!(escapes(&img).contains(&addr), expected, "{rva:#x}");
            assert_eq!(roots.iter().any(|root| root.addr == addr), expected);
        }
        data[0x4b1] = 0xc0;
        let invalid = Image::parse("invalid.dll", data).expect("valid PE");
        assert!(!escapes(&invalid).contains(&(invalid.pe.image_base + 0x1070)));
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
