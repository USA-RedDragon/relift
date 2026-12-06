//! What the analyzer and the emitter made of a module, kept between builds
//! for every guest: the outlines discovery found ([`outlines`]) and the C
//! of every emitted function ([`EmitStore`]).
//!
//! Both are keyed on a `tool` hash the caller gives: the hash of the
//! analyzer and lifter sources (`relift/lift_hash.rs`), so a cache made by
//! a relift whose lifting code differs is never read, and one made by a
//! relift that only differs elsewhere is.

mod emit;
pub mod outlines;

pub use emit::{Counts, EmitStore};

/// An error of the cache.
pub type BoxError = Box<dyn std::error::Error + Send + Sync>;

/// The SHA-256 of `data`.
pub fn sha256(data: &[u8]) -> [u8; 32] {
    use sha2::{Digest as _, Sha256};
    Sha256::digest(data).into()
}

/// Where a guest keeps its caches of one program or game, and the hash of
/// the lifting code that made them.
#[derive(Clone, Debug)]
pub struct Dir {
    /// The folder; each module's caches are named by its index in it.
    pub path: std::path::PathBuf,
    /// The hash of the analyzer and lifter sources.
    pub tool: [u8; 32],
}

impl Dir {
    /// The outlines file of module `i` at discovery round `round`.
    pub fn outlines(&self, i: usize, round: usize) -> std::path::PathBuf {
        self.path.join("analysis").join(format!("{i}.{round}.zst"))
    }

    /// The superset outlines file of module `i`.
    pub fn superset(&self, i: usize) -> std::path::PathBuf {
        self.path.join("analysis").join(format!("{i}.cold.zst"))
    }

    /// The emit store folder of module `i`'s unit `unit` (`""` for the
    /// hot unit, `"c"` for the cold copy).
    pub fn emit(&self, i: usize, unit: &str) -> std::path::PathBuf {
        self.path.join("emit").join(format!("{i}{unit}"))
    }
}
