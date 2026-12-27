//! The outlines of each module, kept between builds: an unchanged module
//! is not outlined again at all, and a guest that changes a few functions
//! can outline again only those ([`relift_analyze::rediscover`]).

use std::io::{Read as _, Seek as _, SeekFrom, Write as _};
use std::path::Path;

use relift_analyze::{Analysis, Layout};
use relift_guest::{Frontend, Module};
use sha2::{Digest as _, Sha256};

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

/// Reads a layout and its guest-specific auxiliary data from one checkpoint.
pub fn read_checkpoint(path: &Path, key: &str) -> Option<(Layout, Vec<u8>)> {
    let mut file = std::fs::File::open(path).ok()?;
    let mut header = [0; 68];
    file.read_exact(&mut header).ok()?;
    if &header[..4] != b"RLC2" || header[4..36] != sha256(key.as_bytes()) {
        return None;
    }
    let mut hash = Sha256::new();
    let mut chunk = [0; 32 * 1024];
    loop {
        let n = file.read(&mut chunk).ok()?;
        if n == 0 {
            break;
        }
        hash.update(&chunk[..n]);
    }
    if hash.finalize()[..] != header[36..] {
        return None;
    }
    file.seek(SeekFrom::Start(header.len() as u64)).ok()?;
    let bytes = zstd::decode_all(file).ok()?;
    let (head, body) = bytes.split_at_checked(8)?;
    let size = usize::try_from(u64::from_le_bytes(head.try_into().ok()?)).ok()?;
    let (outline, extra) = body.split_at_checked(size)?;
    let (stored, layout) = relift_analyze::from_bytes(outline).ok()?;
    (key == stored).then(|| (layout, extra.to_vec()))
}

/// Atomically publishes a layout and its guest-specific auxiliary data.
///
/// # Errors
///
/// Compression or publication failed.
pub fn write_checkpoint(
    path: &Path,
    key: &str,
    layout: &Layout,
    extra: &[u8],
) -> Result<(), BoxError> {
    let outline = relift_analyze::to_bytes(layout, key);
    let mut frame = Vec::from(*b"RLC2");
    frame.extend_from_slice(&sha256(key.as_bytes()));
    frame.resize(68, 0);
    let mut enc = zstd::stream::Encoder::new(frame, 3)?;
    enc.include_checksum(true)?;
    enc.write_all(&(outline.len() as u64).to_le_bytes())?;
    enc.write_all(&outline)?;
    enc.write_all(extra)?;
    let mut frame = enc.finish()?;
    let hash = sha256(&frame[68..]);
    frame[36..68].copy_from_slice(&hash);
    if let Some(dir) = path.parent() {
        std::fs::create_dir_all(dir)?;
    }
    relift_cache::write_if_changed(path, &frame)?;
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
