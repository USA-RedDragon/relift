//! What a guest adds to its runtime object: the compiles of third-party
//! code it builds beside the runtime's layers, and the fetching of pinned
//! archives that code comes from.

use std::path::{Path, PathBuf};

use relift_build::Compile;

use crate::BoxError;

/// Fetches and unpacks the pinned archives a guest's runtime builds from.
pub trait Fetch {
    /// Downloads `url` to `to`.
    ///
    /// # Errors
    ///
    /// The download fails.
    fn download(&self, url: &str, to: &Path) -> Result<(), String>;

    /// Unpacks the tar archive `file` into `into`, dropping the first
    /// `strip` path components.
    ///
    /// # Errors
    ///
    /// The archive cannot be read or a file cannot be written.
    fn unpack_tar(&self, file: &Path, into: &Path, strip: u32) -> std::io::Result<()>;

    /// A name no other build, in this process or another, makes.
    fn unique(&self) -> String;
}

/// What a guest's runtime compiles are made with: the runtime root, the
/// runtime object's cache directory, the target's OS, whether the compiler
/// is zig's, the position-independent and static-runtime flags of the
/// build, the cache root, and the fetcher of pinned archives.
pub struct RuntimeCtx<'a> {
    /// The runtime root.
    pub rt: &'a Path,
    /// The runtime object's cache directory.
    pub rt_dir: &'a Path,
    /// The target's OS.
    pub os: &'static str,
    /// Whether the compiler is zig's.
    pub zig: bool,
    /// The position-independent flag of the build.
    pub pic: Option<String>,
    /// The static-runtime flag of the build.
    pub static_rt: Option<String>,
    /// The cache root.
    pub cache_root: &'a Path,
    /// The fetcher of pinned archives.
    pub fetch: &'a dyn Fetch,
}

/// What the libraries a guest builds itself are built with: the runtime
/// root, the cross target's triple, whether the build is a release one, the
/// cache root and the target triple this relift was built for.
pub struct LibraryCtx<'a> {
    /// The runtime root.
    pub rt: &'a Path,
    /// The cross target's triple, `None` for this host.
    pub triple: Option<&'a str>,
    /// Whether the build is a release one.
    pub release: bool,
    /// The cache root.
    pub cache_root: &'a Path,
    /// The target triple this relift was built for.
    pub host_target: &'static str,
}

/// Builds the libraries a guest's program links; a program older than one
/// of them is linked again.
pub type Libraries = fn(&LibraryCtx<'_>) -> Result<Vec<PathBuf>, BoxError>;

/// Lists the compiles a guest adds to the runtime object.
pub type RuntimeExtra = fn(&RuntimeCtx<'_>) -> Result<Vec<Compile>, BoxError>;
