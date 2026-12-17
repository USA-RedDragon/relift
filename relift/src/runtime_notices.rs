//! Common notices shipped with Relift game builds. Platform-specific notices
//! (e.g. the AppImage loader or APK driver support) are additional to this set.

use std::io;
use std::path::Path;

const FILES: &[(&str, &[u8])] = &[
    ("relift-LICENSE", include_bytes!("../../LICENSE")),
    (
        "runtime-NOTICES",
        include_bytes!("../licenses/runtime-NOTICES"),
    ),
    (
        "GAME-FONT-NOTICES",
        include_bytes!("../licenses/GAME-FONT-NOTICES"),
    ),
    (
        "NotoCJK-LICENSE",
        include_bytes!("../licenses/NotoCJK-LICENSE"),
    ),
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

fn require_kind(path: &Path, directory: bool) -> io::Result<()> {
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
    require_kind(dir, true)?;
    std::fs::create_dir_all(dir)?;
    stage(|name, bytes| {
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
        relift_cache::write_if_changed(&path, bytes).map(|_| ())
    })
}

/// Writes `licenses/` beside a standalone executable.
///
/// # Errors
/// `exe` has no parent directory, or one of the notices could not be staged.
pub fn beside(exe: &Path) -> io::Result<()> {
    let dir = exe
        .parent()
        .ok_or_else(|| io::Error::new(io::ErrorKind::InvalidInput, "the program has no folder"))?;
    stage_dir(&dir.join("licenses"))
}

/// Write the standalone viewer beside the streaming Wasm module and its notices.
pub(crate) fn stage_wasm_viewer(dir: &Path) -> io::Result<()> {
    let viewer = dir.join("index.html");
    require_kind(&viewer, false)?;
    let project = std::fs::read_to_string(dir.join(crate::projectfile::FILE))?
        .parse::<toml::Table>()
        .map_err(|err| io::Error::new(io::ErrorKind::InvalidData, err))?;
    let title = project
        .get("game")
        .and_then(|game| {
            ["title", "name"].into_iter().find_map(|key| {
                game.get(key)?
                    .as_str()
                    .map(str::trim)
                    .filter(|title| !title.is_empty())
            })
        })
        .unwrap_or("relift");
    let html = include_str!("../../runtime/host/wasm/index.html").replacen(
        r#"<p id="game-title">relift</p>"#,
        &format!(r#"<p id="game-title">{}</p>"#, html_text(title)),
        1,
    );
    relift_cache::write_if_changed(&viewer, html.as_bytes())?;
    Ok(())
}

fn html_text(text: &str) -> String {
    text.replace('&', "&amp;")
        .replace('<', "&lt;")
        .replace('>', "&gt;")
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

    #[test]
    fn staged_wasm_viewer_treats_project_title_as_text() {
        let root = Scratch(
            std::env::temp_dir().join(format!("relift-wasm-viewer-{}", std::process::id())),
        );
        fs::create_dir(&root.0).unwrap();
        let (before, after) = include_str!("../../runtime/host/wasm/index.html")
            .split_once(r#"<p id="game-title">relift</p>"#)
            .unwrap();
        for (project, title) in [
            (
                "[game]\ntitle = '  </p><script>test</script> & café  '\nname = 'fallback'\n",
                "&lt;/p&gt;&lt;script&gt;test&lt;/script&gt; &amp; café",
            ),
            ("[game]\ntitle = '  '\nname = '  A & B  '\n", "A &amp; B"),
            ("[game]\ntitle = 42\nname = ' '\n", "relift"),
            ("", "relift"),
        ] {
            fs::write(root.0.join(crate::projectfile::FILE), project).unwrap();
            stage_wasm_viewer(&root.0).unwrap();
            let actual = fs::read(root.0.join("index.html")).unwrap();
            let expected = format!("{before}<p id=\"game-title\">{title}</p>{after}");
            assert!(
                actual == expected.as_bytes(),
                "viewer changed for {project:?}"
            );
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
            "dav1d-LICENSE",
        ]);
        let names = apk
            .keys()
            .map(|key| key.strip_prefix("assets/licenses/").unwrap());
        assert_eq!(names.collect::<BTreeSet<_>>(), expected);
        let notice = &apk["assets/licenses/runtime-NOTICES"];
        assert_eq!(notice, include_bytes!("../licenses/runtime-NOTICES"));
        let screen = include_bytes!("../licenses/screen-shader-NOTICE");
        assert!(notice.windows(screen.len()).any(|window| window == screen));

        let windows = root.0.join("windows-x64/bin/game.exe");
        beside(&windows).unwrap();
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
