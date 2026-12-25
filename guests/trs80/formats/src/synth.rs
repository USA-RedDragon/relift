//! Synthetic files for tests and tools; never program or disk data from a
//! real release. Every payload is a counting pattern.

use crate::crc;
use crate::jv3;

/// A counting pattern of `len` bytes starting at `seed`.
pub fn pattern(len: usize, seed: u8) -> Vec<u8> {
    (0..len).map(|i| seed.wrapping_add(i as u8)).collect()
}

/// A load module: a module header named `name` (when given), a copyright
/// block, one load block per `(address, bytes)`, and a transfer address.
pub fn cmd(name: Option<&str>, blocks: &[(u16, Vec<u8>)], transfer: Option<u16>) -> Vec<u8> {
    let mut v = Vec::new();
    if let Some(n) = name {
        v.push(0x05);
        v.push(n.len() as u8);
        v.extend(n.as_bytes());
    }
    v.extend([0x1F, 4]);
    v.extend(b"TEST");
    for (addr, data) in blocks {
        assert!(!data.is_empty() && data.len() <= 256);
        v.push(0x01);
        v.push(((data.len() + 2) & 0xFF) as u8);
        v.extend(addr.to_le_bytes());
        v.extend(data);
    }
    if let Some(t) = transfer {
        v.extend([0x02, 2]);
        v.extend(t.to_le_bytes());
    }
    v
}

struct BitWriter {
    out: Vec<u8>,
    bits: usize,
}

impl BitWriter {
    fn new(shift: usize) -> BitWriter {
        BitWriter {
            out: Vec::new(),
            bits: shift,
        }
    }

    fn bit(&mut self, b: u8) {
        if self.bits / 8 >= self.out.len() {
            self.out.push(0);
        }
        if b != 0 {
            self.out[self.bits / 8] |= 0x80 >> (self.bits % 8);
        }
        self.bits += 1;
    }

    fn byte(&mut self, v: u8, framed: bool) {
        if framed {
            self.bit(0);
        }
        for i in (0..8).rev() {
            self.bit((v >> i) & 1);
        }
    }
}

/// The bits of a tape: the leader and sync byte for `high` speed (1500
/// baud) or low speed, then `body`, framed with a start bit at 1500 baud.
/// The whole stream starts `shift` bits into the file (0 is byte aligned).
pub fn tape(high: bool, body: &[u8], shift: usize) -> Vec<u8> {
    let mut w = BitWriter::new(shift);
    if shift > 0 {
        w.out.push(0);
    }
    let (leader, sync) = if high { (0x55, 0x7F) } else { (0x00, 0xA5) };
    for _ in 0..64 {
        w.byte(leader, false);
    }
    w.byte(sync, false);
    for &b in body {
        w.byte(b, high);
    }
    w.out
}

/// The body of a SYSTEM tape: name, blocks, entry; the checksum of block
/// `bad_block` is wrong when given.
pub fn system_body(
    name: &str,
    blocks: &[(u16, Vec<u8>)],
    entry: u16,
    bad_block: Option<usize>,
) -> Vec<u8> {
    let mut v = vec![0x55];
    let mut n = name.as_bytes().to_vec();
    n.resize(6, b' ');
    v.extend(&n[..6]);
    for (i, (addr, data)) in blocks.iter().enumerate() {
        assert!(!data.is_empty() && data.len() <= 256);
        v.push(0x3C);
        v.push((data.len() & 0xFF) as u8);
        let [lo, hi] = addr.to_le_bytes();
        v.extend([lo, hi]);
        v.extend(data);
        let sum = data
            .iter()
            .fold(lo.wrapping_add(hi), |a, &b| a.wrapping_add(b));
        v.push(if bad_block == Some(i) {
            sum.wrapping_add(1)
        } else {
            sum
        });
    }
    v.push(0x78);
    v.extend(entry.to_le_bytes());
    v
}

/// The body of a BASIC tape named `name` holding `program`.
pub fn basic_body(name: u8, program: &[u8]) -> Vec<u8> {
    let mut v = vec![0xD3, 0xD3, 0xD3, name];
    v.extend(program);
    v
}

/// The body of a Level I tape: start and end address (big endian), data,
/// and the checksum that makes the data sum to zero.
pub fn level_one_body(start: u16, data: &[u8]) -> Vec<u8> {
    let end = start + data.len() as u16 - 1;
    let mut v = Vec::new();
    v.extend(start.to_be_bytes());
    v.extend(end.to_be_bytes());
    v.extend(data);
    let sum = data.iter().fold(0u8, |a, &b| a.wrapping_add(b));
    v.push(sum.wrapping_neg());
    v
}

/// A JV1 image of `tracks` tracks; each sector's bytes are its track and
/// sector number then a counting pattern.
pub fn jv1(tracks: usize) -> Vec<u8> {
    let mut v = Vec::new();
    for t in 0..tracks {
        for s in 0..10u8 {
            let mut sec = pattern(256, s);
            sec[0] = t as u8;
            sec[1] = s;
            v.extend(sec);
        }
    }
    v
}

