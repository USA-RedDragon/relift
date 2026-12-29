//! The project file, `relift.toml`: one per project folder, holding both
//! what relift reads as its own settings (top-level keys and the
//! `toolchain`, `emit`, `package` and `build` tables, see [`crate::settings`]) and the
//! project's own tables ([`PROJECT_TABLES`]): `[game]` with the guest, the
//! import and the name, `[hints]` that relift writes, and the tables a guest
//! or a game declares for itself. The settings loader ignores the project's
//! tables; the project readers ignore the settings.

use std::path::Path;

use serde::de::DeserializeOwned;

/// The file name of the project file.
pub const FILE: &str = "relift.toml";

/// The file beside [`FILE`] that holds the machine-local `[game]` keys
/// (`dump`, `dump_toc`, and an `import_dir` override); a repo ignores it.
pub const LOCAL_FILE: &str = "relift.local.toml";

/// The name an earlier relift gave the project data.
const OLD_FILE: &str = "game.toml";

/// The top-level tables that belong to the project, not to relift's
/// settings.
pub const PROJECT_TABLES: [&str; 15] = [
    "game", "hints", "settings", "defaults", "places", "input", "mods", "menu", "n64", "nds",
    "prompts", "sdk", "library", "shaders", "gb",
];

/// `text`, the content of a project file, decoded as `T`, the settings, with
/// the project's own tables left out.
///
/// # Errors
///
/// `text` is not TOML, or what is left of it does not fit `T`.
pub fn settings_from_str<T: DeserializeOwned>(text: &str) -> Result<T, toml::de::Error> {
    let mut table: toml::Table = text.parse()?;
    for name in PROJECT_TABLES {
        table.remove(name);
    }
    table.try_into()
}

/// Whether the folder `dir` still holds the project data in the file an
/// earlier relift wrote, as an error naming the new place.
///
/// # Errors
///
/// `dir` holds a `game.toml`.
pub fn refuse_old_file(dir: &Path) -> Result<(), String> {
    if dir.join(OLD_FILE).exists() {
        return Err(format!(
            "{}: the project data now lives in {FILE}; move the tables of {OLD_FILE} (such as [game] and [hints]) into {FILE} and delete {OLD_FILE}",
            dir.join(OLD_FILE).display()
        ));
    }
    Ok(())
}

/// Puts the project tables of `stub` into the project file `path`: the file
/// is made when it is missing, and the tables are added after the settings
/// when it holds no `[game]` yet. A file with a `[game]` is left as it is.
/// Returns whether the file changed.
///
/// # Errors
///
/// The file cannot be read or written.
pub fn write_stub(path: &Path, stub: &str) -> std::io::Result<bool> {
    let have = match std::fs::read_to_string(path) {
        Ok(t) => t,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        Err(e) => return Err(e),
    };
    let has_game = have
        .parse::<toml::Table>()
        .is_ok_and(|t| t.contains_key("game"));
    if has_game {
        return Ok(false);
    }
    let text = if have.trim().is_empty() {
        stub.to_string()
    } else {
        format!("{}\n\n{stub}", have.trim_end())
    };
    relift_cache::write_if_changed(path, text.as_bytes())
}

/// The project file `manifest`, as a table, with the tables of the
/// local file beside it laid over it. A project with every key
/// in `manifest` reads as before.
///
/// # Errors
///
/// `manifest` cannot be read or is not TOML; the local file is not TOML.
pub fn merged(manifest: &Path) -> Result<toml::Table, Box<dyn std::error::Error + Send + Sync>> {
    let read = |p: &Path| -> Result<toml::Table, Box<dyn std::error::Error + Send + Sync>> {
        let text = std::fs::read_to_string(p).map_err(|e| format!("{}: {e}", p.display()))?;
        Ok(text.parse().map_err(|e| format!("{}: {e}", p.display()))?)
    };
    let mut table = read(manifest)?;
    let local = manifest.with_file_name(LOCAL_FILE);
    if local.is_file() {
        overlay(&mut table, &read(&local)?);
    }
    Ok(table)
}

