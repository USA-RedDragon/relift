//! PE32+ images (Windows executables and DLLs) as their loader sees them:
//! headers, sections at their relative virtual addresses, and the data
//! directories a lifter or an image writer needs (imports, delay imports,
//! exports, base relocations, TLS, the exception table, resources).
//!
//! Only 64-bit images are read. Addresses are relative to the image base
//! (RVAs) unless a field says it is a virtual address.

use crate::{Error, err};

/// `IMAGE_FILE_MACHINE_AMD64`.
pub const MACHINE_AMD64: u16 = 0x8664;
/// `IMAGE_FILE_MACHINE_ARM64`.
pub const MACHINE_ARM64: u16 = 0xAA64;
/// `IMAGE_FILE_DLL` in the file header's characteristics.
pub const FILE_DLL: u16 = 0x2000;
/// `IMAGE_SCN_CNT_CODE`.
pub const SCN_CODE: u32 = 0x20;
/// `IMAGE_SCN_CNT_UNINITIALIZED_DATA`.
pub const SCN_BSS: u32 = 0x80;
/// `IMAGE_SCN_MEM_EXECUTE`.
pub const SCN_EXEC: u32 = 0x2000_0000;
/// `IMAGE_SCN_MEM_READ`.
pub const SCN_READ: u32 = 0x4000_0000;
/// `IMAGE_SCN_MEM_WRITE`.
pub const SCN_WRITE: u32 = 0x8000_0000;

/// The data directory indexes.
pub mod dir {
    /// Exports.
    pub const EXPORT: usize = 0;
    /// Imports.
    pub const IMPORT: usize = 1;
    /// Resources.
    pub const RESOURCE: usize = 2;
    /// The exception table (`.pdata`).
    pub const EXCEPTION: usize = 3;
    /// The certificate table (a file offset, not an RVA).
    pub const SECURITY: usize = 4;
    /// Base relocations.
    pub const BASERELOC: usize = 5;
    /// The debug directory.
    pub const DEBUG: usize = 6;
    /// Thread-local storage.
    pub const TLS: usize = 9;
    /// The load configuration.
    pub const LOAD_CONFIG: usize = 10;
    /// Bound imports.
    pub const BOUND_IMPORT: usize = 11;
    /// The import address table.
    pub const IAT: usize = 12;
    /// Delay-load imports.
    pub const DELAY_IMPORT: usize = 13;
    /// The CLR header of a managed image.
    pub const CLR: usize = 14;
}

/// One section header and its bytes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Section {
    /// The name (up to eight bytes).
    pub name: String,
    /// The RVA.
    pub rva: u32,
    /// The size in memory.
    pub vsize: u32,
    /// The bytes in the file (may be shorter or longer than `vsize`).
    pub raw: Vec<u8>,
    /// `IMAGE_SCN_*` flags.
    pub characteristics: u32,
}

impl Section {
    /// Whether the section is executable.
    pub fn exec(&self) -> bool {
        self.characteristics & SCN_EXEC != 0
    }

    /// Whether the section is writable.
    pub fn write(&self) -> bool {
        self.characteristics & SCN_WRITE != 0
    }

    /// The size the section takes in memory: `vsize`, or the raw size when
    /// a linker left `vsize` zero.
    pub fn mem_size(&self) -> u32 {
        if self.vsize == 0 {
            u32::try_from(self.raw.len()).unwrap_or(u32::MAX)
        } else {
            self.vsize
        }
    }
}

/// What an import names.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ImportName {
    /// By name, with the hint.
    Name(u16, String),
    /// By ordinal.
    Ordinal(u16),
}

/// One imported function or variable.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ImportEntry {
    /// The RVA of its slot in the import address table.
    pub iat: u32,
    /// What it names.
    pub name: ImportName,
}

/// The imports from one DLL.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Import {
    /// The DLL name as the image spells it.
    pub dll: String,
    /// The entries in table order.
    pub entries: Vec<ImportEntry>,
}

