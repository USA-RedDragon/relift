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
    plugin: Option<Plugin>,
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
            plugin: None,
        };
        if let Some(c) = settings.and_then(|t| t.get("container")) {
            let command: Vec<String> = c
                .as_array()
                .and_then(|a| {
                    a.iter()
                        .map(|v| v.as_str().map(str::to_string))
                        .collect::<Option<Vec<_>>>()
                })
                .filter(|v| v.first().is_some_and(|p| !p.is_empty()))
                .ok_or("[prompts.switch]: container is a command, [\"program\", \"arg\"...]")?;
            files.plugin = Some(Plugin {
                command,
                romfs: found.path().to_path_buf(),
                work: std::env::temp_dir().join(format!(
                    "relift-prompts-{}-{}",
                    std::process::id(),
                    std::time::SystemTime::now()
                        .duration_since(std::time::UNIX_EPOCH)?
                        .as_nanos()
                )),
                also: Default::default(),
            });
        }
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

/// A project's own container plug-in (`[prompts.switch] container = [command...]`): an executable run at build time
/// that unwraps and rewraps a member of a file the game's RomFS holds, named `<file>#<member>` in the table.
///
/// `<command...> unwrap <romfs> <file> <member> <out>` writes the member's content to `<out>`;
/// `<command...> wrap <romfs> <file> <member> <content> <out>` writes the served replacement of `<file>` (a
/// `.rlsplice` file) holding the new content. Both print `{"content_at": n}` on stdout: content byte i is byte
/// n + i of the replacement. A failure exits non-zero and says why on stderr.
struct Plugin {
    command: Vec<String>,
    romfs: std::path::PathBuf,
    work: std::path::PathBuf,
    also: std::sync::Arc<std::sync::Mutex<Extras>>,
}

type Extras = Vec<(String, Vec<u8>)>;

/// A private directory for one invocation, removed on success and error.
struct Scratch(std::path::PathBuf);

impl Scratch {
    fn create(path: &Path) -> std::io::Result<Self> {
        let mut builder = std::fs::DirBuilder::new();
        #[cfg(unix)]
        std::os::unix::fs::DirBuilderExt::mode(&mut builder, 0o700);
        builder.create(path)?;
        Ok(Self(path.to_owned()))
    }
}

impl Drop for Scratch {
    fn drop(&mut self) {
        let _ = std::fs::remove_dir_all(&self.0);
    }
}

struct Plugged {
    plugin: Plugin,
    file: String,
    member: String,
    content_at: usize,
}

impl Plugin {
    fn run(&self, verb: &str, args: &[&Path]) -> Result<(usize, serde_json::Value), BoxError> {
        let mut c = relift_proc::command(&self.command[0]);
        c.args(&self.command[1..]).arg(verb).arg(&self.romfs);
        for a in args {
            c.arg(a);
        }
        let out = c
            .output()
            .map_err(|e| format!("[prompts.switch] container {}: {e}", self.command[0]))?;
        if !out.status.success() {
            return Err(format!(
                "[prompts.switch] container {} {verb}: {}: {}",
                self.command[0],
                out.status,
                String::from_utf8_lossy(&out.stderr).trim()
            )
            .into());
        }
        let v: serde_json::Value = serde_json::from_slice(&out.stdout).map_err(|e| {
            format!(
                "container {} {verb}: its output is not JSON: {e}",
                self.command[0]
            )
        })?;
        let at = v["content_at"]
            .as_u64()
            .and_then(|n| usize::try_from(n).ok())
            .ok_or_else(|| format!("container {} {verb}: no content_at", self.command[0]))?;
        Ok((at, v))
    }

