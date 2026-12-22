//! Code payloads of imported directory slots, not raw dumps or runtime data.
use std::{
    collections::{btree_map::Entry, BTreeMap},
    io,
    path::{Component, Path, PathBuf},
};

/// Relative file names and SHA-256 digests. Do not mix in directory metadata:
/// the import may contain the project itself or even be the project root.
pub(crate) type Inventory = BTreeMap<PathBuf, String>;

/// `None` leaves unrelated slots to their existing stamp policy. This reads
/// every selected payload in full, so collect it off the UI thread.
pub(crate) fn inventory(
    project: &Path,
    guest: &str,
    slot: &str,
    root: &Path,
) -> io::Result<Option<Inventory>> {
    inventory_with(project, guest, slot, root, crate::downloads::sha256_of)
}

pub(crate) fn scoped(guest: &str, slot: &str) -> bool {
    slot == "game.import_dir" && matches!(guest, "wasm" | "switch")
}

pub(crate) fn inventory_with(
    project: &Path,
    guest: &str,
    slot: &str,
    root: &Path,
    mut identify: impl FnMut(&Path) -> io::Result<String>,
) -> io::Result<Option<Inventory>> {
    if !scoped(guest, slot) {
        return Ok(None);
    }
    let project = project.canonicalize()?;
    let root = root.canonicalize()?;
    let output = |name: &str| -> io::Result<PathBuf> {
        let path = project.join(name);
        if path.try_exists()? {
            path.canonicalize()
        } else {
            Ok(path)
        }
    };
    let outputs = [
        (
            project.join("build/host"),
            project.join(".relift-built.json"),
        ),
        (output("build/host")?, output(".relift-built.json")?),
    ];
    let input = |name: &Path| checked_input(&root, name, &outputs);
    let mut files = Inventory::new();
    let modules = if guest == "wasm" {
        vec![Module {
            path: "module.wasm".into(),
        }]
    } else {
        let table = Path::new("modules.toml");
        // Review only reads the table and stats its references. Keep that
        // work bounded even when handed an arbitrary directory.
        use io::Read;
        const MAX_TABLE: u64 = 256 * 1024;
        let mut text = String::new();
        std::fs::File::open(input(table)?)?
            .take(MAX_TABLE + 1)
            .read_to_string(&mut text)?;
        if text.len() as u64 > MAX_TABLE {
            return Err(invalid("modules.toml too large"));
        }
        let parsed: Table =
            toml::from_str(&text).map_err(|e| invalid(format!("modules.toml: {e}")))?;
        if parsed.module.len() > 256 {
            return Err(invalid("Too many modules"));
        }
        if parsed.module.is_empty() {
            return Err(invalid("modules.toml lists no module"));
        }
        files.insert(table.into(), crate::toolchain::hex(text.as_bytes()));
        parsed.module
    };
    for module in modules {
        if let Entry::Vacant(entry) = files.entry(module.path) {
            let hash = identify(&input(entry.key())?)?;
            entry.insert(hash);
        }
    }
    Ok(Some(files))
}

#[derive(serde::Deserialize)]
struct Table {
    module: Vec<Module>,
}

#[derive(serde::Deserialize)]
struct Module {
    path: PathBuf,
}

fn invalid(message: impl Into<String>) -> io::Error {
    io::Error::new(io::ErrorKind::InvalidData, message.into())
}

