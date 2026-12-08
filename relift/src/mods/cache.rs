//! The outlines of each module, kept between builds: a build with other
//! mods outlines again only the functions whose bytes differ
//! ([`relift_analyze::rediscover`]), and an unchanged module is not
//! outlined again at all. The cache itself is shared by every guest
//! ([`relift_liftcache::outlines`]).

pub use relift_liftcache::outlines::{key, read, superset_key, write};

use crate::import::BoxError;

/// The key of every cache that holds what the analyzer and the lifter made:
/// the SHA-256 of the sources of the Switch lift path: the dependency closure
/// of `lift_hash::SWITCH_ROOTS` (`relift/lift_hash.rs`),
/// so a cache from a relift whose lifting code differs is never read, and
/// one from a relift that only differs elsewhere is.
///
/// # Errors
///
/// Never fails; the signature is kept for the callers that propagate.
pub fn tool_hash() -> Result<[u8; 32], BoxError> {
    Ok(lift_hash_switch())
}

/// [`tool_hash`] for callers that cannot fail.
pub fn lift_hash() -> [u8; 32] {
    relift_liftcache::sha256(env!("RELIFT_LIFT_HASH").as_bytes())
}

/// [`lift_hash`] of the Linux guest: the hash of its own lifting sources
/// only (`lift_hash::LINUX_CRATES`), so a change to another guest or CPU,
/// or to a comment, keeps its outlines and emitted C.
pub fn lift_hash_linux() -> [u8; 32] {
    relift_liftcache::sha256(env!("RELIFT_LIFT_HASH_LINUX").as_bytes())
}

/// [`lift_hash`] of the Switch guest: the hash of the dependency closure of
/// its lifting crates, so a change to the Linux guest, ppc, n64 or any other
/// CPU or guest keeps its outlines and emitted C, and a change to the shared
/// core re-lifts it.
pub fn lift_hash_switch() -> [u8; 32] {
    relift_liftcache::sha256(env!("RELIFT_LIFT_HASH_SWITCH").as_bytes())
}
