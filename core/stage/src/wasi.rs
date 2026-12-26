//! What a guest's `wasm32-wasip1` program is linked from: the runtime
//! sources and include paths of its plan, and the WASI host layer it uses.

use std::path::{Path, PathBuf};

use crate::BoxError;

/// The WASI host layer a program runs on.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WasiHost {
    /// Single stack with shared settings, menu, input and audio services.
    Console,
    /// Ordered CPU fibers with full core services and launcher stack switching.
    Jspi,
}

/// The runtime sources and include paths of a `wasm32-wasip1` program,
/// below the runtime root.
pub struct WasiRuntime<'a> {
    /// The include paths.
    pub include: &'a [&'a str],
    /// The source files.
    pub sources: &'a [&'a str],
    /// More source files, one per line.
    pub list: &'a str,
    /// Patterns with one `*` in the file name, each adding the matching
    /// files of its directory in name order.
    pub globs: &'a [&'a str],
    /// Quoted includes the plan's sources name but never reach, as exact
    /// `(includer, spelling)` pairs below the runtime root: headers a vendored
    /// library includes only under a configuration the plan leaves off.
    pub external_includes: &'a [(&'a str, &'a str)],
}

impl WasiRuntime<'_> {
    /// Every source file of the plan below `runtime`.
    ///
    /// # Errors
    ///
    /// A pattern is malformed or its directory cannot be read.
    pub fn files(&self, runtime: &Path) -> Result<Vec<PathBuf>, BoxError> {
        let mut files: Vec<_> = self
            .sources
            .iter()
            .copied()
            .chain(self.list.lines())
            .map(|src| runtime.join(src))
            .collect();
        for pattern in self.globs {
            files.extend(expand(runtime, pattern)?);
        }
        Ok(files)
    }
}

fn expand(runtime: &Path, pattern: &str) -> Result<Vec<PathBuf>, BoxError> {
    let (dir, name) = pattern
        .rsplit_once('/')
        .ok_or("a source pattern has a directory")?;
    let (head, tail) = name
        .split_once('*')
        .ok_or("a source pattern has one star")?;
    let mut files: Vec<PathBuf> = std::fs::read_dir(runtime.join(dir))?
        .filter_map(Result::ok)
        .map(|e| e.path())
        .filter(|p| {
            p.file_name()
                .and_then(|n| n.to_str())
                .is_some_and(|n| n.starts_with(head) && n.ends_with(tail))
        })
        .collect();
    files.sort();
    Ok(files)
}

/// The line a build prints where it stopped with the C written.
#[must_use]
pub fn stopped_at_c(out: &Path) -> String {
    format!(
        "C written to {}; compile it with zig cc on a host that can run one",
        out.join("c").display()
    )
}
