//! The outlines of each module, kept between builds: an unchanged module
//! is not outlined again at all, and a guest that changes a few functions
//! can outline again only those ([`relift_analyze::rediscover`]).

use std::path::Path;

use relift_analyze::{Analysis, Layout};
use relift_guest::{Frontend, Module};

use crate::{BoxError, sha256};

/// The key of a cached layout: the lifting code's hash `tool` and
/// everything of the module that discovery reads. A module without entry
/// registers keys as it did before they existed.
pub fn key(tool: &[u8; 32], m: &Module) -> String {
    let mut all = tool.to_vec();
    all.extend_from_slice(m.name.as_bytes());
    all.push(0);
    all.extend_from_slice(&sha256(&m.image));
    all.extend_from_slice(&m.base.to_le_bytes());
    all.extend_from_slice(format!("{:?}", (&m.sections, &m.roots, &m.pads)).as_bytes());
    if m.entry_regs != relift_guest::EntryRegs::default() {
        all.extend_from_slice(format!("{:?}", m.entry_regs).as_bytes());
    }
    sha256(&all).iter().map(|b| format!("{b:02x}")).collect()
}

/// The cached layout at `path` when its key is `key`.
pub fn read(path: &Path, key: &str) -> Option<Layout> {
    let z = std::fs::read(path).ok()?;
    let bytes = zstd::decode_all(z.as_slice()).ok()?;
    let (k, l) = relift_analyze::from_bytes(&bytes).ok()?;
    (k == key).then_some(l)
}

/// Writes `l` to `path` under `key`.
///
/// # Errors
///
/// The file cannot be written.
pub fn write(path: &Path, key: &str, l: &Layout) -> Result<(), BoxError> {
    let bytes = relift_analyze::to_bytes(l, key);
    let z = zstd::encode_all(bytes.as_slice(), 3)?;
    if let Some(d) = path.parent() {
        std::fs::create_dir_all(d)?;
    }
    relift_cache::write_if_changed(path, &z)?;
    Ok(())
}

/// [`relift_analyze::discover`] of `module` through the cache at `path`:
/// the outlines come from it when the module is as it was, else discovery
/// runs and keeps them there. Gives the analysis and whether it came from
/// the cache.
///
/// # Errors
///
/// The cache cannot be written.
pub fn discover(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    tool: &[u8; 32],
    path: &Path,
) -> Result<(Analysis, bool), BoxError> {
    let key = key(tool, module);
    if let Some(l) = read(path, &key) {
        return Ok((l.lift(fe, module), true));
    }
    let l = relift_analyze::outline_with(fe, module, &mut |_| {});
    write(path, &key, &l)?;
    Ok((l.lift(fe, module), false))
}

/// The superset functions of `module` over its outlines `hot`
/// ([`relift_analyze::total::superset`]) through the cache at `path`, from
/// it when the module and `hot` are as they were. Gives whether they came
/// from the cache.
///
/// # Errors
///
/// The cache cannot be written.
pub fn superset(
    fe: &(dyn Frontend + Sync),
    module: &Module,
    hot: &Layout,
    tool: &[u8; 32],
    path: &Path,
) -> Result<(relift_analyze::total::Superset, bool), BoxError> {
    let key = superset_key(&key(tool, module), hot);
    if let Some(layout) = read(path, &key) {
        return Ok((relift_analyze::total::Superset { layout, roots: 0 }, true));
    }
    let s = relift_analyze::total::superset(fe, module, hot);
    write(path, &key, &s.layout)?;
    Ok((s, false))
}

/// The key of the superset over the hot outlines `hot` of a module whose
/// key is `module_key`.
pub fn superset_key(module_key: &str, hot: &Layout) -> String {
    let mut h = std::hash::DefaultHasher::new();
    for o in hot.functions.values() {
        std::hash::Hash::hash(&(o.entry, &o.runs), &mut h);
    }
    format!("cold {module_key} {:016x}", std::hash::Hasher::finish(&h))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::BTreeMap;

    #[test]
    fn the_same_input_writes_the_same_frame() {
        let m = Module {
            name: "m".into(),
            base: 0x1000,
            image: vec![1, 2, 3, 4],
            sections: Vec::new(),
            roots: Vec::new(),
            pads: Vec::new(),
            entry_regs: Default::default(),
        };
        let hot = Layout {
            functions: BTreeMap::new(),
        };
        let dir = std::env::temp_dir().join(format!("relift-outlines-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        let mut frames = Vec::new();
        for i in 0..2 {
            // A new hasher state per round: a key made from random state would differ.
            let key = superset_key(&key(&[5; 32], &m), &hot);
            let path = dir.join(format!("{i}.zst"));
            write(&path, &key, &hot).unwrap();
            frames.push(std::fs::read(&path).unwrap());
        }
        std::thread::spawn({
            let (m, hot, a) = (m, hot, frames[0].clone());
            let dir = dir.clone();
            move || {
                let key = superset_key(&key(&[5; 32], &m), &hot);
                write(&dir.join("t.zst"), &key, &hot).unwrap();
                assert_eq!(std::fs::read(dir.join("t.zst")).unwrap(), a);
            }
        })
        .join()
        .unwrap();
        assert_eq!(frames[0], frames[1]);
        std::fs::remove_dir_all(&dir).unwrap();
    }

    #[test]
    fn entry_registers_change_the_key() {
        let mut m = Module {
            name: "m".into(),
            base: 0x1000,
            image: vec![1, 2, 3, 4],
            sections: Vec::new(),
            roots: Vec::new(),
            pads: Vec::new(),
            entry_regs: relift_guest::EntryRegs::default(),
        };
        let plain = key(&[5; 32], &m);
        m.entry_regs.all.push((relift_ir::Reg(2), 0x8000));
        let with = key(&[5; 32], &m);
        assert_ne!(plain, with);
        m.entry_regs.all[0].1 = 0x8008;
        assert_ne!(key(&[5; 32], &m), with);
    }
}