/// One export.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Export {
    /// The ordinal (biased).
    pub ordinal: u32,
    /// The name, when the export has one.
    pub name: Option<String>,
    /// The RVA, or 0 for a forwarder.
    pub rva: u32,
    /// The forwarder string (`DLL.name`), for a forwarded export.
    pub forward: Option<String>,
}

/// The TLS directory.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Tls {
    /// The template's first byte (VA).
    pub start: u64,
    /// The template's end (VA).
    pub end: u64,
    /// The VA of the module's `_tls_index` variable.
    pub index: u64,
    /// The VA of the zero-terminated callback array.
    pub callbacks_va: u64,
    /// The callbacks (VAs) the array holds.
    pub callbacks: Vec<u64>,
    /// Zero bytes after the template.
    pub zero_fill: u32,
    /// The characteristics word (alignment).
    pub characteristics: u32,
}

/// One entry of the exception table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RuntimeFunction {
    /// The function's first byte (RVA).
    pub begin: u32,
    /// Its end (RVA).
    pub end: u32,
    /// Its `UNWIND_INFO` (RVA); bit 0 set for chained entries in some images.
    pub unwind: u32,
}

/// What an `UNWIND_INFO` names besides the unwind codes.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UnwindInfo {
    /// `UNW_FLAG_EHANDLER` or `UNW_FLAG_UHANDLER`: a language handler.
    pub handler: Option<u32>,
    /// The RVA of the handler data that follows the handler RVA.
    pub handler_data: Option<u32>,
    /// The parent entry of a chained `UNWIND_INFO`.
    pub chained: Option<RuntimeFunction>,
}

/// A PE32+ image.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Pe {
    /// `IMAGE_FILE_MACHINE_*`.
    pub machine: u16,
    /// The file header's characteristics.
    pub characteristics: u16,
    /// The preferred base.
    pub image_base: u64,
    /// The size of the image in memory.
    pub size_of_image: u32,
    /// The size of the headers.
    pub size_of_headers: u32,
    /// Section alignment.
    pub section_alignment: u32,
    /// File alignment.
    pub file_alignment: u32,
    /// The entry point (RVA, 0 for none).
    pub entry: u32,
    /// The subsystem.
    pub subsystem: u16,
    /// `IMAGE_DLLCHARACTERISTICS_*`.
    pub dll_characteristics: u16,
    /// Stack and heap reserve and commit sizes.
    pub stack_heap: [u64; 4],
    /// The data directories as (RVA, size).
    pub dirs: Vec<(u32, u32)>,
    /// The bytes of the headers.
    pub headers: Vec<u8>,
    /// The sections.
    pub sections: Vec<Section>,
    /// Offset of the optional header in `headers`.
    pub opt_offset: usize,
}

fn u16_at(b: &[u8], o: usize) -> Option<u16> {
    Some(u16::from_le_bytes(b.get(o..o + 2)?.try_into().ok()?))
}

fn u32_at(b: &[u8], o: usize) -> Option<u32> {
    Some(u32::from_le_bytes(b.get(o..o + 4)?.try_into().ok()?))
}

fn u64_at(b: &[u8], o: usize) -> Option<u64> {
    Some(u64::from_le_bytes(b.get(o..o + 8)?.try_into().ok()?))
}

/// Whether `bytes` start like a PE image (an MZ header pointing at `PE\0\0`).
pub fn is_pe(bytes: &[u8]) -> bool {
    bytes.starts_with(b"MZ")
        && u32_at(bytes, 0x3C)
            .and_then(|o| bytes.get(o as usize..o as usize + 4))
            .is_some_and(|s| s == b"PE\0\0")
}

