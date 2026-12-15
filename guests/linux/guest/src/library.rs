//! Closed, eager ELF loader for embedding. No kernel image or guest ld.so.

use std::collections::{BTreeMap, BTreeSet};
use std::ops::Range;

use relift_guest::{Mapping, ModulePlan};
use relift_objfile::{Binding, Machine, Object, RelocKind, SymbolKind, WordSize, elf};

use crate::program::{Placed, Role};

/// Reserve low memory for the null guard and typed host gates.
pub const BASE: u64 = 0x1_0000;

/// Single-module dynamic TLS resolver for SysV.
pub const TLS_RESOLVER: &str = "__tls_get_addr@GLIBC_2.3";

/// The SysV stdio variables hold opaque guest tokens, never host FILE pointers.
pub const STDIN: u64 = 0x800;
const STREAMS: u64 = 0x8000;
fn stream(name: &str) -> Option<u64> {
    [
        "stdin@GLIBC_2.2.5",
        "stdout@GLIBC_2.2.5",
        "stderr@GLIBC_2.2.5",
    ]
    .iter()
    .position(|&s| s == name)
    .map(|i| STREAMS + 8 * i as u64)
}

/// Validate and place one root, returning its analysis input and loader view.
///
/// # Errors
/// Refuses unbound imports, unsupported dynamic tags and invalid fixup or hook addresses.
pub fn plan(
    file: &[u8],
    gates: &BTreeMap<String, u64>,
    dependencies: &BTreeMap<String, Vec<String>>,
) -> Result<(Placed, ModulePlan), String> {
    let (mut o, seal) = elf::shared(file).map_err(|e| e.to_string())?;
    let x64 = o.machine == Machine::X86_64;
    if (!x64 && o.machine != Machine::Aarch64) || o.big_endian || o.word_size != WordSize::Bits64 {
        return Err("expected AArch64 or x86-64 little-endian ELF64".into());
    }
    let base = o
        .segments
        .iter()
        .map(|s| s.align)
        .max()
        .unwrap_or(0)
        .max(BASE);
    let high = o
        .segments
        .iter()
        .try_fold(0u64, |end, s| {
            s.addr.checked_add(s.mem_size).map(|v| v.max(end))
        })
        .ok_or("ELF segment extent overflow")?;
    if high == 0
        || high
            .checked_add(base)
            .is_none_or(|end| end > isize::MAX as u64)
        || o.segments.iter().any(|s| {
            !s.perm.read
                || (s.perm.write && s.perm.exec)
                || (s.align > 1 && !s.align.is_power_of_two())
        })
    {
        return Err("unsupported library segment size, permissions or alignment".into());
    }
    o.rebase(base).map_err(|e| e.to_string())?;
    o.entry = 0;
    let d = o.dynamic.as_ref().ok_or("missing dynamic section")?;
    if dependencies.len() != d.needed.len()
        || d.needed.iter().any(|name| !dependencies.contains_key(name))
    {
        return Err(format!("unbound dependencies: {:?}", d.needed));
    }
    let mut bindings = BTreeMap::new();
    let mut provided = Vec::new();
    for (soname, names) in dependencies {
        if names
            .iter()
            .any(|n| bindings.insert(n.clone(), soname).is_some())
        {
            return Err(format!("missing or ambiguous host binding for {soname}"));
        }
    }
    for s in &mut o.dynamic_symbols {
        if !s.defined
            && let Some((module, name)) = s.name.split_once('!')
        {
            if bindings.get(name).copied().map(String::as_str) != Some(module) {
                return Err(format!("unbound versioned import {}", s.name));
            }
            s.name = name.to_owned();
        }
    }
    let mut exports = BTreeMap::new();
    for s in o.exports().filter(|s| s.kind == SymbolKind::Function) {
        if !o.is_code(s.value)
            || (!x64 && s.value % 4 != 0)
            || exports.insert(s.name.clone(), s.value).is_some()
        {
            return Err(format!("invalid or ambiguous export {}", s.name));
        }
    }
    let mut has_streams = false;
    for s in o.imports() {
        if s.bind == Binding::Weak
            && !gates.contains_key(&s.name)
            && !bindings.contains_key(&s.name)
        {
            continue;
        }
        if x64
            && s.kind == SymbolKind::Object
            && stream(&s.name).is_some()
            && bindings
                .remove(&s.name)
                .is_some_and(|lib| lib == "libc.so.6")
        {
            has_streams = true;
            continue;
        }
        let resolver = x64 && s.name == TLS_RESOLVER && o.tls.is_some();
        if resolver {
            provided.push(s.name.clone());
        }
        if (!dependencies.is_empty() && bindings.remove(&s.name).is_none())
            || (!resolver && !gates.contains_key(&s.name))
            || !matches!(s.kind, SymbolKind::Function | SymbolKind::Other)
        {
            return Err(format!("unsupported import {}", s.name));
        }
    }
    if !bindings.is_empty() {
        return Err(format!("unused host bindings: {bindings:?}"));
    }
    let mut tls = Vec::new();
    let mut tls_offset = 0;
    if let Some(t) = &o.tls {
        let align = t.align.max(1);
        if !align.is_power_of_two() || align > BASE || t.file_size > t.mem_size {
            return Err("invalid PT_TLS".into());
        }
        tls_offset = if x64 {
            0
        } else {
            16u64.next_multiple_of(align) + t.addr % align
        };
        let len = t
            .mem_size
            .checked_add(tls_offset)
            .filter(|&n| n <= (isize::MAX as u64 / 16).saturating_sub(BASE))
            .and_then(|n| usize::try_from(n).ok())
            .ok_or("unmapped or overflowing PT_TLS")?;
        tls.try_reserve_exact(len)
            .map_err(|_| "cannot allocate TLS template")?;
        tls.resize(len, 0);
    }
    let mut seen = BTreeSet::new();
    for r in &o.relocations {
        let value = match r.kind {
            RelocKind::Relative => r.addend as u64,
            RelocKind::TlsModule
                if x64 && r.symbol.is_none() && r.addend == 0 && o.tls.is_some() =>
            {
                1
            }
            RelocKind::TlsThreadOffset if !x64 => {
                let value = match r.symbol {
                    Some(index) => {
                        o.dynamic_symbols
                            .get(index)
                            .filter(|s| s.defined && s.kind == SymbolKind::Tls)
                            .ok_or("invalid TLS symbol")?
                            .value
                    }
                    None => 0,
                };
                let off = value
                    .checked_add_signed(r.addend)
                    .and_then(|v| v.checked_add(tls_offset))
                    .ok_or("TLS relocation overflow")?;
                if off >= tls.len() as u64 {
                    return Err("TLS relocation outside PT_TLS".into());
                }
                off
            }
            RelocKind::JumpSlot | RelocKind::GlobalData if r.addend == 0 => {
                let s = o.relocation_symbol(r).ok_or("missing relocation symbol")?;
                let defs = if s.defined { &exports } else { gates };
                if !s.defined
                    && s.kind == SymbolKind::Object
                    && has_streams
                    && r.kind == RelocKind::GlobalData
                {
                    stream(&s.name).ok_or("invalid stream relocation")?
                } else if !s.defined && x64 && s.name == TLS_RESOLVER && !provided.is_empty() {
                    0x1000 + gates.len() as u64 * 4
                } else if !s.defined && s.bind == Binding::Weak && !gates.contains_key(&s.name) {
                    0
                } else {
                    *defs
                        .get(&s.name)
                        .ok_or_else(|| format!("unresolved {}", s.name))?
                }
            }
            _ => {
                return Err(format!(
                    "unsupported relocation {:?} at {:#x}",
                    r.kind, r.offset
                ));
            }
        };
        let segment = o
            .segments
            .iter_mut()
            .find(|s| s.perm.write && s.contains(r.offset))
            .ok_or("relocation outside writable segment")?;
        let at = (r.offset - segment.addr) as usize;
        if r.offset % 8 != 0 || at + 8 > segment.mem_size as usize || !seen.insert(r.offset) {
            return Err("invalid or duplicate relocation".into());
        }
        segment.data.resize(segment.data.len().max(at + 8), 0);
        segment.data[at..at + 8].copy_from_slice(&value.to_le_bytes());
    }
    let mut init: Vec<_> = d.init.into_iter().collect();
    init.extend(array(&o, d.init_array)?);
    let mut fini = array(&o, d.fini_array)?;
    fini.reverse();
    fini.extend(d.fini);
    if init
        .iter()
        .chain(&fini)
        .any(|&pc| !o.is_code(pc) || (!x64 && pc % 4 != 0))
    {
        return Err("invalid library initializer or finalizer".into());
    }
    if let Some(t) = &o.tls
        && t.file_size != 0
    {
        let data = o
            .read(t.addr, t.file_size as usize)
            .ok_or("unmapped PT_TLS")?;
        tls[tls_offset as usize..][..data.len()].copy_from_slice(data);
    }
    let mut mappings = mappings(&o, seal)?;
    if has_streams {
        mappings.insert(
            0,
            Mapping {
                range: STREAMS..STREAMS + 24,
                bytes: (STDIN..STDIN + 3).flat_map(u64::to_le_bytes).collect(),
                writable: true,
                executable: false,
            },
        );
    }
    let image = o.image(high).map_err(|e| e.to_string())?;
    let placed = Placed {
        name: "library".into(),
        role: Role::Library,
        paths: vec![],
        file: vec![],
        file_len: file.len(),
        align: base,
        object: o,
        image,
    };
    Ok((
        placed,
        ModulePlan {
            mappings,
            tls,
            tp_relative: vec![],
            entry: None,
            provided,
            init,
            fini,
            exports,
        },
    ))
}

