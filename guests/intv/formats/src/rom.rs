//! Intellicart `.ROM` images (and the CC3 variant): the Intellicart
//! download protocol stored as a file. A byte `0xA8` (CC3: `0x41`), the
//! segment count and its complement; per segment its first and last
//! 256-word page, the words big-endian and an Intellicart CRC-16 over the
//! two page bytes and the data; the 16-byte access table and the 32-byte
//! fine address restriction table with a CRC-16 over both; then optional
//! metadata tags (the ROM metadata tag draft v0.13).

use crate::crc::icart16;
use crate::error::{Error, Result};
use crate::map::{BANKSW, Compat, Features, Layout, READ, Range, Segment, WRITE};

/// The first byte of an Intellicart image.
pub const MAGIC: u8 = 0xA8;
/// The first byte of a CC3 image.
pub const MAGIC_CC3: u8 = 0x41;

/// One metadata tag after the tables.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Tag {
    /// The tag type.
    pub kind: u8,
    /// The body.
    pub body: Vec<u8>,
    /// Whether its CRC-16 matched.
    pub crc_ok: bool,
}

/// A parsed `.ROM` image.
#[derive(Debug, Clone)]
pub struct Rom {
    /// Whether the first byte was the CC3 one.
    pub cc3: bool,
    /// The memory and its tables.
    pub layout: Layout,
    /// The segments.
    pub segments: Vec<Segment>,
    /// The access table as stored.
    pub access: [u8; 16],
    /// The fine address restriction table as stored.
    pub fine: [u8; 32],
    /// The metadata tags.
    pub tags: Vec<Tag>,
    /// The features tag 0x06 gives (defaults without it).
    pub features: Features,
    /// The title (tag 0x01), if any.
    pub title: Option<String>,
    /// Notes on what was read.
    pub notes: Vec<String>,
}

/// Whether `bytes` starts like a `.ROM` image.
#[must_use]
pub fn sniff(bytes: &[u8]) -> bool {
    bytes.len() >= 3
        && (bytes[0] == MAGIC || bytes[0] == MAGIC_CC3)
        && bytes[1] != 0
        && bytes[1] ^ 0xFF == bytes[2]
}

struct Cur<'a> {
    b: &'a [u8],
    at: usize,
}