/// Every table of `local` laid over `table`'s, key by key: a key in both takes
/// the local value, a table in both is merged the same way, and any other
/// top-level key or table of `local` is added.
fn overlay(table: &mut toml::Table, local: &toml::Table) {
    for (k, v) in local {
        match (table.get_mut(k), v) {
            (Some(toml::Value::Table(base)), toml::Value::Table(over)) => overlay(base, over),
            _ => {
                table.insert(k.clone(), v.clone());
            }
        }
    }
}

/// Writes the local file `dir` holds beside `relift.toml`: `text`, or no
/// file when `text` is `None`.
///
/// # Errors
///
/// The file cannot be written or removed.
pub fn write_local(dir: &Path, text: Option<&str>) -> std::io::Result<()> {
    let path = dir.join(LOCAL_FILE);
    match text {
        Some(t) => relift_cache::write_if_changed(&path, t.as_bytes()).map(|_| ()),
        None => match std::fs::remove_file(&path) {
            Err(e) if e.kind() != std::io::ErrorKind::NotFound => Err(e),
            _ => Ok(()),
        },
    }
}

/// A Switch dump's identity, as `relift import` found it.
pub struct DumpId<'a> {
    pub title_id: &'a str,
    pub version: u32,
    pub modules: &'a [(String, String)],
}

fn short(id: &str) -> String {
    if id.len() > 8 {
        format!("{}...", &id[..8])
    } else {
        id.to_string()
    }
}

