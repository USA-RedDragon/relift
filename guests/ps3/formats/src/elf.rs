//! The PPU executable: ELF64 big-endian for PowerPC64 with the PS3's
//! program header types, its function descriptors and its import and
//! export library tables.

use crate::bytes::{slice, u8_at, u16_at, u32_at, u64_at};
use crate::error::{Error, Result, format};
use crate::spu::SpuElf;

/// `e_machine` of PowerPC64.
pub const EM_PPC64: u16 = 21;
/// OS ABI byte the PS3 SDK writes.
pub const OSABI_LV2: u8 = 0x66;
/// `PT_LOAD`.
pub const PT_LOAD: u32 = 1;
/// `PT_TLS`.
pub const PT_TLS: u32 = 7;
/// The process parameter segment (`sys_process_param_t`).
pub const PT_PROC_PARAM: u32 = 0x6000_0001;
/// The PRX parameter segment (library table bounds).
pub const PT_PRX_PARAM: u32 = 0x6000_0002;
/// Magic of `sys_process_param_t`.
pub const PROC_PARAM_MAGIC: u32 = 0x13bc_c5f6;
/// Magic of the PRX parameter.
pub const PRX_PARAM_MAGIC: u32 = 0x1b43_4cec;

/// A loadable segment.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Segment {
    /// Load address.
    pub vaddr: u64,
    /// Offset of the bytes in the file.
    pub offset: u64,
    /// Bytes in the file.
    pub filesz: u64,
    /// Bytes in memory (the rest is zero).
    pub memsz: u64,
    /// `PF_X` 1, `PF_W` 2, `PF_R` 4.
    pub flags: u32,
    /// The file bytes.
    pub data: Vec<u8>,
}

impl Segment {
    /// Readable.
    pub fn readable(&self) -> bool {
        self.flags & 4 != 0
    }

    /// Writable.
    pub fn writable(&self) -> bool {
        self.flags & 2 != 0
    }

    /// Executable.
    pub fn executable(&self) -> bool {
        self.flags & 1 != 0
    }

    fn holds(&self, addr: u64, len: u64) -> bool {
        addr >= self.vaddr && addr - self.vaddr + len <= self.filesz
    }
}

/// The thread-local storage template.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Tls {
    /// Address of the initialized image.
    pub vaddr: u64,
    /// Initialized bytes.
    pub filesz: u64,
    /// Total bytes per thread.
    pub memsz: u64,
    /// Alignment.
    pub align: u64,
    /// The initialized bytes.
    pub data: Vec<u8>,
}

/// `sys_process_param_t`: what the program asks of its process.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ProcParam {
    /// Size field.
    pub size: u32,
    /// Magic, [`PROC_PARAM_MAGIC`].
    pub magic: u32,
    /// Structure version.
    pub version: u32,
    /// SDK version word.
    pub sdk_version: u32,
    /// Primary thread priority.
    pub primary_prio: i32,
    /// Primary thread stack size in bytes.
    pub primary_stacksize: u32,
    /// Page size of the process heap (`sys_memory` allocations).
    pub malloc_pagesize: u32,
    /// PPC segment mode.
    pub ppc_seg: u32,
    /// Crash dump parameter address, present from a longer structure.
    pub crash_dump_param_addr: Option<u32>,
}

/// The PRX parameter: where the export and import tables lie.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct PrxParam {
    /// Size field.
    pub size: u32,
    /// Magic, [`PRX_PARAM_MAGIC`].
    pub magic: u32,
    /// Version.
    pub version: u32,
    /// The fourth word as stored.
    pub sdk_version: u32,
    /// Start of the export (libent) table.
    pub libent_start: u32,
    /// End of the export table.
    pub libent_end: u32,
    /// Start of the import (libstub) table.
    pub libstub_start: u32,
    /// End of the import table.
    pub libstub_end: u32,
}

/// An imported symbol: its NID and the address of the 4-byte slot the loader fills.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ImportSym {
    /// FNID or variable NID.
    pub nid: u32,
    /// Address of the slot.
    pub slot: u32,
}

