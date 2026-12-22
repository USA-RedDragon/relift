//! Replace a verified package on the same filesystem. Roll back on failed startup.
use std::{fs, io, path::Path};

#[cfg(target_os = "android")]
pub(super) fn install(package: &Path, offer: &super::Offer) -> io::Result<()> {
    let root = crate::android::root().ok_or_else(|| io::Error::other("Missing app folder."))?;
    stage(package, &root.join("update.apk"), &offer.hash)?;
    crate::android::install()
}

#[cfg(target_os = "ios")]
pub(super) fn install(_: &Path, _: &super::Offer) -> io::Result<()> {
    Err(io::Error::other("Updates are managed by iOS."))
}

#[cfg(target_arch = "wasm32")]
pub(super) fn install(_: &Path, _: &super::Offer) -> io::Result<()> {
    Err(io::Error::other(
        "Updates arrive with the site; reload to activate them.",
    ))
}

#[cfg(target_os = "linux")]
fn stage(package: &Path, output: &Path, hash: &str) -> io::Result<()> {
    // Only the child opens the new executable for writing. A fork on another
    // launcher thread could otherwise inherit the writer until exec, leaving
    // even a closed and renamed AppImage busy at restart.
    let mut child = relift_proc::command("/proc/self/exe");
    #[cfg(not(test))]
    child.arg("--stage-copy");
    // The unit test binary has libtest's main instead of the launcher's.
    #[cfg(test)]
    child.args(["--exact", "upgrade::replace::tests::stage_copy_child"]);
    let status = child
        .stdin(fs::File::open(package)?)
        .env("RELIFT_STAGE_PATH", output)
        .status()?;
    if !status.success() {
        return Err(io::Error::other(format!(
            "Could not stage AppImage: {status}"
        )));
    }
    verify(output, hash)
}

/// Internal Linux launcher entry point, before starting any UI or workers.
#[cfg(target_os = "linux")]
pub fn stage_copy() -> io::Result<()> {
    let output = std::env::var_os("RELIFT_STAGE_PATH")
        .ok_or_else(|| io::Error::other("Missing launcher staging path."))?;
    copy_package(io::stdin().lock(), Path::new(&output))
}

#[cfg(not(any(target_os = "linux", target_arch = "wasm32")))]
fn stage(package: &Path, output: &Path, hash: &str) -> io::Result<()> {
    copy_package(fs::File::open(package)?, output)?;
    verify(output, hash)
}

#[cfg(not(target_arch = "wasm32"))]
fn copy_package(mut file: impl io::Read, output: &Path) -> io::Result<()> {
    use std::io::Write;
    let mut stream = relift_cache::StreamWriter::new(output)?;
    let mut buf = [0u8; 65536];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        stream.write_all(&buf[..n])?;
    }
    stream.finish()?;
    Ok(())
}

