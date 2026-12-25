//! Synthetic images for tests and tools; never game data.

use crate::fds::{FDS_SIDE, QD_SIDE, VERIFY};

/// Fields of a NES 2.0 or iNES header to build.
#[derive(Clone, Debug, Default)]
pub struct HeaderSpec {
    /// Byte 4 (PRG ROM size, low byte in NES 2.0).
    pub prg: u8,
    /// Byte 5 (CHR ROM size, low byte in NES 2.0).
    pub chr: u8,
    /// Byte 6.
    pub flags6: u8,
    /// Byte 7.
    pub flags7: u8,
    /// Byte 8.
    pub byte8: u8,
    /// Byte 9.
    pub byte9: u8,
    /// Byte 10.
    pub byte10: u8,
    /// Byte 11.
    pub byte11: u8,
    /// Byte 12.
    pub byte12: u8,
    /// Byte 13.
    pub byte13: u8,
    /// Byte 14.
    pub byte14: u8,
    /// Byte 15.
    pub byte15: u8,
}

/// A 16-byte header from `spec`.
#[must_use]
pub fn header(spec: &HeaderSpec) -> Vec<u8> {
    let mut h = vec![0u8; 16];
    h[..4].copy_from_slice(b"NES\x1A");
    h[4] = spec.prg;
    h[5] = spec.chr;
    h[6] = spec.flags6;
    h[7] = spec.flags7;
    h[8] = spec.byte8;
    h[9] = spec.byte9;
    h[10] = spec.byte10;
    h[11] = spec.byte11;
    h[12] = spec.byte12;
    h[13] = spec.byte13;
    h[14] = spec.byte14;
    h[15] = spec.byte15;
    h
}

/// A position-dependent byte pattern of `len` bytes, offset by `seed`.
#[must_use]
pub fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len)
        .map(|i| (i.wrapping_mul(7).wrapping_add(i / 256) as u8) ^ seed)
        .collect()
}

/// An iNES 1.0 image: `prg_units` of 16 KiB, `chr_units` of 8 KiB, a mapper,
/// the low flag bits (mirroring, battery) and an optional trainer.
#[must_use]
pub fn ines(prg_units: u8, chr_units: u8, mapper: u8, flags: u8, trainer: bool) -> Vec<u8> {
    let mut f6 = (mapper << 4) | (flags & 0x0B);
    if trainer {
        f6 |= 4;
    }
    let mut v = header(&HeaderSpec {
        prg: prg_units,
        chr: chr_units,
        flags6: f6,
        flags7: mapper & 0xF0,
        ..HeaderSpec::default()
    });
    if trainer {
        v.extend(pattern(512, 0x5A));
    }
    v.extend(pattern(usize::from(prg_units) * 16384, 0x11));
    v.extend(pattern(usize::from(chr_units) * 8192, 0x22));
    v
}

/// A NES 2.0 image around `spec`, with `prg_len` and `chr_len` bytes of ROM
/// after the header (and a trainer when `spec.flags6` asks for one).
#[must_use]
pub fn nes2(spec: &HeaderSpec, prg_len: usize, chr_len: usize) -> Vec<u8> {
    let mut s = spec.clone();
    s.flags7 = (s.flags7 & 0xF3) | 0x08;
    let mut v = header(&s);
    if s.flags6 & 4 != 0 {
        v.extend(pattern(512, 0x5A));
    }
    v.extend(pattern(prg_len, 0x11));
    v.extend(pattern(chr_len, 0x22));
    v
}

/// A UNIF chunk: id, little-endian length, data.
#[must_use]
pub fn unif_chunk(id: &[u8; 4], data: &[u8]) -> Vec<u8> {
    let mut v = id.to_vec();
    v.extend((data.len() as u32).to_le_bytes());
    v.extend_from_slice(data);
    v
}

/// A UNIF image holding `chunks`.
#[must_use]
pub fn unif(revision: u32, chunks: &[Vec<u8>]) -> Vec<u8> {
    let mut v = vec![0u8; 32];
    v[..4].copy_from_slice(b"UNIF");
    v[4..8].copy_from_slice(&revision.to_le_bytes());
    for c in chunks {
        v.extend_from_slice(c);
    }
    v
}

/// One file of a synthetic disk side.
#[derive(Clone, Debug)]
pub struct DiskFile {
    /// The file id.
    pub id: u8,
    /// The name, up to 8 bytes.
    pub name: &'static str,
    /// The load address.
    pub addr: u16,
    /// The kind byte.
    pub kind: u8,
    /// The data.
    pub data: Vec<u8>,
}

fn crc16_kermit(data: &[u8]) -> u16 {
    let mut crc: u16 = 0;
    for &b in data {
        crc ^= u16::from(b);
        for _ in 0..8 {
            crc = if crc & 1 != 0 {
                (crc >> 1) ^ 0x8408
            } else {
                crc >> 1
            };
        }
    }
    crc
}

/// One side: the info, count and file blocks, zero padded to the side length
/// of the container. `qd` adds the 2-byte CRC after every block and pads to
/// 65,536 bytes; otherwise the side is 65,500 bytes.
#[must_use]
pub fn side(
    game: &[u8; 3],
    side_no: u8,
    boot: u8,
    files: &[DiskFile],
    count: u8,
    qd: bool,
) -> Vec<u8> {
    let mut v = Vec::new();
    let block = |v: &mut Vec<u8>, b: Vec<u8>| {
        v.extend_from_slice(&b);
        if qd {
            v.extend(crc16_kermit(&b).to_le_bytes());
        }
    };
    let mut info = vec![0u8; 56];
    info[0] = 1;
    info[1..15].copy_from_slice(VERIFY);
    info[0x0F] = 0x01;
    info[0x10..0x13].copy_from_slice(game);
    info[0x13] = 0x20;
    info[0x14] = 2;
    info[0x15] = side_no;
    info[0x16] = side_no / 2;
    info[0x19] = boot;
    info[0x1F..0x22].copy_from_slice(&[0x62, 0x12, 0x25]);
    info[0x22] = 0x49;
    info[0x2C..0x2F].copy_from_slice(&[0x62, 0x12, 0x25]);
    block(&mut v, info);
    block(&mut v, vec![2, count]);
    for (n, f) in files.iter().enumerate() {
        let mut h = vec![0u8; 16];
        h[0] = 3;
        h[1] = n as u8;
        h[2] = f.id;
        h[3..11].fill(b' ');
        h[3..3 + f.name.len().min(8)].copy_from_slice(&f.name.as_bytes()[..f.name.len().min(8)]);
        h[0x0B..0x0D].copy_from_slice(&f.addr.to_le_bytes());
        h[0x0D..0x0F].copy_from_slice(&(f.data.len() as u16).to_le_bytes());
        h[0x0F] = f.kind;
        block(&mut v, h);
        let mut d = vec![4u8];
        d.extend_from_slice(&f.data);
        block(&mut v, d);
    }
    v.resize(if qd { QD_SIDE } else { FDS_SIDE }, 0);
    v
}

/// A headerless FDS image of `sides`.
#[must_use]
pub fn fds_headerless(sides: &[Vec<u8>]) -> Vec<u8> {
    sides.concat()
}

/// An FDS image with the fwNES header.
#[must_use]
pub fn fds(sides: &[Vec<u8>]) -> Vec<u8> {
    let mut v = vec![0u8; 16];
    v[..4].copy_from_slice(b"FDS\x1A");
    v[4] = sides.len() as u8;
    for s in sides {
        v.extend_from_slice(s);
    }
    v
}
