//! Synthetic cartridge images for tests and tools; never game data.

use crate::container::interleave;

/// What a synthetic image looks like.
#[derive(Clone, Debug)]
pub struct Spec {
    /// The ROM length (at least 512).
    pub len: usize,
    /// The system type field.
    pub system: String,
    /// The copyright field.
    pub copyright: String,
    /// The domestic title.
    pub domestic: String,
    /// The overseas title.
    pub overseas: String,
    /// The serial number field.
    pub serial: String,
    /// The device support letters.
    pub devices: String,
    /// The extra memory field bytes, or spaces when `None`.
    pub extra: Option<[u8; 12]>,
    /// The modem field text.
    pub modem: String,
    /// The three region bytes.
    pub region: [u8; 3],
    /// Write the correct checksum.
    pub checksum: bool,
    /// Write the 32X `MARS` entry text at `$3C0`.
    pub mars: bool,
    /// Return the image interleaved with a copier header.
    pub smd: bool,
}

impl Default for Spec {
    fn default() -> Spec {
        Spec {
            len: 0x8_0000,
            system: "SEGA MEGA DRIVE".into(),
            copyright: "(C)TEST 2001.JAN".into(),
            domestic: "SYNTHETIC CARTRIDGE".into(),
            overseas: "SYNTHETIC CARTRIDGE".into(),
            serial: "GM 00000001-00".into(),
            devices: "J".into(),
            extra: None,
            modem: String::new(),
            region: *b"JUE",
            checksum: true,
            mars: false,
            smd: false,
        }
    }
}

/// The 12-byte descriptor of RAM or EEPROM: `RA`, the type, the mark and
/// the two addresses.
#[must_use]
pub fn ram_field(type_byte: u8, mark: u8, start: u32, end: u32) -> [u8; 12] {
    let mut f = [0u8; 12];
    f[..2].copy_from_slice(b"RA");
    f[2] = type_byte;
    f[3] = mark;
    f[4..8].copy_from_slice(&start.to_be_bytes());
    f[8..12].copy_from_slice(&end.to_be_bytes());
    f
}

fn put(r: &mut [u8], at: usize, n: usize, s: &[u8]) {
    r[at..at + n].fill(b' ');
    let k = s.len().min(n);
    r[at..at + k].copy_from_slice(&s[..k]);
}

/// Build an image from `spec`. Filler bytes are never `MARS`.
#[must_use]
pub fn rom(spec: &Spec) -> Vec<u8> {
    let len = spec.len.max(0x200);
    let mut r: Vec<u8> = (0..len).map(|i| (i % 253) as u8 | 1).collect();
    put(&mut r, 0x100, 16, spec.system.as_bytes());
    put(&mut r, 0x110, 16, spec.copyright.as_bytes());
    put(&mut r, 0x120, 48, spec.domestic.as_bytes());
    put(&mut r, 0x150, 48, spec.overseas.as_bytes());
    put(&mut r, 0x180, 14, spec.serial.as_bytes());
    put(&mut r, 0x190, 16, spec.devices.as_bytes());
    r[0x1A0..0x1A4].copy_from_slice(&0u32.to_be_bytes());
    r[0x1A4..0x1A8].copy_from_slice(&((len as u32).wrapping_sub(1)).to_be_bytes());
    r[0x1A8..0x1AC].copy_from_slice(&0xFF_0000u32.to_be_bytes());
    r[0x1AC..0x1B0].copy_from_slice(&0xFF_FFFFu32.to_be_bytes());
    match spec.extra {
        Some(f) => r[0x1B0..0x1BC].copy_from_slice(&f),
        None => r[0x1B0..0x1BC].fill(b' '),
    }
    put(&mut r, 0x1BC, 12, spec.modem.as_bytes());
    r[0x1C8..0x1F0].fill(b' ');
    r[0x1F0..0x1F3].copy_from_slice(&spec.region);
    r[0x1F3..0x200].fill(b' ');
    if spec.mars {
        r[0x3C0..0x3C4].copy_from_slice(b"MARS");
    }
    if spec.checksum && len > 0x200 {
        let sum = crate::header::compute_checksum(&r);
        r[0x18E..0x190].copy_from_slice(&sum.to_be_bytes());
    }
    if spec.smd {
        return interleave(&r);
    }
    r
}
