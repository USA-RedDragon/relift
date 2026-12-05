//! One Mach-O image as discovery reads it: its `__TEXT` segment (code and
//! the constants beside it) and the entries the file names exactly, from
//! the function starts table, the exports trie, the entry point and the
//! initializers.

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
