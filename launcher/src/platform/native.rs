//! Native implementations of the platform traits.

use super::{Cli, CliCall, CliOutput, Files, Invocation, Outcome, Pending, Report, Runner};
use std::collections::BTreeMap;
use std::io::{self, BufRead, BufReader, Read};
use std::path::{Component, Path, PathBuf};
use std::process::Stdio;
use std::time::Duration;

/// Files below one root folder on the real disk.
#[derive(Clone, Debug)]
pub struct Disk {
    root: PathBuf,
}

impl Disk {
    pub fn new(root: impl Into<PathBuf>) -> Self {
        Self { root: root.into() }
    }
    /// The whole disk: paths are used as given, relative ones from the working folder.
    pub fn ambient() -> Self {
        Self::new("")
    }
    fn at(&self, path: &Path) -> io::Result<PathBuf> {
        if self.root.as_os_str().is_empty() {
            return Ok(path.to_path_buf());
        }
        if path
            .components()
            .any(|c| matches!(c, Component::ParentDir | Component::Prefix(_)))
        {
            return Err(io::Error::new(
                io::ErrorKind::PermissionDenied,
                "path leaves the granted folder",
            ));
        }
        let relative = path.strip_prefix("/").unwrap_or(path);
        Ok(self.root.join(relative))
    }
}

impl Files for Disk {
    fn reviews_originals(&self) -> bool {
        true
    }

    fn original_digest(&self, path: &Path) -> io::Result<Option<String>> {
        let path = self.at(path)?.canonicalize()?;
        if !path.metadata()?.is_file() {
            return Err(io::Error::other("Expected a regular file"));
        }
        crate::mods::digest(&path, None).map(Some)
    }

    fn safe_input(&self, path: &Path) -> bool {
        let Ok(full) = self.at(path) else {
            return false;
        };
        #[cfg(target_os = "macos")]
        let directory_only = {
            let spelling = full.as_os_str().as_encoded_bytes();
            spelling.ends_with(b"/") || spelling.ends_with(b"/.")
        };
        #[cfg(not(target_os = "macos"))]
        let directory_only = false;
        #[cfg(target_os = "macos")]
        let full = super::resolve_system_alias(&full);
        #[cfg(target_os = "macos")]
        let full = full.components().as_path();
        // Check parents first: don't even stat a child through a link.
        for part in full.ancestors().collect::<Vec<_>>().into_iter().rev() {
            if part.as_os_str().is_empty() {
                continue;
            }
            match std::fs::symlink_metadata(part) {
                Ok(m) if m.is_dir() || m.is_file() && (!directory_only || part != full) => (),
                Err(e) if e.kind() == io::ErrorKind::NotFound => break,
                _ => return false,
            }
        }
        true
    }
    fn read(&self, path: &Path) -> io::Result<Vec<u8>> {
        std::fs::read(self.at(path)?)
    }
    fn write(&self, path: &Path, bytes: &[u8]) -> io::Result<()> {
        let full = self.at(path)?;
        if let Some(parent) = full.parent() {
            std::fs::create_dir_all(parent)?;
        }
        relift_cache::write_if_changed(&full, bytes).map(|_| ())
    }
    fn list(&self, dir: &Path) -> io::Result<Vec<String>> {
        let mut names = Vec::new();
        for entry in std::fs::read_dir(self.at(dir)?)? {
            names.push(entry?.file_name().to_string_lossy().into_owned());
        }
        names.sort();
        Ok(names)
    }
    fn len(&self, path: &Path) -> io::Result<u64> {
        let meta = std::fs::metadata(self.at(path)?)?;
        if meta.is_file() {
            Ok(meta.len())
        } else {
            Err(io::ErrorKind::NotFound.into())
        }
    }
    fn read_at(&self, path: &Path, offset: u64, max: usize) -> io::Result<Vec<u8>> {
        use std::io::Seek;
        let mut file = std::fs::File::open(self.at(path)?)?;
        file.seek(io::SeekFrom::Start(offset))?;
        let mut bytes = Vec::new();
        file.take(max as u64).read_to_end(&mut bytes)?;
        Ok(bytes)
    }
    fn is_dir(&self, path: &Path) -> bool {
        self.at(path).is_ok_and(|p| p.is_dir())
    }
    fn remove(&self, path: &Path) -> io::Result<()> {
        let full = self.at(path)?;
        match std::fs::metadata(&full) {
            Ok(m) if m.is_dir() => std::fs::remove_dir_all(full),
            Ok(_) => std::fs::remove_file(full),
            Err(e) if e.kind() == io::ErrorKind::NotFound => Ok(()),
            Err(e) => Err(e),
        }
    }
}

