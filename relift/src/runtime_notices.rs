//! Common notices shipped with Relift game builds. Platform-specific notices
//! (e.g. the AppImage loader or APK driver support) are additional to this set.

use std::io;
use std::path::Path;

const GAME_FONT_RECEIPT: (&str, &[u8]) = (
    "GAME-FONT-NOTICES",
    include_bytes!("../licenses/GAME-FONT-NOTICES"),
);
const NOTO_CJK_OFL: (&str, &[u8]) = (
    "NotoCJK-LICENSE",
    include_bytes!("../licenses/NotoCJK-LICENSE"),
);

const AGGREGATE: (&str, &[u8]) = (
    "runtime-NOTICES",
    include_bytes!("../licenses/runtime-NOTICES"),
);
const AGGREGATE_END: &str = "---- End of relift runtime notices ----\n";
/// The device component's heading in the runtime notice format.
pub(crate) const DEVICE_SECTION: &str = include_str!("../licenses/runtime-device-heading.txt");

const FILES: &[(&str, &[u8])] = &[
    ("relift-LICENSE", include_bytes!("../../LICENSE")),
    (
        "screenfx-NOTICES",
        include_bytes!("../../gpus/screenfx/NOTICE"),
    ),
    AGGREGATE,
    GAME_FONT_RECEIPT,
    NOTO_CJK_OFL,
    (
        "FONT-NOTICES",
        include_bytes!("../../launcher/licenses/FONT-NOTICES"),
    ),
    (
        "manifest.json",
        include_bytes!("../../launcher/licenses/manifest.json"),
    ),
    (
        "verbatimfonttexts/Hack-Regular.txt",
        include_bytes!("../../launcher/licenses/verbatimfonttexts/Hack-Regular.txt"),
    ),
    (
        "verbatimfonttexts/OFL.txt",
        include_bytes!("../../launcher/licenses/verbatimfonttexts/OFL.txt"),
    ),
    (
        "verbatimfonttexts/UFL.txt",
        include_bytes!("../../launcher/licenses/verbatimfonttexts/UFL.txt"),
    ),
    (
        "verbatimfonttexts/emoji-icon-font-mit-license.txt",
        include_bytes!("../../launcher/licenses/verbatimfonttexts/emoji-icon-font-mit-license.txt"),
    ),
    (
        "fxaa-LICENSE",
        include_bytes!("../../runtime/third_party/fxaa/LICENSE"),
    ),
    (
        "cmaa2-LICENSE",
        include_bytes!("../../runtime/third_party/cmaa2/LICENSE"),
    ),
    (
        "smaa-LICENSE",
        include_bytes!("../../runtime/third_party/smaa/LICENSE"),
    ),
    (
        "fsr1-LICENSE",
        include_bytes!("../../runtime/third_party/fsr1/LICENSE"),
    ),
    (
        "nis-LICENSE",
        include_bytes!("../../runtime/third_party/nis/LICENSE"),
    ),
    (
        "sgsr-LICENSE",
        include_bytes!("../../runtime/third_party/sgsr/LICENSE"),
    ),
    (
        "renderdoc-LICENSE",
        include_bytes!("../../runtime/third_party/renderdoc/LICENSE"),
    ),
    (
        "fsr2-LICENSE",
        include_bytes!("../../runtime/third_party/fsr2/LICENSE"),
    ),
    (
        "fsr3-LICENSE",
        include_bytes!("../../runtime/third_party/fsr3/LICENSE"),
    ),
    (
        "zstd-LICENSE",
        include_bytes!("../../runtime/third_party/zstd/LICENSE"),
    ),
    (
        "emu2149-LICENSE",
        include_bytes!("../../runtime/third_party/emu2149/LICENSE"),
    ),
    (
        "libatrac9-LICENSE",
        include_bytes!("../../runtime/third_party/libatrac9/LICENSE"),
    ),
    (
        "mbedtls-LICENSE",
        include_bytes!("../../runtime/third_party/mbedtls/LICENSE"),
    ),
    (
        "dav1d-LICENSE",
        include_bytes!("../../runtime/host/dav1d/NOTICE"),
    ),
];

/// Stages every common notice through `put`, with a relative, slash-separated
/// path and verbatim bytes. Use this with an archive writer, or [`stage_dir`]
/// when assembling an on-disk distribution. The set can include notices for
/// components not used by this build.
///
/// # Errors
/// Returns the first error from `put`.
pub fn stage(mut put: impl FnMut(&str, &[u8]) -> io::Result<()>) -> io::Result<()> {
    for (name, bytes) in FILES {
        put(name, bytes)?;
    }
    Ok(())
}

