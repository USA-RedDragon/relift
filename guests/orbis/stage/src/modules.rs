use std::collections::BTreeMap;
use std::ffi::OsString;
use std::path::Path;

use relift_orbis::{Import, Program, ProgramError};
use relift_orbis_formats::{
    elf::{Dynamic, PT_LOAD, PT_SCE_RELRO, Symbol, r},
    names, nid,
};
use relift_stage::BoxError;

pub(super) fn load(main: &Program, app: &Path) -> Result<(Vec<Program>, Vec<OsString>), BoxError> {
    let dir = match app.join("sce_module").read_dir() {
        Ok(dir) => dir,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok((Vec::new(), Vec::new())),
        Err(e) => return Err(e.into()),
    };
    let mut files = Vec::new();
    for entry in dir {
        let entry = entry?;
        let path = entry.path();
        if entry.file_type()?.is_file()
            && path
                .extension()
                .is_some_and(|ext| ext == "prx" || ext == "sprx")
        {
            files.push(path);
        }
    }
    files.sort_unstable();
    let mut end = end_of(main)?;
    let mut modules = Vec::new();
    let mut encrypted = Vec::new();
    for path in files {
        let mut p = match Program::parse_at(&std::fs::read(&path)?, end) {
            Ok(p) => p,
            Err(ProgramError::Encrypted) => {
                encrypted.push(
                    path.file_name()
                        .ok_or("missing bundled module file name")?
                        .to_owned(),
                );
                continue;
            }
            Err(e) => return Err(e.into()),
        };
        if !p.elf.is_module() || p.base < end {
            return Err("invalid placement of bundled Orbis module".into());
        }
        end = end_of(&p)?;
        p.ps5 = main.ps5;
        modules.push(p);
    }
    Ok((modules, encrypted))
}

fn end_of(p: &Program) -> Result<u64, BoxError> {
    p.base
        .checked_add(p.image.len().try_into()?)
        .ok_or_else(|| "invalid Orbis image range".into())
}

type Key = (u64, String, String);

pub(super) fn bind(main: &mut Program, modules: &mut [Program]) -> Result<DataBindings, BoxError> {
    let data = if main.ps5 {
        bind_objects(main, modules)?
    } else {
        DataBindings::default()
    };
    let mut exports = BTreeMap::<Key, Option<u64>>::new();
    for p in std::iter::once(&*main).chain(modules.iter()) {
        let Some(d) = &p.elf.dynamic else { continue };
        let Some(owner) = &d.module else { continue };
        for exp in d.exports() {
            let Some(library) = exp.library else { continue };
            if exp.nid.module != owner.id {
                continue;
            }
            let addr = exp
                .symbol
                .value
                .checked_add(p.bias)
                .ok_or("invalid Orbis export")?;
            if exp.symbol.kind != 2 || !p.is_code(addr) {
                continue;
            }
            exports
                .entry((exp.nid.nid, library.into(), owner.name.clone()))
                .and_modify(|current| {
                    if *current != Some(addr) {
                        *current = None;
                    }
                })
                .or_insert(Some(addr));
        }
    }
    for p in std::iter::once(main).chain(modules) {
        let mut remaining = Vec::new();
        for imp in std::mem::take(&mut p.imports) {
            if let Some(addr) = target(&exports, &imp)? {
                let end = imp.slot.checked_add(8).ok_or("invalid Orbis import slot")?;
                if !p.elf.segments.iter().any(|s| {
                    matches!(
                        s.kind,
                        relift_orbis_formats::elf::PT_LOAD
                            | relift_orbis_formats::elf::PT_SCE_RELRO
                    ) && s.vaddr.checked_add(p.bias).is_some_and(|start| {
                        start <= imp.slot
                            && start.checked_add(s.memsz).is_some_and(|limit| end <= limit)
                    })
                }) {
                    return Err("bundled Orbis import slot is not mapped".into());
                }
                let slot = imp
                    .slot
                    .checked_sub(p.base)
                    .and_then(|v| usize::try_from(v).ok())
                    .and_then(|at| p.image.get_mut(at..))
                    .and_then(|tail| tail.get_mut(..8))
                    .ok_or("bundled Orbis import slot is outside its image")?;
                slot.copy_from_slice(&addr.to_le_bytes());
            } else {
                remaining.push(imp);
            }
        }
        p.imports = remaining;
    }
    Ok(data)
}

#[derive(Clone, Copy, PartialEq, Eq)]
struct Object {
    addr: u64,
    size: u64,
}

const GUARD_SIZE: u64 = 64;