/// Keep the previous executable pinned on the destination volume until the
/// new process presents its first frame. Never run the download in place.
#[cfg(any(all(test, not(target_arch = "wasm32")), windows, target_os = "linux"))]
fn replace_file(
    dst: &Path,
    package: &Path,
    hash: &str,
    start: impl FnOnce(&Path) -> io::Result<()>,
) -> io::Result<()> {
    if !dst.symlink_metadata()?.is_file() || !package.symlink_metadata()?.is_file() {
        return Err(io::Error::other("Expected a regular launcher file."));
    }
    let parent = dst
        .parent()
        .ok_or_else(|| io::Error::other("Missing installation folder."))?;
    let work = tempfile::Builder::new()
        .prefix(".relift-update-")
        .tempdir_in(parent)?;
    let backup = work.path().join("previous");
    let staged = work.path().join("launcher");
    stage(package, &staged, hash)?;
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt;
        fs::set_permissions(&staged, fs::Permissions::from_mode(0o755))?;
    }
    // Keep the launcher's descriptor read-only even for the final sync.
    #[cfg(unix)]
    fs::File::open(&staged)?.sync_all()?;
    // FlushFileBuffers needs a writable handle on Windows. Close before renaming.
    #[cfg(not(unix))]
    relift_cache::lock_file(&staged)?.sync_all()?;
    verify(&staged, hash)?;
    #[cfg(not(windows))]
    fs::hard_link(dst, &backup)?;
    #[cfg(windows)]
    fs::rename(dst, &backup)?;
    if let Err(e) = fs::rename(&staged, dst).and_then(|()| start(dst)) {
        #[cfg(windows)]
        if dst.exists() {
            let _ = fs::rename(dst, &staged);
        }
        if let Err(restore) = fs::rename(&backup, dst) {
            let saved = work.keep();
            return Err(io::Error::other(format!(
                "{e}. Restore failed: {restore}. Backup: {}",
                saved.display()
            )));
        }
        return Err(io::Error::other(format!(
            "Could not start the new launcher: {e}. Restored the previous version."
        )));
    }
    // Windows pins the old image until this process exits. Mark only a
    // confirmed replacement for deletion; never sweep a recovery backup.
    #[cfg(windows)]
    let _ = fs::rename(
        &backup,
        work.path().join(format!("retired-{}", std::process::id())),
    );
    Ok(())
}
#[cfg(not(target_arch = "wasm32"))]
fn verify(path: &Path, hash: &str) -> io::Result<()> {
    if crate::downloads::sha256_of(path)? != hash {
        return Err(io::Error::other(
            "The launcher checksum changed. Download it again.",
        ));
    }
    Ok(())
}

#[cfg(target_os = "linux")]
fn appimage(
    dst: &Path,
    package: &Path,
    hash: &str,
    start: impl FnOnce(&Path) -> io::Result<()>,
) -> io::Result<()> {
    use std::io::Read;
    for p in [dst, package] {
        let mut b = [0; 11];
        fs::File::open(p)?.read_exact(&mut b)?;
        if !b.starts_with(b"\x7fELF") || &b[8..] != b"AI\x02" {
            return Err(io::Error::other("Expected a type 2 AppImage."));
        }
    }
    replace_file(dst, package, hash, start)
}

/// The child must actually present a frame. Successfully spawning a corrupt
/// AppImage runtime or returning from `open` is not a successful restart.
#[cfg(not(any(target_os = "android", target_arch = "wasm32")))]
fn restart(path: &Path, version: &str) -> io::Result<()> {
    #[cfg(target_os = "linux")]
    use rustix::process::{kill_process_group, waitid, Pid, Signal, WaitId, WaitIdOptions};
    #[cfg(target_os = "linux")]
    use std::os::unix::process::CommandExt;
    use std::{process::Child, time::Duration};
    use web_time::Instant;
    let temp = tempfile::Builder::new().prefix("relift-ready-").tempdir()?;
    let ready = temp.path().join("presented");
    let mut cmd = relift_proc::command(path);
    cmd.args(std::env::args_os().skip(1))
        .env("RELIFT_LAUNCHER_READY", &ready)
        .env_remove("APPDIR")
        .env_remove("APPIMAGE");
    #[cfg(windows)]
    cmd.env("RELIFT_LAUNCHER_PARENT", std::process::id().to_string());
    #[cfg(target_os = "linux")]
    cmd.process_group(0);
    let mut child = cmd.spawn()?;
    #[cfg(target_os = "linux")]
    let group = Pid::from_child(&child);
    let stop_and_wait = |child: &mut Child| {
        #[cfg(target_os = "linux")]
        let _ = kill_process_group(group, Signal::KILL);
        #[cfg(not(target_os = "linux"))]
        let _ = child.kill();
        child.wait()
    };
    let until = Instant::now() + Duration::from_secs(45);
    loop {
        #[cfg(target_os = "linux")]
        let exited = waitid(
            WaitId::Pid(group),
            WaitIdOptions::EXITED | WaitIdOptions::NOHANG | WaitIdOptions::NOWAIT,
        )?
        .is_some();
        #[cfg(not(target_os = "linux"))]
        let exited = child.try_wait()?.is_some();
        if exited {
            let status = stop_and_wait(&mut child)?;
            return Err(io::Error::other(format!("New launcher exited: {status}")));
        }
        if let Ok(s) = fs::read_to_string(&ready) {
            if s == version {
                return Ok(());
            }
            if !s.is_empty() {
                break;
            }
        }
        if Instant::now() >= until {
            break;
        }
        std::thread::park_timeout(Duration::from_millis(50));
    }
    stop_and_wait(&mut child)?;
    Err(io::Error::other(
        "The new launcher did not confirm its version.",
    ))
}