#[cfg(test)]
pub(crate) fn assert_staged_notices<T: AsRef<[u8]>>(
    screenfx_llvm: bool,
    mut read: impl FnMut(&str) -> Option<T>,
) {
    for (files, required) in [(FILES, true), (SCREENFX_LLVM, screenfx_llvm)] {
        for &(name, expected) in files {
            let actual = read(name);
            assert_eq!(actual.is_some(), required, "staged notice presence: {name}");
            if let Some(actual) = actual {
                assert!(actual.as_ref() == expected, "staged notice bytes: {name}");
            }
        }
    }
}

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

pub(crate) fn screenfx_llvm(linked: bool, target: &str, zig: bool) -> bool {
    linked
        && (target == "aarch64-linux-android"
            || zig
                && matches!(
                    target,
                    "x86_64-unknown-linux-gnu"
                        | "aarch64-unknown-linux-gnu"
                        | "x86_64-pc-windows-gnullvm"
                        | "aarch64-pc-windows-gnullvm"
                ))
}

pub(crate) fn stage_for(
    screenfx_llvm: bool,
    mut put: impl FnMut(&str, &[u8]) -> io::Result<()>,
) -> io::Result<()> {
    stage(&mut put)?;
    if screenfx_llvm {
        for (name, text) in SCREENFX_LLVM {
            put(name, text)?;
        }
    }
    Ok(())
}

pub(super) fn require_kind(path: &Path, directory: bool) -> io::Result<()> {
    match std::fs::symlink_metadata(path) {
        Ok(m) if (directory && m.is_dir()) || (!directory && m.is_file()) => Ok(()),
        Ok(_) => Err(io::Error::new(
            io::ErrorKind::InvalidInput,
            format!(
                "{}: expected a regular notice {} (not a link)",
                path.display(),
                if directory { "directory" } else { "file" }
            ),
        )),
        Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
        Err(e) => Err(e),
    }
}

/// Writes the common notices into `dir`, creating needed subdirectories and
/// leaving identical existing files untouched. Use a `dir` under a trusted
/// package root; links at `dir` and below are not followed.
///
/// # Errors
/// An output is not a regular file or directory, or cannot be read or written.
pub fn stage_dir(dir: &Path) -> io::Result<()> {
    write_files(dir, FILES)
}

pub(crate) fn stage_dir_for(dir: &Path, screenfx_llvm: bool) -> io::Result<()> {
    stage_dir(dir)?;
    if screenfx_llvm {
        return write_files(dir, SCREENFX_LLVM);
    }
    for (name, bytes) in SCREENFX_LLVM {
        let path = dir.join(name);
        match std::fs::symlink_metadata(&path) {
            Ok(meta) if meta.is_file() && meta.len() == bytes.len() as u64 => {
                if std::fs::read(&path)?.as_slice() == *bytes {
                    std::fs::remove_file(path)?;
                }
            }
            Ok(_) => (),
            Err(err) if err.kind() == io::ErrorKind::NotFound => (),
            Err(err) => return Err(err),
        }
    }
    Ok(())
}

fn device_extension(dir: &Path) -> io::Result<Option<String>> {
    require_kind(dir, true)?;
    let notice = dir.join(AGGREGATE.0);
    require_kind(&notice, false)?;
    use std::io::Read as _;
    const LIMIT: u64 = 2 * 1024 * 1024;
    let mut bytes = String::new();
    match std::fs::File::open(&notice) {
        Ok(file) => file.take(LIMIT).read_to_string(&mut bytes)?,
        Err(error) if error.kind() == io::ErrorKind::NotFound => return Ok(None),
        Err(error) => return Err(error),
    };
    if bytes.len() as u64 >= LIMIT {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "oversize runtime notice",
        ));
    }
    let heading = format!("\n{DEVICE_SECTION}");
    let Some((_, extension)) = bytes.split_once(heading.as_str()) else {
        return Ok(None);
    };
    if !bytes.starts_with("Relift runtime source-component notices\nRuntime notice format: 1\n")
        || !extension.ends_with(AGGREGATE_END)
        || extension.contains(DEVICE_SECTION)
        || bytes.contains('\0')
    {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid device archive notice",
        ));
    }
    Ok(Some(extension.to_owned()))
}

