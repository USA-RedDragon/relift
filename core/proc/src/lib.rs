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