fn checked_input(
    root: &Path,
    relative: &Path,
    outputs: &[(PathBuf, PathBuf)],
) -> io::Result<PathBuf> {
    if relative
        .components()
        .any(|c| !matches!(c, Component::Normal(_) | Component::CurDir))
    {
        return Err(invalid("Expected relative module path"));
    }
    let candidate = root.join(relative);
    let path = candidate.canonicalize()?;
    if !path.starts_with(root) || !path.metadata()?.is_file() {
        return Err(invalid("Expected a regular file in the import"));
    }
    if [&candidate, &path].into_iter().any(|p| {
        outputs
            .iter()
            .any(|(host, receipt)| p.starts_with(host) || p == receipt)
    }) {
        return Err(invalid("Original overlaps build output"));
    }
    Ok(path)
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::fixture_file;
    use std::fs;

    #[test]
    fn other_guests_and_slots_fall_through_without_io() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let missing = dir.path().join("missing");
        for (guest, slot) in [
            ("linux", "game.import_dir"),
            ("switch", "game"),
            ("wasm", "game.rom"),
        ] {
            assert!(inventory(&missing, guest, slot, &missing)?.is_none());
        }
        Ok(())
    }

    #[cfg(unix)]
    #[test]
    fn reject_reference_to_output_link_even_when_target_is_an_input() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        fs::create_dir_all(root.join("build/host"))?;
        fixture_file(root.join("main"), b"payload")?;
        std::os::unix::fs::symlink(root.join("main"), root.join("build/host/game"))?;
        fixture_file(
            root.join("modules.toml"),
            "[[module]]\npath='build/host/game'",
        )?;
        assert_eq!(
            inventory(root, "switch", "game.import_dir", root)
                .unwrap_err()
                .kind(),
            io::ErrorKind::InvalidData
        );
        fs::rename(root.join("build/host"), root.join("target"))?;
        std::os::unix::fs::symlink(root.join("target"), root.join("build/host"))?;
        // Both paths now resolve elsewhere. The table still names a host output.
        assert_eq!(
            inventory(root, "switch", "game.import_dir", root)
                .unwrap_err()
                .kind(),
            io::ErrorKind::InvalidData
        );
        Ok(())
    }

    #[cfg(unix)]
    #[test]
    fn check_resolved_paths_on_both_sides_of_overlap() -> io::Result<()> {
        use std::os::unix::fs::symlink;
        let dir = tempfile::tempdir()?;
        let project = dir.path();
        let root = project.join("import");
        fs::create_dir(&root)?;
        fs::create_dir(project.join("build"))?;
        fixture_file(project.join("outside"), b"outside")?;
        let module = root.join("module.wasm");
        let inspect = || inventory(project, "wasm", "game.import_dir", &root);
        symlink(project.join("outside"), &module)?;
        assert_eq!(inspect().unwrap_err().kind(), io::ErrorKind::InvalidData);
        fs::remove_file(&module)?;
        fixture_file(&module, b"payload")?;
        symlink(&root, project.join("build/host"))?;
        assert_eq!(inspect().unwrap_err().kind(), io::ErrorKind::InvalidData);
        Ok(())
    }

    #[test]
    fn reject_invalid_tables_and_nonlocal_or_nonfile_references() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let project = dir.path();
        let root = project.join("import");
        fs::create_dir(&root)?;
        fixture_file(project.join("outside"), b"data")?;
        fixture_file(root.join("inside"), b"data")?;
        let table = root.join("modules.toml");
        let inspect = || inventory(project, "switch", "game.import_dir", &root);
        for contents in ["module=[]", "bad", "[[module]]", "[[module]]\npath=1"] {
            fixture_file(&table, contents)?;
            assert_eq!(inspect().unwrap_err().kind(), io::ErrorKind::InvalidData);
        }
        for name in ["", ".", "../outside", root.join("inside").to_str().unwrap()] {
            fixture_file(&table, format!("[[module]]\npath='{name}'"))?;
            assert_eq!(inspect().unwrap_err().kind(), io::ErrorKind::InvalidData);
        }
        Ok(())
    }

    #[test]
    fn reject_payloads_inside_project_outputs_not_similar_names() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let project = root.join("project");
        let host = project.join("build/host");
        fs::create_dir_all(&host)?;
        fs::create_dir_all(project.join("build/host-data"))?;
        let inspect = |name: &str| {
            fixture_file(root.join(name), b"payload")?;
            fixture_file(
                root.join("modules.toml"),
                format!("[[module]]\npath='{name}'"),
            )?;
            inventory(&project, "switch", "game.import_dir", root)
        };
        assert!(inspect("project/build/host-data/main")?.is_some());
        for name in ["project/build/host/game", "project/.relift-built.json"] {
            assert_eq!(
                inspect(name).unwrap_err().kind(),
                io::ErrorKind::InvalidData
            );
        }
        fixture_file(host.join("module.wasm"), b"payload")?;
        assert_eq!(
            inventory(&project, "wasm", "game.import_dir", &host)
                .unwrap_err()
                .kind(),
            io::ErrorKind::InvalidData
        );
        Ok(())
    }

    #[test]
    fn switch_tracks_table_and_references_not_siblings_or_nested_project() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let project = root.join("project");
        fs::create_dir_all(project.join("build/host"))?;
        fs::create_dir(root.join("modules"))?;
        let inspect = || inventory(&project, "switch", "game.import_dir", root);
        let table = root.join("modules.toml");
        let contents = "[[module]]\npath='modules/game-main.nso'\n[[module]]\npath='other'\n";
        fixture_file(&table, contents)?;
        fixture_file(root.join("modules/game-main.nso"), b"main")?;
        fixture_file(root.join("other"), b"orig")?;
        let before = inspect()?.expect("scoped Switch import");
        assert_eq!(before.len(), 3);
        for name in [
            "modules/unused.nso",
            "project/.relift-built.json",
            "project/build/host/game",
            "romfs.img",
        ] {
            fixture_file(root.join(name), b"generated or unrelated")?;
        }
        assert_eq!(inspect()?.unwrap(), before);
        for name in ["modules/game-main.nso", "other"] {
            let path = root.join(name);
            let old = fs::read(&path)?;
            fixture_file(&path, b"edit")?;
            assert_ne!(inspect()?.unwrap(), before);
            fixture_file(path, old)?;
        }
        fixture_file(&table, format!("{contents}# changed"))?;
        assert_ne!(inspect()?.unwrap(), before);
        fs::remove_file(root.join("other"))?;
        assert_eq!(inspect().unwrap_err().kind(), io::ErrorKind::NotFound);
        Ok(())
    }

    #[test]
    fn wasm_tracks_only_module_even_at_project_root() -> io::Result<()> {
        let dir = tempfile::tempdir()?;
        let root = dir.path();
        let inspect = || inventory(root, "wasm", "game.import_dir", root);
        let module = root.join("module.wasm");
        fixture_file(&module, b"orig")?;
        let before = inspect()?.expect("scoped Wasm import");
        assert_eq!(
            before.keys().collect::<Vec<_>>(),
            [Path::new("module.wasm")]
        );
        fs::create_dir_all(root.join("build/host"))?;
        for output in [".relift-built.json", "build/host/game", "relift.toml"] {
            fixture_file(root.join(output), b"generated")?;
        }
        assert_eq!(inspect()?.unwrap(), before);
        fixture_file(&module, b"edit")?;
        assert_ne!(inspect()?.unwrap(), before);
        fs::remove_file(module)?;
        assert_eq!(inspect().unwrap_err().kind(), io::ErrorKind::NotFound);
        Ok(())
    }
}