fn program_dir(exe: &Path) -> io::Result<std::path::PathBuf> {
    Ok(exe
        .parent()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "the program has no folder"))?
        .join("licenses"))
}

fn combine(extension: &str) -> Vec<u8> {
    let mut bytes = AGGREGATE
        .1
        .strip_suffix(AGGREGATE_END.as_bytes())
        .expect("embedded runtime notice footer")
        .to_vec();
    bytes.extend_from_slice(DEVICE_SECTION.as_bytes());
    bytes.extend_from_slice(extension.as_bytes());
    bytes
}

/// Uses the installed runtime component's own device notice only if it
/// identifies the exact archive that just linked. Older components can
/// contain the common notices without the device section.
pub(crate) fn beside_linked_devices(
    exe: &Path,
    screenfx_llvm: bool,
    component_lib: &Path,
    archive_sha256: impl FnOnce() -> io::Result<String>,
) -> io::Result<()> {
    let dir = program_dir(exe)?;
    stage_dir_for(&dir, screenfx_llvm)?;
    if let Some(extension) = device_extension(component_lib)? {
        let archive_sha256 = archive_sha256()?;
        let header = extension
            .split("\n===== ")
            .next()
            .expect("device notice header");
        if !header
            .lines()
            .any(|line| line.strip_prefix("Archive SHA-256: ") == Some(archive_sha256.as_str()))
        {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "device notice does not match the linked archive",
            ));
        }
        write_files(&dir, &[(AGGREGATE.0, &combine(&extension))])?;
    }
    Ok(())
}

/// Package the notices staged with the linked program, keeping the rest of
/// the common notice collection and the platform-specific additions intact.
pub(crate) fn stage_dir_from_program(
    dir: &Path,
    screenfx_llvm: bool,
    exe: &Path,
) -> io::Result<()> {
    let extension = device_extension(&program_dir(exe)?)?;
    stage_dir_for(dir, screenfx_llvm)?;
    if let Some(extension) = extension {
        write_files(dir, &[(AGGREGATE.0, &combine(&extension))])?;
    }
    Ok(())
}

pub(crate) fn stage_for_program(
    screenfx_llvm: bool,
    exe: Option<&Path>,
    mut put: impl FnMut(&str, &[u8]) -> io::Result<()>,
) -> io::Result<()> {
    let extension = if let Some(exe) = exe {
        device_extension(&program_dir(exe)?)?.map(|s| combine(&s))
    } else {
        None
    };
    stage_for(screenfx_llvm, |name, bytes| {
        put(
            name,
            if name == AGGREGATE.0 {
                extension.as_deref().unwrap_or(bytes)
            } else {
                bytes
            },
        )
    })
}

pub fn stage_font_dir(dir: &Path) -> io::Result<()> {
    write_files(dir, &[GAME_FONT_RECEIPT, NOTO_CJK_OFL])
}

fn write_files(dir: &Path, files: &[(&str, &[u8])]) -> io::Result<()> {
    require_kind(dir, true)?;
    std::fs::create_dir_all(dir)?;
    for &(name, bytes) in files {
        let name = Path::new(name);
        let mut parent = dir.to_path_buf();
        if let Some(relative) = name.parent() {
            for part in relative.components() {
                parent.push(part.as_os_str());
                require_kind(&parent, true)?;
                std::fs::create_dir_all(&parent)?;
            }
        }
        let path = dir.join(name);
        require_kind(&path, false)?;
        relift_cache::write_if_changed(&path, bytes)?;
    }
    Ok(())
}

/// Writes `licenses/` beside a standalone executable.
///
/// # Errors
/// `exe` has no parent directory, or one of the notices could not be staged.
pub(crate) fn beside(exe: &Path, screenfx_llvm: bool) -> io::Result<()> {
    let dir = exe
        .parent()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "the program has no folder"))?;
    stage_dir_for(&dir.join("licenses"), screenfx_llvm)
}