/// One imported library.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Import {
    /// Library name.
    pub library: String,
    /// Library version word.
    pub version: u16,
    /// Attribute word.
    pub attrs: u16,
    /// Number of thread-local variable imports.
    pub tls_vars: u16,
    /// Functions, in table order.
    pub funcs: Vec<ImportSym>,
    /// Variables, in table order.
    pub vars: Vec<ImportSym>,
}

/// An exported symbol: its NID and the address of its descriptor or data.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct ExportSym {
    /// FNID or variable NID.
    pub nid: u32,
    /// Address the export table holds.
    pub addr: u32,
}

/// One exported library.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Export {
    /// Library name (empty for the module's own anonymous export).
    pub library: String,
    /// Library version word.
    pub version: u16,
    /// Attribute word.
    pub attrs: u16,
    /// Functions.
    pub funcs: Vec<ExportSym>,
    /// Variables.
    pub vars: Vec<ExportSym>,
}

/// An SPU ELF found inside the loaded data.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct EmbeddedSpu {
    /// Offset in the PPU ELF file.
    pub file_offset: u64,
    /// Guest address of its first byte.
    pub addr: u64,
    /// Bytes it occupies.
    pub len: usize,
    /// The parsed image.
    pub elf: SpuElf,
}

/// A parsed PPU executable.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Ppu {
    /// ELF type (`ET_EXEC` 2; a relocatable PRX has `0xFFA4`).
    pub e_type: u16,
    /// OS ABI byte.
    pub os_abi: u8,
    /// Address of the entry function descriptor.
    pub entry_desc: u64,
    /// Entry code address from the descriptor.
    pub entry: u32,
    /// TOC (r2) from the descriptor.
    pub toc: u32,
    /// The `PT_LOAD` segments.
    pub segments: Vec<Segment>,
    /// The TLS template.
    pub tls: Option<Tls>,
    /// The process parameter, when the segment is present and filled.
    pub proc_param: Option<ProcParam>,
    /// The PRX parameter.
    pub prx_param: Option<PrxParam>,
    /// Import libraries.
    pub imports: Vec<Import>,
    /// Export libraries.
    pub exports: Vec<Export>,
    /// Embedded SPU ELFs, by address.
    pub spu_images: Vec<EmbeddedSpu>,
}

