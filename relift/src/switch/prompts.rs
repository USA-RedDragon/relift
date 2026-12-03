//! The Switch side of the button prompts (crate::prompts): files read from
//! the game's RomFS in the import, and its containers: `.zs` zstd frames
//! (with the dictionary `[prompts.switch] zstd_dictionary` names, as
//! `<pack>:<name>`), `.bfotf`/`.bfttf` font wrappers, and the resource size
//! table `[prompts.switch] size_table` names, whose entries are raised for
//! the files that grew.

use std::path::Path;

use relift_switch_formats::romfs::Romfs;
use relift_switch_formats::{bfttf, bntx, restbl, romfs_image, zs};

use crate::import::BoxError;
use crate::prompts::{Container, Files};

/// The game's RomFS with its containers.
pub struct RomfsFiles {
    romfs: Romfs,
    dictionary: Option<Vec<u8>>,
    size_table: Option<String>,
}

impl RomfsFiles {
    /// The RomFS of `import`, with the settings of `[prompts.switch]`.
    ///
    /// # Errors
    ///
    /// The import has no RomFS, it cannot be read, or the dictionary is missing.
    pub fn open(import: &Path, settings: Option<&toml::Table>) -> Result<RomfsFiles, BoxError> {
        let found = romfs_image::find(import).ok_or("[prompts]: the import has no romfs")?;
        let romfs = Romfs::open(romfs_image::open(found.path())?)?;
        let get = |k: &str| {
            settings
                .and_then(|t| t.get(k))
                .and_then(toml::Value::as_str)
        };
        let mut files = RomfsFiles {
            romfs,
            dictionary: None,
            size_table: get("size_table").map(str::to_string),
        };
        if let Some(d) = get("zstd_dictionary") {
            let (pack, name) = d
                .split_once(':')
                .ok_or("[prompts.switch]: zstd_dictionary is <pack>:<name>")?;
            let pack = zs::decompress(&files.read(pack)?, None)?;
            files.dictionary = Some(zs::sarc_file(&pack, name)?.to_vec());
        }
        Ok(files)
    }

    fn read(&self, path: &str) -> Result<Vec<u8>, BoxError> {
        let f = self
            .romfs
            .files()
            .iter()
            .find(|f| f.path == path)
            .ok_or_else(|| format!("[prompts]: {path}: no such file in the romfs"))?;
        let mut out = Vec::with_capacity(f.size as usize);
        self.romfs.copy_file(f, &mut out)?;
        Ok(out)
    }

    fn unzs(&self, path: &str, raw: &[u8]) -> Result<Vec<u8>, BoxError> {
        zs::decompress(raw, self.dictionary.as_deref())
            .or_else(|_| zs::decompress(raw, None))
            .map_err(|e| format!("{path}: {e}").into())
    }
}

struct Wrap {
    zs: bool,
    key: Option<u32>,
}

impl Container for Wrap {
    fn wrap(&self, content: &[u8]) -> Vec<u8> {
        let inner = match self.key {
            Some(k) => bfttf::encode(content, k),
            None => content.to_vec(),
        };
        if self.zs {
            zs::raw_frame(&inner)
        } else {
            inner
        }
    }

    fn runs(&self, at: usize, bytes: &[u8]) -> Vec<(usize, Vec<u8>)> {
        let (at, bytes) = match self.key {
            Some(k) => {
                let k = k.to_le_bytes();
                (
                    at + 8,
                    bytes
                        .iter()
                        .enumerate()
                        .map(|(i, b)| b ^ k[(at + i) % 4])
                        .collect(),
                )
            }
            None => (at, bytes.to_vec()),
        };
        if self.zs {
            zs::raw_runs(at, &bytes)
        } else {
            vec![(at, bytes)]
        }
    }
}

fn font_ext(path: &str) -> bool {
    let p = path.strip_suffix(".zs").unwrap_or(path);
    p.ends_with(".bfotf") || p.ends_with(".bfttf")
}

fn texture(path: &str, content: &[u8], name: &str) -> Result<bntx::Texture, BoxError> {
    bntx::textures(content)
        .map_err(|e| format!("{path}: {e}"))?
        .into_iter()
        .find(|t| t.name == name)
        .ok_or_else(|| format!("{path}: no texture {name}").into())
}

impl Files for RomfsFiles {
    fn loaded_starts(&self, _path: &str, content: &[u8]) -> Vec<u32> {
        let mut v = vec![0];
        if let Some(d) = bntx::data_start(content) {
            v.push(d as u32);
        }
        v
    }

    fn texture_size(&self, path: &str, content: &[u8], name: &str) -> Result<(u32, u32), BoxError> {
        let t = texture(path, content, name)?;
        Ok((t.width, t.height))
    }

    fn texture_pixels(&self, path: &str, content: &[u8], name: &str) -> Result<Vec<u8>, BoxError> {
        let t = texture(path, content, name)?;
        let one = t.decode_bc4(content).map_err(|e| format!("{path}: {e}"))?;
        Ok(one.iter().flat_map(|&v| [v, v, v, 255]).collect())
    }

    fn texture_runs(
        &self,
        path: &str,
        content: &[u8],
        name: &str,
        rgba: &[u8],
    ) -> Result<Vec<(usize, Vec<u8>)>, BoxError> {
        let t = texture(path, content, name)?;
        Ok(t.encode(rgba, None).map_err(|e| format!("{path}: {e}"))?)
    }

    fn open(&self, path: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError> {
        let raw = self.read(path)?;
        let zs = path.ends_with(".zs");
        let content = if zs { self.unzs(path, &raw)? } else { raw };
        let (content, key) = if font_ext(path) {
            (
                bfttf::decode(&content).map_err(|e| format!("{path}: {e}"))?,
                bfttf::key(&content),
            )
        } else {
            (content, None)
        };
        Ok((content, Box::new(Wrap { zs, key })))
    }

    fn also(&self, grown: &[(String, i64)]) -> Result<Vec<(String, Vec<u8>)>, BoxError> {
        let Some(table_path) = &self.size_table else {
            return Ok(Vec::new());
        };
        let raw = self.read(table_path)?;
        let mut table = self.unzs(table_path, &raw)?;
        let mut changed = false;
        for (path, by) in grown {
            let by = u32::try_from((*by).max(0)).map_err(|_| format!("{path}: grew past 4 GiB"))?;
            let entry = path.strip_suffix(".zs").unwrap_or(path);
            if let Some(t) = restbl::raise(&table, entry, by)? {
                table = t;
                changed = true;
            }
        }
        Ok(if changed {
            vec![(table_path.clone(), zs::raw_frame(&table))]
        } else {
            Vec::new()
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_runs_bytes_land_where_the_wrapped_file_has_them() {
        let content: Vec<u8> = (0..300_000u32).map(|i| (i % 251) as u8).collect();
        let w = Wrap {
            zs: true,
            key: Some(0x1234_5678),
        };
        let mut changed = content.clone();
        changed[200_000..200_002].copy_from_slice(&[0xAB, 0xCD]);
        let mut file = w.wrap(&content);
        for (at, b) in w.runs(200_000, &[0xAB, 0xCD]) {
            file[at..at + b.len()].copy_from_slice(&b);
        }
        assert_eq!(file, w.wrap(&changed));
    }
}