    fn open(&self, file: &str, member: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError> {
        let _scratch = Scratch::create(&self.work)?;
        let out = self.work.join("content");
        let (content_at, _) = self.run(
            "unwrap",
            &[Path::new(file), Path::new(member), out.as_path()],
        )?;
        let content = std::fs::read(&out)?;
        let plugin = Plugin {
            command: self.command.clone(),
            romfs: self.romfs.clone(),
            work: self.work.clone(),
            also: self.also.clone(),
        };
        Ok((
            content,
            Box::new(Plugged {
                plugin,
                file: file.into(),
                member: member.into(),
                content_at,
            }),
        ))
    }
}

impl Container for Plugged {
    fn wrap(&self, content: &[u8]) -> Result<Vec<u8>, BoxError> {
        let _scratch = Scratch::create(&self.plugin.work)?;
        let (input, out) = (
            self.plugin.work.join("wrapped"),
            self.plugin.work.join("splice"),
        );
        relift_cache::write_if_changed(&input, content)?;
        let (at, v) = self.plugin.run(
            "wrap",
            &[
                Path::new(&self.file),
                Path::new(&self.member),
                input.as_path(),
                out.as_path(),
            ],
        )?;
        if at != self.content_at {
            return Err(format!(
                "container {}: the content moved from {} to {at} in the wrapped file",
                self.plugin.command[0], self.content_at
            )
            .into());
        }
        if let Some(m) = v["also"].as_object() {
            let mut also = self.plugin.also.lock().unwrap();
            for (path, file) in m {
                let f = file
                    .as_str()
                    .ok_or("container: an also entry names no file")?;
                also.retain(|(p, _)| p != path);
                also.push((path.clone(), std::fs::read(f)?));
            }
        }
        Ok(std::fs::read(&out)?)
    }

    fn runs(&self, at: usize, bytes: &[u8]) -> Vec<(usize, Vec<u8>)> {
        vec![(self.content_at + at, bytes.to_vec())]
    }

    fn served(&self, _path: &str) -> String {
        format!("{}.rlsplice", self.file)
    }
}

struct Wrap {
    zs: bool,
    key: Option<u32>,
}

impl Container for Wrap {
    fn wrap(&self, content: &[u8]) -> Result<Vec<u8>, BoxError> {
        let inner = match self.key {
            Some(k) => bfttf::encode(content, k),
            None => content.to_vec(),
        };
        Ok(if self.zs {
            zs::raw_frame(&inner)
        } else {
            inner
        })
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

/// The BNTX of `content` and where it starts in it: the content itself, or the `timg/__Combined.bntx` of a layout
/// archive (SARC).
fn bntx_of<'a>(path: &str, content: &'a [u8]) -> Result<(usize, &'a [u8]), BoxError> {
    if content.get(..4) != Some(b"SARC") {
        return Ok((0, content));
    }
    let inner =
        zs::sarc_file(content, "timg/__Combined.bntx").map_err(|e| format!("{path}: {e}"))?;
    let at = inner.as_ptr() as usize - content.as_ptr() as usize;
    Ok((at, inner))
}

fn texture(path: &str, content: &[u8], name: &str) -> Result<(usize, bntx::Texture), BoxError> {
    let (at, inner) = bntx_of(path, content)?;
    let t = bntx::textures(inner)
        .map_err(|e| format!("{path}: {e}"))?
        .into_iter()
        .find(|t| t.name == name)
        .ok_or_else(|| format!("{path}: no texture {name}"))?;
    Ok((at, t))
}

impl Files for RomfsFiles {
    fn label(&self, path: &str) -> Result<Vec<u8>, BoxError> {
        let bytes = self.open(path)?.0;
        if path.contains('#') && !matches!(bytes.get(..4), Some(b"OTTO" | b"\0\x01\0\0" | b"ttcf"))
        {
            return bfttf::decode(&bytes).map_err(|e| format!("{path}: {e}").into());
        }
        Ok(bytes)
    }

    fn loaded_starts(&self, _path: &str, content: &[u8]) -> Vec<u32> {
        let mut v = vec![0];
        if let Ok((at, inner)) = bntx_of("", content)
            && let Some(d) = bntx::data_start(inner)
        {
            v.push((at + d) as u32);
        }
        v
    }

    fn texture_size(&self, path: &str, content: &[u8], name: &str) -> Result<(u32, u32), BoxError> {
        let (_, t) = texture(path, content, name)?;
        Ok((t.width, t.height))
    }