impl Pe {
    /// Reads a PE32+ image.
    ///
    /// # Errors
    ///
    /// Not a PE file, not PE32+, or a header points outside the file.
    pub fn parse(b: &[u8]) -> Result<Pe, Error> {
        let bad = || Error("truncated PE header".into());
        if !is_pe(b) {
            return err("not a PE image");
        }
        let pe = u32_at(b, 0x3C).ok_or_else(bad)? as usize;
        let fh = pe + 4;
        let machine = u16_at(b, fh).ok_or_else(bad)?;
        let nsec = usize::from(u16_at(b, fh + 2).ok_or_else(bad)?);
        let opt_size = usize::from(u16_at(b, fh + 16).ok_or_else(bad)?);
        let characteristics = u16_at(b, fh + 18).ok_or_else(bad)?;
        let opt = fh + 20;
        let st = opt.checked_add(opt_size).ok_or_else(bad)?;
        let header = b.get(opt..st).ok_or_else(bad)?;
        if u16_at(header, 0) != Some(0x20B) {
            return err("not a PE32+ (64-bit) image");
        }
        let entry = u32_at(header, 16).ok_or_else(bad)?;
        let image_base = u64_at(header, 24).ok_or_else(bad)?;
        let section_alignment = u32_at(header, 32).ok_or_else(bad)?;
        let file_alignment = u32_at(header, 36).ok_or_else(bad)?;
        let size_of_image = u32_at(header, 56).ok_or_else(bad)?;
        let size_of_headers = u32_at(header, 60).ok_or_else(bad)?;
        let subsystem = u16_at(header, 68).ok_or_else(bad)?;
        let dll_characteristics = u16_at(header, 70).ok_or_else(bad)?;
        let mut stack_heap = [0u64; 4];
        for (i, v) in stack_heap.iter_mut().enumerate() {
            *v = u64_at(header, 72 + 8 * i).ok_or_else(bad)?;
        }
        let ndirs = u32_at(header, 108).ok_or_else(bad)? as usize;
        if ndirs > (header.len() - 112) / 8 {
            return Err(bad());
        }
        let mut dirs = Vec::with_capacity(16);
        for i in 0..16 {
            if i < ndirs {
                let o = 112 + 8 * i;
                dirs.push((
                    u32_at(header, o).ok_or_else(bad)?,
                    u32_at(header, o + 4).ok_or_else(bad)?,
                ));
            } else {
                dirs.push((0, 0));
            }
        }
        let table_end = st.checked_add(40 * nsec).ok_or_else(bad)?;
        let table = b.get(st..table_end).ok_or_else(bad)?;
        let mut sections = Vec::with_capacity(nsec);
        for s in table.as_chunks::<40>().0 {
            let name_b = &s[..8];
            let end = name_b.iter().position(|&c| c == 0).unwrap_or(8);
            let name = String::from_utf8_lossy(&name_b[..end]).into_owned();
            let vsize = u32_at(s, 8).ok_or_else(bad)?;
            let rva = u32_at(s, 12).ok_or_else(bad)?;
            let raw_size = u32_at(s, 16).ok_or_else(bad)? as usize;
            let raw_off = u32_at(s, 20).ok_or_else(bad)? as usize;
            let chars = u32_at(s, 36).ok_or_else(bad)?;
            let raw = if raw_size == 0 || chars & SCN_BSS != 0 && raw_off == 0 {
                Vec::new()
            } else {
                raw_off
                    .checked_add(raw_size)
                    .and_then(|end| b.get(raw_off..end))
                    .ok_or_else(|| Error(format!("section {name} lies outside the file")))?
                    .to_vec()
            };
            sections.push(Section {
                name,
                rva,
                vsize,
                raw,
                characteristics: chars,
            });
        }
        let hsize = (size_of_headers as usize).min(b.len());
        Ok(Pe {
            machine,
            characteristics,
            image_base,
            size_of_image,
            size_of_headers,
            section_alignment,
            file_alignment,
            entry,
            subsystem,
            dll_characteristics,
            stack_heap,
            dirs,
            headers: b[..hsize].to_vec(),
            sections,
            opt_offset: opt,
        })
    }

    /// Whether the image is a DLL.
    pub fn is_dll(&self) -> bool {
        self.characteristics & FILE_DLL != 0
    }

    /// The image as the loader lays it out: headers and sections at their
    /// RVAs, `size_of_image` bytes, zero elsewhere.
    pub fn image(&self) -> Vec<u8> {
        let mut m = vec![0u8; self.size_of_image as usize];
        let h = self.headers.len().min(m.len());
        m[..h].copy_from_slice(&self.headers[..h]);
        for s in &self.sections {
            let n = s.raw.len().min(s.mem_size() as usize);
            let at = s.rva as usize;
            if at < m.len() {
                let n = n.min(m.len() - at);
                m[at..at + n].copy_from_slice(&s.raw[..n]);
            }
        }
        m
    }

