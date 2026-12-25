//! `PARAM.SFO`.
//!
//! Reuse: the container is the one the PSP uses, so the parser lives in the
//! shared `relift-sfo` crate (moved out of the PSP formats crate) and is
//! re-exported here. A Vita SFO differs only in its keys, such as `TITLE_ID`,
//! `TITLE`, `CATEGORY` and `APP_VER`.

pub use relift_sfo::{Sfo, Value};
