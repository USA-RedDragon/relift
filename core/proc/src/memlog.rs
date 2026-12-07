//! Peak memory by phase: with `RELIFT_MEM_LOG` set, [`phase`] writes the
//! process's peak and current resident size since the last mark to standard
//! error and starts a new peak, so each line is the peak of the phase it
//! names. Linux only (reads `/proc/self/status`, resets the peak through
//! `/proc/self/clear_refs`); elsewhere it does nothing. With
//! `RELIFT_MEM_LOG=stop` a build also ends after its lift and emit
//! ([`stop`]), for tests that measure only those.

use std::sync::OnceLock;

fn on() -> bool {
    static ON: OnceLock<bool> = OnceLock::new();
    *ON.get_or_init(|| std::env::var_os("RELIFT_MEM_LOG").is_some())
}

/// Whether `RELIFT_MEM_LOG` is `stop`: the build ends once its lift and
/// emit are logged, before the compile.
pub fn stop() -> bool {
    std::env::var_os("RELIFT_MEM_LOG").is_some_and(|v| v == "stop")
}

/// The `VmHWM` and `VmRSS` lines of `/proc/self/status`, in KiB.
pub fn peak_and_now() -> Option<(u64, u64)> {
    let s = std::fs::read_to_string("/proc/self/status").ok()?;
    let kib = |key: &str| {
        s.lines()
            .find_map(|l| l.strip_prefix(key))
            .and_then(|r| r.split_whitespace().next()?.parse::<u64>().ok())
    };
    Some((kib("VmHWM:")?, kib("VmRSS:")?))
}

/// Logs the peak resident size since the last mark as the peak of `name`,
/// then starts a new peak (only with `RELIFT_MEM_LOG` set).
pub fn phase(name: &str) {
    if !on() {
        return;
    }
    if let Some((peak, now)) = peak_and_now() {
        eprintln!(
            "mem: {name}: peak {} MiB, now {} MiB",
            peak / 1024,
            now / 1024
        );
    }
    reset_peak();
}

/// Starts a new `VmHWM` (writes `5` to `/proc/self/clear_refs`): a kernel
/// control file, not a file relift_cache would write.
#[expect(
    clippy::disallowed_methods,
    reason = "a kernel control write, not an output file"
)]
fn reset_peak() {
    let _ = std::fs::write("/proc/self/clear_refs", "5");
}