    fn texture_pixels(&self, path: &str, content: &[u8], name: &str) -> Result<Vec<u8>, BoxError> {
        let (at, t) = texture(path, content, name)?;
        let inner = &content[at..];
        if t.format >> 8 == bntx::FORMAT_BC5 {
            let two = t.decode_bc5(inner).map_err(|e| format!("{path}: {e}"))?;
            return Ok(two
                .chunks(2)
                .flat_map(|p| [p[0], p[0], p[0], p[1]])
                .collect());
        }
        let one = t.decode_bc4(inner).map_err(|e| format!("{path}: {e}"))?;
        Ok(one.iter().flat_map(|&v| [v, v, v, 255]).collect())
    }

    fn texture_runs(
        &self,
        path: &str,
        content: &[u8],
        name: &str,
        rgba: &[u8],
    ) -> Result<Vec<(usize, Vec<u8>)>, BoxError> {
        let (at, t) = texture(path, content, name)?;
        Ok(t.encode(rgba, None)
            .map_err(|e| format!("{path}: {e}"))?
            .into_iter()
            .map(|(o, b)| (o + at, b))
            .collect())
    }

    fn open(&self, path: &str) -> Result<(Vec<u8>, Box<dyn Container>), BoxError> {
        if let Some((file, member)) = path.split_once('#') {
            let plugin = self
                .plugin
                .as_ref()
                .ok_or_else(|| format!("{path}: [prompts.switch] container names no plug-in"))?;
            return plugin.open(file, member);
        }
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
        let mut extra = self
            .plugin
            .as_ref()
            .map(|p| p.also.lock().unwrap().clone())
            .unwrap_or_default();
        let Some(table_path) = &self.size_table else {
            return Ok(extra);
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
        if changed {
            extra.push((table_path.clone(), zs::raw_frame(&table)));
        }
        Ok(extra)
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
        let mut file = w.wrap(&content).unwrap();
        for (at, b) in w.runs(200_000, &[0xAB, 0xCD]) {
            file[at..at + b.len()].copy_from_slice(&b);
        }
        assert_eq!(file, w.wrap(&changed).unwrap());
    }

    fn scratch(name: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("relift-prompts-{name}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[cfg(unix)]
    #[test]
    fn a_member_path_is_unwrapped_and_rewrapped_by_the_projects_plug_in() {
        use std::os::unix::fs::PermissionsExt;
        let d = scratch("plugin");
        let tool = d.join("tool.sh");
        relift_cache::write_if_changed(
            &tool,
            b"#!/bin/sh\ncase \"$1\" in\n\
             unwrap) printf 'abcdef' > \"$5\"; echo '{\"content_at\": 10}';;\n\
             wrap) printf 'HEAD......' > \"$6\"; cat \"$5\" >> \"$6\"; printf 'EXTRA' > \"$6.x\"; echo \"{\\\"content_at\\\": 10, \\\"also\\\": {\\\"b.rlsplice\\\": \\\"$6.x\\\"}}\";;\n\
             *) exit 3;; esac\n",
        )
        .unwrap();
        std::fs::set_permissions(&tool, std::fs::Permissions::from_mode(0o755)).unwrap();
        let plug = Plugin {
            command: vec![tool.display().to_string()],
            romfs: d.join("romfs.map"),
            work: d.join("work"),
            also: Default::default(),
        };
        let (content, wrap) = plug.open("packs/ui.bin", "a/b.arc").unwrap();
        assert_eq!(content, b"abcdef");
        assert_eq!(wrap.wrap(b"abXdef").unwrap(), b"HEAD......abXdef");
        assert_eq!(wrap.runs(2, b"X"), vec![(12, b"X".to_vec())]);
        assert_eq!(wrap.served("packs/ui.bin#a/b.arc"), "packs/ui.bin.rlsplice");
        assert_eq!(
            plug.also.lock().unwrap().clone(),
            vec![("b.rlsplice".to_string(), b"EXTRA".to_vec())]
        );
        drop(wrap);
        assert!(!plug.work.exists(), "decoded user assets left on disk");
        let _ = std::fs::remove_dir_all(&d);
    }

    fn bntx_one(w: u32, h: u32) -> Vec<u8> {
        let mut b = vec![0u8; 0x1000 + 0x4000];
        b[..4].copy_from_slice(b"BNTX");
        b[0x20..0x24].copy_from_slice(b"NX  ");
        b[0x24..0x28].copy_from_slice(&1u32.to_le_bytes());
        b[0x28..0x30].copy_from_slice(&0x100u64.to_le_bytes());
        b[0x100..0x108].copy_from_slice(&0x200u64.to_le_bytes());
        let p = 0x200;
        b[p..p + 4].copy_from_slice(b"BRTI");
        b[p + 0x1C..p + 0x20].copy_from_slice(&0x1E01u32.to_le_bytes());
        b[p + 0x24..p + 0x28].copy_from_slice(&w.to_le_bytes());
        b[p + 0x28..p + 0x2C].copy_from_slice(&h.to_le_bytes());
        b[p + 0x34..p + 0x38].copy_from_slice(&1u32.to_le_bytes());
        b[p + 0x60..p + 0x68].copy_from_slice(&0x400u64.to_le_bytes());
        b[p + 0x70..p + 0x78].copy_from_slice(&0x500u64.to_le_bytes());
        b[0x400..0x402].copy_from_slice(&3u16.to_le_bytes());
        b[0x402..0x405].copy_from_slice(b"Pic");
        b[0x500..0x508].copy_from_slice(&0x1000u64.to_le_bytes());
        b[0x1000..0x1004].copy_from_slice(b"BRTD");
        b
    }

    fn sarc_of(name: &str, file: &[u8]) -> Vec<u8> {
        let data = 0x80usize;
        let mut b = vec![0u8; data];
        b[..4].copy_from_slice(b"SARC");
        b[4..6].copy_from_slice(&0x14u16.to_le_bytes());
        b[6..8].copy_from_slice(&0xFEFFu16.to_le_bytes());
        b[12..16].copy_from_slice(&(data as u32).to_le_bytes());
        b[0x14..0x18].copy_from_slice(b"SFAT");
        b[0x18..0x1A].copy_from_slice(&0xCu16.to_le_bytes());
        b[0x1A..0x1C].copy_from_slice(&1u16.to_le_bytes());
        b[0x20 + 4..0x20 + 8].copy_from_slice(&0x0100_0000u32.to_le_bytes());
        b[0x20 + 12..0x20 + 16].copy_from_slice(&(file.len() as u32).to_le_bytes());
        b[0x30..0x34].copy_from_slice(b"SFNT");
        b[0x34..0x36].copy_from_slice(&8u16.to_le_bytes());
        b[0x38..0x38 + name.len()].copy_from_slice(name.as_bytes());
        b.extend_from_slice(file);
        b
    }

    #[test]
    fn a_texture_inside_a_layout_archive_is_read_and_written_at_its_place_in_the_archive() {
        let sarc = sarc_of("timg/__Combined.bntx", &bntx_one(8, 8));
        let (at, inner) = bntx_of("x", &sarc).unwrap();
        assert_eq!((at, inner.get(..4)), (0x80, Some(&b"BNTX"[..])));
        let (_, t) = texture("x", &sarc, "Pic").unwrap();
        assert_eq!((t.width, t.height), (8, 8));
        let rgba: Vec<u8> = (0..64).flat_map(|i| [(i * 4) as u8, 0, 0, 255]).collect();
        let mut file = sarc.clone();
        let (at, t) = texture("x", &file, "Pic").unwrap();
        for (o, bytes) in t.encode(&rgba, None).unwrap() {
            let o = o + at;
            file[o..o + bytes.len()].copy_from_slice(&bytes);
        }
        let (at, t) = texture("x", &file, "Pic").unwrap();
        let two = t.decode_bc5(&file[at..]).unwrap();
        assert_eq!(two[1], 255);
        assert!(two[2 * 63] > two[0]);
    }

    #[test]
    fn a_failing_plug_in_names_its_error() {
        let d = scratch("fail");
        let plug = Plugin {
            command: vec!["false".into()],
            romfs: d.join("romfs.map"),
            work: d.join("work"),
            also: Default::default(),
        };
        let e = plug.open("x", "y").err().unwrap().to_string();
        assert!(e.contains("false"), "{e}");
        assert!(!plug.work.exists(), "failed command left scratch files");
        let _ = std::fs::remove_dir_all(&d);
    }
}