#[cfg(unix)]
#[path = "native/tree_unix.rs"]
mod process_tree;
#[cfg(windows)]
#[path = "native/tree_windows.rs"]
mod process_tree;
#[cfg(not(any(unix, windows)))]
mod process_tree {
    pub(super) struct Tree;

    pub(super) fn spawn(
        command: &mut std::process::Command,
    ) -> std::io::Result<(std::process::Child, Tree)> {
        command.spawn().map(|child| (child, Tree))
    }

    impl Tree {
        pub(super) fn stop(self) {}
    }
}

#[cfg(any(unix, windows))]
type ChildPause = Box<dyn Fn(&mut dyn FnMut(bool) -> bool) + Send + Sync>;

/// Runs the CLI as a child process: no shell, explicit program path.
pub struct ChildRunner {
    cli: PathBuf,
    tools: Vec<(&'static str, std::ffi::OsString)>,
    originals: BTreeMap<String, PathBuf>,
    #[cfg(any(unix, windows))]
    pause: Option<ChildPause>,
}

impl ChildRunner {
    pub fn new(cli: impl Into<PathBuf>) -> Self {
        Self {
            cli: cli.into(),
            tools: Vec::new(),
            originals: BTreeMap::new(),
            #[cfg(any(unix, windows))]
            pause: None,
        }
    }
    #[cfg(any(unix, windows))]
    pub(crate) fn with_pause(mut self, pause: ChildPause) -> Self {
        self.pause = Some(pause);
        self
    }
    /// Bind the selected original files to this runner's CLI invocations.
    pub fn with_originals(mut self, originals: BTreeMap<String, PathBuf>) -> Self {
        self.originals = originals;
        self
    }
    pub(crate) fn with_tools(mut self, tools: Vec<(&'static str, std::ffi::OsString)>) -> Self {
        self.tools = tools;
        self
    }

    fn command(&self, args: &[String]) -> std::process::Command {
        let mut cmd = relift_proc::command(&self.cli);
        // Never inherit a legacy binding meant for a different project.
        cmd.env_remove("RELIFT_NDS_ROM");
        // A queued build cannot consent to a loader download, even if the
        // verified cache entry was removed after the resource check.
        cmd.env("RELIFT_APPIMAGE_CACHE_ONLY", "1");
        cmd.env_remove(crate::components::Tool::ScreenFx.variable());
        if self
            .tools
            .iter()
            .any(|(name, _)| *name == "RELIFT_RUSTLIB_MANAGED")
        {
            for tool in crate::components::Tool::RUST_LIBS {
                cmd.env_remove(tool.variable());
            }
            cmd.env_remove("RELIFT_RTCODE_COMPONENT");
        }
        for (key, value) in &self.tools {
            cmd.env(key, value);
        }
        for (slot, path) in &self.originals {
            cmd.arg("--original").arg(slot).arg(path);
        }
        cmd.args(args);
        cmd
    }
    pub fn path(&self) -> &Path {
        &self.cli
    }
}

impl Runner for ChildRunner {
    fn program(&self) -> String {
        self.cli
            .file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_default()
    }

