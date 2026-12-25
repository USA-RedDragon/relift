//! The disk byte codes of the Disk II: 4-and-4 for address fields, 6-and-2
//! (16 sectors) and 5-and-3 (13 sectors) for sector data.

/// The 64 disk bytes of the 6-and-2 code, by 6-bit value.
pub const SIX_AND_TWO: [u8; 64] = [
    0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
    0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
    0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
    0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF,
];

/// The 32 disk bytes of the 5-and-3 code, by 5-bit value.
pub const FIVE_AND_THREE: [u8; 32] = [
    0xAB, 0xAD, 0xAE, 0xAF, 0xB5, 0xB6, 0xB7, 0xBA, 0xBB, 0xBD, 0xBE, 0xBF, 0xD6, 0xD7, 0xDA, 0xDB,
    0xDD, 0xDE, 0xDF, 0xEA, 0xEB, 0xED, 0xEE, 0xEF, 0xF5, 0xF6, 0xF7, 0xFA, 0xFB, 0xFD, 0xFE, 0xFF,
];

/// Nibbles of a 6-and-2 data field, checksum included.
pub const NIBBLES_62: usize = 343;
/// Nibbles of a 5-and-3 data field, checksum included.
pub const NIBBLES_53: usize = 411;

/// Marker for a disk byte that is not part of a code.
pub const INVALID: u8 = 0xFF;

fn reverse(table: &[u8]) -> [u8; 256] {
    let mut r = [INVALID; 256];
    for (v, &b) in table.iter().enumerate() {
        r[usize::from(b)] = v as u8;
    }
    r
}

/// The 4-and-4 encoding of one byte: odd bits first.
#[must_use]
pub fn encode_4and4(b: u8) -> [u8; 2] {
    [(b >> 1) | 0xAA, b | 0xAA]
}

/// The byte of a 4-and-4 pair.
#[must_use]
pub fn decode_4and4(a: u8, b: u8) -> u8 {
    ((a << 1) | 1) & b
}

fn swap2(b: u8) -> u8 {
    ((b & 1) << 1) | ((b >> 1) & 1)
}

fn chain(raw: &[u8], table: &[u8]) -> Vec<u8> {
    let mut out = Vec::with_capacity(raw.len() + 1);
    let mut prev = 0u8;
    for &r in raw {
        out.push(table[usize::from(r ^ prev)]);
        prev = r;
    }
    out.push(table[usize::from(prev)]);
    out
}

/// Why a data field did not decode.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GcrError {
    /// The field has the wrong number of nibbles.
    Length,
    /// A byte is not in the code.
    BadNibble,
    /// The checksum nibble does not match.
    BadChecksum,
}

fn unchain(nibbles: &[u8], table: &[u8]) -> Result<Vec<u8>, GcrError> {
    let rev = reverse(table);
    let (&sum, body) = nibbles.split_last().ok_or(GcrError::Length)?;
    let mut acc = 0u8;
    let mut raw = Vec::with_capacity(body.len());
    for &n in body {
        let v = rev[usize::from(n)];
        if v == INVALID {
            return Err(GcrError::BadNibble);
        }
        acc ^= v;
        raw.push(acc);
    }
    let s = rev[usize::from(sum)];
    if s == INVALID {
        return Err(GcrError::BadNibble);
    }
    if s != acc {
        return Err(GcrError::BadChecksum);
    }
    Ok(raw)
}

/// The 343 disk bytes of a 6-and-2 data field for one sector: 86 nibbles of
/// the low bit pairs, 256 of the high six bits, then the checksum.
#[must_use]
pub fn encode_62(sector: &[u8; 256]) -> Vec<u8> {
    let mut aux = [0u8; 86];
    for (i, a) in aux.iter_mut().enumerate() {
        let part = |k: usize| swap2(sector[(i + k) & 255] & 3);
        *a = part(0) | (part(86) << 2) | (part(172) << 4);
    }
    let mut raw = Vec::with_capacity(342);
    raw.extend(aux.iter());
    raw.extend(sector.iter().map(|b| b >> 2));
    chain(&raw, &SIX_AND_TWO)
}

