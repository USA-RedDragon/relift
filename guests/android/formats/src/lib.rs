//! Android guest formats, read from bytes: the APK zip container ([`apk`]),
//! the manifest view over Android binary XML ([`manifest`]), the
//! `resources.arsc` table ([`resources`]), the native library inventory per
//! ABI ([`native`]) and DEX files ([`dex`]).
//!
//! Signatures are never verified and never required.

pub mod apk;
pub mod dex;
pub mod manifest;
pub mod native;
pub mod resources;
