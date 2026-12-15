//! Project data mods. The executable's sibling directory can also contain hand-installed mods.
use std::fs;
use std::io;
use std::path::Path;

const OWNED: &str = ".relift-project-mod";

fn directory(path: &Path) -> io::Result<bool> {
    match fs::symlink_metadata(path) {
        Ok(m) if m.is_dir() => Ok(true),
        Ok(_) => Err(io::Error::other(format!(
            "{}: expected a directory, not a file or link",
            path.display()
        ))),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(false),
        Err(e) => Err(e),
    }
}

fn copy_pack(from: &Path, to: &Path) -> io::Result<()> {
    fs::create_dir(to)?;
    for entry in fs::read_dir(from)? {
        let entry = entry?;
        let dst = to.join(entry.file_name());
        let ty = entry.file_type()?;
        if ty.is_dir() {
            copy_pack(&entry.path(), &dst)?;
        } else if ty.is_file() {
            let mut writer = relift_cache::StreamWriter::new(&dst)?;
            use std::io::{Read, Write};
            let mut input = fs::File::open(entry.path())?;
            let mut buf = vec![0; 1 << 16];
            loop {
                let n = input.read(&mut buf)?;
                if n == 0 {
                    break;
                }
                writer.write_all(&buf[..n])?;
            }
            writer.finish()?;
        } else {
            return Err(io::Error::other(format!(
                "{}: not a regular file or directory",
                entry.path().display()
            )));
        }
    }
    Ok(())
}

/// Package what the build installed, never the user's own packs.
pub(crate) fn package(host: &Path, bin: &Path) -> io::Result<()> {
    let mods = host.join("mods");
    if directory(&mods)? {
        for entry in fs::read_dir(mods)? {
            let entry = entry?;
            if entry.file_type()?.is_dir() && entry.path().join(OWNED).is_file() {
                let dest = bin.join("mods");
                fs::create_dir_all(&dest)?;
                copy_pack(&entry.path(), &dest.join(entry.file_name()))?;
            }
        }
    }
    Ok(())
}

/// Install each named pack separately: never mirror over a user's own mods.
pub(crate) fn install(source: &Path, out: &Path) -> io::Result<()> {
    let mods = out.join("mods");
    let has_source = directory(source)?;
    if !directory(&mods)? {
        if !has_source {
            return Ok(());
        }
        fs::create_dir_all(&mods)?;
    }
    let mut previous = std::collections::BTreeSet::new();
    for entry in fs::read_dir(&mods)? {
        let entry = entry?;
        if entry.file_type()?.is_dir() && entry.path().join(OWNED).is_file() {
            previous.insert(entry.file_name());
        }
    }
    if has_source {
        for entry in fs::read_dir(source)? {
            let entry = entry?;
            let name = entry.file_name();
            if name.to_string_lossy().starts_with('.') {
                continue;
            }
            let dst = mods.join(&name);
            if !entry.file_type()?.is_dir() || (dst.try_exists()? && !previous.contains(&name)) {
                return Err(io::Error::other(format!(
                    "{}: expected a pack directory with no user mod of the same name",
                    entry.path().display()
                )));
            }
            let next = out.join(format!(".mod-stage-{}", std::process::id()));
            if next.try_exists()? {
                return Err(io::Error::other(format!(
                    "{} already exists",
                    next.display()
                )));
            }
            if let Err(e) = copy_pack(&entry.path(), &next) {
                let _ = fs::remove_dir_all(next);
                return Err(e);
            }
            relift_cache::write_if_changed(
                &next.join(OWNED),
                b"Installed by relift; replaced at build time.\n",
            )?;
            if previous.remove(&name) {
                fs::remove_dir_all(&dst)?;
            }
            fs::rename(next, dst)?;
        }
    }
    for name in previous {
        fs::remove_dir_all(mods.join(name))?;
    }
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn data_mods_track_source_without_removing_user_packs() -> io::Result<()> {
        let dir = std::env::temp_dir().join(format!("relift-data-mods-{}", std::process::id()));
        fs::create_dir(&dir)?;
        let source = dir.join("data-mods");
        let out = dir.join("host");
        let mods = out.join("mods");
        install(&source, &out)?;
        assert!(!mods.exists());
        fs::create_dir_all(mods.join("user"))?;
        relift_cache::write_if_changed(&mods.join("user/file"), b"user")?;
        fs::create_dir_all(source.join("fx/romfs"))?;
        let file = "fx/romfs/sample.bin";
        relift_cache::write_if_changed(&source.join(file), b"one")?;
        install(&source, &out)?;
        assert_eq!(fs::read(mods.join(file))?, b"one");
        relift_cache::write_if_changed(&source.join(file), b"two")?;
        install(&source, &out)?;
        assert_eq!(fs::read(mods.join(file))?, b"two");
        fs::create_dir(source.join("user"))?;
        assert!(install(&source, &out).is_err());
        fs::remove_dir_all(&source)?;
        install(&source, &out)?;
        assert!(!mods.join("fx").exists());
        assert_eq!(fs::read(mods.join("user/file"))?, b"user");
        fs::remove_dir_all(dir)
    }
}
