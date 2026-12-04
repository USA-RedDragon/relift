//! macOS formats for the macOS guest: the dyld shared cache a player's
//! own Mac holds ([`dsc`]). Mach-O and fat files are read by
//! `relift-objfile`.

pub mod dsc;
