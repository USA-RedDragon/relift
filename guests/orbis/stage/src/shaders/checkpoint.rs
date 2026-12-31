use super::{BoxError, Program, Shaders, discover, file_loads};
use serde::{Deserialize, Serialize};
use sha2::{Digest, Sha256};
use std::io::Read;
use std::path::Path;

#[derive(Serialize, Deserialize)]
pub(super) struct Snapshot {
    pub(super) source: String,
    pub(super) bindings: String,
    pub(super) widths: Vec<u8>,
    pub(super) summary: String,
    pub(super) cos: bool,
    pub(super) trig: bool,
    warnings: Vec<String>,
}

fn compiler() -> std::io::Result<[u8; 32]> {
    let mut file = std::fs::File::open("/proc/self/exe")?;
    let mut hash = Sha256::new();
    let mut buffer = vec![0; 128 * 1024];
    loop {
        let n = file.read(&mut buffer)?;
        if n == 0 {
            return Ok(hash.finalize().into());
        }
        hash.update(&buffer[..n]);
    }
}

fn key<'a>(
    programs: impl Iterator<Item = &'a Program>,
    compiler: [u8; 32],
    version: &str,
    flags: &str,
) -> Result<Option<[u8; 32]>, BoxError> {
    let mut hash = Sha256::new();
    hash.update(b"relift-ps5-shaders-v1");
    hash.update(compiler);
    for field in [version, flags] {
        hash.update(field.len().to_le_bytes());
        hash.update(field.as_bytes());
    }
    for p in programs {
        if !p.ps5 {
            return Ok(None);
        }
        let loads = file_loads(p)?;
        hash.update(loads.len().to_le_bytes());
        for (address, data) in loads {
            hash.update(address.to_le_bytes());
            hash.update(data.len().to_le_bytes());
            hash.update(data);
        }
        hash.update(p.bias.to_le_bytes());
        let relocations = p.elf.dynamic.as_ref().map_or(&[][..], |d| &d.rela[..]);
        hash.update(relocations.len().to_le_bytes());
        for r in relocations {
            hash.update(r.offset.to_le_bytes());
            hash.update(r.kind.to_le_bytes());
            hash.update(r.sym.to_le_bytes());
            hash.update(r.addend.to_le_bytes());
        }
    }
    Ok(Some(hash.finalize().into()))
}

fn seal(key: [u8; 32], data: &[u8]) -> [u8; 32] {
    Sha256::new()
        .chain_update(key)
        .chain_update(data)
        .finalize()
        .into()
}

fn read(path: &Path, key: [u8; 32]) -> Option<Snapshot> {
    let bytes = std::fs::read(path).ok()?;
    let (digest, data) = bytes.split_at_checked(32)?;
    if digest != seal(key, data) {
        return None;
    }
    serde_json::from_slice(data).ok()
}

impl Shaders {
    pub(crate) fn whole<'a>(
        programs: impl Iterator<Item = &'a Program> + Clone,
        out: &Path,
        packed: Option<&Path>,
        on_hit: impl FnOnce(),
    ) -> Result<Self, BoxError> {
        let path = out.join("ps5-shaders.v1");
        let key = if packed.is_some() {
            if programs.clone().any(|p| !p.ps5) {
                return Err("packed graphics require PS5 modules".into());
            }
            if let Err(e) = std::fs::remove_file(&path)
                && e.kind() != std::io::ErrorKind::NotFound
            {
                return Err(e.into());
            }
            None
        } else if let Ok(id) = compiler() {
            key(
                programs.clone(),
                id,
                env!("CARGO_PKG_VERSION"),
                "ps5 --dev --emit.exec native RELIFT_ORBIS_WHOLE=1",
            )?
        } else {
            None
        };
        if let Some(saved) = key.and_then(|k| read(&path, k)) {
            on_hit();
            for warning in &saved.warnings {
                eprintln!("{warning}");
            }
            return Ok(Self {
                saved: Some(saved),
                ..Self::default()
            });
        }
        let mut shaders = Self::default();
        for p in programs {
            if p.ps5 {
                discover(p, &mut shaders, None)?;
            } else {
                shaders.ci.discover(p, &mut shaders.compute)?;
            }
        }
        if let Some(dir) = packed {
            shaders.graphics.packed_files(dir)?;
        }
        let Some(key) = key else {
            return Ok(shaders);
        };
        let mut source = String::new();
        let bindings = shaders.emit(&mut source)?;
        shaders.warnings.extend(shaders.graphics.warnings());
        let saved = Snapshot {
            source,
            bindings,
            widths: shaders.width_witness()?,
            summary: shaders.live_summary(),
            cos: shaders.has_cos_table(),
            trig: shaders.has_trig(),
            warnings: shaders.warnings,
        };
        let mut bytes = vec![0; 32];
        serde_json::to_writer(&mut bytes, &saved)?;
        let (digest, data) = bytes.split_at_mut(32);
        digest.copy_from_slice(&seal(key, data));
        if let Err(e) = relift_cache::write_if_changed(&path, &bytes) {
            eprintln!("warning: PS5 shader checkpoint not saved: {e}");
        }
        Ok(Self {
            saved: Some(saved),
            ..Self::default()
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use relift_orbis_formats::synth::{self, Spec};

    #[test]
    fn checkpoint_binds_compiler_mode_version_loads_and_relocations() {
        let elf = synth::build(&Spec {
            ps5_tags: true,
            ..Spec::default()
        });
        let mut p = Program::parse(&elf).unwrap();
        let mut other = Program::parse(&elf).unwrap();
        let id = |p: &Program| {
            key([p].into_iter(), [1; 32], "1", "native")
                .unwrap()
                .unwrap()
        };
        let original = id(&p);
        for (compiler, version, flags) in [
            ([2; 32], "1", "native"),
            ([1; 32], "2", "native"),
            ([1; 32], "1", "both"),
        ] {
            assert_ne!(
                key([&p].into_iter(), compiler, version, flags).unwrap(),
                Some(original)
            );
        }
        other.image[0] ^= 1;
        assert_ne!(id(&other), original);
        let ordered = |a, b| key([a, b].into_iter(), [1; 32], "1", "native").unwrap();
        assert_ne!(ordered(&p, &other), ordered(&other, &p));
        p.elf.dynamic.as_mut().unwrap().rela[0].offset ^= 8;
        assert_ne!(id(&p), original);
        p.ps5 = false;
        assert_eq!(key([&p].into_iter(), [1; 32], "1", "native").unwrap(), None);
    }
}
