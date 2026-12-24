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
        let helpers = if m.cpu_type == relift_objfile::macho::CPU_TYPE_X86_64 {
            resolver_helpers_x86(sec.addr, bytes)
        } else {
            resolver_helpers(sec.addr, bytes)
        };
        for a in helpers {
            add(a, RootKind::Pointer);
        }
    }
    // x86-64 stubs (`jmp [rip + d]`, 6 bytes each): in the shared cache other
    // images branch into them, so each is a root, not only those this
    // image's own code calls.
    if m.cpu_type == relift_objfile::macho::CPU_TYPE_X86_64 {
        for sec in o.sections.iter().filter(|s| s.name == "__TEXT,__stubs") {
            let off = (sec.addr - base) as usize;
            let bytes = seg.data.get(off..off + sec.size as usize).unwrap_or(&[]);
            for a in stubs_x86(sec.addr, bytes) {
                add(a, RootKind::Pointer);
            }
        }
    }
    // x86-64 jump tables whose index discovery cannot bound (a state
    // number set on many paths, as libsystem_c's vfprintf keeps): each case
    // a table of the compiler's relative shape names is a root.
    if m.cpu_type == relift_objfile::macho::CPU_TYPE_X86_64 {
        let code: Vec<(u64, u64)> = sections
            .iter()
            .filter(|s| s.kind == SectionKind::Code)
            .map(|s| (s.addr, s.addr + s.size))
            .collect();
        for &(lo, hi) in &code {
            let bytes = seg
                .data
                .get((lo - base) as usize..(hi - base) as usize)
                .unwrap_or(&[]);
            for a in relative_tables_x86(lo, bytes, base, &seg.data, &code) {
                add(a, RootKind::Pointer);
            }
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
        entry_regs: Default::default(),
    })
}

/// The helpers of a `__TEXT,__resolver_help` section of `bytes` at `addr`.
///
/// The linker writes one helper per symbol with a resolver function and
/// points that symbol's pointer slot at it, so only data reaches them: a
/// helper calls the resolver, stores the answer in the slot and branches to
/// it through `x16`. The helpers lie back to back, so one starts at the
/// section and after each `br x16` or `braaz x16`.
/// The x86-64 linker's resolver helpers in `bytes` (a `__resolver_help`
/// section at `addr`): each saves the argument registers, calls its
/// resolver, stores the result through `mov [rip + d], rax` (`48 89 05`),
/// restores the registers and ends in `jmp [rip + d]` (`ff 25`); the next
/// helper starts after that jump. A lazy stub's slot points at its helper
/// until the first call resolves it, so every helper is a discovery root.
#[must_use]
pub fn resolver_helpers_x86(addr: u64, bytes: &[u8]) -> Vec<u64> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < bytes.len() {
        out.push(addr + at as u64);
        let Some(store) = find(&bytes[at..], &[0x48, 0x89, 0x05]) else {
            break;
        };
        let after = at + store + 7;
        let Some(jump) = bytes.get(after..).and_then(|b| find(b, &[0xff, 0x25])) else {
            break;
        };
        at = after + jump + 6;
    }
    out
}

/// The most bytes between a table's `lea` and the `jmp` through it.
const TABLE_REACH: usize = 40;
/// How far from its jump a case may lie.
const CASE_REACH: u64 = 1 << 16;
/// The most entries read from one table.
const TABLE_MAX: usize = 1024;

