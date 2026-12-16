//! GameCube boot images and FST / RARC walk. Only read selected extents.
mod tree;
use crate::dol::{Dol, HEADER_SIZE};
use crate::rel::Rel;
use nod::common::Format;
use nod::read::{DiscOptions, DiscReader};
use std::collections::BTreeMap;
use std::fs::File;
use std::io::{self, Read, Result, Seek, SeekFrom};
use std::path::Path;

/// A raw GCM has the GameCube signature and no Wii signature.
#[must_use]
pub fn is_gamecube(header: &[u8]) -> bool {
    word(header, 0x1c).ok() == Some(0xc233_9f3d) && word(header, 0x18).ok() != Some(0x5d1c_9ea3)
}

fn probe(path: &Path) -> Result<Format> {
    if !path.is_file() {
        return Err(bad());
    }
    let mut header = [0; 32];
    File::open(path)?.read_exact(&mut header)?;
    let format = DiscReader::detect(&mut header.as_slice())?.ok_or_else(bad)?;
    if format == Format::Iso && !is_gamecube(&header) {
        return Err(wii());
    }
    Ok(format)
}

fn wii() -> io::Error {
    io::Error::new(
        io::ErrorKind::Unsupported,
        "expected an unencrypted GameCube disc, not a Wii image",
    )
}

/// Probe the outer format only. The console inside a container is checked by [`open`].
#[must_use]
pub fn is_disc(path: &Path) -> bool {
    tree::root(path).is_some() || probe(path).is_ok()
}

/// Wii magic marks word offsets in the disc header and FST.
#[must_use]
pub fn is_wii(h: &[u8]) -> bool {
    word(h, 0x18).ok() == Some(0x5d1c_9ea3)
}

/// A seekable logical disc or game partition.
pub trait Image: Read + Seek {}
impl<T: Read + Seek> Image for T {}