fn mapped(p: &Program, addr: u64, size: u64) -> bool {
    addr.checked_add(size).is_some_and(|end| {
        p.elf.segments.iter().any(|s| {
            matches!(s.kind, PT_LOAD | PT_SCE_RELRO)
                && s.vaddr.checked_add(p.bias).is_some_and(|start| {
                    start <= addr && start.checked_add(s.memsz).is_some_and(|limit| end <= limit)
                })
        })
    })
}

fn object_exports(main: &Program, modules: &[Program]) -> BTreeMap<Key, Option<Object>> {
    let mut exports = BTreeMap::<Key, Option<Object>>::new();
    for p in std::iter::once(main).chain(modules) {
        let Some(d) = &p.elf.dynamic else { continue };
        let Some(owner) = &d.module else { continue };
        for exp in d.exports() {
            let Some(library) = exp.library else { continue };
            if exp.symbol.kind != 1 || exp.nid.module != owner.id {
                continue;
            }
            let size = exp.symbol.size;
            let addr = exp.symbol.value.checked_add(p.bias);
            let object = addr
                .filter(|a| mapped(p, *a, size.max(1)))
                .map(|addr| Object { addr, size });
            exports
                .entry((exp.nid.nid, library.into(), owner.name.clone()))
                .and_modify(|old| {
                    if *old != object {
                        *old = None;
                    }
                })
                .or_insert(object);
        }
    }
    exports
}

fn object_key(d: &Dynamic, sym: &Symbol) -> Option<Key> {
    let n = sym.nid?;
    let lib = d.import_libs.iter().find(|l| l.id == n.library)?;
    let module = d.needed_modules.iter().find(|m| m.id == n.module)?;
    Some((n.nid, lib.name.clone(), module.name.clone()))
}

fn object_name(sym: &Symbol, key: Option<&Key>) -> String {
    let name = sym
        .nid
        .and_then(|n| names::name(n.nid))
        .unwrap_or(&sym.name);
    key.map_or_else(
        || name.to_owned(),
        |(_, lib, module)| format!("{name} ({lib}/{module})"),
    )
}

#[derive(Debug, Default)]
pub(super) struct DataBindings {
    pub guard: Option<u64>,
    pub progname: Option<u64>,
    pub missing: Vec<(u64, u64, String)>,
}

fn reserve(next: &mut u64, size: u64) -> Result<u64, BoxError> {
    let addr = *next;
    *next = addr
        .checked_add(size)
        .ok_or("invalid PS5 data page range")?;
    Ok(addr)
}

type MissingKey = (Option<Key>, Option<(usize, String)>);

struct MissingObject {
    lo: i128,
    hi: i128,
    name: String,
    base: u64,
}

enum Target {
    Resolved(u64),
    Missing(MissingKey, i64),
}