/// The case addresses of the x86-64 jump tables in `code` (at `addr`): the
/// compiler's relative table, `lea rT, [rip + d]` then within
/// [`TABLE_REACH`] bytes `movsxd rX, dword [rT + rI*4]` and `add rX, rT`
/// (the sum jumped to at once, or stored and jumped to later). Entries are read from the table (in `image` at `base`) while
/// each gives an address inside a code range of `code` and within
/// [`CASE_REACH`] of the table's `lea`; a table needs two such entries. The bound is
/// a guess, so a case past the table's real end may be a root that is
/// never run; a real case is never missed while the cases lie in order.
#[must_use]
pub fn relative_tables_x86(
    addr: u64,
    code: &[u8],
    base: u64,
    image: &[u8],
    ranges: &[(u64, u64)],
) -> Vec<u64> {
    let mut out = Vec::new();
    let in_code = |a: u64| ranges.iter().any(|&(lo, hi)| a >= lo && a < hi);
    let mut k = 0;
    while k + 7 <= code.len() {
        // lea r64, [rip + disp32]: REX.W (and R), 8d, ModR/M mod 00 rm 101.
        let rex = code[k];
        if !(rex == 0x48 || rex == 0x4c) || code[k + 1] != 0x8d || code[k + 2] & 0xc7 != 0x05 {
            k += 1;
            continue;
        }
        let treg = ((code[k + 2] >> 3) & 7) | if rex == 0x4c { 8 } else { 0 };
        let disp = i32::from_le_bytes([code[k + 3], code[k + 4], code[k + 5], code[k + 6]]);
        let table = (addr + k as u64 + 7).wrapping_add(i64::from(disp) as u64);
        let end = (k + 7 + TABLE_REACH).min(code.len());
        let tail = &code[k + 7..end];
        // movsxd rX, dword [rT + rI*4]: REX.W 63 with a SIB whose base is rT;
        // then add rX, rT (REX.W 01 /r, reg rT, rm rX). The sum is jumped to
        // at once or kept in a frame slot and jumped to later (libobjc).
        let uses = tail.windows(7).any(|w| {
            (w[0] & 0xf8) == 0x48
                && w[1] == 0x63
                && w[2] & 0xc7 == 0x04
                && ((w[3] & 7) | if w[0] & 1 != 0 { 8 } else { 0 }) == treg
                && (w[4] & 0xf8) == 0x48
                && w[5] == 0x01
                && w[6] >> 6 == 3
                && (((w[6] >> 3) & 7) | if w[4] & 4 != 0 { 8 } else { 0 }) == treg
        });
        let jump = uses.then_some(0usize);
        if let Some(j) = jump {
            let at = addr + (k + j) as u64;
            let mut cases = Vec::new();
            for i in 0..TABLE_MAX {
                let Some(off) = table
                    .checked_sub(base)
                    .map(|o| o as usize + 4 * i)
                    .filter(|&o| o + 4 <= image.len())
                else {
                    break;
                };
                let e = i32::from_le_bytes([
                    image[off],
                    image[off + 1],
                    image[off + 2],
                    image[off + 3],
                ]);
                let t = table.wrapping_add(i64::from(e) as u64);
                if !in_code(t) || t.abs_diff(at) > CASE_REACH {
                    break;
                }
                cases.push(t);
            }
            if cases.len() >= 2 {
                out.extend(cases);
            }
        }
        k += 1;
    }
    out.sort_unstable();
    out.dedup();
    out
}

/// The x86-64 stubs of a `__stubs` section at `addr`: one `jmp [rip + d]`
/// (`ff 25` and a 32-bit displacement) every 6 bytes.
#[must_use]
pub fn stubs_x86(addr: u64, bytes: &[u8]) -> Vec<u64> {
    bytes
        .as_chunks::<6>()
        .0
        .iter()
        .enumerate()
        .filter(|(_, c)| c[0] == 0xff && c[1] == 0x25)
        .map(|(i, _)| addr + 6 * i as u64)
        .collect()
}

fn find(hay: &[u8], needle: &[u8]) -> Option<usize> {
    hay.windows(needle.len()).position(|w| w == needle)
}

#[must_use]
pub fn resolver_helpers(addr: u64, bytes: &[u8]) -> Vec<u64> {
    const BR_X16: u32 = 0xd61f_0200;
    const BRAAZ_X16: u32 = 0xd61f_0a1f;
    let mut out = Vec::new();
    let mut start = true;
    for (i, w) in bytes.as_chunks::<4>().0.iter().enumerate() {
        let at = addr + 4 * i as u64;
        if start {
            out.push(at);
        }
        let w = u32::from_le_bytes(*w);
        start = w == BR_X16 || w == BRAAZ_X16;
    }
    out
}