/// Read the logical ISO bytes, independently of the source container.
///
/// # Errors
/// Unreadable, invalid or non-GameCube image. NFS is an encrypted Wii U
/// Virtual Console format, so do not ask the reader to open its key file.
pub fn open(path: &Path) -> Result<Box<dyn Image>> {
    if let Some(root) = tree::root(path) {
        return Ok(Box::new(tree::Tree::open(&root)?));
    }
    let format = probe(path)?;
    if matches!(format, Format::Rvz | Format::Wia)
        && let Some(partition) = nod::read::WiiPartition::open(path)
            .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?
    {
        return Ok(Box::new(partition));
    }
    if format == Format::Nfs {
        return Err(wii());
    }
    if path.metadata()?.len() <= 32 {
        return Err(io::Error::new(
            io::ErrorKind::UnexpectedEof,
            "missing disc payload",
        ));
    }
    let disc = DiscReader::new(path, &DiscOptions::default())
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
    if disc.header().is_wii() || !disc.header().is_gamecube() {
        return Err(wii());
    }
    Ok(Box::new(disc))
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

/// Disc identity and executable files needed at build time.
pub struct Boot {
    pub wii: bool,
    pub title_id: String,
    pub title: String,
    pub version: u8,
    pub dol: Vec<u8>,
    pub apploader: Vec<u8>,
}

/// Extract the DOL and the complete apploader (header, body and trailer).
///
/// # Errors
/// Not a GameCube image, invalid DOL, unreadable or oversized extents.
pub fn boot(d: &mut (impl Read + Seek)) -> Result<Boot> {
    const LOADER: usize = 0x2440;

    let header = read(d, 0, 0x424)?;
    let wii = is_wii(&header);
    if !wii && !is_gamecube(&header) {
        return Err(bad());
    }
    let loader = Apploader::parse(&read(d, LOADER, 32)?)?;
    let size = 32usize
        .checked_add(loader.body_size)
        .and_then(|n| n.checked_add(loader.trailer_size))
        .ok_or_else(bad)?;
    let offset = word(&header, 0x420)?
        .checked_mul(if wii { 4 } else { 1 })
        .ok_or_else(bad)?;
    if loader.body_size == 0 || offset < LOADER.checked_add(size).ok_or_else(bad)? {
        return Err(bad());
    }
    let dol_header = read(d, offset, HEADER_SIZE)?;
    let dol = Dol::parse_header(&dol_header, MAX)
        .map_err(|e| io::Error::new(io::ErrorKind::InvalidData, e))?;
    let len = dol
        .sections
        .iter()
        .map(|s| (s.offset + s.size) as usize)
        .max()
        .ok_or_else(bad)?;
    let text = |bytes: &[u8]| {
        let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
        String::from_utf8_lossy(&bytes[..end]).trim().to_owned()
    };
    Ok(Boot {
        wii,
        title_id: text(&header[..6]),
        title: text(&header[0x20..0x400]),
        version: header[7],
        dol: read(d, offset, len)?,
        apploader: read(d, LOADER, size)?,
    })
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
/// Unpack Nintendo's LZ77 type 0x11 (a `.LZ` file): a type byte, the
/// unpacked size in 24 bits little-endian (0 then 32 bits for larger), then
/// groups of a flag byte (most significant bit first) and eight items, each
/// a literal byte or a reference of 2, 3 or 4 bytes.
///
/// # Errors
/// Another type, a size over 64 MiB, a reference before the start or a
/// stream that ends early.
pub fn lz11(bytes: &[u8]) -> Result<Vec<u8>> {
    if bytes.first() != Some(&0x11) || bytes.len() < 4 {
        return Err(bad());
    }
    let mut n = usize::from(bytes[1]) | usize::from(bytes[2]) << 8 | usize::from(bytes[3]) << 16;
    let mut at = 4;
    if n == 0 {
        let w = bytes.get(4..8).ok_or_else(bad)?;
        n = u32::from_le_bytes([w[0], w[1], w[2], w[3]]) as usize;
        at = 8;
    }
    if n > MAX {
        return Err(bad());
    }
    let mut it = bytes[at..].iter().copied();
    let mut next = || it.next().ok_or_else(bad);
    let mut out = Vec::with_capacity(n);
    while out.len() < n {
        let flags = next()?;
        for bit in (0..8).rev() {
            if out.len() >= n {
                break;
            }
            if flags >> bit & 1 == 0 {
                out.push(next()?);
                continue;
            }
            let b1 = usize::from(next()?);
            let (len, disp) = match b1 >> 4 {
                0 => {
                    let (b2, b3) = (usize::from(next()?), usize::from(next()?));
                    (((b1 & 15) << 4 | b2 >> 4) + 0x11, ((b2 & 15) << 8 | b3) + 1)
                }
                1 => {
                    let (b2, b3, b4) = (
                        usize::from(next()?),
                        usize::from(next()?),
                        usize::from(next()?),
                    );
                    (
                        ((b1 & 15) << 12 | b2 << 4 | b3 >> 4) + 0x111,
                        ((b3 & 15) << 8 | b4) + 1,
                    )
                }
                l => (l + 1, ((b1 & 15) << 8 | usize::from(next()?)) + 1),
            };
            let from = out.len().checked_sub(disp).ok_or_else(bad)?;
            for i in 0..len.min(n - out.len()) {
                out.push(out[from + i]);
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
/// Collect loose RELs (`.rel`, or LZ11 packed `.rel.LZ` as Wii retail discs ship
/// them) and RARC-contained RELs (optionally Yaz0 packed) by ID.
///
/// # Errors
/// Invalid input, conflicting modules, or an extent over 64 MiB.
pub fn modules(d: &mut (impl Read + Seek)) -> Result<Modules> {
    let h = read(d, 0, 0x42c)?;
    let scale = if is_wii(&h) { 4 } else { 1 };
    let offset = |b: &[u8], i| word(b, i)?.checked_mul(scale).ok_or_else(bad);
    let t = read(d, offset(&h, 0x424)?, offset(&h, 0x428)?)?;
    let table = slice(&t, 0, word(&t, 8)?.checked_mul(12).ok_or_else(bad)?)?;
    let mut out = Modules::new();
    for e in table.as_chunks::<12>().0.iter().skip(1) {
        if e[0] != 0 {
            continue;
        }
        let n = name(&t[table.len()..], word(e, 0)?)?;
        let off = offset(e, 4)?;
        let len = word(e, 8)?;
        if suffix(n, b".rel") {
            add(&mut out, read(d, off, len)?)?;
        } else if suffix(n, b".rel.lz") {
            add(&mut out, lz11(&read(d, off, len)?)?)?;
        } else if suffix(n, b".arc") || suffix(n, b".rarc") {
            let magic = read(d, off, len.min(4))?;
            if magic == b"RARC" || magic == b"Yaz0" {
                archive(&mut out, &unpack(read(d, off, len)?)?)?;
            }
        }
    }
    Ok(out)
}
