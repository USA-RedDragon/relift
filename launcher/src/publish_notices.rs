//! Preserve the notices staged by the CLI that built the game. The launcher
//! cannot substitute its own notices: it can use a different CLI version.

use std::fs;
use std::io;
use std::path::Path;

pub(crate) fn copy(source: &Path, target: &Path) -> io::Result<()> {
    match fs::symlink_metadata(source) {
        // Older CLIs don't stage the set. Keep publishing their results as before.
        Err(e) if e.kind() == io::ErrorKind::NotFound => return Ok(()),
        Err(e) => return Err(e),
        Ok(data) if !data.is_dir() => return Err(unexpected(source)),
        Ok(_) => {}
    }
    match fs::symlink_metadata(target) {
        Ok(data) if !data.is_dir() => return Err(unexpected(target)),
        Err(e) if e.kind() == io::ErrorKind::NotFound => fs::create_dir(target)?,
        Err(e) => return Err(e),
        Ok(_) => {}
    }
    for entry in fs::read_dir(source)? {
        let entry = entry?;
        let kind = entry.file_type()?;
        let dest = target.join(entry.file_name());
        if kind.is_dir() {
            copy(&entry.path(), &dest)?;
        } else if kind.is_file() {
            match fs::symlink_metadata(&dest) {
                Ok(data) if !data.is_file() => return Err(unexpected(&dest)),
                Err(e) if e.kind() != io::ErrorKind::NotFound => return Err(e),
                _ => {}
            }
            relift_cache::write_if_changed(&dest, &fs::read(entry.path())?)?;
        } else {
            return Err(unexpected(&entry.path()));
        }
    }
    Ok(())
}

fn unexpected(path: &Path) -> io::Error {
    io::Error::new(
        io::ErrorKind::InvalidInput,
        format!("{}: unexpected notice path", path.display()),
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn publishes_nested_notices_from_the_build_without_replacing_foreign_files() {
        let dir =
            std::env::temp_dir().join(format!("relift-publish-notices-{}", std::process::id()));
        fs::create_dir(&dir).unwrap();
        struct Cleanup(std::path::PathBuf);
        impl Drop for Cleanup {
            fn drop(&mut self) {
                let _ = fs::remove_dir_all(&self.0);
            }
        }
        let _cleanup = Cleanup(dir.clone());
        let source = dir.join("cli");
        let target = dir.join("published");
        copy(&source, &target).unwrap();
        assert!(!target.exists());
        fs::create_dir_all(source.join("font-texts")).unwrap();
        fs::write(source.join("runtime-NOTICES"), b"pin from this build").unwrap();
        fs::write(source.join("font-texts/OFL.txt"), b"font license").unwrap();
        fs::create_dir(&target).unwrap();
        fs::write(target.join("other.txt"), b"unrelated").unwrap();
        copy(&source, &target).unwrap();
        assert_eq!(
            fs::read(target.join("runtime-NOTICES")).unwrap(),
            b"pin from this build"
        );
        assert_eq!(
            fs::read(target.join("font-texts/OFL.txt")).unwrap(),
            b"font license"
        );
        assert_eq!(fs::read(target.join("other.txt")).unwrap(), b"unrelated");
    }
}