/// Acquire the process handle before acknowledging startup, so that a reused
/// PID cannot make us wait on an unrelated process. The UI never waits.
#[cfg(windows)]
fn retire_parent() {
    use std::os::windows::io::{AsRawHandle, FromRawHandle, OwnedHandle};
    use windows_sys::Win32::{
        Foundation::WAIT_OBJECT_0,
        System::Threading::{OpenProcess, WaitForSingleObject, PROCESS_SYNCHRONIZE},
    };
    let Some(pid) = std::env::var("RELIFT_LAUNCHER_PARENT")
        .ok()
        .and_then(|p| p.parse::<u32>().ok())
    else {
        return;
    };
    // SAFETY: request only synchronization rights and own the non-null handle.
    let raw = unsafe { OpenProcess(PROCESS_SYNCHRONIZE, 0, pid) };
    if raw.is_null() {
        return;
    }
    // SAFETY: OpenProcess returned a new handle; no other owner exists.
    let parent = unsafe { OwnedHandle::from_raw_handle(raw) };
    crate::platform::tasks::threaded(move || {
        // SAFETY: parent remains live until this bounded wait returns.
        if unsafe { WaitForSingleObject(parent.as_raw_handle(), 60_000) } != WAIT_OBJECT_0 {
            return;
        }
        let Ok(exe) = std::env::current_exe() else {
            return;
        };
        let Some(dir) = exe.parent() else { return };
        let Ok(entries) = fs::read_dir(dir) else {
            return;
        };
        for entry in entries.flatten() {
            if entry
                .file_name()
                .to_string_lossy()
                .starts_with(".relift-update-")
                && entry.file_type().is_ok_and(|kind| kind.is_dir())
                && fs::remove_file(entry.path().join(format!("retired-{pid}"))).is_ok()
            {
                let _ = fs::remove_dir(entry.path());
            }
        }
    });
}

/// Write once, with no ability to overwrite an existing file.
pub(crate) fn presented() {
    use std::io::Write;
    if let Some(path) = std::env::var_os("RELIFT_LAUNCHER_READY") {
        let path = Path::new(&path);
        if path.file_name() == Some(std::ffi::OsStr::new("presented"))
            && path
                .parent()
                .and_then(|p| p.file_name())
                .is_some_and(|n| n.to_string_lossy().starts_with("relift-ready-"))
        {
            if let Ok(mut f) = fs::File::create_new(path) {
                #[cfg(windows)]
                retire_parent();
                let _ = f.write_all(super::CURRENT.as_bytes());
            }
        }
    }
}

#[cfg(target_os = "linux")]
pub(super) fn install(package: &Path, offer: &super::Offer) -> io::Result<()> {
    let current = std::env::current_exe()?;
    let appdir = std::env::var_os("APPDIR").and_then(|p| fs::canonicalize(p).ok());
    let dest=std::env::var_os("APPIMAGE").map(std::path::PathBuf::from).filter(|p|p.is_absolute()&&appdir.is_some_and(|d|current.starts_with(d))).ok_or_else(||io::Error::other("This installation is managed by your Linux package manager. Use it to update relift."))?;
    crate::ui::update_receipt(&dest, &offer.hash, || {
        appimage(&dest, package, &offer.hash, |path| {
            restart(path, &offer.version)
        })
    })
}
#[cfg(windows)]
pub(super) fn install(package: &Path, offer: &super::Offer) -> io::Result<()> {
    replace_file(&std::env::current_exe()?, package, &offer.hash, |path| {
        restart(path, &offer.version)
    })
}

