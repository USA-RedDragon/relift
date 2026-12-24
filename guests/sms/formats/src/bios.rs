//! The free replacement BIOS images relift ships as the default for the
//! consoles that need one: the ColecoJam BIOS (MIT) for the ColecoVision and
//! C-BIOS (BSD 2-Clause) for MSX1. Both are vendored verbatim in
//! `guests/sms/formats/bios` with their notices, which ship in the runtime notices
//! of every game; neither holds a byte of a console maker's firmware. A
//! project may name its own BIOS instead.

use crate::System;

/// A vendored BIOS image and where it came from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Image {
    /// The image's name for people, with its version.
    pub name: &'static str,
    /// The SPDX identifier of its license.
    pub license: &'static str,
    /// Where its source is published, at the vendored revision.
    pub source: &'static str,
    /// The image's SHA-256, lowercase hex.
    pub sha256: &'static str,
    /// The image as published.
    pub bytes: &'static [u8],
    /// The provenance notice vendored beside it, as the runtime notices
    /// carry it.
    pub notice: &'static [u8],
    /// The upstream license text vendored beside it, verbatim.
    pub license_text: &'static [u8],
}

/// The ColecoJam BIOS, build/colecojam.bin of the pinned commit.
pub const COLECOJAM: Image = Image {
    name: "ColecoJam BIOS 8a47fdc",
    license: "MIT",
    source: "https://github.com/cogliano/ColecoJam_BIOS/tree/8a47fdc502d5afdae9276422c1f159ecff5ba887",
    sha256: "0124841d4b50e7b2262dd2c077a79dfbf77dd1212ae3b49a587bffa1d83d9df4",
    bytes: include_bytes!("../bios/colecojam/colecojam.bin"),
    notice: include_bytes!("../bios/colecojam/NOTICE"),
    license_text: include_bytes!("../bios/colecojam/LICENSE"),
};

/// C-BIOS 0.29a, the international MSX1 main ROM.
pub const CBIOS_MSX1: Image = Image {
    name: "C-BIOS 0.29a",
    license: "BSD-2-Clause",
    source: "https://downloads.sourceforge.net/project/cbios/cbios/0.29/cbios-0.29a.zip",
    sha256: "921d35edf143f1fde8e53570f92f85e05854610d6a5ea76cce881f2f9040cd9c",
    bytes: include_bytes!("../bios/cbios/cbios_main_msx1.rom"),
    notice: include_bytes!("../bios/cbios/NOTICE"),
    license_text: include_bytes!("../bios/cbios/cbios.txt"),
};

/// The BIOS a build of `system` uses when its project names none; `None`
/// for a console that runs without one.
#[must_use]
pub fn default_image(system: System) -> Option<&'static Image> {
    match system {
        System::Coleco => Some(&COLECOJAM),
        System::Msx1 => Some(&CBIOS_MSX1),
        System::Sms | System::Gg | System::Sg1000 => None,
    }
}