/// Whether the dump `id` is the game the `[game]` table of `pin` names.
/// Only the identity keys the pin holds are compared: `guest`, `title_id`,
/// `version`, and the build id of every `[[game.module]]`.
///
/// # Errors
///
/// One message naming the pinned game and the dump's, then a line for each
/// differing field.
pub fn check_pin(pin: &toml::Table, guest: &str, id: &DumpId) -> Result<(), String> {
    let Some(g) = pin.get("game").and_then(|g| g.as_table()) else {
        return Ok(());
    };
    let mut diffs = Vec::new();
    let mut note = |field: String, pinned: String, dump: String| {
        diffs.push(format!("  {field}: project {pinned}, dump {dump}"));
    };
    if let Some(v) = g.get("guest").and_then(|v| v.as_str())
        && v != guest
    {
        note("guest".into(), v.into(), guest.into());
    }
    let pin_tid = g.get("title_id").and_then(|v| v.as_str());
    if let Some(v) = pin_tid
        && !v.eq_ignore_ascii_case(id.title_id)
    {
        note("title id".into(), v.into(), id.title_id.into());
    }
    let pin_ver = g.get("version").and_then(|v| v.as_integer());
    if let Some(v) = pin_ver
        && v != i64::from(id.version)
    {
        note("version".into(), v.to_string(), id.version.to_string());
    }
    let pin_mods: Vec<(&str, &str)> = g
        .get("module")
        .and_then(|m| m.as_array())
        .map(|a| {
            a.iter()
                .filter_map(|m| Some((m.get("name")?.as_str()?, m.get("build_id")?.as_str()?)))
                .collect()
        })
        .unwrap_or_default();
    if !pin_mods.is_empty() {
        for (name, build) in &pin_mods {
            match id.modules.iter().find(|(n, _)| n == name) {
                Some((_, b)) if b.eq_ignore_ascii_case(build) => {}
                Some((_, b)) => note(format!("{name} build id"), (*build).into(), b.clone()),
                None => note(format!("{name} module"), (*build).into(), "missing".into()),
            }
        }
        for (name, build) in id.modules {
            if !pin_mods.iter().any(|(n, _)| n == name) {
                note(format!("{name} module"), "missing".into(), build.clone());
            }
        }
    }
    if diffs.is_empty() {
        return Ok(());
    }
    let main = |pin: bool| {
        let b = if pin {
            pin_mods
                .iter()
                .find(|(n, _)| *n == "main")
                .map(|(_, b)| (*b).to_string())
        } else {
            id.modules
                .iter()
                .find(|(n, _)| n == "main")
                .map(|(_, b)| b.clone())
        };
        b.map_or_else(String::new, |b| format!(" (main build {})", short(&b)))
    };
    Err(format!(
        "this project is for title {} v{}{}; the dump is title {} v{}{}: import the matching version\n{}",
        pin_tid.unwrap_or("?"),
        pin_ver.map_or_else(|| "?".into(), |v| v.to_string()),
        main(true),
        id.title_id,
        id.version,
        main(false),
        diffs.join("\n")
    ))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[derive(serde::Deserialize, Debug, PartialEq)]
    #[serde(deny_unknown_fields)]
    struct S {
        jobs: u32,
    }

    fn scratch(tag: &str) -> std::path::PathBuf {
        let d =
            std::env::temp_dir().join(format!("relift-projectfile-{tag}-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&d);
        std::fs::create_dir_all(&d).unwrap();
        d
    }

    #[test]
    fn the_settings_loader_skips_the_project_tables_only() {
        let s: S =
            settings_from_str("jobs = 2\n[game]\nguest = \"gb\"\n[hints]\ncode = []\n").unwrap();
        assert_eq!(s, S { jobs: 2 });
        assert!(settings_from_str::<S>("jobs = 2\njobz = 3\n").is_err());
    }

    #[test]
    fn the_settings_loader_skips_the_gb_table() {
        let t = "jobs = 3\n[[gb.cheat]]\nid = \"fixture\"\nformat = \"game-genie\"\ncode = \"3D1-52F\"\n";
        assert_eq!(settings_from_str::<S>(t).unwrap(), S { jobs: 3 });
    }

    #[test]
    fn the_settings_loader_skips_the_sdk_table() {
        let t = "jobs = 3\n[[sdk]]\nname = \"v\"\nurl = \"https://x.test/f\"\n";
        assert_eq!(settings_from_str::<S>(t).unwrap(), S { jobs: 3 });
    }

    #[test]
    fn a_stub_joins_the_settings_that_are_already_there() {
        let d = scratch("stub");
        let p = d.join(FILE);
        assert!(write_stub(&p, "[game]\nguest = \"gb\"\n").unwrap());
        assert!(!write_stub(&p, "[game]\nguest = \"gba\"\n").unwrap());
        assert!(std::fs::read_to_string(&p).unwrap().contains("gb\""));
        let q = d.join("other.toml");
        relift_cache::write_if_changed(&q, b"jobs = 2\n").unwrap();
        assert!(write_stub(&q, "[game]\nguest = \"gb\"\n").unwrap());
        let t: toml::Table = std::fs::read_to_string(&q).unwrap().parse().unwrap();
        assert_eq!(t["jobs"].as_integer(), Some(2));
        assert_eq!(t["game"]["guest"].as_str(), Some("gb"));
    }

    #[test]
    fn the_old_file_is_refused_with_the_new_name() {
        let d = scratch("old");
        assert!(refuse_old_file(&d).is_ok());
        relift_cache::write_if_changed(&d.join("game.toml"), b"[game]\n").unwrap();
        let e = refuse_old_file(&d).unwrap_err();
        assert!(e.contains("relift.toml") && e.contains("game.toml"), "{e}");
    }

    fn id_of<'a>(version: u32, mods: &'a [(String, String)]) -> DumpId<'a> {
        DumpId {
            title_id: "0100feedcafe0000",
            version,
            modules: mods,
        }
    }

    const PIN: &str = "[game]\nguest = \"switch\"\ntitle_id = \"0100feedcafe0000\"\nversion = 1\n[[game.module]]\nname = \"main\"\nbuild_id = \"e0f3aaaabbbbccccdddd\"\n";

    #[test]
    fn a_matching_dump_passes_the_pin() {
        let pin: toml::Table = PIN.parse().unwrap();
        let mods = [("main".to_string(), "E0F3AAAABBBBCCCCDDDD".to_string())];
        assert!(check_pin(&pin, "switch", &id_of(1, &mods)).is_ok());
        let upper = DumpId {
            title_id: "0100FEEDCAFE0000",
            ..id_of(1, &mods)
        };
        assert!(check_pin(&pin, "switch", &upper).is_ok());
        let none: toml::Table = "jobs = 2\n".parse().unwrap();
        assert!(check_pin(&none, "switch", &id_of(9, &mods)).is_ok());
        let guest_only: toml::Table = "[game]\nguest = \"switch\"\n".parse().unwrap();
        assert!(check_pin(&guest_only, "switch", &id_of(9, &mods)).is_ok());
    }

    #[test]
    fn a_different_title_is_refused_even_with_the_same_version_and_build() {
        let pin: toml::Table = PIN.parse().unwrap();
        let mods = [("main".to_string(), "e0f3aaaabbbbccccdddd".to_string())];
        let other = DumpId {
            title_id: "0100feedcafe2000",
            ..id_of(1, &mods)
        };
        let e = check_pin(&pin, "switch", &other).unwrap_err();
        let (_, details) = e.split_once('\n').unwrap();
        assert_eq!(
            details,
            "  title id: project 0100feedcafe0000, dump 0100feedcafe2000"
        );
    }

    #[test]
    fn a_different_version_and_build_are_listed() {
        let pin: toml::Table = PIN.parse().unwrap();
        let mods = [
            ("main".to_string(), "1234567890abcdef".to_string()),
            ("sdk".to_string(), "ff".to_string()),
        ];
        let e = check_pin(&pin, "switch", &id_of(2, &mods)).unwrap_err();
        assert!(
            e.starts_with("this project is for title 0100feedcafe0000 v1 (main build e0f3aaaa...); the dump is title 0100feedcafe0000 v2 (main build 12345678...): import the matching version\n"),
            "{e}"
        );
        assert!(e.contains("  version: project 1, dump 2"), "{e}");
        assert!(
            e.contains("  main build id: project e0f3aaaabbbbccccdddd, dump 1234567890abcdef"),
            "{e}"
        );
        assert!(e.contains("  sdk module: project missing, dump ff"), "{e}");
        assert!(!e.contains("guest"), "{e}");
    }

    #[test]
    fn the_local_file_is_laid_over_the_project_file() {
        let d = scratch("merge");
        let m = d.join(FILE);
        relift_cache::write_if_changed(&m, b"[game]\nguest = \"switch\"\ndump = \"old\"\n")
            .unwrap();
        assert_eq!(merged(&m).unwrap()["game"]["dump"].as_str(), Some("old"));
        write_local(&d, Some("[game]\ndump = \"new\"\ndump_toc = \"ab\"\n")).unwrap();
        let t = merged(&m).unwrap();
        assert_eq!(t["game"]["guest"].as_str(), Some("switch"));
        assert_eq!(t["game"]["dump"].as_str(), Some("new"));
        assert_eq!(t["game"]["dump_toc"].as_str(), Some("ab"));
        write_local(&d, None).unwrap();
        assert_eq!(merged(&m).unwrap()["game"]["dump"].as_str(), Some("old"));
        write_local(&d, None).unwrap();
    }

    #[test]
    fn every_table_of_the_local_file_applies() {
        let d = scratch("merge-tables");
        let m = d.join(FILE);
        relift_cache::write_if_changed(
            &m,
            b"[game]\nguest = \"switch\"\n[hints]\na = 1\nb = 2\n[settings.gfx]\nscale = 1\n",
        )
        .unwrap();
        write_local(
            &d,
            Some("[hints]\nb = 3\nc = 4\n[settings.gfx]\nscale = 2\n[settings.audio]\nvol = 5\n[extra]\nx = 6\n"),
        )
        .unwrap();
        let t = merged(&m).unwrap();
        assert_eq!(t["game"]["guest"].as_str(), Some("switch"));
        assert_eq!(t["hints"]["a"].as_integer(), Some(1));
        assert_eq!(t["hints"]["b"].as_integer(), Some(3));
        assert_eq!(t["hints"]["c"].as_integer(), Some(4));
        assert_eq!(t["settings"]["gfx"]["scale"].as_integer(), Some(2));
        assert_eq!(t["settings"]["audio"]["vol"].as_integer(), Some(5));
        assert_eq!(t["extra"]["x"].as_integer(), Some(6));
        write_local(&d, None).unwrap();
    }
}
