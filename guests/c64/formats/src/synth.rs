//! Synthetic images for tests and tools; never anyone's program or disk.

use crate::crt::MAGIC;
use crate::petscii;

/// A program at `load` of `len` bytes of a position-dependent pattern.
#[must_use]
pub fn prg(load: u16, len: usize) -> Vec<u8> {
    let mut v = load.to_le_bytes().to_vec();
    v.extend((0..len).map(|i| (i * 7 + i / 256) as u8 ^ 0x5A));
    v
}

/// A program at `$0801` whose one BASIC line is `10 SYS <addr>`.
#[must_use]
pub fn basic_sys(addr: u16) -> Vec<u8> {
    let digits = addr.to_string();
    let next = 0x0801 + 2 + 2 + 1 + digits.len() as u16 + 1;
    let mut v = vec![0x01, 0x08];
    v.extend_from_slice(&next.to_le_bytes());
    v.extend_from_slice(&10u16.to_le_bytes());
    v.push(0x9E);
    v.extend_from_slice(digits.as_bytes());
    v.extend_from_slice(&[0, 0, 0]);
    v
}

/// A P00 wrapping `file` under `name`.
#[must_use]
pub fn p00(name: &[u8], file: &[u8]) -> Vec<u8> {
    let mut v = b"C64File\0".to_vec();
    v.extend(petscii::pad(name, 16, 0));
    v.extend_from_slice(&[0, 0]);
    v.extend_from_slice(file);
    v
}

/// A T64 with one normal tape file per `(name, load, data)`; with
/// `bad_end` every record states the bad end address `$C3C6`.
#[must_use]
pub fn t64(files: &[(&[u8], u16, &[u8])], bad_end: bool) -> Vec<u8> {
    let slots = files.len().max(1);
    let mut v = vec![0u8; 64 + 32 * slots];
    v[..20].copy_from_slice(b"C64S tape image file");
    v[32..34].copy_from_slice(&0x0101u16.to_le_bytes());
    v[34..36].copy_from_slice(&(slots as u16).to_le_bytes());
    v[36..38].copy_from_slice(&(files.len() as u16).to_le_bytes());
    v[40..64].copy_from_slice(&petscii::pad(b"SYNTHETIC", 24, b' '));
    for (i, (name, load, data)) in files.iter().enumerate() {
        let off = v.len() as u32;
        let r = 64 + 32 * i;
        v[r] = 1;
        v[r + 1] = 0x82;
        v[r + 2..r + 4].copy_from_slice(&load.to_le_bytes());
        let end = if bad_end {
            0xC3C6
        } else {
            load.wrapping_add(data.len() as u16)
        };
        v[r + 4..r + 6].copy_from_slice(&end.to_le_bytes());
        v[r + 8..r + 12].copy_from_slice(&off.to_le_bytes());
        v[r + 16..r + 32].copy_from_slice(&petscii::pad(name, 16, b' '));
        v.extend_from_slice(data);
    }
    v
}

/// A TAP of `version` holding `pulses` (cycle lengths).
#[must_use]
pub fn tap(version: u8, pulses: &[u32]) -> Vec<u8> {
    let mut data = Vec::new();
    for &p in pulses {
        if p % 8 == 0 && (8..=255 * 8).contains(&p) {
            data.push((p / 8) as u8);
        } else if version == 0 {
            data.push(0);
        } else {
            data.push(0);
            data.extend_from_slice(&p.to_le_bytes()[..3]);
        }
    }
    let mut v = b"C64-TAPE-RAW".to_vec();
    v.extend_from_slice(&[version, 0, 0, 0]);
    v.extend_from_slice(&(data.len() as u32).to_le_bytes());
    v.extend(data);
    v
}

/// A CRT of `hardware` with lines `exrom`/`game` and CHIP packets
/// `(bank, load, data)`.
#[must_use]
pub fn crt(hardware: u16, exrom: u8, game: u8, chips: &[(u16, u16, &[u8])]) -> Vec<u8> {
    let mut v = MAGIC.to_vec();
    v.extend_from_slice(&0x40u32.to_be_bytes());
    v.extend_from_slice(&[1, 0]);
    v.extend_from_slice(&hardware.to_be_bytes());
    v.extend_from_slice(&[exrom, game, 0, 0, 0, 0, 0, 0]);
    v.extend(petscii::pad(b"SYNTHETIC", 32, 0));
    for (bank, load, data) in chips {
        v.extend_from_slice(b"CHIP");
        v.extend_from_slice(&(0x10 + data.len() as u32).to_be_bytes());
        v.extend_from_slice(&0u16.to_be_bytes());
        v.extend_from_slice(&bank.to_be_bytes());
        v.extend_from_slice(&load.to_be_bytes());
        v.extend_from_slice(&(data.len() as u16).to_be_bytes());
        v.extend_from_slice(data);
    }
    v
}

/// `len` bytes of a position-dependent pattern seeded by `seed`.
#[must_use]
pub fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| (i as u8).wrapping_mul(31).wrapping_add(seed) ^ (i >> 8) as u8)
        .collect()
}
