//! Native source picker and drop path. Mod archives have their own importer.
use sha2::{Digest, Sha256};
use std::fs;
use std::io::{self, Read, Write};
use std::path::{Path, PathBuf};

pub(super) fn open(path: &Path, library: Option<&Path>) -> io::Result<PathBuf> {
    let root = library.ok_or_else(|| io::Error::other("Choose a project folder in Settings."))?;
    let mut file = fs::File::open(path)?;
    let metadata = file.metadata()?;
    if !metadata.is_file() {
        return Err(io::Error::other("Select a regular ZIP file"));
    }
    let size = usize::try_from(metadata.len())
        .map_err(|_| io::Error::other("Project ZIP exceeds host address space"))?;
    let mut bytes = Vec::new();
    bytes.try_reserve_exact(size).map_err(io::Error::other)?;
    bytes.resize(size, 0);
    file.read_exact(&mut bytes)?;
    if file.read(&mut [0])? != 0 {
        return Err(io::Error::other("Project ZIP changed while reading"));
    }
    let files = crate::project_zip::unpack(&bytes).map_err(io::Error::other)?;
    drop(bytes);
    prepare(root, files)?.publish()
}

/// Only the accepting picker may publish. Dropping an unaccepted import
/// removes its temporary directory, never an existing working copy.
pub(crate) struct PreparedProject {
    project: PathBuf,
    staging: Option<tempfile::TempDir>,
}

impl PreparedProject {
    pub(crate) fn publish(self) -> io::Result<PathBuf> {
        if let Some(staging) = self.staging {
            fs::rename(staging.path(), &self.project)?;
        }
        Ok(self.project)
    }
}

pub(crate) fn prepare(
    root: &Path,
    files: std::collections::BTreeMap<String, Vec<u8>>,
) -> io::Result<PreparedProject> {
    // Identity is independent of the download name, wrapper, timestamps and compression.
    let mut hash = Sha256::new();
    for (name, data) in &files {
        for field in [name.as_bytes(), data.as_slice()] {
            hash.update((field.len() as u64).to_le_bytes());
            hash.update(field);
        }
    }
    let mut id = String::from("project-");
    for byte in hash.finalize() {
        use std::fmt::Write;
        write!(id, "{byte:02x}").unwrap();
    }
    let project = root.join(id);
    if project.try_exists()? {
        // Reuse the working copy (including local edits); never unpack over it.
        if !fs::symlink_metadata(&project)?.is_dir()
            || !fs::symlink_metadata(project.join("relift.toml"))?.is_file()
        {
            return Err(io::Error::other("Invalid existing project folder"));
        }
        return Ok(PreparedProject {
            project,
            staging: None,
        });
    }
    fs::create_dir_all(root)?;
    let staging = tempfile::tempdir_in(root)?;
    for (name, data) in files {
        // Callers supply only checked relative regular files. Exclusive creation
        // also catches filesystem-specific aliases on case-insensitive volumes.
        let target = staging.path().join(name);
        fs::create_dir_all(target.parent().unwrap())?;
        fs::File::create_new(target)?.write_all(&data)?;
    }
    if !crate::inspect_source(staging.path())?.is_project {
        return Err(io::Error::other("Invalid relift.toml in project ZIP"));
    }
    Ok(PreparedProject {
        project,
        staging: Some(staging),
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::{Cursor, Write};

    fn fixture(recipe: &[u8]) -> Vec<u8> {
        let mut zip = zip::ZipWriter::new(Cursor::new(Vec::new()));
        for (name, contents) in [
            ("game-main/relift.toml", recipe),
            ("game-main/src/file.c", b"source"),
        ] {
            zip.start_file(name, zip::write::SimpleFileOptions::default())
                .unwrap();
            zip.write_all(contents).unwrap();
        }
        zip.finish().unwrap().into_inner()
    }

    #[test]
    fn project_zip_larger_than_64_mib() {
        use std::io::{Seek, SeekFrom};
        let home = tempfile::tempdir().unwrap();
        let path = home.path().join("large.zip");
        // A sparse prefix crosses the old input limit without a large payload.
        let mut file = relift_cache::resume_partial(&path, 0).unwrap();
        file.seek(SeekFrom::Start(64 << 20)).unwrap();
        let mut zip = zip::ZipWriter::new(file);
        zip.start_file("relift.toml", zip::write::SimpleFileOptions::default())
            .unwrap();
        let recipe = b"[game]\nguest='linux'\n";
        zip.write_all(recipe).unwrap();
        drop(zip.finish().unwrap());
        assert!(fs::metadata(&path).unwrap().len() > 64 << 20);
        let project = open(&path, Some(&home.path().join("library"))).unwrap();
        assert_eq!(fs::read(project.join("relift.toml")).unwrap(), recipe);
    }

    #[test]
    fn picker_and_drop_select_the_same_project_as_its_manifest() {
        use super::super::{Kind, SourceView};
        let home = tempfile::tempdir().unwrap();
        let path = home.path().join("game.zip");
        crate::fixture_file(&path, fixture(b"[game]\nguest='linux'\n")).unwrap();
        let library = home.path().join("library");
        let mut view = SourceView {
            library: Some(library.clone()),
            picker: Some(Kind::File),
            ..Default::default()
        };
        view.select(path.clone());
        let (project, info) = view.selection.take().unwrap();
        assert!(info.is_project && project.starts_with(&library));
        assert_eq!(info.detected, Some("linux"));
        for source in [path, project.join("relift.toml"), project.clone()] {
            view.select(source);
            assert_eq!(view.selection.take().unwrap().0, project);
        }
    }

    #[test]
    fn invalid_manifest_does_not_publish_a_project() {
        let home = tempfile::tempdir().unwrap();
        let library = home.path().join("library");
        let path = home.path().join("bad.zip");
        crate::fixture_file(&path, fixture(b"not a project")).unwrap();
        assert!(open(&path, Some(&library)).is_err());
        assert!(!library.exists() || library.read_dir().unwrap().next().is_none());
    }

    #[test]
    fn github_archive_is_a_durable_project_not_a_raw_input() {
        let home = tempfile::tempdir().unwrap();
        let library = home.path().join("library");
        let path = home.path().join("game-main.ZIP");
        let recipe = b"[game]\nguest='linux'\n";
        let bytes = fixture(recipe);
        crate::fixture_file(&path, &bytes).unwrap();
        let project = open(&path, Some(&library)).unwrap();
        assert!(project.starts_with(&library), "selected {project:?}");
        assert_eq!(std::fs::read(project.join("relift.toml")).unwrap(), recipe);
        assert_eq!(
            std::fs::read(project.join("src/file.c")).unwrap(),
            b"source"
        );
        assert_eq!(std::fs::read(&path).unwrap(), bytes);
        crate::fixture_file(project.join("local.txt"), b"retain").unwrap();
        let other = home.path().join("another.zip");
        std::fs::rename(&path, &other).unwrap();
        assert_eq!(open(&other, Some(&library)).unwrap(), project);
        assert_eq!(std::fs::read(project.join("local.txt")).unwrap(), b"retain");
        crate::fixture_file(&other, fixture(b"[game]\nguest='gba'\n")).unwrap();
        assert_ne!(open(&other, Some(&library)).unwrap(), project);
        std::fs::remove_file(other).unwrap();
        assert_eq!(std::fs::read(project.join("relift.toml")).unwrap(), recipe);
    }
}
