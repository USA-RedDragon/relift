//! The AmigaDOS hunk executable that `LoadSeg` reads: `HUNK_HEADER` with
//! the hunk table and sizes, then per hunk a `HUNK_CODE`, `HUNK_DATA` or
//! `HUNK_BSS` block followed by relocation, symbol and debug blocks and
//! `HUNK_END`. Overlays and the link-time blocks of object files are
//! refused. Source: the AmigaDOS Manual, chapter 10, and the V37
//! additions (`HUNK_RELOC32SHORT`, and `HUNK_DREL32` meaning the same in a
//! load file).

use crate::be::{get_u32, u16_at};
use crate::error::{Error, Result};

/// Block type: object unit start.
pub const HUNK_UNIT: u32 = 0x3E7;
/// Block type: hunk name.
pub const HUNK_NAME: u32 = 0x3E8;
/// Block type: code.
pub const HUNK_CODE: u32 = 0x3E9;
/// Block type: initialised data.
pub const HUNK_DATA: u32 = 0x3EA;
/// Block type: zeroed data.
pub const HUNK_BSS: u32 = 0x3EB;
/// Block type: 32-bit absolute relocations.
pub const HUNK_RELOC32: u32 = 0x3EC;
/// Block type: external symbols (object files only).
pub const HUNK_EXT: u32 = 0x3EF;
/// Block type: symbols.
pub const HUNK_SYMBOL: u32 = 0x3F0;
/// Block type: debug data.
pub const HUNK_DEBUG: u32 = 0x3F1;
/// Block type: end of a hunk.
pub const HUNK_END: u32 = 0x3F2;
/// Block type: the load file header.
pub const HUNK_HEADER: u32 = 0x3F3;
/// Block type: overlay table.
pub const HUNK_OVERLAY: u32 = 0x3F5;
/// Block type: overlay break.
pub const HUNK_BREAK: u32 = 0x3F6;
/// Block type: 32-bit data-relative relocations; in a load file the V37
/// loader reads it as `HUNK_RELOC32SHORT`.
pub const HUNK_DREL32: u32 = 0x3F7;
/// Block type: 32-bit relocations with 16-bit offsets (V37).
pub const HUNK_RELOC32SHORT: u32 = 0x3FC;

/// Where a hunk must be loaded.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum MemKind {
    /// Any memory.
    Any,
    /// Chip memory (the custom chips' DMA reaches only it).
    Chip,
    /// Fast memory.
    Fast,
    /// Explicit attributes, the extra longword after the size.
    Attrs(u32),
}

impl MemKind {
    fn from_bits(v: u32, extra: Option<u32>) -> MemKind {
        match v >> 30 {
            1 => MemKind::Chip,
            2 => MemKind::Fast,
            3 => MemKind::Attrs(extra.unwrap_or(0)),
            _ => MemKind::Any,
        }
    }

    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            MemKind::Any => "any",
            MemKind::Chip => "chip",
            MemKind::Fast => "fast",
            MemKind::Attrs(_) => "attrs",
        }
    }
}

/// What a hunk holds.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum HunkKind {
    /// 68000 code.
    Code,
    /// Initialised data.
    Data,
    /// Zeroed memory.
    Bss,
}

impl HunkKind {
    /// The name used in reports.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            HunkKind::Code => "code",
            HunkKind::Data => "data",
            HunkKind::Bss => "bss",
        }
    }
}

/// One loaded hunk.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Hunk {
    /// What it holds.
    pub kind: HunkKind,
    /// Where it must go.
    pub mem: MemKind,
    /// Its size in memory in bytes, from the header table.
    pub alloc: u32,
    /// The bytes stored in the file (none for BSS); the rest of `alloc`
    /// is zero.
    pub data: Vec<u8>,
    /// Relocations: (target hunk, offsets in this hunk of the longwords
    /// that get the target's base added).
    pub relocs: Vec<(u32, Vec<u32>)>,
    /// Symbols: (name, offset).
    pub symbols: Vec<(String, u32)>,
    /// The hunk's name, when a `HUNK_NAME` block gave one.
    pub name: Option<String>,
    /// Bytes of `HUNK_DEBUG` data skipped.
    pub debug_bytes: u32,
}

/// A parsed load file.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct HunkFile {
    /// Resident library names from the header (normally none).
    pub libraries: Vec<String>,
    /// The number of the first hunk.
    pub first: u32,
    /// The hunks, first to last.
    pub hunks: Vec<Hunk>,
}