#[cfg(target_os = "macos")]
pub(super) fn install(package: &Path, offer: &super::Offer) -> io::Result<()> {
    let current = std::env::current_exe()?;
    let dst = current
        .ancestors()
        .find(|p| p.extension().is_some_and(|e| e == "app"))
        .ok_or_else(|| io::Error::other("Open relift from its app bundle to update."))?;
    let parent = dst
        .parent()
        .ok_or_else(|| io::Error::other("Missing Applications folder"))?;
    let work = tempfile::Builder::new()
        .prefix(".relift-update-")
        .tempdir_in(parent)?;
    let archive = work.path().join("download.zip");
    stage(package, &archive, &offer.hash)?;
    let unpack = work.path().join("unpack");
    if !relift_proc::command("/usr/bin/ditto")
        .args(["-x", "-k"])
        .arg(&archive)
        .arg(&unpack)
        .status()?
        .success()
    {
        return Err(io::Error::other("Could not unpack the launcher."));
    }
    let app = unpack.join("relift.app");
    if !app.symlink_metadata()?.is_dir()
        || !relift_proc::command("/usr/bin/codesign")
            .args(["--verify", "--deep", "--strict"])
            .arg(&app)
            .status()?
            .success()
        || !relift_proc::command("/usr/sbin/spctl")
            .args(["--assess", "--type", "execute"])
            .arg(&app)
            .status()?
            .success()
    {
        return Err(io::Error::other("macOS could not verify the update."));
    }
    let previous = work.path().join("previous.app");
    fs::rename(dst, &previous)?;
    if let Err(e) = fs::rename(&app, dst).and_then(|()| restart(&current, &offer.version)) {
        if dst.exists() {
            let _ = fs::rename(dst, &app);
        }
        if fs::rename(&previous, dst).is_err() {
            let path = work.keep();
            return Err(io::Error::other(format!(
                "Could not restore app. Backup: {}",
                path.display()
            )));
        }
        return Err(io::Error::other(format!("Restored previous app: {e}")));
    }
    Ok(())
}
#[cfg(all(test, not(target_arch = "wasm32")))]
mod tests {
    use super::*;
    #[test]
    #[cfg(target_os = "linux")]
    fn appimage_update_rejects_the_extracted_executable_and_invalid_package() {
        let dir = tempfile::tempdir().unwrap();
        let dst = dir.path().join("installed.AppImage");
        let package = dir.path().join("package");
        crate::fixture_file(&dst, b"\x7fELF1234AI\x02old").unwrap();
        crate::fixture_file(&package, b"not an AppImage").unwrap();
        let hash = crate::downloads::sha256_of(&package).unwrap();
        assert!(appimage(&dst, &package, &hash, |_| panic!("must not run")).is_err());
        crate::fixture_file(&package, b"\x7fELF1234AI\x02new").unwrap();
        let hash = crate::downloads::sha256_of(&package).unwrap();
        appimage(&dst, &package, &hash, |_| Ok(())).unwrap();
        assert_eq!(
            std::fs::read(&dst).unwrap(),
            std::fs::read(&package).unwrap()
        );
        crate::fixture_file(&dst, b"\x7fELF1234plain").unwrap();
        assert!(appimage(&dst, &package, &hash, |_| panic!("must not run")).is_err());
    }
    #[test]
    #[cfg(target_os = "linux")]
    fn stage_copy_child() {
        if std::env::var_os("RELIFT_STAGE_PATH").is_some() {
            stage_copy().unwrap();
        }
    }

