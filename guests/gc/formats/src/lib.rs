//! GameCube and Wii file formats relift reads. Every input is decrypted
//! (relift reads only decrypted files): a DOL needs no decryption at all.

pub mod disc;
pub mod dol;
pub mod rel;
