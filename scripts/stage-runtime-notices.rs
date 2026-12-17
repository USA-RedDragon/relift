//! Standalone filesystem adapter for shell-driven host builds (see stage-runtime-notices.sh).

use std::path::PathBuf;

#[path = "../relift/src/runtime_notices.rs"]
pub mod runtime_notices;

fn main() -> std::io::Result<()> {
    let mut args = std::env::args_os().skip(1);
    let dir = args
        .next()
        .filter(|_| args.next().is_none())
        .ok_or_else(|| {
            std::io::Error::new(
                std::io::ErrorKind::InvalidInput,
                "usage: stage-runtime-notices LICENSE_DIR",
            )
        })?;
    runtime_notices::stage_dir(&PathBuf::from(dir))
}
