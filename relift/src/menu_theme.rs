//! A game's own look of the settings screen: `[menu] theme` in relift.toml
//! names a folder of the project holding `theme.rcss` (the style sheet the
//! RmlUi presenter, `runtime/host/menu_rmlui.cpp`, lays relift's markup out
//! with), `menu.txt` (its tabs, hints, buttons and spinners) and `fonts.txt`.
//!
//! `fonts.txt` names each font as `<family> <weight> <normal|italic> <file>`.
//! A file `romfs:<path>` is read from the game's RomFS in the import, so the
//! game's own fonts come from the player's dump and relift ships none: a
//! `.zs` file is a zstd frame (made with the dictionary a `dictionary <pack>
//! <name>` line names, a file of a SARC pack in the RomFS), and a `.bfotf` or
//! `.bfttf` file is the console's font wrapper. A build writes the theme, its
//! pictures (each `.png` in the folder, for the style sheet and `menu.txt`)
//! and the decoded fonts to `menu/` beside the program.

use std::path::{Path, PathBuf};

use relift_switch_formats::romfs::Romfs;
use relift_switch_formats::{bfttf, romfs_image, zs};

use crate::import::BoxError;

/// The folder beside the program.
pub const DIR: &str = "menu";

/// The theme folder `[menu] theme` names (relative to the project), if any.
///
/// # Errors
///
/// `[menu]` or its `theme` is not what it should be.
pub fn of(game: &toml::Table) -> Result<Option<PathBuf>, BoxError> {
    let Some(menu) = game.get("menu") else {
        return Ok(None);
    };
    let menu = menu.as_table().ok_or("[menu] is a table")?;
    for k in menu.keys() {
        if k != "theme" {
            return Err(format!("[menu]: unknown key {k} (theme is the only one)").into());
        }
    }
    match menu.get("theme") {
        None => Ok(None),
        Some(t) => Ok(Some(PathBuf::from(
            t.as_str()
                .ok_or("[menu] theme is a folder of the project, as a string")?,
        ))),
    }
}

/// Reads RomFS files of the import, `.zs` frames decoded.
struct Files {
    romfs: Romfs,
    dictionary: Option<Vec<u8>>,
}

impl Files {
    fn open(import: &Path) -> Result<Files, BoxError> {
        let found = romfs_image::find(import)
            .ok_or("[menu] fonts.txt reads the RomFS, and the import has none")?;
        Ok(Files {
            romfs: Romfs::open(romfs_image::open(found.path())?)?,
            dictionary: None,
        })
    }

    fn raw(&self, path: &str) -> Result<Vec<u8>, BoxError> {
        let f = self
            .romfs
            .files()
            .iter()
            .find(|f| f.path == path)
            .ok_or_else(|| format!("the RomFS has no {path}"))?;
        let mut out = Vec::with_capacity(usize::try_from(f.size).unwrap_or(0));
        self.romfs.copy_file(f, &mut out)?;
        Ok(out)
    }

    fn read(&self, path: &str) -> Result<Vec<u8>, BoxError> {
        let raw = self.raw(path)?;
        if path.ends_with(".zs") {
            Ok(zs::decompress(&raw, self.dictionary.as_deref())
                .map_err(|e| format!("{path}: {e}"))?)
        } else {
            Ok(raw)
        }
    }
}