/// One JV3 sector to write: track, side, sector, flags without size and
/// side bits, and the IBM size code.
#[derive(Clone, Copy, Debug)]
pub struct Jv3Sector {
    /// The track.
    pub track: u8,
    /// The side.
    pub side: u8,
    /// The sector number.
    pub sector: u8,
    /// Density, DAM, CRC error and non-IBM bits.
    pub flags: u8,
    /// The IBM size code, 0 to 3.
    pub size_code: u8,
}

/// A JV3 image of `sectors` in one header block, free entries after them;
/// each sector's data starts with its track, side and sector number.
pub fn jv3(sectors: &[Jv3Sector], write_protect: u8) -> Vec<u8> {
    let mut head = vec![0u8; jv3::HEADER_LEN];
    let mut data = Vec::new();
    for i in 0..jv3::ENTRIES {
        let e = &mut head[i * 3..i * 3 + 3];
        match sectors.get(i) {
            Some(s) => {
                e[0] = s.track;
                e[1] = s.sector;
                e[2] = s.flags
                    | if s.side != 0 { jv3::FLAG_SIDE } else { 0 }
                    | ((s.size_code & 3) ^ 1);
                let mut d = pattern(128 << (s.size_code & 3), s.sector);
                d[0] = s.track;
                d[1] = s.side;
                d[2] = s.sector;
                data.extend(d);
            }
            None => {
                e[0] = jv3::FREE;
                e[1] = jv3::FREE;
                e[2] = 0xFC | 1;
            }
        }
    }
    head[jv3::WRITE_PROTECT] = write_protect;
    head.extend(data);
    head
}

/// The shape of a synthetic DMK image.
#[derive(Clone, Copy, Debug)]
pub struct DmkShape {
    /// Tracks per side.
    pub tracks: u8,
    /// Sides, 1 or 2.
    pub sides: u8,
    /// Sectors per track, numbered from `first_sector`.
    pub sectors: u8,
    /// The number of the first sector.
    pub first_sector: u8,
    /// The IBM size code of every sector.
    pub size_code: u8,
    /// Double density when set.
    pub double_density: bool,
    /// Store single density bytes once (option bit 6).
    pub single_bytes: bool,
    /// Break the data CRC of track 0 side 0 sector `first_sector`.
    pub bad_crc: bool,
}

fn dmk_track(shape: &DmkShape, track: u8, side: u8) -> (Vec<u8>, Vec<u16>) {
    let dd = shape.double_density;
    let step = if dd || shape.single_bytes { 1 } else { 2 };
    let mut raw: Vec<u8> = Vec::new();
    let mut ptrs = Vec::new();
    let put = |raw: &mut Vec<u8>, b: u8, n: usize| {
        for _ in 0..n * step {
            raw.push(b);
        }
    };
    let gap = if dd { 0x4E } else { 0xFF };
    put(&mut raw, gap, 16);
    for k in 0..shape.sectors {
        let n = shape.first_sector + k;
        put(&mut raw, 0x00, if dd { 12 } else { 6 });
        if dd {
            put(&mut raw, 0xA1, 3);
        }
        ptrs.push((crate::dmk::TABLE_LEN + raw.len()) as u16 | if dd { 0x8000 } else { 0 });
        let id = [0xFE, track, side, n, shape.size_code];
        let c = crc::field(dd, id);
        for b in id.into_iter().chain(c.to_be_bytes()) {
            put(&mut raw, b, 1);
        }
        put(&mut raw, gap, if dd { 22 } else { 11 });
        put(&mut raw, 0x00, if dd { 12 } else { 6 });
        if dd {
            put(&mut raw, 0xA1, 3);
        }
        let mut field = vec![0xFB];
        let mut d = pattern(128 << (shape.size_code & 3), n);
        d[0] = track;
        d[1] = side;
        d[2] = n;
        field.extend(d);
        let mut c = crc::field(dd, field.iter().copied());
        if shape.bad_crc && track == 0 && side == 0 && k == 0 {
            c ^= 1;
        }
        field.extend(c.to_be_bytes());
        for b in field {
            put(&mut raw, b, 1);
        }
        put(&mut raw, gap, 24);
    }
    (raw, ptrs)
}

/// A DMK image of `shape`.
pub fn dmk(shape: &DmkShape) -> Vec<u8> {
    let mut tracks = Vec::new();
    for t in 0..shape.tracks {
        for s in 0..shape.sides {
            tracks.push(dmk_track(shape, t, s));
        }
    }
    let body = tracks.iter().map(|(r, _)| r.len()).max().unwrap_or(0);
    let track_len = crate::dmk::TABLE_LEN + body;
    let mut v = vec![0u8; crate::dmk::HEADER_LEN];
    v[1] = shape.tracks;
    v[2..4].copy_from_slice(&(track_len as u16).to_le_bytes());
    v[4] = if shape.sides == 1 { 0x10 } else { 0 } | if shape.single_bytes { 0x40 } else { 0 };
    for (raw, ptrs) in tracks {
        let mut table = vec![0u8; crate::dmk::TABLE_LEN];
        for (i, p) in ptrs.iter().enumerate() {
            table[i * 2..i * 2 + 2].copy_from_slice(&p.to_le_bytes());
        }
        v.extend(table);
        let fill = raw.last().copied().unwrap_or(0);
        v.extend(&raw);
        v.extend(std::iter::repeat_n(fill, body - raw.len()));
    }
    v
}
