//! Open a notice beneath verified directory handles rather than reopening a checked path.

use std::fs::File;
use std::path::{Component, Path};

/// `path` has been validated as a relative path by the reader. Also check the
/// full component root: accepting a replaced ancestor would bypass a leaf-only
/// no-follow open.
pub(super) fn regular_file(root: &Path, path: &Path) -> Option<File> {
    let full = std::path::absolute(root).ok()?.join(path);
    #[cfg(target_os = "macos")]
    let full = crate::platform::resolve_system_alias(&full);
    let mut parts = full.components();
    let anchor = match parts.next()? {
        Component::RootDir => Path::new("/"),
        #[cfg(windows)]
        Component::Prefix(_) => {
            if parts.next()? != Component::RootDir {
                return None;
            }
            // Preserve the platform's original drive/UNC root spelling.
            full.ancestors().last().filter(|p| p.has_root())?
        }
        _ => return None,
    };
    let mut dir = platform::anchor(anchor)?;
    let mut parts = parts.peekable();
    while let Some(Component::Normal(name)) = parts.next() {
        let directory = parts.peek().is_some();
        let child = platform::child(&dir, name, directory)?;
        if !directory {
            return child.metadata().ok()?.is_file().then_some(child);
        }
        dir = child;
    }
    None
}

#[cfg(unix)]
mod platform {
    use rustix::fs::{open, openat, Mode, OFlags};
    use std::{ffi::OsStr, fs::File, path::Path};

    const DIRECTORY: OFlags = OFlags::RDONLY
        .union(OFlags::NOFOLLOW)
        .union(OFlags::CLOEXEC)
        .union(OFlags::DIRECTORY);
    // An attacker can substitute a FIFO as well as a symlink; do not block
    // before the caller has a chance to verify the file type.
    const LEAF: OFlags = OFlags::RDONLY
        .union(OFlags::NOFOLLOW)
        .union(OFlags::CLOEXEC)
        .union(OFlags::NONBLOCK);

    pub(super) fn anchor(path: &Path) -> Option<File> {
        open(path, DIRECTORY, Mode::empty()).ok().map(File::from)
    }

    pub(super) fn child(parent: &File, name: &OsStr, directory: bool) -> Option<File> {
        openat(
            parent,
            name,
            if directory { DIRECTORY } else { LEAF },
            Mode::empty(),
        )
        .ok()
        .map(File::from)
    }
}

#[cfg(windows)]
mod platform {
    use std::ffi::OsStr;
    use std::fs::File;
    use std::os::windows::ffi::OsStrExt;
    use std::os::windows::fs::MetadataExt;
    use std::os::windows::io::{AsRawHandle, FromRawHandle};
    use std::path::Path;
    use std::ptr::{null, null_mut};
    use windows_sys::Wdk::Foundation::OBJECT_ATTRIBUTES;
    use windows_sys::Wdk::Storage::FileSystem::{
        NtCreateFile, FILE_DIRECTORY_FILE, FILE_NON_DIRECTORY_FILE, FILE_OPEN,
        FILE_OPEN_REPARSE_POINT, FILE_SYNCHRONOUS_IO_NONALERT,
    };
    use windows_sys::Win32::Foundation::{
        GENERIC_READ, INVALID_HANDLE_VALUE, OBJ_CASE_INSENSITIVE, OBJ_DONT_REPARSE, UNICODE_STRING,
    };
    use windows_sys::Win32::Storage::FileSystem::{
        CreateFileW, GetFileType, FILE_ATTRIBUTE_REPARSE_POINT, FILE_FLAG_BACKUP_SEMANTICS,
        FILE_FLAG_OPEN_REPARSE_POINT, FILE_GENERIC_READ, FILE_SHARE_DELETE, FILE_SHARE_READ,
        FILE_SHARE_WRITE, FILE_TYPE_DISK, OPEN_EXISTING,
    };
    use windows_sys::Win32::System::IO::IO_STATUS_BLOCK;

    const SHARE: u32 = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

    fn checked(file: File, directory: bool) -> Option<File> {
        // SAFETY: file owns and keeps this handle valid during the call.
        if unsafe { GetFileType(file.as_raw_handle()) } != FILE_TYPE_DISK {
            return None;
        }
        let meta = file.metadata().ok()?;
        (meta.file_attributes() & FILE_ATTRIBUTE_REPARSE_POINT == 0
            && if directory {
                meta.is_dir()
            } else {
                meta.is_file()
            })
        .then_some(file)
    }

    pub(super) fn anchor(path: &Path) -> Option<File> {
        let mut name: Vec<u16> = path.as_os_str().encode_wide().collect();
        if name.contains(&0) {
            return None;
        }
        name.push(0);
        let handle = unsafe {
            CreateFileW(
                name.as_ptr(),
                GENERIC_READ,
                SHARE,
                null(),
                OPEN_EXISTING,
                FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT,
                null_mut(),
            )
        };
        if handle == INVALID_HANDLE_VALUE {
            return None;
        }
        checked(unsafe { File::from_raw_handle(handle) }, true)
    }