pub(crate) fn finish_beside(exe: &Path, screenfx_llvm: bool) -> io::Result<()> {
    stage_dir_from_program(&program_dir(exe)?, screenfx_llvm, exe)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::collections::{BTreeMap, BTreeSet};
    use std::fs;
    use std::path::PathBuf;

    struct Scratch(PathBuf);

    impl Drop for Scratch {
        fn drop(&mut self) {
            let _ = fs::remove_dir_all(&self.0);
        }
    }

    #[cfg(unix)]
    #[test]
    fn staging_does_not_follow_links_out_of_the_notice_tree() {
        use std::os::unix::fs::symlink;

        let root = Scratch(
            std::env::temp_dir().join(format!("relift-notice-links-{}", std::process::id())),
        );
        fs::create_dir(&root.0).unwrap();
        let foreign = root.0.join("foreign");
        fs::create_dir(&foreign).unwrap();
        let file = foreign.join("outside.txt");
        relift_cache::write_if_changed(&file, b"keep me").unwrap();

        let licenses = root.0.join("licenses");
        symlink(&foreign, &licenses).unwrap();
        let follows_root = stage_dir(&licenses).is_ok();
        fs::remove_file(&licenses).unwrap();
        fs::create_dir(&licenses).unwrap();
        symlink(&file, licenses.join("runtime-NOTICES")).unwrap();
        let follows_file = stage_dir(&licenses).is_ok();
        fs::remove_file(licenses.join("runtime-NOTICES")).unwrap();
        fs::hard_link(&file, licenses.join("runtime-NOTICES")).unwrap();
        stage_dir(&licenses).unwrap();
        assert!(
            !follows_root,
            "staging must reject a symlinked license directory"
        );
        assert!(!follows_file, "staging must reject a symlinked notice");
        assert_eq!(
            fs::read(file).unwrap(),
            b"keep me",
            "staging must not truncate a hard link"
        );
    }

    #[test]
    fn device_extension_is_bound_to_the_linked_archive() {
        let root = Scratch(
            std::env::temp_dir().join(format!("relift-device-notice-{}", std::process::id(),)),
        );
        let lib = root.0.join("runtime/lib");
        stage_dir(&lib).unwrap();
        let exe = root.0.join("game/game");
        let digest = "a".repeat(64);
        let extension = format!("License: MIT\n\nArchive SHA-256: {digest}\n\n{AGGREGATE_END}");
        let notice = combine(&extension);
        relift_cache::write_if_changed(&lib.join(AGGREGATE.0), &notice).unwrap();
        let err = beside_linked_devices(&exe, false, &lib, || Ok("b".repeat(64))).unwrap_err();
        assert_eq!(err.kind(), io::ErrorKind::InvalidData);
        beside_linked_devices(&exe, false, &lib, || Ok(digest)).unwrap();
        let dir = program_dir(&exe).unwrap();
        assert_eq!(fs::read(dir.join(AGGREGATE.0)).unwrap(), notice);
        let mut sink = BTreeMap::new();
        stage_for_program(false, Some(&exe), |name, bytes| {
            assert!(sink.insert(name.to_owned(), bytes.to_vec()).is_none());
            Ok(())
        })
        .unwrap();
        assert_eq!(sink[AGGREGATE.0], notice);
        stage_dir(&lib).unwrap();
        beside_linked_devices(&exe, false, &lib, || unreachable!("no device section")).unwrap();
        assert_eq!(fs::read(dir.join(AGGREGATE.0)).unwrap(), AGGREGATE.1);
    }

    #[test]
    fn only_static_screenfx_links_stage_exact_llvm_notices() {
        let root = Scratch(
            std::env::temp_dir().join(format!("relift-screenfx-notices-{}", std::process::id(),)),
        );
        let expected = [
            (
                "zig-libc++.txt",
                include_bytes!("../../gpus/screenfx/licenses/zig-libc++.txt").as_slice(),
            ),
            (
                "zig-libc++abi.txt",
                include_bytes!("../../gpus/screenfx/licenses/zig-libc++abi.txt").as_slice(),
            ),
            (
                "zig-libunwind.txt",
                include_bytes!("../../gpus/screenfx/licenses/zig-libunwind.txt").as_slice(),
            ),
        ];
        for (linked, target, zig, want) in [
            (true, "x86_64-unknown-linux-gnu", true, true),
            (true, "aarch64-unknown-linux-gnu", false, false),
            (true, "x86_64-pc-windows-gnullvm", true, true),
            (true, "aarch64-linux-android", false, true),
            (true, "aarch64-apple-darwin", true, false),
            (true, "aarch64-apple-ios", false, false),
            (false, "x86_64-unknown-linux-gnu", true, false),
        ] {
            let carries = screenfx_llvm(linked, target, zig);
            assert_eq!(carries, want, "{target} (Zig: {zig})");
            stage_dir_for(&root.0, carries).unwrap();
            let mut apk = BTreeMap::new();
            stage_for(carries, |name, bytes| {
                apk.insert(name.to_owned(), bytes.to_vec());
                Ok(())
            })
            .unwrap();
            assert_eq!(
                apk["screenfx-NOTICES"],
                include_bytes!("../../gpus/screenfx/NOTICE")
            );
            for (name, text) in expected {
                assert_eq!(apk.get(name).map(Vec::as_slice), want.then_some(text));
                assert_eq!(
                    fs::read(root.0.join(name)).ok().as_deref(),
                    want.then_some(text)
                );
            }
        }
    }

    #[test]
    fn all_directory_layouts_and_the_archive_sink_stage_the_full_set() {
        let root = Scratch(std::env::temp_dir().join(format!(
            "relift-package-notices-{}-{}",
            std::process::id(),
            std::time::SystemTime::now()
                .duration_since(std::time::UNIX_EPOCH)
                .unwrap()
                .as_nanos(),
        )));
        fs::create_dir(&root.0).unwrap();
        let mut apk = BTreeMap::new();
        stage(|name, bytes| {
            assert!(
                apk.insert(format!("assets/licenses/{name}"), bytes.to_vec())
                    .is_none()
            );
            Ok(())
        })
        .unwrap();
        let expected = BTreeSet::from([
            "relift-LICENSE",
            "screenfx-NOTICES",
            "runtime-NOTICES",
            "GAME-FONT-NOTICES",
            "NotoCJK-LICENSE",
            "FONT-NOTICES",
            "manifest.json",
            "verbatimfonttexts/Hack-Regular.txt",
            "verbatimfonttexts/OFL.txt",
            "verbatimfonttexts/UFL.txt",
            "verbatimfonttexts/emoji-icon-font-mit-license.txt",
            "fxaa-LICENSE",
            "cmaa2-LICENSE",
            "smaa-LICENSE",
            "fsr1-LICENSE",
            "nis-LICENSE",
            "sgsr-LICENSE",
            "renderdoc-LICENSE",
            "fsr2-LICENSE",
            "fsr3-LICENSE",
            "zstd-LICENSE",
            "emu2149-LICENSE",
            "libatrac9-LICENSE",
            "mbedtls-LICENSE",
            "dav1d-LICENSE",
        ]);
        let names = apk
            .keys()
            .map(|key| key.strip_prefix("assets/licenses/").unwrap());
        assert_eq!(names.collect::<BTreeSet<_>>(), expected);
        let notice = &apk["assets/licenses/runtime-NOTICES"];
        assert_eq!(notice, include_bytes!("../licenses/runtime-NOTICES"));
        assert_eq!(
            &apk["assets/licenses/screenfx-NOTICES"],
            include_bytes!("../../gpus/screenfx/NOTICE")
        );
        let screen = include_bytes!("../licenses/screen-shader-NOTICE");
        assert!(notice.windows(screen.len()).any(|window| window == screen));

        let windows = root.0.join("windows-x64/bin/game.exe");
        beside(&windows, false).unwrap();
        for layout in [
            "AppDir/usr/share/licenses/game",
            "macOS/game.app/Contents/Resources/licenses",
            "iOS/licenses.app/Relift.Licenses",
            "windows-x64/bin/licenses",
            "ps4/licenses",
            "wasm/licenses",
        ] {
            let dir = root.0.join(layout);
            if layout != "windows-x64/bin/licenses" {
                stage_dir(&dir).unwrap();
            }
            let mut staged = BTreeSet::new();
            let mut dirs = vec![dir.clone()];
            while let Some(parent) = dirs.pop() {
                for entry in fs::read_dir(parent).unwrap() {
                    let entry = entry.unwrap();
                    let path = entry.path();
                    if entry.file_type().unwrap().is_dir() {
                        dirs.push(path);
                    } else {
                        staged.insert(path.strip_prefix(&dir).unwrap().to_path_buf());
                    }
                }
            }
            assert_eq!(
                staged,
                expected.iter().map(PathBuf::from).collect(),
                "{layout}"
            );
            for name in &expected {
                assert_eq!(
                    fs::read(dir.join(name)).unwrap(),
                    apk[&format!("assets/licenses/{name}")],
                    "{layout}/{name}"
                );
            }
        }

        let blocked = root.0.join("not-a-directory");
        relift_cache::write_if_changed(&blocked, b"do not replace").unwrap();
        assert!(stage_dir(&blocked).is_err());
        assert_eq!(fs::read(blocked).unwrap(), b"do not replace");
    }
}