    /// The bytes at `rva` to the end of its section (or of the headers).
    pub fn at(&self, rva: u32) -> Option<&[u8]> {
        if (rva as usize) < self.headers.len() && rva < self.size_of_headers {
            return self.headers.get(rva as usize..);
        }
        self.sections.iter().find_map(|s| {
            let off = rva.checked_sub(s.rva)?;
            (off < s.mem_size()).then(|| s.raw.get(off as usize..).unwrap_or(&[]))
        })
    }

    fn u32_rva(&self, rva: u32) -> Option<u32> {
        u32_at(self.at(rva)?, 0)
    }

    fn u64_rva(&self, rva: u32) -> Option<u64> {
        u64_at(self.at(rva)?, 0)
    }

    fn str_rva(&self, rva: u32) -> Option<String> {
        let b = self.at(rva)?;
        let n = b.iter().position(|&c| c == 0)?;
        Some(String::from_utf8_lossy(&b[..n]).into_owned())
    }

    /// The RVA of virtual address `va` (zero when it lies below the base).
    pub fn rva_of(&self, va: u64) -> u32 {
        u32::try_from(va.wrapping_sub(self.image_base)).unwrap_or(0)
    }

    fn thunk_list(&self, lookup: u32, iat: u32) -> Vec<ImportEntry> {
        let mut out = Vec::new();
        let first = if lookup != 0 { lookup } else { iat };
        for i in 0u32.. {
            let Some(v) = self.u64_rva(first + 8 * i) else {
                break;
            };
            if v == 0 {
                break;
            }
            let name = if v >> 63 != 0 {
                ImportName::Ordinal((v & 0xFFFF) as u16)
            } else {
                let r = (v & 0x7FFF_FFFF) as u32;
                let hint = self.at(r).and_then(|b| u16_at(b, 0)).unwrap_or(0);
                ImportName::Name(hint, self.str_rva(r + 2).unwrap_or_default())
            };
            out.push(ImportEntry {
                iat: iat + 8 * i,
                name,
            });
        }
        out
    }

    /// The import directory.
    pub fn imports(&self) -> Vec<Import> {
        let (rva, _) = self.dirs[dir::IMPORT];
        let mut out = Vec::new();
        if rva == 0 {
            return out;
        }
        for i in 0u32.. {
            let d = rva + 20 * i;
            let (Some(lookup), Some(name), Some(iat)) =
                (self.u32_rva(d), self.u32_rva(d + 12), self.u32_rva(d + 16))
            else {
                break;
            };
            if name == 0 && iat == 0 {
                break;
            }
            out.push(Import {
                dll: self.str_rva(name).unwrap_or_default(),
                entries: self.thunk_list(lookup, iat),
            });
        }
        out
    }

    /// The delay-load import directory (RVA-based descriptors).
    pub fn delay_imports(&self) -> Vec<Import> {
        let (rva, _) = self.dirs[dir::DELAY_IMPORT];
        let mut out = Vec::new();
        if rva == 0 {
            return out;
        }
        for i in 0u32.. {
            let d = rva + 32 * i;
            let (Some(name), Some(iat), Some(int)) = (
                self.u32_rva(d + 4),
                self.u32_rva(d + 12),
                self.u32_rva(d + 16),
            ) else {
                break;
            };
            if name == 0 {
                break;
            }
            out.push(Import {
                dll: self.str_rva(name).unwrap_or_default(),
                entries: self.thunk_list(int, iat),
            });
        }
        out
    }

