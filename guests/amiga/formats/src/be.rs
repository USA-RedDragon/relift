//! Big-endian reads and writes over byte slices, and the two checksums
//! AmigaDOS uses.

/// The big-endian word at `off`.
#[must_use]
pub fn u16_at(b: &[u8], off: usize) -> u16 {
    u16::from_be_bytes([b[off], b[off + 1]])
}

/// The big-endian longword at `off`.
#[must_use]
pub fn u32_at(b: &[u8], off: usize) -> u32 {
    u32::from_be_bytes([b[off], b[off + 1], b[off + 2], b[off + 3]])
}

/// The big-endian longword at `off`, or `None` past the end.
#[must_use]
pub fn get_u32(b: &[u8], off: usize) -> Option<u32> {
    let s = b.get(off..off.checked_add(4)?)?;
    Some(u32::from_be_bytes([s[0], s[1], s[2], s[3]]))
}

/// Write the big-endian word `v` at `off`.
pub fn put_u16(b: &mut [u8], off: usize, v: u16) {
    b[off..off + 2].copy_from_slice(&v.to_be_bytes());
}

/// Write the big-endian longword `v` at `off`.
pub fn put_u32(b: &mut [u8], off: usize, v: u32) {
    b[off..off + 4].copy_from_slice(&v.to_be_bytes());
}

/// The wrapping sum of every longword of `b`, the one at `skip` read as 0.
#[must_use]
pub fn sum_skipping(b: &[u8], skip: usize) -> u32 {
    let mut s = 0u32;
    for off in (0..b.len() / 4 * 4).step_by(4) {
        if off != skip {
            s = s.wrapping_add(u32_at(b, off));
        }
    }
    s
}

/// The filesystem block checksum: the value at `at` that makes the
/// wrapping sum of all longwords of the block zero.
#[must_use]
pub fn block_checksum(b: &[u8], at: usize) -> u32 {
    sum_skipping(b, at).wrapping_neg()
}

/// The sum with end-around carry the bootblock and the Kickstart ROM use,
/// the longword at `skip` read as 0 (`usize::MAX` skips nothing).
#[must_use]
pub fn carry_sum(b: &[u8], skip: usize) -> u32 {
    let mut s = 0u32;
    for off in (0..b.len() / 4 * 4).step_by(4) {
        if off == skip {
            continue;
        }
        let (r, c) = s.overflowing_add(u32_at(b, off));
        s = r.wrapping_add(u32::from(c));
    }
    s
}

/// A BCPL string: a length byte and up to `max` characters after it.
#[must_use]
pub fn bstr(b: &[u8], off: usize, max: usize) -> Vec<u8> {
    let n = usize::from(b[off]).min(max);
    b[off + 1..off + 1 + n].to_vec()
}

/// Write `s` as a BCPL string of at most `max` characters at `off`.
pub fn put_bstr(b: &mut [u8], off: usize, s: &[u8], max: usize) {
    let n = s.len().min(max);
    b[off] = n as u8;
    b[off + 1..off + 1 + n].copy_from_slice(&s[..n]);
}
