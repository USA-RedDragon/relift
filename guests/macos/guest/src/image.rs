//! One Mach-O image as discovery reads it: its `__TEXT` segment (code and
//! the constants beside it) and the entries the file names exactly, from
//! the function starts table, the exports trie, the entry point, the
//! initializers and the linker's resolver helpers.

use relift_guest::{Module, Root, RootKind, Section, SectionKind};
use relift_objfile::macho::MachO;

/// The analysis view of `m`, named `name`; `exports` are its exported
/// addresses (the trie needs the bytes of `__LINKEDIT`, which the caller
/// reads).
///
/// # Errors
///
/// The image has no `__TEXT` segment with bytes.
pub fn module(name: &str, m: &MachO, exports: &[u64]) -> Result<Module, String> {
    module_at(name, m, exports, 0)
}

/// [`module`] for an image the loader places `bias` bytes above where it is
/// linked (the dyld file the kernel maps), with every address moved by it.
///
/// # Errors
///
/// As [`module`].
pub fn module_at(name: &str, m: &MachO, exports: &[u64], bias: u64) -> Result<Module, String> {
    let mut md = linked(name, m, exports)?;
    md.base = md.base.wrapping_add(bias);
    for s in &mut md.sections {
        s.addr = s.addr.wrapping_add(bias);
    }
    for r in &mut md.roots {
        r.addr = r.addr.wrapping_add(bias);
    }
    Ok(md)
}

fn linked(name: &str, m: &MachO, exports: &[u64]) -> Result<Module, String> {
    let o = &m.object;
    let text = m
        .segment_commands
        .iter()
        .find(|s| s.name == "__TEXT")
        .ok_or_else(|| format!("{name}: no __TEXT segment"))?;
    let seg = o
        .segments
        .iter()
        .find(|s| s.addr == text.vmaddr)
        .ok_or_else(|| format!("{name}: __TEXT has no bytes"))?;
    let (base, end) = (seg.addr, seg.addr + seg.data.len() as u64);
    let mut sections: Vec<Section> = o
        .sections
        .iter()
        .filter(|s| s.exec && s.addr >= base && s.addr + s.size <= end)
        .map(|s| Section {
            addr: s.addr,
            size: s.size,
            kind: SectionKind::Code,
        })
        .collect();
    sections.push(Section {
        addr: base,
        size: end - base,
        kind: SectionKind::ReadOnly,
    });
    let mut roots = Vec::new();
    let mut add = |addr: u64, kind: RootKind| {
        if sections
            .iter()
            .any(|s| s.kind == SectionKind::Code && addr >= s.addr && addr - s.addr < s.size)
        {
            roots.push(Root {
                addr,
                kind,
                name: None,
            });
        }
    };
    if o.entry != 0 {
        add(o.entry, RootKind::Entry);
    }
    for &a in &m.function_starts {
        add(a, RootKind::Symbol);
    }
    for &a in exports {
        add(a, RootKind::Symbol);
    }
    for sec in o
        .sections
        .iter()
        .filter(|s| s.name == "__TEXT,__resolver_help")
    {
        let off = (sec.addr - base) as usize;
        let bytes = seg.data.get(off..off + sec.size as usize).unwrap_or(&[]);
        for a in resolver_helpers(sec.addr, bytes) {
            add(a, RootKind::Pointer);
        }
    }
    for &a in &m.init_offsets {
        add(a, RootKind::Pointer);
    }
    for s in o.functions() {
        add(s.value, RootKind::Symbol);
    }
    roots.sort_by_key(|r| r.addr);
    roots.dedup_by_key(|r| r.addr);
    Ok(Module {
        name: name.to_string(),
        base,
        image: seg.data.clone(),
        sections,
        roots,
        pads: Vec::new(),
    })
}

/// The helpers of a `__TEXT,__resolver_help` section of `bytes` at `addr`.
///
/// The linker writes one helper per symbol with a resolver function and
/// points that symbol's pointer slot at it, so only data reaches them: a
/// helper calls the resolver, stores the answer in the slot and branches to
/// it through `x16`. The helpers lie back to back, so one starts at the
/// section and after each `br x16` or `braaz x16`.
#[must_use]
pub fn resolver_helpers(addr: u64, bytes: &[u8]) -> Vec<u64> {
    const BR_X16: u32 = 0xd61f_0200;
    const BRAAZ_X16: u32 = 0xd61f_0a1f;
    let mut out = Vec::new();
    let mut start = true;
    for (i, w) in bytes.chunks_exact(4).enumerate() {
        let at = addr + 4 * i as u64;
        if start {
            out.push(at);
        }
        let w = u32::from_le_bytes([w[0], w[1], w[2], w[3]]);
        start = w == BR_X16 || w == BRAAZ_X16;
    }
    out
}