struct Reader<'a> {
    b: &'a [u8],
    at: usize,
}

impl Reader<'_> {
    fn long(&mut self) -> Result<u32> {
        let v = get_u32(self.b, self.at).ok_or_else(|| {
            Error::Malformed(format!("the file ends inside a block at {:#x}", self.at))
        })?;
        self.at += 4;
        Ok(v)
    }

    fn bytes(&mut self, n: usize) -> Result<&[u8]> {
        let s = self
            .b
            .get(self.at..self.at.saturating_add(n))
            .ok_or_else(|| Error::Malformed(format!("a block of {n} bytes runs past the end")))?;
        self.at += n;
        Ok(s)
    }

    fn longs(&mut self, n: u32) -> Result<&[u8]> {
        self.bytes(n as usize * 4)
    }

    fn name(&mut self) -> Result<String> {
        let n = self.long()?;
        let b = self.longs(n)?;
        let end = b.iter().position(|&c| c == 0).unwrap_or(b.len());
        Ok(crate::fs::latin1(&b[..end]))
    }

    fn done(&self) -> bool {
        self.at + 4 > self.b.len()
    }
}

impl HunkFile {
    /// Whether `b` starts with `HUNK_HEADER`.
    #[must_use]
    pub fn sniff(b: &[u8]) -> bool {
        get_u32(b, 0) == Some(HUNK_HEADER)
    }