    /// The export directory: its DLL name and exports.
    pub fn exports(&self) -> (Option<String>, Vec<Export>) {
        let (rva, size) = self.dirs[dir::EXPORT];
        if rva == 0 {
            return (None, Vec::new());
        }
        let g = |o| self.u32_rva(rva + o).unwrap_or(0);
        let name = self.str_rva(g(12));
        let base = g(16);
        let (nfun, nnames) = (g(20), g(24));
        let (funs, names, ords) = (g(28), g(32), g(36));
        let mut by_index: Vec<Option<String>> = vec![None; nfun as usize];
        for i in 0..nnames {
            let ord = self
                .at(ords + 2 * i)
                .and_then(|b| u16_at(b, 0))
                .unwrap_or(u16::MAX);
            if let Some(slot) = by_index.get_mut(usize::from(ord)) {
                *slot = self.u32_rva(names + 4 * i).and_then(|r| self.str_rva(r));
            }
        }
        let mut out = Vec::new();
        for (i, n) in by_index.into_iter().enumerate() {
            let f = self.u32_rva(funs + 4 * i as u32).unwrap_or(0);
            if f == 0 {
                continue;
            }
            let fwd = f >= rva && f < rva + size;
            out.push(Export {
                ordinal: base + i as u32,
                name: n,
                rva: if fwd { 0 } else { f },
                forward: if fwd { self.str_rva(f) } else { None },
            });
        }
        (name, out)
    }

    /// The base relocations as (RVA, type).
    pub fn relocations(&self) -> Vec<(u32, u8)> {
        let (rva, size) = self.dirs[dir::BASERELOC];
        let mut out = Vec::new();
        let mut at = 0u32;
        while at + 8 <= size {
            let (Some(page), Some(len)) = (self.u32_rva(rva + at), self.u32_rva(rva + at + 4))
            else {
                break;
            };
            if len < 8 {
                break;
            }
            for k in 0..(len - 8) / 2 {
                let e = self
                    .at(rva + at + 8 + 2 * k)
                    .and_then(|b| u16_at(b, 0))
                    .unwrap_or(0);
                let ty = (e >> 12) as u8;
                if ty != 0 {
                    out.push((page + u32::from(e & 0xFFF), ty));
                }
            }
            at += len;
        }
        out
    }

    /// The TLS directory.
    pub fn tls(&self) -> Option<Tls> {
        let (rva, _) = self.dirs[dir::TLS];
        if rva == 0 {
            return None;
        }
        let q = |o| self.u64_rva(rva + o).unwrap_or(0);
        let callbacks_va = q(24);
        let mut callbacks = Vec::new();
        if callbacks_va != 0 {
            let r = self.rva_of(callbacks_va);
            for i in 0u32..256 {
                match self.u64_rva(r + 8 * i) {
                    Some(0) | None => break,
                    Some(v) => callbacks.push(v),
                }
            }
        }
        Some(Tls {
            start: q(0),
            end: q(8),
            index: q(16),
            callbacks_va,
            callbacks,
            zero_fill: self.u32_rva(rva + 32).unwrap_or(0),
            characteristics: self.u32_rva(rva + 36).unwrap_or(0),
        })
    }

    /// The exception table.
    pub fn runtime_functions(&self) -> Vec<RuntimeFunction> {
        let (rva, size) = self.dirs[dir::EXCEPTION];
        (0..size / 12)
            .filter_map(|i| {
                let o = rva + 12 * i;
                Some(RuntimeFunction {
                    begin: self.u32_rva(o)?,
                    end: self.u32_rva(o + 4)?,
                    unwind: self.u32_rva(o + 8)?,
                })
            })
            .filter(|f| f.begin != 0 && f.end > f.begin)
            .collect()
    }

    /// The handler and chain of the `UNWIND_INFO` at `rva`.
    pub fn unwind_info(&self, rva: u32) -> Option<UnwindInfo> {
        let b = self.at(rva & !1)?;
        let flags = b.first()? >> 3;
        let count = u32::from(*b.get(2)?);
        let tail = (rva & !1) + 4 + 2 * (count + (count & 1));
        let mut info = UnwindInfo {
            handler: None,
            handler_data: None,
            chained: None,
        };
        if flags & 4 != 0 {
            info.chained = Some(RuntimeFunction {
                begin: self.u32_rva(tail)?,
                end: self.u32_rva(tail + 4)?,
                unwind: self.u32_rva(tail + 8)?,
            });
        } else if flags & 3 != 0 {
            info.handler = Some(self.u32_rva(tail)?);
            info.handler_data = Some(tail + 4);
        }
        Some(info)
    }

