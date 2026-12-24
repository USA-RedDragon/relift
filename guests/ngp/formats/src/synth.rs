//! Synthetic cartridge images for tests and tools; never game data.

use crate::header::{COPYRIGHT, LICENSED};

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The image length.
    pub len: usize,
    /// Use the third-party license string.
    pub licensed: bool,
    /// Write no license string.
    pub no_license: bool,
    /// The startup address.
    pub startup: u32,
    /// The software id.
    pub software_id: u16,
    /// The version byte.
    pub version: u8,
    /// The system flag byte.
    pub system_flag: u8,
    /// The title, at most 12 bytes.
    pub title: String,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 512 * 1024,
            licensed: false,
            no_license: false,
            startup: 0x0020_0040,
            software_id: 0x1234,
            version: 1,
            system_flag: 0x10,
            title: "SYNTH TEST".to_string(),
        }
    }
}

/// Build an image from `spec`; the filler after the header is a pattern.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let mut r: Vec<u8> = (0..spec.len).map(|i| (i % 253) as u8).collect();
    if r.len() < 0x30 {
        return r;
    }
    if spec.no_license {
        r[..28].fill(0);
    } else {
        r[..28].copy_from_slice(if spec.licensed { &LICENSED } else { &COPYRIGHT });
    }
    r[0x1C..0x20].copy_from_slice(&spec.startup.to_le_bytes());
    r[0x20..0x22].copy_from_slice(&spec.software_id.to_le_bytes());
    r[0x22] = spec.version;
    r[0x23] = spec.system_flag;
    r[0x24..0x30].fill(0);
    let t = spec.title.as_bytes();
    let n = t.len().min(12);
    r[0x24..0x24 + n].copy_from_slice(&t[..n]);
    r
}