impl<'a> Cur<'a> {
    fn take(&mut self, n: usize, what: &'static str) -> Result<&'a [u8]> {
        if self.at + n > self.b.len() {
            return Err(Error::Truncated(what));
        }
        let s = &self.b[self.at..self.at + n];
        self.at += n;
        Ok(s)
    }
}

/// Parse a `.ROM` image.
///
/// coverage: intv/formats rom.header rom.cc3 rom.segment rom.crc rom.access rom.fine rom.tags
///
/// # Errors
///
/// The header is inconsistent, a segment runs backwards, the image ends
/// early, or a segment or table CRC-16 does not match.
pub fn parse(bytes: &[u8]) -> Result<Rom> {
    if bytes.is_empty() {
        return Err(Error::Empty);
    }
    let mut c = Cur { b: bytes, at: 0 };
    let head = c.take(3, "header")?;
    let cc3 = match head[0] {
        MAGIC => false,
        MAGIC_CC3 => true,
        _ => return Err(Error::BadHeader("first byte is not 0xA8 or 0x41")),
    };
    let n = head[1];
    if n == 0 {
        return Err(Error::BadHeader("no segments"));
    }
    if n ^ 0xFF != head[2] {
        return Err(Error::BadHeader(
            "segment count and its complement disagree",
        ));
    }
    let mut layout = Layout::default();
    let mut segments = Vec::new();
    for _ in 0..n {
        let start = c.at;
        let pg = c.take(2, "segment header")?;
        let (lo, hi) = (pg[0], pg[1]);
        if hi < lo {
            return Err(Error::Backwards { lo, hi });
        }
        let words = (usize::from(hi) - usize::from(lo) + 1) * 256;
        let data = c.take(words * 2, "segment data")?;
        let computed = icart16(&bytes[start..c.at]);
        let crc = c.take(2, "segment CRC")?;
        let stored = u16::from_be_bytes([crc[0], crc[1]]);
        if stored != computed {
            return Err(Error::Checksum {
                what: format!("segment ${lo:02X}00-${hi:02X}FF"),
                stored: u32::from(stored),
                computed: u32::from(computed),
            });
        }
        let w: Vec<u16> = data
            .as_chunks::<2>()
            .0
            .iter()
            .map(|p| u16::from_be_bytes(*p))
            .collect();
        let at = u32::from(lo) << 8;
        layout.load(at, &w);
        segments.push(Segment {
            range: Range {
                lo: u16::from(lo) << 8,
                hi: (u16::from(hi) << 8) | 0xFF,
            },
            page: None,
            at,
        });
    }
    let start = c.at;
    let tables = c.take(48, "enable tables")?;
    let computed = icart16(&bytes[start..c.at]);
    let crc = c.take(2, "enable table CRC")?;
    let stored = u16::from_be_bytes([crc[0], crc[1]]);
    if stored != computed {
        return Err(Error::Checksum {
            what: "enable tables".to_string(),
            stored: u32::from(stored),
            computed: u32::from(computed),
        });
    }
    let mut access = [0u8; 16];
    access.copy_from_slice(&tables[..16]);
    let mut fine = [0u8; 32];
    fine.copy_from_slice(&tables[16..]);
    apply_tables(&mut layout, &access, &fine);
    let mut notes = Vec::new();
    if cc3 {
        notes.push("CC3 image (first byte 0x41)".to_string());
    }
    if !layout.bankswitched().is_empty() {
        notes.push(
            "Intellicart bankswitched windows start identity-mapped; the hardware leaves them undefined"
                .to_string(),
        );
    }
    let tags = parse_tags(&bytes[c.at..], &mut notes);
    let mut features = Features::default();
    let mut title = None;
    for t in &tags {
        match t.kind {
            0x01 => title = Some(String::from_utf8_lossy(&t.body).into_owned()),
            0x06 if t.body.len() >= 3 => {
                let b0 = t.body[0];
                features.kc = Compat::from_rom_tag(b0);
                features.voice = Compat::from_rom_tag(b0 >> 2);
                features.ecs = Compat::from_rom_tag(b0 >> 6);
                features.intv2 = Compat::from_rom_tag(t.body[1]);
                features.tv = Compat::from_rom_tag(t.body[1] >> 2);
                if let Some(&b3) = t.body.get(3) {
                    features.jlp_accel = b3 >> 6;
                    features.lto_mapper = b3 & 0x20 != 0;
                    let lo = t.body.get(4).copied().unwrap_or(0);
                    features.jlp_flash = (u16::from(b3 & 3) << 8) | u16::from(lo);
                }
            }
            _ => {}
        }
    }
    Ok(Rom {
        cc3,
        layout,
        segments,
        access,
        fine,
        tags,
        features,
        title,
        notes,
    })
}

/// Set the paragraph permissions from the access and fine tables.
fn apply_tables(layout: &mut Layout, access: &[u8; 16], fine: &[u8; 32]) {
    for half in 0..32usize {
        let page4k = half >> 1;
        let upper = half & 1;
        let nib = if upper == 1 {
            access[page4k] >> 4
        } else {
            access[page4k] & 0xF
        };
        let mut bits = 0;
        if nib & 1 != 0 {
            bits |= READ;
        }
        if nib & 2 != 0 {
            bits |= WRITE;
        }
        let f = fine[upper * 16 + page4k];
        let (flo, fhi) = (usize::from((f >> 4) & 7), usize::from(f & 7));
        for para in 0..8usize {
            let p = half * 8 + para;
            if para >= flo && para <= fhi {
                layout.perm[p] |= bits;
            }
        }
        if nib & 8 != 0 {
            layout.perm[half * 8] |= BANKSW;
            for para in 1..8 {
                layout.perm[half * 8 + para] |= BANKSW;
            }
        }
    }
}

/// The metadata tags: a variable-length length (two-bit byte count above
/// six bits), a type byte, the body and a CRC-16, ending at a zero length
/// byte or the end of the file. A tag that runs past the end stops the
/// list with a note.
fn parse_tags(b: &[u8], notes: &mut Vec<String>) -> Vec<Tag> {
    let mut out = Vec::new();
    let mut at = 0;
    while at < b.len() {
        let start = at;
        let nb = usize::from(b[at] >> 6);
        let mut len = usize::from(b[at] & 0x3F);
        at += 1;
        if nb == 0 && len == 0 {
            break;
        }
        if at + nb > b.len() {
            notes.push("metadata tag length runs past the end".to_string());
            break;
        }
        for i in 0..nb {
            len |= usize::from(b[at + i]) << (6 + i * 8);
        }
        at += nb;
        if at + 1 + len + 2 > b.len() {
            notes.push("metadata tag runs past the end".to_string());
            break;
        }
        let kind = b[at];
        at += 1;
        let body = b[at..at + len].to_vec();
        at += len;
        let stored = u16::from_be_bytes([b[at], b[at + 1]]);
        let crc_ok = icart16(&b[start..at]) == stored;
        if !crc_ok {
            notes.push(format!("metadata tag {kind:#04x}: CRC-16 does not match"));
        }
        at += 2;
        out.push(Tag { kind, body, crc_ok });
    }
    out
}