    #[test]
    #[cfg(all(target_os = "linux", not(target_feature = "crt-static")))]
    fn replacement_can_run_immediately() {
        let dir = tempfile::tempdir().unwrap();
        // Force the exact fork-to-exec overlap in a separate test process.
        // Only that process gets the fsync interposer, never the test suite.
        const CHILD: &str = "_RELIFT_TEST_FORK_AT_SYNC";
        if std::env::var_os(CHILD).is_none() {
            let shim = dir.path().join("fork-at-sync.so");
            assert!(relift_proc::command("cc")
                .args(["-shared", "-fPIC", "tests/fixtures/fork-at-sync.c", "-o"])
                .arg(&shim)
                .status()
                .unwrap()
                .success());
            let out = relift_proc::command("/proc/self/exe")
                .args([
                    "--exact",
                    "upgrade::replace::tests::replacement_can_run_immediately",
                ])
                .env(CHILD, "1")
                .current_dir(dir.path())
                .env("LD_PRELOAD", "./fork-at-sync.so")
                .output()
                .unwrap();
            assert!(out.status.success(), "{out:?}");
            assert!(
                String::from_utf8_lossy(&out.stderr).contains("forked at sync"),
                "{out:?}"
            );
            return;
        }
        let dst = dir.path().join("installed");
        let package = dir.path().join("package");
        crate::fixture_file(&dst, b"old").unwrap();
        crate::fixture_file(&package, b"#!/bin/sh\nexit 0\n").unwrap();
        let hash = crate::downloads::sha256_of(&package).unwrap();
        replace_file(&dst, &package, &hash, |path| {
            assert!(relift_proc::command(path).status()?.success());
            Ok(())
        })
        .unwrap();
    }

    #[test]
    #[cfg(target_os = "linux")]
    fn rollback_disconnects_the_rejected_launcher_behind_its_runtime() {
        use std::io::Read;
        use std::os::unix::net::{UnixListener, UnixStream};
        use std::time::Duration;

        const SOCKET: &str = "RELIFT_TEST_RESTART_SOCKET";
        const TEST: &str = "upgrade::replace::tests::rollback_disconnects_the_rejected_launcher_behind_its_runtime";
        if let Some(path) = std::env::var_os(SOCKET) {
            let mut connection = UnixStream::connect(path).unwrap();
            connection
                .set_read_timeout(Some(Duration::from_secs(5)))
                .unwrap();
            presented();
            let _ = connection.read(&mut [0]);
            return;
        }

        let dir = tempfile::tempdir().unwrap();
        let socket = dir.path().join("startup.sock");
        let listener = UnixListener::bind(&socket).unwrap();
        let dest = dir.path().join("installed");
        let package = dir.path().join("candidate");
        crate::fixture_file(&dest, b"old").unwrap();
        let script = format!(
            "#!/bin/sh\n{SOCKET}=\"${{0%/*}}/startup.sock\" /proc/{}/exe --exact {TEST} &\nwait\n",
            std::process::id(),
        );
        crate::fixture_file(&package, script.as_bytes()).unwrap();
        let hash = crate::downloads::sha256_of(&package).unwrap();
        let err =
            replace_file(&dest, &package, &hash, |path| restart(path, "different")).unwrap_err();
        assert!(
            err.to_string().contains("did not confirm its version"),
            "{err}"
        );
        assert_eq!(fs::read(&dest).unwrap(), b"old");
        let (mut connection, _) = listener.accept().unwrap();
        connection
            .set_read_timeout(Some(Duration::from_secs(1)))
            .unwrap();
        assert_eq!(
            connection
                .read(&mut [0])
                .expect("rejected launcher still connected"),
            0
        );
    }

    #[test]
    fn checksum_and_startup_both_guard_replacement() {
        let dir = tempfile::tempdir().unwrap();
        let dest = dir.path().join("Launcher.AppImage");
        let package = dir.path().join("staged");
        crate::fixture_file(&dest, b"old").unwrap();
        crate::fixture_file(&package, b"new").unwrap();
        let hash = crate::downloads::sha256_of(&package).unwrap();
        assert!(replace_file(&dest, &package, "bad", |_| panic!("must not launch")).is_err());
        assert_eq!(std::fs::read(&dest).unwrap(), b"old");
        assert!(replace_file(&dest, &package, &hash, |path| {
            assert_eq!(std::fs::read(path).unwrap(), b"new");
            Err(std::io::Error::other("failed startup"))
        })
        .is_err());
        assert_eq!(std::fs::read(&dest).unwrap(), b"old");
        replace_file(&dest, &package, &hash, |_| Ok(())).unwrap();
        assert_eq!(std::fs::read(&dest).unwrap(), b"new");
    }
}