fn array(o: &Object, pair: Option<(u64, u64)>) -> Result<Vec<u64>, String> {
    let Some((at, bytes)) = pair else {
        return Ok(vec![]);
    };
    if bytes % 8 != 0
        || at
            .checked_add(bytes)
            .is_none_or(|end| end > o.high().unwrap_or(0))
    {
        return Err("invalid ELF hook array".into());
    }
    (0..bytes)
        .step_by(8)
        .map(|i| o.read_u64(at + i).ok_or_else(|| "unmapped ELF hook".into()))
        .collect()
}

fn mappings(o: &Object, seal: Vec<Range<u64>>) -> Result<Vec<Mapping>, String> {
    let mut ranges = Vec::new();
    for range in seal {
        if range
            .end
            .checked_add(o.bias)
            .is_none_or(|end| end > o.high().unwrap_or(0))
        {
            return Err("invalid RELRO range".into());
        }
        ranges.push(range.start + o.bias..range.end + o.bias);
    }
    let mut out = Vec::new();
    for s in &o.segments {
        let mut cuts = BTreeSet::from([s.addr, s.addr + s.mem_size]);
        for range in &ranges {
            cuts.extend(
                [range.start, range.end]
                    .into_iter()
                    .filter(|&v| s.contains(v)),
            );
        }
        let cuts: Vec<_> = cuts.into_iter().collect();
        for pair in cuts.windows(2) {
            let offset = |addr| s.data.len().min((addr - s.addr) as usize);
            out.push(Mapping {
                range: pair[0]..pair[1],
                bytes: s.data[offset(pair[0])..offset(pair[1])].to_vec(),
                writable: s.perm.write && !ranges.iter().any(|r| r.contains(&pair[0])),
                executable: s.perm.exec,
            });
        }
    }
    Ok(out)
}
