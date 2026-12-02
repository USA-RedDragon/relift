//! Resource size tables (`ResourceSizeTable.*.rsizetable`, "RESTBL"): the
//! largest size Nintendo EPD's games let each file be. A file larger than its
//! entry is dropped, so a file relift grows needs its entry raised.
//!
//! The table: "RESTBL", u32 version, u32 name field size, u32 hashed entries,
//! u32 named entries; each hashed entry a u32 CRC-32 of the file's path and
//! u32 size, sorted by CRC; each named entry (a path whose CRC another path
//! shares) the path in the name field then u32 size, sorted by path. Paths
//! are without the `.zs` of the compressed file, and the sizes are of the
//! decompressed content plus the game's allowance.

use crate::error::{Error, Result};

/// The CRC-32 (IEEE) of `b`.
#[must_use]
pub fn crc32(b: &[u8]) -> u32 {
    let mut c = !0u32;
    for &x in b {
        c ^= u32::from(x);
        for _ in 0..8 {
            c = if c & 1 != 0 {
                (c >> 1) ^ 0xEDB8_8320
            } else {
                c >> 1
            };
        }
    }
    !c
}

fn rd(b: &[u8], at: usize) -> Option<u32> {
    b.get(at..at + 4)
        .map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
}

/// `table` with the entry of `path` raised so a file `grown` bytes larger than the game's still fits: the entry plus
/// `grown`. None when the entry needs no change (`grown` 0).
///
/// # Errors
///
/// The table is malformed or has no entry for `path`.
pub fn raise(table: &[u8], path: &str, grown: u32) -> Result<Option<Vec<u8>>> {
    let bad = |w: &str| Error::Format(format!("restbl: {w}"));
    if table.get(..6) != Some(b"RESTBL") {
        return Err(bad("not a resource size table"));
    }
    let name = rd(table, 10).ok_or_else(|| bad("short"))? as usize;
    let hashed = rd(table, 14).ok_or_else(|| bad("short"))? as usize;
    let named = rd(table, 18).ok_or_else(|| bad("short"))? as usize;
    if grown == 0 {
        return Ok(None);
    }
    let mut out = table.to_vec();
    let mut bump = |at: usize| -> Result<Option<Vec<u8>>> {
        let v = rd(&out, at).ok_or_else(|| bad("short"))?;
        out[at..at + 4].copy_from_slice(&v.saturating_add(grown).to_le_bytes());
        Ok(Some(std::mem::take(&mut out)))
    };
    let named_at = 22 + 8 * hashed;
    for i in 0..named {
        let e = named_at + (name + 4) * i;
        let n = table.get(e..e + name).ok_or_else(|| bad("short"))?;
        let len = n.iter().position(|&c| c == 0).unwrap_or(name);
        if &n[..len] == path.as_bytes() {
            return bump(e + name);
        }
    }
    let want = crc32(path.as_bytes());
    for i in 0..hashed {
        let e = 22 + 8 * i;
        if rd(table, e) == Some(want) {
            return bump(e + 4);
        }
    }
    Err(bad(&format!("no entry for {path}")))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn table(entries: &[(&str, u32)]) -> Vec<u8> {
        let mut e: Vec<(u32, u32)> = entries
            .iter()
            .map(|(p, s)| (crc32(p.as_bytes()), *s))
            .collect();
        e.sort_unstable();
        let mut t = b"RESTBL".to_vec();
        for v in [1u32, 160, e.len() as u32, 0] {
            t.extend_from_slice(&v.to_le_bytes());
        }
        for (h, s) in e {
            t.extend_from_slice(&h.to_le_bytes());
            t.extend_from_slice(&s.to_le_bytes());
        }
        t
    }

    #[test]
    fn crc32_is_ieee() {
        assert_eq!(crc32(b"123456789"), 0xCBF4_3926);
    }

    #[test]
    fn raises_only_the_named_files_entry() {
        let t = table(&[("Font/A.bfotf", 1000), ("Font/B.bfotf", 50)]);
        let r = raise(&t, "Font/A.bfotf", 300)
            .expect("ok")
            .expect("changed");
        let size_of = |t: &[u8], p: &str| {
            (0..2)
                .find(|i| rd(t, 22 + 8 * i) == Some(crc32(p.as_bytes())))
                .and_then(|i| rd(t, 26 + 8 * i))
        };
        assert_eq!(size_of(&r, "Font/A.bfotf"), Some(1300));
        assert_eq!(size_of(&r, "Font/B.bfotf"), Some(50));
        assert!(raise(&t, "Font/C.bfotf", 1).is_err());
    }
}