fn bind_objects(main: &mut Program, modules: &mut [Program]) -> Result<DataBindings, BoxError> {
    let exports = object_exports(main, modules);
    let guard_nid = nid::nid("__stack_chk_guard");
    let name_nid = nid::nid("__progname");
    let high = std::iter::once(&*main)
        .chain(modules.iter())
        .try_fold(0, |high, p| end_of(p).map(|end| high.max(end)))?;
    let mut next = high
        .checked_add(super::PAGE - 1)
        .ok_or("invalid PS5 data placement")?
        & !(super::PAGE - 1);
    let mut data = DataBindings::default();
    let mut missing = BTreeMap::<MissingKey, MissingObject>::new();
    let mut patches = Vec::new();
    for (image, p) in std::iter::once(&*main).chain(modules.iter()).enumerate() {
        let mut writes = BTreeMap::new();
        let Some(d) = &p.elf.dynamic else {
            patches.push(writes);
            continue;
        };
        let mut occupied: Vec<_> = d
            .rela
            .iter()
            .chain(&d.jmprel)
            .filter(|rel| rel.kind != 0)
            .collect();
        occupied.sort_unstable_by_key(|rel| rel.offset);
        for rel in d.rela.iter().chain(&d.jmprel) {
            let Some(sym) = d.symbols.get(rel.sym as usize) else {
                continue;
            };
            if sym.defined()
                || (sym.kind != 1
                    && !sym
                        .nid
                        .is_some_and(|n| n.nid == guard_nid || n.nid == name_nid))
            {
                continue;
            }
            let key = object_key(d, sym);
            let name = || object_name(sym, key.as_ref());
            let kernel = key
                .as_ref()
                .filter(|(_, lib, module)| lib == "libkernel" && module == "libkernel")
                .map(|(n, _, _)| *n);
            let is_guard = kernel == Some(guard_nid);
            let is_name = kernel == Some(name_nid);
            if sym.kind != 1 {
                if is_guard || is_name {
                    return Err(format!("PS5 data import {} requires STT_OBJECT", name()).into());
                }
                continue;
            }
            let addend = match rel.kind {
                r::GLOB_DAT => 0,
                r::X86_64_64 => rel.addend,
                _ => return Err(format!("unsupported PS5 data relocation for {}", name()).into()),
            };
            let obj = if is_guard || is_name {
                let (ptr, size) = if is_guard {
                    (&mut data.guard, GUARD_SIZE)
                } else {
                    (&mut data.progname, 8)
                };
                let addr = match *ptr {
                    Some(addr) => addr,
                    None => *ptr.insert(reserve(&mut next, super::PAGE)?),
                };
                Some(Object { addr, size })
            } else {
                match key.as_ref().and_then(|k| exports.get(k)) {
                    Some(Some(obj)) => Some(*obj),
                    Some(None) => {
                        return Err(
                            format!("invalid or ambiguous PS5 data export for {}", name()).into(),
                        );
                    }
                    None => None,
                }
            };
            let first = occupied.partition_point(|r| r.offset < rel.offset.saturating_sub(7));
            if occupied[first..]
                .iter()
                .take_while(|r| r.offset.saturating_sub(rel.offset) < 8)
                .any(|r| *r != rel)
            {
                return Err(format!("conflicting PS5 data relocation for {}", name()).into());
            }
            let value = if let Some(obj) = obj {
                if sym.size > obj.size {
                    return Err(format!(
                        "PS5 data export size {} is smaller than import size {} for {}",
                        obj.size,
                        sym.size,
                        name()
                    )
                    .into());
                }
                Target::Resolved(
                    obj.addr
                        .checked_add_signed(addend)
                        .ok_or_else(|| format!("invalid PS5 data addend for {}", name()))?,
                )
            } else {
                let id = (
                    key.clone(),
                    key.is_none().then(|| (image, sym.name.clone())),
                );
                let object = missing.entry(id.clone()).or_insert_with(|| MissingObject {
                    lo: 0,
                    hi: 1,
                    name: name().replace(char::is_control, "?"),
                    base: 0,
                });
                object.lo = object.lo.min(i128::from(addend));
                object.hi = object
                    .hi
                    .max(i128::from(sym.size.max(1)))
                    .max(i128::from(addend) + 1);
                Target::Missing(id, addend)
            };
            let slot = rel
                .offset
                .checked_add(p.bias)
                .filter(|a| mapped(p, *a, 8))
                .ok_or_else(|| format!("unmapped PS5 data relocation for {}", name()))?;
            writes.insert(slot, value);
        }
        patches.push(writes);
    }
    let page = i128::from(super::PAGE);
    for object in missing.values_mut() {
        let lo = object.lo.div_euclid(page) * page;
        let hi = (object.hi + page - 1).div_euclid(page) * page;
        let size = u64::try_from(hi - lo)?;
        let addr = reserve(&mut next, size)?;
        object.base = addr
            .checked_add(u64::try_from(-lo)?)
            .ok_or("invalid PS5 missing data base")?;
        data.missing.push((addr, size, object.name.clone()));
    }
    for (p, writes) in std::iter::once(main).chain(modules.iter_mut()).zip(patches) {
        for (&slot, target) in &writes {
            let value = match target {
                Target::Resolved(value) => *value,
                Target::Missing(id, addend) => missing[id]
                    .base
                    .checked_add_signed(*addend)
                    .ok_or("invalid PS5 missing data addend")?,
            };
            let offset = usize::try_from(
                slot.checked_sub(p.base)
                    .ok_or("PS5 data slot below image")?,
            )?;
            p.image
                .get_mut(offset..)
                .and_then(|tail| tail.get_mut(..8))
                .ok_or("PS5 data slot outside image")?
                .copy_from_slice(&value.to_le_bytes());
        }
        p.imports.retain(|i| !writes.contains_key(&i.slot));
    }
    Ok(data)
}

fn target(exports: &BTreeMap<Key, Option<u64>>, imp: &Import) -> Result<Option<u64>, BoxError> {
    let (Some(library), Some(module)) = (&imp.library, &imp.module) else {
        return Ok(None);
    };
    match exports.get(&(imp.nid.nid, library.clone(), module.clone())) {
        None => Ok(None),
        Some(Some(addr)) => Ok(Some(*addr)),
        Some(None) => Err("ambiguous exact match for an Orbis import".into()),
    }
}