impl Ppu {
    /// Reads a decrypted PPU ELF.
    pub fn parse(b: &[u8]) -> Result<Ppu> {
        if b.starts_with(b"SCE\0") {
            return Err(Error::Encrypted);
        }
        if !b.starts_with(b"\x7fELF") {
            return format("no ELF magic");
        }
        if u8_at(b, 4, "class")? != 2 {
            return format("not a 64-bit ELF");
        }
        if u8_at(b, 5, "data")? != 2 {
            return format("not big-endian");
        }
        let e_type = u16_at(b, 16, "type")?;
        if u16_at(b, 18, "machine")? != EM_PPC64 {
            return format("machine is not PowerPC64 (21)");
        }
        let os_abi = u8_at(b, 7, "OS ABI")?;
        if os_abi != OSABI_LV2 && os_abi != 0 {
            return format(format!("OS ABI {os_abi:#x} is neither 0x66 nor 0"));
        }
        let entry_desc = u64_at(b, 24, "entry")?;
        let phoff = u64_at(b, 32, "phoff")? as usize;
        let phentsize = u16_at(b, 54, "phentsize")? as usize;
        let phnum = u16_at(b, 56, "phnum")? as usize;
        if phentsize < 56 {
            return format("program header entries are smaller than 56 bytes");
        }
        let mut segments = Vec::new();
        let mut tls = None;
        let mut proc_raw = None;
        let mut prx_raw = None;
        for i in 0..phnum {
            let p = phoff + i * phentsize;
            let kind = u32_at(b, p, "program header")?;
            let flags = u32_at(b, p + 4, "segment flags")?;
            let offset = u64_at(b, p + 8, "segment offset")?;
            let vaddr = u64_at(b, p + 16, "segment address")?;
            let filesz = u64_at(b, p + 32, "segment file size")?;
            let memsz = u64_at(b, p + 40, "segment memory size")?;
            let align = u64_at(b, p + 48, "segment alignment")?;
            let data = || Ok(slice(b, offset as usize, filesz as usize, "segment")?.to_vec());
            match kind {
                PT_LOAD => segments.push(Segment {
                    vaddr,
                    offset,
                    filesz,
                    memsz,
                    flags,
                    data: data()?,
                }),
                PT_TLS => {
                    tls = Some(Tls {
                        vaddr,
                        filesz,
                        memsz,
                        align,
                        data: data()?,
                    })
                }
                PT_PROC_PARAM => proc_raw = Some(data()?),
                PT_PRX_PARAM => prx_raw = Some(data()?),
                _ => {}
            }
        }
        let mut ppu = Ppu {
            e_type,
            os_abi,
            entry_desc,
            entry: 0,
            toc: 0,
            segments,
            tls,
            proc_param: proc_raw.as_deref().and_then(parse_proc_param),
            prx_param: None,
            imports: Vec::new(),
            exports: Vec::new(),
            spu_images: Vec::new(),
        };
        ppu.entry = ppu.u32_at(entry_desc, "entry function descriptor")?;
        ppu.toc = ppu.u32_at(entry_desc + 4, "entry function descriptor")?;
        if let Some(raw) = prx_raw {
            let w = |i: usize| u32_at(&raw, 4 * i, "PRX parameter");
            let prm = PrxParam {
                size: w(0)?,
                magic: w(1)?,
                version: w(2)?,
                sdk_version: w(3)?,
                libent_start: w(4)?,
                libent_end: w(5)?,
                libstub_start: w(6)?,
                libstub_end: w(7)?,
            };
            if prm.magic != PRX_PARAM_MAGIC {
                return format(format!("PRX parameter magic {:#010x}", prm.magic));
            }
            ppu.exports = ppu.read_exports(&prm)?;
            ppu.imports = ppu.read_imports(&prm)?;
            ppu.prx_param = Some(prm);
        }
        ppu.spu_images = ppu.find_spu_images();
        Ok(ppu)
    }

    /// `len` bytes of the loaded file data at guest address `addr`.
    pub fn read(&self, addr: u64, len: usize, what: &'static str) -> Result<&[u8]> {
        for s in &self.segments {
            if s.holds(addr, len as u64) {
                let at = (addr - s.vaddr) as usize;
                return Ok(&s.data[at..at + len]);
            }
        }
        Err(Error::Range {
            what,
            offset: addr,
            len: len as u64,
        })
    }

