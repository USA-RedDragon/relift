//! Preserve the notices staged by the CLI that built the game. The launcher
//! cannot substitute its own notices: it can use a different CLI version.

use std::fs;
use std::io;
use std::path::Path;

const SCREENFX_LLVM: &[(&str, &[u8])] = &[
    (
        "zig-libc++.txt",
        include_bytes!("../../gpus/screenfx/licenses/zig-libc++.txt"),
    ),
    (
        "zig-libc++abi.txt",
        include_bytes!("../../gpus/screenfx/licenses/zig-libc++abi.txt"),
    ),
    (
        "zig-libunwind.txt",
        include_bytes!("../../gpus/screenfx/licenses/zig-libunwind.txt"),
    ),
];

pub(crate) fn copy(source: &Path, target: &Path) -> io::Result<()> {
    copy_tree(source, target)?;
    if !target.symlink_metadata().is_ok_and(|meta| meta.is_dir()) {
        return Ok(());
    }
    for (file, bytes) in SCREENFX_LLVM {
        if !matches!(source.join(file).symlink_metadata(), Err(err) if err.kind() == io::ErrorKind::NotFound)
        {
            continue;
        }
        let dest = target.join(file);
        if dest
            .symlink_metadata()
            .is_ok_and(|meta| meta.is_file() && meta.len() == bytes.len() as u64)
            && fs::read(&dest)?.as_slice() == *bytes
        {
            fs::remove_file(dest)?;
        }
    }
    Ok(())
}

fn copy_tree(source: &Path, target: &Path) -> io::Result<()> {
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
            copy_tree(&entry.path(), &dest)?;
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
        crate::fixture_file(source.join("runtime-NOTICES"), b"pin from this build").unwrap();
        crate::fixture_file(source.join("font-texts/OFL.txt"), b"font license").unwrap();
        fs::create_dir(&target).unwrap();
        crate::fixture_file(target.join("other.txt"), b"unrelated").unwrap();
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
        for (name, bytes) in SCREENFX_LLVM {
            crate::fixture_file(source.join(name), bytes).unwrap();
        }
        copy(&source, &target).unwrap();
        for (name, bytes) in SCREENFX_LLVM {
            assert_eq!(fs::read(target.join(name)).unwrap(), *bytes);
            fs::remove_file(source.join(name)).unwrap();
        }
        let unrelated = target.join(SCREENFX_LLVM[0].0);
        crate::fixture_file(&unrelated, b"different file").unwrap();
        copy(&source, &target).unwrap();
        assert_eq!(fs::read(unrelated).unwrap(), b"different file");
        for (name, _) in &SCREENFX_LLVM[1..] {
            assert!(!target.join(name).exists());
        }
    }
}
