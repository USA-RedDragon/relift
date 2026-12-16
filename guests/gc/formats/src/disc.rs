//! Build-time GameCube FST / RARC walk. Only read the selected file extents.
use crate::rel::Rel;
use std::collections::BTreeMap;
use std::io::{self, Read, Result, Seek, SeekFrom};

/// A raw GCM has the GameCube signature and no Wii signature.
#[must_use]
pub fn is_gamecube(header: &[u8]) -> bool {
    word(header, 0x1c).ok() == Some(0xc233_9f3d) && word(header, 0x18).ok() != Some(0x5d1c_9ea3)
}

/// The three big-endian words after the apploader date and padding.
pub struct Apploader {
    pub entry: u32,
    pub body_size: usize,
    pub trailer_size: usize,
}

impl Apploader {
    /// Read just the header, without requiring the payload to be present.
    ///
    /// # Errors
    /// The header is shorter than 32 bytes.
    pub fn parse(bytes: &[u8]) -> Result<Self> {
        let header = slice(bytes, 0, 32)?;
        Ok(Self {
            entry: u32::from_be_bytes(header[16..20].try_into().map_err(|_| bad())?),
            body_size: word(header, 20)?,
            trailer_size: word(header, 24)?,
        })
    }
}

type Modules = BTreeMap<u32, Vec<u8>>;
const MAX: usize = 64 << 20;
fn bad() -> io::Error {
    io::Error::new(
        io::ErrorKind::InvalidData,
        "invalid disc, archive or Yaz0 extent",
    )
}
fn slice(b: &[u8], i: usize, n: usize) -> Result<&[u8]> {
    b.get(i..).and_then(|s| s.get(..n)).ok_or_else(bad)
}
fn word(b: &[u8], i: usize) -> Result<usize> {
    Ok(u32::from_be_bytes(slice(b, i, 4)?.try_into().map_err(|_| bad())?) as usize)
}
fn read(d: &mut (impl Read + Seek), i: usize, n: usize) -> Result<Vec<u8>> {
    if n > MAX {
        return Err(bad());
    }
    d.seek(SeekFrom::Start(i as u64))?;
    let mut data = vec![0; n];
    d.read_exact(&mut data)?;
    Ok(data)
}
fn name(b: &[u8], i: usize) -> Result<&[u8]> {
    let s = b.get(i..).ok_or_else(bad)?;
    Ok(&s[..s.iter().position(|&x| x == 0).ok_or_else(bad)?])
}
fn suffix(n: &[u8], ext: &[u8]) -> bool {
    n[n.len().saturating_sub(ext.len())..].eq_ignore_ascii_case(ext)
}
fn unpack(bytes: Vec<u8>) -> Result<Vec<u8>> {
    if !bytes.starts_with(b"Yaz0") {
        return Ok(bytes);
    }
    let n = word(&bytes, 4)?;
    if n > MAX {
        return Err(bad());
    }
    let mut it = bytes.into_iter().skip(16);
    let mut next = || it.next().ok_or_else(bad);
    let mut out = Vec::new();
    while out.len() < n {
        let flags = next()?;
        for bit in (0..8).rev() {
            if out.len() == n {
                break;
            }
            if flags & (1 << bit) != 0 {
                out.push(next()?);
                continue;
            }
            let a = usize::from(next()?);
            let dist = ((a & 15) << 8) + usize::from(next()?) + 1;
            let len = if a < 16 {
                usize::from(next()?) + 18
            } else {
                (a >> 4) + 2
            };
            if dist > out.len() || len > n - out.len() {
                return Err(bad());
            }
            for _ in 0..len {
                out.push(out[out.len() - dist]);
            }
        }
    }
    Ok(out)
}
fn add(out: &mut Modules, b: Vec<u8>) -> Result<()> {
    let data = unpack(b)?;
    let key = Rel::parse(&data)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?
        .id;
    if let Some(old) = out.get(&key) {
        if *old != data {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                format!("conflicting REL id {key}"),
            ));
        }
    } else {
        out.insert(key, data);
    }
    Ok(())
}
fn archive(out: &mut Modules, b: &[u8]) -> Result<()> {
    if !b.starts_with(b"RARC") {
        return Ok(());
    }
    let info = b.get(word(b, 8)?..).ok_or_else(bad)?;
    let table = slice(
        info,
        word(info, 12)?,
        word(info, 8)?.checked_mul(20).ok_or_else(bad)?,
    )?;
    let strings = slice(info, word(info, 20)?, word(info, 16)?)?;
    let data = info.get(word(b, 12)?..).ok_or_else(bad)?;
    for e in table.as_chunks::<20>().0 {
        if e[4] & 2 != 0 {
            continue;
        }
        if suffix(name(strings, word(e, 4)? & 65535)?, b".rel") {
            add(out, slice(data, word(e, 8)?, word(e, 12)?)?.to_vec())?;
        }
    }
    Ok(())
}
/// Collect loose and RARC-contained RELs (optionally Yaz0 packed) by ID.
///
/// # Errors
/// Invalid input, conflicting modules, or an extent over 64 MiB.
pub fn modules(d: &mut (impl Read + Seek)) -> Result<Modules> {
    let h = read(d, 0x424, 8)?;
    let t = read(d, word(&h, 0)?, word(&h, 4)?)?;
    let table = slice(&t, 0, word(&t, 8)?.checked_mul(12).ok_or_else(bad)?)?;
    let mut out = Modules::new();
    for e in table.as_chunks::<12>().0.iter().skip(1) {
        if e[0] != 0 {
            continue;
        }
        let n = name(&t[table.len()..], word(e, 0)?)?;
        let off = word(e, 4)?;
        let len = word(e, 8)?;
        if suffix(n, b".rel") {
            add(&mut out, read(d, off, len)?)?;
        } else if suffix(n, b".arc") || suffix(n, b".rarc") {
            let magic = read(d, off, len.min(4))?;
            if magic == b"RARC" || magic == b"Yaz0" {
                archive(&mut out, &unpack(read(d, off, len)?)?)?;
            }
        }
    }
    Ok(out)
}