    /// Read a load file.
    pub fn parse(b: &[u8]) -> Result<HunkFile> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        let mut r = Reader { b, at: 0 };
        if r.long()? != HUNK_HEADER {
            return Err(Error::NotThisFormat("no HUNK_HEADER at the start"));
        }
        let mut libraries = Vec::new();
        loop {
            let n = r.long()?;
            if n == 0 {
                break;
            }
            let s = r.longs(n)?;
            let end = s.iter().position(|&c| c == 0).unwrap_or(s.len());
            libraries.push(crate::fs::latin1(&s[..end]));
        }
        let _table = r.long()?;
        let first = r.long()?;
        let last = r.long()?;
        if last < first || last - first > 0xFFFF {
            return Err(Error::Malformed(format!(
                "hunk range {first} to {last} is not valid"
            )));
        }
        let count = (last - first + 1) as usize;
        let mut sizes = Vec::with_capacity(count);
        for _ in 0..count {
            let v = r.long()?;
            let extra = if v >> 30 == 3 { Some(r.long()?) } else { None };
            sizes.push(((v & 0x3FFF_FFFF) * 4, MemKind::from_bits(v, extra)));
        }
        let mut hunks: Vec<Hunk> = Vec::with_capacity(count);
        let mut cur: Option<Hunk> = None;
        let mut name: Option<String> = None;
        while !r.done() {
            let raw = r.long()?;
            let ty = raw & 0x1FFF_FFFF;
            match ty {
                HUNK_CODE | HUNK_DATA | HUNK_BSS => {
                    if cur.is_some() {
                        return Err(Error::Malformed(format!(
                            "hunk {} has no HUNK_END",
                            hunks.len()
                        )));
                    }
                    let i = hunks.len();
                    let &(alloc, mem) = sizes.get(i).ok_or_else(|| {
                        Error::Malformed(format!("more hunks than the {count} in the header"))
                    })?;
                    let n = r.long()? & 0x3FFF_FFFF;
                    let (kind, data) = match ty {
                        HUNK_CODE => (HunkKind::Code, r.longs(n)?.to_vec()),
                        HUNK_DATA => (HunkKind::Data, r.longs(n)?.to_vec()),
                        _ => (HunkKind::Bss, Vec::new()),
                    };
                    if data.len() as u64 > u64::from(alloc) {
                        return Err(Error::Malformed(format!(
                            "hunk {i} stores {} bytes but allocates {alloc}",
                            data.len()
                        )));
                    }
                    cur = Some(Hunk {
                        kind,
                        mem,
                        alloc,
                        data,
                        relocs: Vec::new(),
                        symbols: Vec::new(),
                        name: name.take(),
                        debug_bytes: 0,
                    });
                }
                HUNK_NAME => name = Some(r.name()?),
                HUNK_RELOC32 => {
                    let h = cur.as_mut().ok_or_else(no_hunk)?;
                    loop {
                        let n = r.long()?;
                        if n == 0 {
                            break;
                        }
                        let target = r.long()?;
                        let offs = (0..n).map(|_| r.long()).collect::<Result<Vec<_>>>()?;
                        h.relocs.push((target, offs));
                    }
                }
                HUNK_RELOC32SHORT | HUNK_DREL32 => {
                    let h = cur.as_mut().ok_or_else(no_hunk)?;
                    let start = r.at;
                    loop {
                        let n = u16_at(r.bytes(2)?, 0);
                        if n == 0 {
                            break;
                        }
                        let target = u32::from(u16_at(r.bytes(2)?, 0));
                        let mut offs = Vec::with_capacity(usize::from(n));
                        for _ in 0..n {
                            offs.push(u32::from(u16_at(r.bytes(2)?, 0)));
                        }
                        h.relocs.push((target, offs));
                    }
                    if !(r.at - start).is_multiple_of(4) {
                        r.bytes(2)?;
                    }
                }
                HUNK_SYMBOL => {
                    let h = cur.as_mut().ok_or_else(no_hunk)?;
                    loop {
                        let n = r.long()?;
                        if n == 0 {
                            break;
                        }
                        let s = r.longs(n & 0xFF_FFFF)?;
                        let end = s.iter().position(|&c| c == 0).unwrap_or(s.len());
                        let name = crate::fs::latin1(&s[..end]);
                        let v = r.long()?;
                        h.symbols.push((name, v));
                    }
                }
                HUNK_DEBUG => {
                    let h = cur.as_mut().ok_or_else(no_hunk)?;
                    let n = r.long()?;
                    r.longs(n)?;
                    h.debug_bytes += n * 4;
                }
                HUNK_END => {
                    hunks.push(cur.take().ok_or_else(no_hunk)?);
                }
                HUNK_OVERLAY | HUNK_BREAK => {
                    return Err(Error::Unsupported("overlaid load files".into()));
                }
                HUNK_UNIT | HUNK_EXT => {
                    return Err(Error::Unsupported(
                        "object files (HUNK_UNIT, HUNK_EXT); only load files".into(),
                    ));
                }
                other => {
                    return Err(Error::Unsupported(format!(
                        "hunk block type {other:#x} at {:#x}",
                        r.at - 4
                    )));
                }
            }
        }
        if let Some(h) = cur {
            hunks.push(h);
        }
        if hunks.len() != count {
            return Err(Error::Malformed(format!(
                "the header lists {count} hunks, the file has {}",
                hunks.len()
            )));
        }
        for (i, h) in hunks.iter().enumerate() {
            for (t, offs) in &h.relocs {
                if *t as usize >= count {
                    return Err(Error::Malformed(format!(
                        "hunk {i} relocates against hunk {t}"
                    )));
                }
                if let Some(o) = offs.iter().find(|&&o| o as u64 + 4 > u64::from(h.alloc)) {
                    return Err(Error::Malformed(format!(
                        "hunk {i} relocates offset {o:#x} outside its {} bytes",
                        h.alloc
                    )));
                }
            }
        }
        Ok(HunkFile {
            libraries,
            first,
            hunks,
        })
    }

    /// The hunks' memory images loaded at `bases` (one address per hunk),
    /// relocations applied; BSS and the tail past the stored data are
    /// zero. `LoadSeg` puts a hunk's data 8 bytes into its allocation
    /// (after the size and next-segment longwords); `bases` are the data
    /// addresses.
    pub fn relocate(&self, bases: &[u32]) -> Result<Vec<Vec<u8>>> {
        if bases.len() != self.hunks.len() {
            return Err(Error::Malformed(format!(
                "{} bases for {} hunks",
                bases.len(),
                self.hunks.len()
            )));
        }
        let mut out = Vec::with_capacity(self.hunks.len());
        for h in &self.hunks {
            let mut m = h.data.clone();
            m.resize(h.alloc as usize, 0);
            for (t, offs) in &h.relocs {
                let base = bases[*t as usize];
                for &o in offs {
                    let o = o as usize;
                    let v = u32::from_be_bytes([m[o], m[o + 1], m[o + 2], m[o + 3]]);
                    m[o..o + 4].copy_from_slice(&v.wrapping_add(base).to_be_bytes());
                }
            }
            out.push(m);
        }
        Ok(out)
    }

    /// The entry point: the start of the first hunk, which must be code.
    #[must_use]
    pub fn entry_hunk(&self) -> Option<usize> {
        self.hunks
            .first()
            .is_some_and(|h| h.kind == HunkKind::Code)
            .then_some(0)
    }
}

fn no_hunk() -> Error {
    Error::Malformed("a relocation, symbol, debug or end block outside a hunk".into())
}
