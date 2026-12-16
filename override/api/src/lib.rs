//! The Rust side of the override API used by game repos. Depends on nothing in the tool.

/// The override attribute macros, reached through this crate so a game repo depends on one crate.
pub use relift_override_macros as macros;