    pub(super) fn child(parent: &File, name: &OsStr, directory: bool) -> Option<File> {
        let mut name: Vec<u16> = name.encode_wide().collect();
        if name.iter().any(|&unit| matches!(unit, 0 | 47 | 58 | 92)) {
            return None;
        }
        let length = u16::try_from(name.len().checked_mul(2)?).ok()?;
        let name = UNICODE_STRING {
            Length: length,
            MaximumLength: length,
            Buffer: name.as_mut_ptr(),
        };
        let attributes = OBJECT_ATTRIBUTES {
            Length: std::mem::size_of::<OBJECT_ATTRIBUTES>() as u32,
            RootDirectory: parent.as_raw_handle(),
            ObjectName: &name,
            Attributes: OBJ_CASE_INSENSITIVE | OBJ_DONT_REPARSE,
            SecurityDescriptor: null(),
            SecurityQualityOfService: null(),
        };
        let mut handle = null_mut();
        let mut status_block = IO_STATUS_BLOCK::default();
        let kind = if directory {
            FILE_DIRECTORY_FILE
        } else {
            FILE_NON_DIRECTORY_FILE
        };
        // SAFETY: the name, its buffer, the parent handle, and writable output
        // buffers stay live until the synchronous call returns. No EA or
        // allocation argument is supplied for this open-only operation.
        let status = unsafe {
            NtCreateFile(
                &mut handle,
                FILE_GENERIC_READ,
                &attributes,
                &mut status_block,
                null(),
                0,
                SHARE,
                FILE_OPEN,
                kind | FILE_OPEN_REPARSE_POINT | FILE_SYNCHRONOUS_IO_NONALERT,
                null(),
                0,
            )
        };
        if status < 0 || handle.is_null() {
            return None;
        }
        // SAFETY: successful NtCreateFile transfers ownership of this handle.
        checked(unsafe { File::from_raw_handle(handle) }, directory)
    }
}

#[cfg(all(test, target_os = "macos"))]
mod macos_tests {
    use super::*;
    use crate::platform::{Disk, Files};
    use std::os::unix::fs::symlink;

    fn check_input(root: &Path, accepted: bool) {
        let leaf = Path::new("notice.txt");
        let path = root.join(leaf);
        assert_eq!(
            (
                Disk::ambient().safe_input(&path),
                regular_file(root, leaf).is_some()
            ),
            (accepted, accepted),
            "{path:?}",
        );
    }

    fn write_notice(root: &Path) {
        relift_cache::write_if_changed(&root.join("notice.txt"), b"notice").unwrap();
    }

    #[test]
    fn accepts_the_default_temp_path() {
        let temp = tempfile::tempdir().unwrap();
        write_notice(temp.path());
        check_input(temp.path(), true);
    }

    #[test]
    fn accepts_the_system_tmp_alias() {
        let temp = tempfile::tempdir_in("/tmp").unwrap();
        write_notice(temp.path());
        check_input(temp.path(), true);
    }

    #[test]
    fn rejects_user_symlink_ancestors() {
        let temp = tempfile::tempdir_in("/private/tmp").unwrap();
        write_notice(temp.path());
        let alias = temp.path().join("var");
        symlink(temp.path(), &alias).unwrap();
        check_input(&alias, false);
    }

    #[test]
    fn rejects_symlink_with_trailing_separator_or_dot() {
        let temp = tempfile::tempdir_in("/private/var/tmp").unwrap();
        let alias = temp.path().join("linked");
        symlink(temp.path(), &alias).unwrap();
        let disk = Disk::ambient();
        assert_eq!(
            (
                disk.safe_input(&alias.join("")),
                disk.safe_input(&alias.join("."))
            ),
            (false, false),
        );
    }

    #[test]
    fn accepts_regular_files_with_inner_separators_or_dots() {
        let temp = tempfile::tempdir_in("/tmp").unwrap();
        let inner = temp.path().join("inner");
        std::fs::create_dir(&inner).unwrap();
        write_notice(&inner);
        let disk = Disk::ambient();
        for spelling in ["inner//notice.txt", "inner/./notice.txt"] {
            let path = temp.path().join(spelling);
            assert!(disk.safe_input(&path), "{path:?}");
        }
    }

    #[test]
    fn rejects_a_regular_file_with_a_directory_suffix() {
        let temp = tempfile::tempdir_in("/tmp").unwrap();
        write_notice(temp.path());
        let path = temp.path().join("notice.txt");
        let disk = Disk::ambient();
        assert!(disk.safe_input(&path));
        assert!(!disk.safe_input(&path.join("")));
        assert!(!disk.safe_input(&path.join(".")));
    }

    #[test]
    fn rejects_symlinks_below_private_var() {
        let temp = tempfile::tempdir_in("/private/var/tmp").unwrap();
        write_notice(temp.path());
        let alias = temp.path().join("linked");
        symlink(temp.path(), &alias).unwrap();
        check_input(&alias, false);
        check_input(
            &Path::new("/").join(alias.strip_prefix("/private").unwrap()),
            false,
        );
    }
}
