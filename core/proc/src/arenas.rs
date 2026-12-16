//! One malloc arena for the few threads of a build.
//!
//! glibc gives each thread its own arena (up to eight per CPU) and keeps
//! the memory a thread freed in it, so a lift at `-j 16` held hundreds of
//! MiB that no thread used. glibc reads its arena limit from
//! `MALLOC_ARENA_MAX` once, before `main`, and the workspace forbids the
//! `unsafe` of `mallopt`; so [`limit`] starts the process again with the
//! variable set, once, before it has done anything. Children never see
//! it ([`crate::command`] removes it).

/// The variable glibc reads.
pub(crate) const VAR: &str = "MALLOC_ARENA_MAX";
/// Set in the restarted process: the limit is ours, not the user's.
pub(crate) const MARK: &str = "RELIFT_ARENA_LIMIT";

/// The arenas glibc may make: few enough that threads share the memory
/// one of them freed, enough that they do not queue on one lock.
#[cfg(all(target_os = "linux", target_env = "gnu"))]
const ARENAS: &str = "2";

/// Restarts this process with glibc's arenas limited, unless the user set
/// `MALLOC_ARENA_MAX` or this is the restarted process. Returns only when
/// it did not restart (other platforms, or `exec` failed: then the build
/// goes on with glibc's default).
pub fn limit() {
    #[cfg(all(target_os = "linux", target_env = "gnu"))]
    {
        use std::os::unix::process::CommandExt as _;
        if std::env::var_os(VAR).is_some() || std::env::var_os(MARK).is_some() {
            return;
        }
        let Ok(exe) = std::env::current_exe() else {
            return;
        };
        let mut argv = std::env::args_os();
        let arg0 = argv.next();
        let mut cmd = crate::command(exe);
        if let Some(a) = arg0 {
            cmd.arg0(a);
        }
        // Only the `exec` below returns, and only with its error.
        let _ = cmd.args(argv).env(VAR, ARENAS).env(MARK, "1").exec();
    }
}
