use std::path::Path;

use super::{BoxError, PathBuf, fs};

pub(super) enum ModInput {
    Redirect(PathBuf),
    Sources(Vec<PathBuf>),
}

fn extension(path: &Path, expected: &str) -> bool {
    path.extension().is_some_and(|ext| ext == expected)
}

fn folder(path: &Path, sources: &mut Vec<PathBuf>, depth: usize) -> Result<(), BoxError> {
    if depth > 64 {
        return Err(format!("{}: mod folder nesting exceeds 64 levels", path.display()).into());
    }
    let mut entries = fs::read_dir(path)?
        .map(|entry| entry.map(|entry| entry.path()))
        .collect::<Result<Vec<_>, _>>()?;
    entries.sort();
    for entry in entries {
        let metadata = entry.symlink_metadata()?;
        if metadata.is_dir() {
            folder(&entry, sources, depth + 1)?;
        } else if metadata.is_file() {
            if extension(&entry, "c") {
                sources.push(entry);
            }
        } else {
            return Err(
                format!("{}: expected a regular mod file or folder", entry.display()).into(),
            );
        }
    }
    Ok(())
}

pub(super) fn read(path: &Path) -> Result<ModInput, BoxError> {
    let metadata = path.symlink_metadata()?;
    if metadata.is_file() && !extension(path, "c") {
        return Ok(ModInput::Redirect(path.to_owned()));
    }
    let mut sources = Vec::new();
    if metadata.is_dir() {
        folder(&std::path::absolute(path)?, &mut sources, 0)?;
    } else if metadata.is_file() && extension(path, "c") {
        sources.push(std::path::absolute(path)?);
    }
    if sources.is_empty() {
        return Err(format!("{}: expected C source files or mod folders", path.display()).into());
    }
    Ok(ModInput::Sources(sources))
}
