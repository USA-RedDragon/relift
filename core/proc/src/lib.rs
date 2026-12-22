//! The one place that starts a subprocess.
//!
//! `clippy.toml` disallows `std::process::Command::new` everywhere else, so
//! every compiler, linker and container run goes through [`command`], where
//! logging and a fixed environment for reproducible builds will live.

use std::ffi::OsStr;
use std::process::Command;

/// A [`Command`] that runs `program`.
#[expect(
    clippy::disallowed_methods,
    reason = "the funnel clippy.toml points every other caller at"
)]
pub fn command(program: impl AsRef<OsStr>) -> Command {
    let mut c = Command::new(program);
    if std::env::var_os(arenas::MARK).is_some() {
        // The arena limit is relift's own; a compiler gets glibc's default.
        c.env_remove(arenas::VAR).env_remove(arenas::MARK);
    }
    c
}

pub mod arenas;
pub mod memlog;
pub mod workers;

/// Let Unix compiler subprocesses inherit the highest permitted descriptor limit.
/// Leave the hard limit alone and continue if the OS denies the request.
#[cfg(unix)]
pub fn raise_nofile_limit() {
    use nix::sys::resource::{Resource, getrlimit, setrlimit};

    let resource = Resource::RLIMIT_NOFILE;
    if let Ok((soft, hard)) = getrlimit(resource)
        && soft != hard
    {
        let _ = setrlimit(resource, hard, hard);
    }
}

/// No descriptor limit adjustment on non-Unix hosts.
#[cfg(not(unix))]
pub fn raise_nofile_limit() {}

#[cfg(all(test, unix))]
mod tests {
    use nix::sys::resource::{Resource, getrlimit, setrlimit};

    #[test]
    fn nofile_soft_limit_reaches_hard_limit() {
        const CHILD: &str = "RELIFT_TEST_NOFILE_CHILD";
        if std::env::var_os(CHILD).is_some() {
            let resource = Resource::RLIMIT_NOFILE;
            let (_, maximum) = getrlimit(resource).unwrap();
            let maximum = maximum.min(256);
            assert!(maximum > 1);
            setrlimit(resource, maximum / 2, maximum).unwrap();

            super::raise_nofile_limit();
            assert_eq!(getrlimit(resource).unwrap(), (maximum, maximum));
            super::raise_nofile_limit();
            assert_eq!(getrlimit(resource).unwrap(), (maximum, maximum));
            return;
        }

        let output = super::command(std::env::current_exe().unwrap())
            .args(["--exact", "tests::nofile_soft_limit_reaches_hard_limit"])
            .env(CHILD, "1")
            .output()
            .unwrap();
        assert!(
            output.status.success(),
            "child failed:\n{}\n{}",
            String::from_utf8_lossy(&output.stdout),
            String::from_utf8_lossy(&output.stderr)
        );
    }
}