/// The sector in 343 disk bytes of a 6-and-2 data field.
///
/// # Errors
///
/// A wrong length, a byte outside the code or a bad checksum.
pub fn decode_62(nibbles: &[u8]) -> Result<[u8; 256], GcrError> {
    if nibbles.len() != NIBBLES_62 {
        return Err(GcrError::Length);
    }
    let raw = unchain(nibbles, &SIX_AND_TWO)?;
    let mut out = [0u8; 256];
    for (y, o) in out.iter_mut().enumerate() {
        let aux = raw[y % 86];
        let shift = 2 * (y / 86);
        *o = (raw[86 + y] << 2) | swap2((aux >> shift) & 3);
    }
    Ok(out)
}

/// The 411 disk bytes of a 5-and-3 data field for one sector.
#[must_use]
pub fn encode_53(sector: &[u8; 256]) -> Vec<u8> {
    let mut buf1 = [0u8; 256];
    let mut buf2 = [0u8; 154];
    for x in 0..51usize {
        let n = 50 - x;
        let b: Vec<u8> = (0..5).map(|k| sector[5 * n + k]).collect();
        buf1[x] = b[0] >> 3;
        buf1[0x33 + x] = b[1] >> 3;
        buf1[0x66 + x] = b[2] >> 3;
        buf1[0x99 + x] = b[3] >> 3;
        buf1[0xCC + x] = b[4] >> 3;
        buf2[x] = ((b[0] & 7) << 2) | (((b[3] >> 2) & 1) << 1) | ((b[4] >> 2) & 1);
        buf2[0x33 + x] = ((b[1] & 7) << 2) | (((b[3] >> 1) & 1) << 1) | ((b[4] >> 1) & 1);
        buf2[0x66 + x] = ((b[2] & 7) << 2) | ((b[3] & 1) << 1) | (b[4] & 1);
    }
    buf2[0x99] = sector[255] & 7;
    buf1[0xFF] = sector[255] >> 3;
    let mut raw = Vec::with_capacity(410);
    raw.extend(buf2.iter().rev());
    raw.extend(buf1.iter());
    chain(&raw, &FIVE_AND_THREE)
}

/// The sector in 411 disk bytes of a 5-and-3 data field.
///
/// # Errors
///
/// A wrong length, a byte outside the code or a bad checksum.
pub fn decode_53(nibbles: &[u8]) -> Result<[u8; 256], GcrError> {
    if nibbles.len() != NIBBLES_53 {
        return Err(GcrError::Length);
    }
    let raw = unchain(nibbles, &FIVE_AND_THREE)?;
    let mut buf2 = [0u8; 154];
    for (i, v) in buf2.iter_mut().enumerate() {
        *v = raw[153 - i];
    }
    let buf1 = &raw[154..];
    let mut out = [0u8; 256];
    for x in 0..51usize {
        let n = 50 - x;
        let lo = |k: usize| (buf2[k] >> 2) & 7;
        let bit = |k: usize, s: u32| (buf2[k] >> s) & 1;
        out[5 * n] = (buf1[x] << 3) | lo(x);
        out[5 * n + 1] = (buf1[0x33 + x] << 3) | lo(0x33 + x);
        out[5 * n + 2] = (buf1[0x66 + x] << 3) | lo(0x66 + x);
        out[5 * n + 3] =
            (buf1[0x99 + x] << 3) | (bit(x, 1) << 2) | (bit(0x33 + x, 1) << 1) | bit(0x66 + x, 1);
        out[5 * n + 4] =
            (buf1[0xCC + x] << 3) | (bit(x, 0) << 2) | (bit(0x33 + x, 0) << 1) | bit(0x66 + x, 0);
    }
    out[255] = (buf1[0xFF] << 3) | (buf2[0x99] & 7);
    Ok(out)
}
