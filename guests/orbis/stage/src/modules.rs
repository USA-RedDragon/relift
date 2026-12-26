use std::collections::BTreeMap;
use std::path::Path;

use relift_orbis::{Import, Program, ProgramError};
use relift_stage::BoxError;

pub(super) fn load(main: &Program, app: &Path) -> Result<(Vec<Program>, usize), BoxError> {
    let dir = match app.join("sce_module").read_dir() {
        Ok(dir) => dir,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok((Vec::new(), 0)),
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
    let mut encrypted = 0;
    for path in files {
        let mut p = match Program::parse_at(&std::fs::read(path)?, end) {
            Ok(p) => p,
            Err(ProgramError::Encrypted) => {
                encrypted += 1;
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

pub(super) fn bind(main: &mut Program, modules: &mut [Program]) -> Result<(), BoxError> {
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
    Ok(())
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