/// Writes the theme in `theme` (relative to the working directory, the
/// project) to `out/menu/`, its RomFS fonts read from `import` and decoded.
/// Returns the folder written.
///
/// # Errors
///
/// A theme file is missing, or a font cannot be read or decoded.
pub fn install(theme: &Path, import: &Path, out: &Path) -> Result<PathBuf, BoxError> {
    let dir = out.join(DIR);
    std::fs::create_dir_all(dir.join("fonts"))?;
    for name in ["theme.rcss", "menu.txt"] {
        let src = theme.join(name);
        let bytes =
            std::fs::read(&src).map_err(|e| format!("[menu] theme: {}: {e}", src.display()))?;
        relift_cache::write_if_changed(&dir.join(name), &bytes)?;
    }
    let mut pictures: Vec<PathBuf> = std::fs::read_dir(theme)
        .map_err(|e| format!("[menu] theme: {}: {e}", theme.display()))?
        .filter_map(Result::ok)
        .map(|e| e.path())
        .filter(|p| p.is_file() && p.extension().is_some_and(|x| x.eq_ignore_ascii_case("png")))
        .collect();
    pictures.sort();
    for p in pictures {
        let bytes = std::fs::read(&p).map_err(|e| format!("[menu] theme: {}: {e}", p.display()))?;
        if let Some(name) = p.file_name() {
            relift_cache::write_if_changed(&dir.join(name), &bytes)?;
        }
    }
    let list = theme.join("fonts.txt");
    let text = std::fs::read_to_string(&list)
        .map_err(|e| format!("[menu] theme: {}: {e}", list.display()))?;
    let mut files: Option<Files> = None;
    let mut lines = String::new();
    for (n, line) in text.lines().enumerate() {
        let words: Vec<&str> = line.split_whitespace().collect();
        if words.is_empty() || words[0].starts_with('#') {
            continue;
        }
        let what = || format!("{}:{}", list.display(), n + 1);
        if words[0] == "dictionary" {
            let [_, pack, name] = words[..] else {
                return Err(format!("{}: dictionary <pack> <name>", what()).into());
            };
            let f = match &mut files {
                Some(f) => f,
                None => files.insert(Files::open(import)?),
            };
            let sarc = f.read(pack)?;
            f.dictionary = Some(
                zs::sarc_file(&sarc, name)
                    .map_err(|e| format!("{}: {e}", what()))?
                    .to_vec(),
            );
            continue;
        }
        if words.len() < 4 {
            return Err(format!("{}: <family> <weight> <normal|italic> <file>", what()).into());
        }
        let file = words[3..].join(" ");
        let bytes = if let Some(path) = file.strip_prefix("romfs:") {
            let f = match &mut files {
                Some(f) => f,
                None => files.insert(Files::open(import)?),
            };
            let b = f.read(path)?;
            let unwrapped = path.trim_end_matches(".zs");
            if unwrapped.ends_with(".bfotf") || unwrapped.ends_with(".bfttf") {
                bfttf::decode(&b).map_err(|e| format!("{path}: {e}"))?
            } else {
                b
            }
        } else {
            std::fs::read(theme.join(&file)).map_err(|e| format!("{}: {file}: {e}", what()))?
        };
        let local = format!("fonts/{}.otf", lines.lines().count());
        relift_cache::write_if_changed(&dir.join(&local), &bytes)?;
        lines += &format!("{} {} {} {local}\n", words[0], words[1], words[2]);
    }
    relift_cache::write_if_changed(&dir.join("fonts.txt"), lines.as_bytes())?;
    Ok(dir)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_theme_is_the_menu_tables_theme() {
        let t: toml::Table = "[menu]\ntheme = \"menu/dark\"\n".parse().unwrap();
        assert_eq!(of(&t).unwrap(), Some(PathBuf::from("menu/dark")));
        let none: toml::Table = "[game]\nguest = \"switch\"\n".parse().unwrap();
        assert_eq!(of(&none).unwrap(), None);
        let bad: toml::Table = "[menu]\nthem = \"x\"\n".parse().unwrap();
        assert!(of(&bad).is_err());
    }

    #[test]
    fn local_fonts_and_pictures_are_copied_and_listed() {
        let root = Path::new(env!("CARGO_MANIFEST_DIR"))
            .join("../target/tmp")
            .join(format!("menu-theme-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        let theme = root.join("theme");
        std::fs::create_dir_all(&theme).unwrap();
        relift_cache::write_if_changed(&theme.join("theme.rcss"), "body {}".as_bytes()).unwrap();
        relift_cache::write_if_changed(&theme.join("menu.txt"), "tab Debug Debug\n".as_bytes())
            .unwrap();
        relift_cache::write_if_changed(&theme.join("a.otf"), b"OTTO").unwrap();
        relift_cache::write_if_changed(&theme.join("logo.png"), b"\x89PNG").unwrap();
        relift_cache::write_if_changed(
            &theme.join("fonts.txt"),
            "# fonts\nSans 400 normal a.otf\n".as_bytes(),
        )
        .unwrap();
        let dir = install(&theme, &root.join("import"), &root.join("out")).unwrap();
        assert_eq!(
            std::fs::read_to_string(dir.join("fonts.txt")).unwrap(),
            "Sans 400 normal fonts/0.otf\n"
        );
        assert_eq!(std::fs::read(dir.join("fonts/0.otf")).unwrap(), b"OTTO");
        assert_eq!(std::fs::read(dir.join("logo.png")).unwrap(), b"\x89PNG");
        assert_eq!(
            std::fs::read_to_string(dir.join("menu.txt")).unwrap(),
            "tab Debug Debug\n"
        );
        let _ = std::fs::remove_dir_all(&root);
    }
}
