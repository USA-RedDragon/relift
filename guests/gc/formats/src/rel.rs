//! Dolphin OS REL files, versions 1–3. All on-disk pointers are offsets.
//! See OSLink.h: OSModuleHeader, OSImportInfo, OSSectionInfo and OSRel.

/// Non-control relocation types accepted by Dolphin OSLink.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
#[repr(u8)]
pub enum Kind {
    Addr32 = 1,
    Addr24,
    Addr16,
    Addr16Lo,
    Addr16Hi,
    Addr16Ha,
    Addr14,
    Addr14Taken,
    Addr14NotTaken,
    Rel24,
    Rel14,
    Rel14Taken,
    Rel14NotTaken,
}
const KINDS: [Kind; 13] = {
    use Kind::*;
    [
        Addr32,
        Addr24,
        Addr16,
        Addr16Lo,
        Addr16Hi,
        Addr16Ha,
        Addr14,
        Addr14Taken,
        Addr14NotTaken,
        Rel24,
        Rel14,
        Rel14Taken,
        Rel14NotTaken,
    ]
};

/// A resolved destination, but still a symbolic source (section + addend).
#[derive(Debug, Clone, Copy)]
pub struct Patch {
    pub kind: Kind,
    pub section: u8,
    pub offset: u32,
    pub target: u8,
    pub addend: u32,
}
/// One stream; zero is the main executable and uses absolute addends.
#[derive(Debug)]
pub struct Import {
    pub id: u32,
    pub patches: Vec<Patch>,
}
/// Empty slots retain their indices. Nonempty BSS has offset zero.
#[derive(Debug, Clone, Copy)]
pub struct Section {
    pub offset: u32,
    pub size: u32,
    pub text: bool,
}
/// Entry points are file offsets. The name refers to an external string table.
#[derive(Debug)]
pub struct Rel {
    pub id: u32,
    pub version: u32,
    pub section_offset: u32,
    pub sections: Vec<Section>,
    pub name_offset: u32,
    pub name_size: u32,
    pub bss_size: u32,
    pub align: u32,
    pub bss_align: u32,
    pub fix_size: Option<u32>,
    pub prolog: Option<u32>,
    pub epilog: Option<u32>,
    pub unresolved: Option<u32>,
    pub imports: Vec<Import>,
}

type Result<T> = std::result::Result<T, &'static str>;
fn word(b: &[u8], i: usize) -> u32 {
    u32::from_be_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]])
}
fn range(b: &[u8], start: u32, size: u32) -> Result<&[u8]> {
    b.get(start as usize..start.checked_add(size).ok_or("REL range overflow")? as usize)
        .ok_or("REL range outside file")
}
impl Rel {
    /// Read the header and expand SECTION, NOP and delta records once.
    ///
    /// # Errors
    /// Rejects malformed ranges, missing terminators and unknown relocations.
    pub fn parse(b: &[u8]) -> Result<Self> {
        range(b, 0, 0x40)?;
        let id = word(b, 0);
        let version = word(b, 28);
        let header = match version {
            1 => 0x40,
            2 => 0x48,
            3 => 0x4c,
            _ => return Err("unsupported REL version"),
        };
        range(b, 0, header)?;
        let n = word(b, 12);
        let section_offset = word(b, 16);
        if id == 0 || !(1..=256).contains(&n) || section_offset < header {
            return Err("invalid REL header");
        }
        let mut sections = Vec::new();
        for s in range(b, section_offset, n * 8)?.as_chunks::<8>().0 {
            let raw = word(s, 0);
            let offset = raw & !1;
            let size = word(s, 4);
            let text = raw & 1 != 0;
            if offset != 0 {
                range(b, offset, size)?;
            } else if text && size != 0 {
                return Err("executable REL BSS");
            }
            sections.push(Section { offset, size, text });
        }
        let entry = |i: usize| {
            let slot = b[0x30 + i];
            if slot == 0 {
                return Ok(None);
            }
            let s = sections
                .get(slot as usize)
                .ok_or("invalid REL entry section")?;
            let off = word(b, 0x34 + i * 4);
            if !s.text || !off.is_multiple_of(4) || off >= s.size {
                return Err("invalid REL entry");
            }
            Ok(Some(s.offset + off))
        };
        let mut imports = Vec::new();
        let size = word(b, 44);
        if !size.is_multiple_of(8) {
            return Err("partial REL import");
        }
        // Limit total stream work even if hostile imports alias a long list.
        let mut budget = b.len() / 8;
        for imp in range(b, word(b, 40), size)?.as_chunks::<8>().0 {
            let key = word(imp, 0);
            let mut pos = word(imp, 4);
            if pos < word(b, 36) {
                return Err("REL stream before relocation table");
            }
            let mut patches = Vec::new();
            let mut section = None;
            let mut offset = 0u32;
            loop {
                budget = budget.checked_sub(1).ok_or("overlapping REL streams")?;
                let r = range(b, pos, 8)?;
                pos += 8;
                let target = r[3];
                let op = r[2];
                if op == 203 {
                    break;
                }
                if op == 202 {
                    if u32::from(target) >= n {
                        return Err("invalid REL patch section");
                    }
                    section = Some(target);
                    offset = 0;
                    continue;
                }
                offset = offset
                    .checked_add(u32::from(u16::from_be_bytes([r[0], r[1]])))
                    .ok_or("REL delta overflow")?;
                if matches!(op, 0 | 201 | 204) {
                    continue;
                }
                let kind = *KINDS
                    .get(usize::from(op - 1))
                    .ok_or("unknown REL relocation")?;
                let section = section.ok_or("REL patch before SECTION")?;
                let width = if (3..=6).contains(&op) { 2 } else { 4 };
                if offset
                    .checked_add(width)
                    .is_none_or(|end| end > sections[section as usize].size)
                    || (key == id && u32::from(target) >= n)
                {
                    return Err("invalid REL patch");
                }
                patches.push(Patch {
                    kind,
                    section,
                    offset,
                    target,
                    addend: word(r, 4),
                });
            }
            imports.push(Import { id: key, patches });
        }
        Ok(Self {
            id,
            version,
            section_offset,
            name_offset: word(b, 20),
            name_size: word(b, 24),
            bss_size: word(b, 32),
            align: if version >= 2 { word(b, 64) } else { 0 },
            bss_align: if version >= 2 { word(b, 68) } else { 0 },
            fix_size: (version >= 3).then(|| word(b, 72)),
            prolog: entry(0)?,
            epilog: entry(1)?,
            unresolved: entry(2)?,
            sections,
            imports,
        })
    }
}