    fn run(&self, job: &Invocation<'_>, cancelled: &dyn Fn() -> bool) -> Report {
        if !self.cli.is_absolute() {
            return Report {
                outcome: Outcome::SpawnFailed("Expected an absolute CLI path.".into()),
                stdout: vec![],
                stderr: vec![],
            };
        }
        let mut cmd = self.command(job.args);
        if let Some(dir) = job.project {
            cmd.current_dir(dir);
        }
        cmd.stdin(Stdio::null())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        let (mut child, tree) = match process_tree::spawn(&mut cmd) {
            Ok(pair) => pair,
            Err(e) => {
                return Report {
                    outcome: Outcome::SpawnFailed(e.to_string()),
                    stdout: vec![],
                    stderr: vec![],
                };
            }
        };
        std::thread::scope(|scope| {
            let drain = |r: Box<dyn Read + Send>| {
                scope.spawn(move || {
                    let mut b = Vec::new();
                    let mut reader = BufReader::new(r);
                    loop {
                        let start = b.len();
                        match reader.read_until(b'\n', &mut b) {
                            Ok(0) | Err(_) => break,
                            Ok(_) => {
                                if let Some(observe) = job.observe {
                                    observe(String::from_utf8_lossy(&b[start..]).trim());
                                    if b.len() > 65536 {
                                        b.drain(..start);
                                    }
                                }
                            }
                        }
                    }
                    b
                })
            };
            let out = drain(Box::new(child.stdout.take().expect("piped")));
            let err = drain(Box::new(child.stderr.take().expect("piped")));
            #[cfg(any(unix, windows))]
            let mut tree = tree;
            let outcome = loop {
                if cancelled() {
                    tree.stop();
                    let _ = child.kill();
                    let _ = child.wait();
                    break Outcome::Cancelled;
                }
                if out.is_finished() && err.is_finished() {
                    match child.try_wait() {
                        Ok(Some(st)) if st.success() => break Outcome::Success,
                        Ok(Some(st)) => break Outcome::Failed(st.code()),
                        Ok(None) => {}
                        Err(e) => {
                            tree.stop();
                            let _ = child.kill();
                            let _ = child.wait();
                            break Outcome::SpawnFailed(e.to_string());
                        }
                    }
                }
                #[cfg(any(unix, windows))]
                if let Some(pause) = &self.pause {
                    pause(&mut |on| tree.pause(on));
                }
                std::thread::sleep(Duration::from_millis(10));
            };
            Report {
                outcome,
                stdout: out.join().unwrap_or_default(),
                stderr: err.join().unwrap_or_default(),
            }
        })
    }
}

/// Runs each call as a child process on its own task.
pub struct ChildCli {
    cli: PathBuf,
}

impl ChildCli {
    pub fn new(cli: impl Into<PathBuf>) -> Self {
        Self { cli: cli.into() }
    }
}

struct Running(Option<super::tasks::Task<CliOutput>>);

impl Pending for Running {
    fn poll(&mut self) -> Option<CliOutput> {
        if !self.0.as_ref()?.is_finished() {
            return None;
        }
        Some(self.0.take()?.join().unwrap_or_else(|| CliOutput {
            spawn_error: Some("The CLI call stopped.".into()),
            ..CliOutput::default()
        }))
    }
}

impl Cli for ChildCli {
    fn start(&self, call: CliCall) -> Box<dyn Pending> {
        let cli = self.cli.clone();
        Box::new(Running(Some(super::tasks::spawn(move || {
            let output = super::cli_program(&cli).and_then(|program| {
                let mut cmd = relift_proc::command(program);
                if let Some(dir) = &call.cwd {
                    cmd.current_dir(dir);
                }
                cmd.args(&call.args).stdin(Stdio::null()).output()
            });
            match output {
                Ok(o) => CliOutput {
                    code: o.status.code(),
                    stdout: o.stdout,
                    stderr: o.stderr,
                    spawn_error: None,
                },
                Err(e) => CliOutput {
                    spawn_error: Some(e.to_string()),
                    ..CliOutput::default()
                },
            }
        }))))
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::ffi::OsStr;

    #[test]
    fn queued_builds_cannot_fetch_a_missing_appimage_runtime() {
        let cmd = ChildRunner::new("relift").command(&["build".into()]);
        assert!(cmd
            .get_envs()
            .any(|(k, v)| k == "RELIFT_APPIMAGE_CACHE_ONLY" && v == Some(OsStr::new("1"))));
    }

    #[test]
    fn originals_precede_the_verb_and_preserve_native_paths() {
        #[cfg(unix)]
        let path = {
            use std::os::unix::ffi::OsStrExt;
            PathBuf::from(OsStr::from_bytes(b"-game \xff.bin"))
        };
        #[cfg(not(unix))]
        let path = PathBuf::from("-game 旅.bin");
        let runner = ChildRunner::new("relift").with_originals(BTreeMap::from([
            ("rom".into(), path.clone()),
            ("bios".into(), PathBuf::from("my bios.bin")),
        ]));
        let cmd = runner.command(&["build".into(), "--release".into()]);
        assert_eq!(
            cmd.get_args().collect::<Vec<_>>(),
            [
                OsStr::new("--original"),
                OsStr::new("bios"),
                OsStr::new("my bios.bin"),
                OsStr::new("--original"),
                OsStr::new("rom"),
                path.as_os_str(),
                OsStr::new("build"),
                OsStr::new("--release"),
            ]
        );
        assert!(cmd
            .get_envs()
            .any(|(k, v)| k == "RELIFT_NDS_ROM" && v.is_none()));
    }
}