    /// The big-endian word at `addr`.
    pub fn u32_at(&self, addr: u64, what: &'static str) -> Result<u32> {
        let s = self.read(addr, 4, what)?;
        Ok(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
    }

    /// The NUL-terminated string at `addr`; an address of zero gives an empty string.
    pub fn cstr(&self, addr: u64, what: &'static str) -> Result<String> {
        if addr == 0 {
            return Ok(String::new());
        }
        for s in &self.segments {
            if s.holds(addr, 1) {
                let tail = &s.data[(addr - s.vaddr) as usize..];
                let n = tail.iter().position(|&c| c == 0).ok_or(Error::Range {
                    what,
                    offset: addr,
                    len: tail.len() as u64 + 1,
                })?;
                return Ok(String::from_utf8_lossy(&tail[..n]).into_owned());
            }
        }
        Err(Error::Range {
            what,
            offset: addr,
            len: 1,
        })
    }

    fn words(&self, addr: u32, n: usize, what: &'static str) -> Result<Vec<u32>> {
        (0..n)
            .map(|i| self.u32_at(u64::from(addr) + 4 * i as u64, what))
            .collect()
    }

    fn import_syms(&self, nids: u32, slots: u32, n: usize) -> Result<Vec<ImportSym>> {
        if n == 0 {
            return Ok(Vec::new());
        }
        let t = self.words(nids, n, "import NID table")?;
        Ok(t.into_iter()
            .enumerate()
            .map(|(i, nid)| ImportSym {
                nid,
                slot: slots.wrapping_add(4 * i as u32),
            })
            .collect())
    }

    fn read_imports(&self, prm: &PrxParam) -> Result<Vec<Import>> {
        let mut out = Vec::new();
        let mut at = u64::from(prm.libstub_start);
        while at < u64::from(prm.libstub_end) {
            let e = self.read(at, 44, "import library entry")?;
            let size = u64::from(e[0]);
            if size < 44 {
                return format(format!("import library entry at {at:#x} has size {size}"));
            }
            let w = |i: usize| u32::from_be_bytes([e[i], e[i + 1], e[i + 2], e[i + 3]]);
            let h = |i: usize| u16::from_be_bytes([e[i], e[i + 1]]);
            let (nfunc, nvar) = (usize::from(h(6)), usize::from(h(8)));
            out.push(Import {
                library: self.cstr(u64::from(w(16)), "import library name")?,
                version: h(2),
                attrs: h(4),
                tls_vars: h(10),
                funcs: self.import_syms(w(20), w(24), nfunc)?,
                vars: self.import_syms(w(28), w(32), nvar)?,
            });
            at += size;
        }
        Ok(out)
    }

    fn read_exports(&self, prm: &PrxParam) -> Result<Vec<Export>> {
        let mut out = Vec::new();
        let mut at = u64::from(prm.libent_start);
        while at < u64::from(prm.libent_end) {
            let e = self.read(at, 28, "export library entry")?;
            let size = u64::from(e[0]);
            if size < 28 {
                return format(format!("export library entry at {at:#x} has size {size}"));
            }
            let w = |i: usize| u32::from_be_bytes([e[i], e[i + 1], e[i + 2], e[i + 3]]);
            let h = |i: usize| u16::from_be_bytes([e[i], e[i + 1]]);
            let (nfunc, nvar) = (usize::from(h(6)), usize::from(h(8)));
            let n = nfunc + nvar;
            let mut syms = Vec::new();
            if n > 0 {
                let ids = self.words(w(20), n, "export NID table")?;
                let ads = self.words(w(24), n, "export address table")?;
                syms = ids
                    .into_iter()
                    .zip(ads)
                    .map(|(nid, addr)| ExportSym { nid, addr })
                    .collect();
            }
            let vars = syms.split_off(nfunc);
            out.push(Export {
                library: self.cstr(u64::from(w(16)), "export library name")?,
                version: h(2),
                attrs: h(4),
                funcs: syms,
                vars,
            });
            at += size;
        }
        Ok(out)
    }

    fn find_spu_images(&self) -> Vec<EmbeddedSpu> {
        let mut out = Vec::new();
        for s in &self.segments {
            let mut at = 0;
            while at + 20 <= s.data.len() {
                if SpuElf::looks_like(&s.data[at..])
                    && let Ok(elf) = SpuElf::parse(&s.data[at..])
                {
                    let len = elf.size;
                    out.push(EmbeddedSpu {
                        file_offset: s.offset + at as u64,
                        addr: s.vaddr + at as u64,
                        len,
                        elf,
                    });
                    at += len.max(1);
                    continue;
                }
                at += 1;
            }
        }
        out
    }
}

fn parse_proc_param(raw: &[u8]) -> Option<ProcParam> {
    let w = |i: usize| u32_at(raw, 4 * i, "process parameter").ok();
    if raw.len() < 32 || w(1)? != PROC_PARAM_MAGIC {
        return None;
    }
    Some(ProcParam {
        size: w(0)?,
        magic: w(1)?,
        version: w(2)?,
        sdk_version: w(3)?,
        primary_prio: w(4)? as i32,
        primary_stacksize: w(5)?,
        malloc_pagesize: w(6)?,
        ppc_seg: w(7)?,
        crash_dump_param_addr: w(8),
    })
}