    /// The CLR header's directory, when the image is managed.
    pub fn is_managed(&self) -> bool {
        self.dirs[dir::CLR].0 != 0
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A minimal PE32+ image: one code section with `ret`, one import of
    /// `k.dll!F`, an export `E`, a TLS directory with one callback, one
    /// exception entry and one base relocation.
    pub(crate) fn tiny() -> Vec<u8> {
        let mut f = vec![0u8; 0xC00];
        f[0] = b'M';
        f[1] = b'Z';
        f[0x3C] = 0x80;
        f[0x80..0x84].copy_from_slice(b"PE\0\0");
        let fh = 0x84;
        f[fh..fh + 2].copy_from_slice(&MACHINE_AMD64.to_le_bytes());
        f[fh + 2..fh + 4].copy_from_slice(&2u16.to_le_bytes());
        f[fh + 16..fh + 18].copy_from_slice(&240u16.to_le_bytes());
        f[fh + 18..fh + 20].copy_from_slice(&0x22u16.to_le_bytes());
        let o = fh + 20;
        f[o..o + 2].copy_from_slice(&0x20Bu16.to_le_bytes());
        f[o + 16..o + 20].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 24..o + 32].copy_from_slice(&0x1_4000_0000u64.to_le_bytes());
        f[o + 32..o + 36].copy_from_slice(&0x1000u32.to_le_bytes());
        f[o + 36..o + 40].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 56..o + 60].copy_from_slice(&0x3000u32.to_le_bytes());
        f[o + 60..o + 64].copy_from_slice(&0x200u32.to_le_bytes());
        f[o + 68..o + 70].copy_from_slice(&3u16.to_le_bytes());
        f[o + 108..o + 112].copy_from_slice(&16u32.to_le_bytes());
        let d = |f: &mut Vec<u8>, i: usize, rva: u32, size: u32| {
            f[o + 112 + 8 * i..o + 116 + 8 * i].copy_from_slice(&rva.to_le_bytes());
            f[o + 116 + 8 * i..o + 120 + 8 * i].copy_from_slice(&size.to_le_bytes());
        };
        d(&mut f, dir::IMPORT, 0x2000, 40);
        d(&mut f, dir::EXPORT, 0x2100, 40);
        d(&mut f, dir::TLS, 0x2200, 40);
        d(&mut f, dir::EXCEPTION, 0x2300, 12);
        d(&mut f, dir::BASERELOC, 0x2400, 12);
        let st = o + 240;
        let sec = |f: &mut Vec<u8>, i: usize, name: &[u8], rva: u32, off: u32, ch: u32| {
            let s = st + 40 * i;
            f[s..s + name.len()].copy_from_slice(name);
            f[s + 8..s + 12].copy_from_slice(&0x1000u32.to_le_bytes());
            f[s + 12..s + 16].copy_from_slice(&rva.to_le_bytes());
            f[s + 16..s + 20]
                .copy_from_slice(&(if i == 0 { 0x200u32 } else { 0x800 }).to_le_bytes());
            f[s + 20..s + 24].copy_from_slice(&off.to_le_bytes());
            f[s + 36..s + 40].copy_from_slice(&ch.to_le_bytes());
        };
        sec(
            &mut f,
            0,
            b".text",
            0x1000,
            0x200,
            SCN_CODE | SCN_EXEC | SCN_READ,
        );
        sec(&mut f, 1, b".rdata", 0x2000, 0x400, SCN_READ | SCN_WRITE);
        f[0x200] = 0xC3;
        f[0x201] = 0xC3;
        let put32 = |f: &mut Vec<u8>, rva: u32, v: u32| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + 4].copy_from_slice(&v.to_le_bytes());
        };
        let put64 = |f: &mut Vec<u8>, rva: u32, v: u64| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + 8].copy_from_slice(&v.to_le_bytes());
        };
        let puts = |f: &mut Vec<u8>, rva: u32, s: &[u8]| {
            let a = (rva - 0x2000 + 0x400) as usize;
            f[a..a + s.len()].copy_from_slice(s);
        };
        put32(&mut f, 0x2000, 0x2040);
        put32(&mut f, 0x2000 + 12, 0x2060);
        put32(&mut f, 0x2000 + 16, 0x2050);
        put64(&mut f, 0x2040, 0x2070);
        put64(&mut f, 0x2050, 0x2070);
        puts(&mut f, 0x2060, b"k.dll\0");
        puts(&mut f, 0x2072, b"F\0");
        put32(&mut f, 0x2100 + 12, 0x2180);
        put32(&mut f, 0x2100 + 16, 1);
        put32(&mut f, 0x2100 + 20, 1);
        put32(&mut f, 0x2100 + 24, 1);
        put32(&mut f, 0x2100 + 28, 0x2140);
        put32(&mut f, 0x2100 + 32, 0x2150);
        put32(&mut f, 0x2100 + 36, 0x2160);
        put32(&mut f, 0x2140, 0x1001);
        put32(&mut f, 0x2150, 0x2190);
        puts(&mut f, 0x2180, b"t.dll\0");
        puts(&mut f, 0x2190, b"E\0");
        put64(&mut f, 0x2200, 0x1_4000_2280);
        put64(&mut f, 0x2208, 0x1_4000_2288);
        put64(&mut f, 0x2210, 0x1_4000_2290);
        put64(&mut f, 0x2218, 0x1_4000_22A0);
        put64(&mut f, 0x22A0, 0x1_4000_1001);
        put32(&mut f, 0x2300, 0x1000);
        put32(&mut f, 0x2304, 0x1001);
        put32(&mut f, 0x2308, 0x2320);
        put32(&mut f, 0x2320, 0x0000_0009);
        put32(&mut f, 0x2324, 0x1001);
        put32(&mut f, 0x2400, 0x2000);
        put32(&mut f, 0x2404, 12);
        put32(&mut f, 0x2408, 0x0000_A050);
        f
    }

    #[test]
    fn directories_must_fit_the_optional_header() {
        let mut f = tiny();
        let pe = u32_at(&f, 0x3c).unwrap() as usize;
        f[pe + 6..pe + 8].copy_from_slice(&0u16.to_le_bytes());
        f[pe + 20..pe + 22].copy_from_slice(&112u16.to_le_bytes());
        assert!(Pe::parse(&f).is_err());
    }

    #[test]
    fn initialized_sections_must_fit_the_file() {
        let mut f = tiny();
        f.pop();
        assert!(Pe::parse(&f).is_err());
    }

    #[test]
    fn reads_every_directory_of_a_small_image() {
        let f = tiny();
        assert!(is_pe(&f));
        let pe = Pe::parse(&f).expect("parses");
        assert_eq!(pe.machine, MACHINE_AMD64);
        assert_eq!(pe.image_base, 0x1_4000_0000);
        assert_eq!(pe.entry, 0x1000);
        assert!(pe.sections[0].exec());
        let img = pe.image();
        assert_eq!(img.len(), 0x3000);
        assert_eq!(img[0x1000], 0xC3);
        let imp = pe.imports();
        assert_eq!(imp.len(), 1);
        assert_eq!(imp[0].dll, "k.dll");
        assert_eq!(imp[0].entries[0].iat, 0x2050);
        assert_eq!(imp[0].entries[0].name, ImportName::Name(0, "F".into()));
        let (name, ex) = pe.exports();
        assert_eq!(name.as_deref(), Some("t.dll"));
        assert_eq!(ex[0].name.as_deref(), Some("E"));
        assert_eq!(ex[0].rva, 0x1001);
        let tls = pe.tls().expect("tls");
        assert_eq!(tls.callbacks, vec![0x1_4000_1001]);
        assert_eq!(tls.index, 0x1_4000_2290);
        let rf = pe.runtime_functions();
        assert_eq!(rf.len(), 1);
        let ui = pe.unwind_info(rf[0].unwind).expect("unwind");
        assert_eq!(ui.handler, Some(0x1001));
        assert_eq!(pe.relocations(), vec![(0x2050, 10)]);
        assert!(Pe::parse(b"MZ").is_err());
    }
}
