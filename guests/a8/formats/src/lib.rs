//! The Atari 8-bit computer media formats (400, 800, XL, XE, XEGS): ATR
//! and XFD disks with the DOS 2.0/2.5 file system, ATX (VAPI) disks with
//! sector timing, FDC status, duplicate and weak sectors, DOS binary load
//! files (XEX), CAS tapes with their SIO records and boot files, CAR
//! cartridges with their type table and checksum, and raw ROM dumps. All of
//! them are plain dumps, so nothing here needs keys or decryption.
//!
//! Sources, read for facts only: the SIO2PC ATR description, the A8CAS CAS
//! format page, the public VAPI/ATX format notes, the Atari800 project's
//! cartridge type list (`DOC/cart.txt`) and the DOS 2 layout in the Atari
//! DOS manuals. No emulator code is used. This crate only reads bytes;
//! every test builds its input with [`synth`].

pub mod atr;
pub mod atx;
pub mod car;
pub mod cas;
pub mod detect;
pub mod dos2;
pub mod error;
pub mod synth;
pub mod xex;

pub use atr::{BootHeader, BootLayout, Density, Disk};
pub use atx::Atx;
pub use car::{Car, CartType, Machine, Rom};
pub use cas::Cas;
pub use detect::{Image, Kind};
pub use error::{Error, Result};
pub use xex::Xex;
