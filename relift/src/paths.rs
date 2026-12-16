//! Path helpers.

use std::io;
use std::path::{Path, PathBuf};

/// The canonical form of `path` that the C compiler can search from. On
/// Windows `std::fs::canonicalize` returns a `\\?\` verbatim path, and
/// clang looks up a quoted `#include` beside the including file by
/// textual path, which fails for that form; a verbatim drive path is
/// turned back into the plain one. Elsewhere this is `canonicalize`.
///
/// # Errors
///
/// As [`std::fs::canonicalize`].
pub fn canonical(path: impl AsRef<Path>) -> io::Result<PathBuf> {
    let p = std::fs::canonicalize(path)?;
    Ok(plain(p))
}

fn plain(p: PathBuf) -> PathBuf {
    let s = p.to_string_lossy();
    match s.strip_prefix(r"\\?\") {
        Some(rest) if is_drive_path(rest) => PathBuf::from(rest),
        _ => p,
    }
}

fn is_drive_path(s: &str) -> bool {
    let b = s.as_bytes();
    b.len() >= 3 && b[0].is_ascii_alphabetic() && b[1] == b':' && (b[2] == b'\\' || b[2] == b'/')
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn only_wasi_starts_in_pwd_and_only_when_it_is_absolute() {
        let pwd = || Some(std::ffi::OsString::from("/proj"));
        assert_eq!(start_dir(pwd(), true), Some(PathBuf::from("/proj")));
        assert_eq!(start_dir(pwd(), false), None);
        assert_eq!(start_dir(Some("proj".into()), true), None);
        assert_eq!(start_dir(None, true), None);
    }

    #[test]
    fn a_verbatim_drive_path_becomes_plain() {
        assert_eq!(
            plain(PathBuf::from(r"\\?\C:\a\b")),
            PathBuf::from(r"C:\a\b")
        );
    }

    #[test]
    fn other_paths_are_kept() {
        for p in [r"\\?\UNC\host\share", r"C:\a", "/usr/lib", r"\\?\pipe"] {
            assert_eq!(plain(PathBuf::from(p)), PathBuf::from(p));
        }
    }
}

/// Creates `path`, readable by this user alone where the host has modes.
///
/// # Errors
///
/// The directory cannot be created.
pub fn private_dir(path: &Path) -> io::Result<()> {
    #[cfg(unix)]
    {
        let mut builder = std::fs::DirBuilder::new();
        std::os::unix::fs::DirBuilderExt::mode(&mut builder, 0o700);
        builder.create(path)
    }
    #[cfg(not(unix))]
    std::fs::create_dir(path)
}

/// Where a program that starts in `/` (WASI has no working directory) is
/// told to work: the guest path in `pwd`, which the host sets to the
/// directory it opened for the program.
fn start_dir(pwd: Option<std::ffi::OsString>, wasi: bool) -> Option<PathBuf> {
    pwd.filter(|p| wasi && Path::new(p).is_absolute())
        .map(PathBuf::from)
}

/// Makes `PWD` the working directory on WASI; elsewhere does nothing.
///
/// # Errors
///
/// `PWD` names a directory the host did not open.
pub fn enter_pwd() -> io::Result<()> {
    match start_dir(std::env::var_os("PWD"), cfg!(target_os = "wasi")) {
        Some(dir) => std::env::set_current_dir(dir),
        None => Ok(()),
    }
}
