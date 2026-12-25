//! PETSCII names as stored in the images: padded with `$A0` on disk, with
//! spaces on tape and with zeros in P00 and CRT headers.

/// The bytes of a padded name without its padding (`$A0`, `$00` or, when
/// `spaces` is set, trailing spaces).
#[must_use]
pub fn trim(raw: &[u8], spaces: bool) -> Vec<u8> {
    let mut end = raw.len();
    while end > 0 {
        let b = raw[end - 1];
        if b == 0xA0 || b == 0x00 || (spaces && b == b' ') {
            end -= 1;
        } else {
            break;
        }
    }
    raw[..end].to_vec()
}

/// A readable form of a PETSCII name: printable ASCII stays, the unshifted
/// letters `$C1`-`$DA` become `A`-`Z`, anything else becomes `\xNN`.
#[must_use]
pub fn display(raw: &[u8]) -> String {
    let mut s = String::new();
    for &b in raw {
        match b {
            0x20..=0x7E => s.push(char::from(b)),
            0xC1..=0xDA => s.push(char::from(b - 0x80)),
            _ => s.push_str(&format!("\\x{b:02X}")),
        }
    }
    s
}

/// `name` padded with `pad` to `len` bytes, cut when longer.
#[must_use]
pub fn pad(name: &[u8], len: usize, pad: u8) -> Vec<u8> {
    let mut v: Vec<u8> = name.iter().copied().take(len).collect();
    v.resize(len, pad);
    v
}
