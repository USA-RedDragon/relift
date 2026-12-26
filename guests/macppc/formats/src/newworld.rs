//! The New World `Mac OS ROM` file (file type `tbxi`): an Open Firmware
//! bootinfo file. Its data fork starts with a `<CHRP-BOOT>` text script
//! (CR line ends) holding `<COMPATIBLE>`, `<DESCRIPTION>`, `<BOOT-SCRIPT>`
//! and `<OS-BADGE-ICONS>` sections; the boot script names its binary
//! payloads with `h# <hex> constant <name>` lines (`elf-offset`,
//! `elf-size`, `parcels-offset`, `parcels-size`, or `lzss-offset` and
//! `lzss-size` in the oldest files, `info-size`). The payload is a chain of
//! `prcl` parcels or an LZSS-compressed 4 MB ROM image.
//!
//! Identification and listing only: relift never ships this file, and the
//! user supplies their own.

use crate::be;
use crate::error::{Error, Result};
use crate::lzss;

/// The script's opening tag.
pub const OPEN: &[u8] = b"<CHRP-BOOT>";
/// The script's closing tag.
pub const CLOSE: &[u8] = b"</CHRP-BOOT>";
/// The parcel blob's magic.
pub const PRCL: &[u8; 4] = b"prcl";
/// The size of a parcel node header.
pub const NODE_LEN: usize = 88;
/// The size of a parcel child entry.
pub const CHILD_LEN: usize = 60;
/// The largest unpacked size accepted for one blob.
pub const MAX_UNPACKED: usize = 64 << 20;

/// Whether `b` starts like a bootinfo file.
pub fn detect(b: &[u8]) -> bool {
    b.starts_with(OPEN)
}

/// One `h# <hex> constant <name>` definition of the boot script.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Constant {
    /// The name.
    pub name: String,
    /// The value.
    pub value: u64,
}

/// What a payload is.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum PayloadKind {
    /// A `prcl` parcel chain.
    Parcels,
    /// An LZSS-compressed ROM image.
    Lzss,
}

/// The parsed bootinfo file.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct BootInfo {
    /// The bytes of the script, closing tag included.
    pub script_len: usize,
    /// `<COMPATIBLE>`: the machine names it boots, as text.
    pub compatible: Option<String>,
    /// `<DESCRIPTION>`.
    pub description: Option<String>,
    /// `<BOOT-SCRIPT>`: the Forth boot script.
    pub boot_script: Option<String>,
    /// The bytes of `<OS-BADGE-ICONS>`.
    pub badge_icons_len: Option<usize>,
    /// The constants of the boot script, in order.
    pub constants: Vec<Constant>,
    /// The ELF bootloader's range, if named.
    pub elf: Option<(usize, usize)>,
    /// The payload's range and kind, if named.
    pub payload: Option<(usize, usize, PayloadKind)>,
}

impl BootInfo {
    /// The value of the constant `name`.
    pub fn constant(&self, name: &str) -> Option<u64> {
        self.constants
            .iter()
            .find(|c| c.name == name)
            .map(|c| c.value)
    }

    /// Read the script of `b` and locate its payloads.
    ///
    /// # Errors
    ///
    /// There is no `<CHRP-BOOT>` script, or a named range is outside `b`.
    pub fn parse(b: &[u8]) -> Result<BootInfo> {
        if b.is_empty() {
            return Err(Error::Empty);
        }
        if !detect(b) {
            return Err(Error::Unsupported("not a CHRP-BOOT bootinfo file".into()));
        }
        let end = find(b, CLOSE).ok_or(Error::Truncated("CHRP-BOOT script"))? + CLOSE.len();
        let script = &b[..end];
        let section = |tag: &str| {
            let open = format!("<{tag}>");
            let close = format!("</{tag}>");
            let s = find(script, open.as_bytes())? + open.len();
            let e = find(&script[s..], close.as_bytes())? + s;
            Some(&script[s..e])
        };
        let show = |t: &[u8]| be::text(t).replace('\r', "\n").trim().to_string();
        let boot = section("BOOT-SCRIPT");
        let constants = boot.map(constants).unwrap_or_default();
        let mut info = BootInfo {
            script_len: end,
            compatible: section("COMPATIBLE").map(show),
            description: section("DESCRIPTION").map(show),
            boot_script: boot.map(show),
            badge_icons_len: section("OS-BADGE-ICONS").map(<[u8]>::len),
            constants,
            elf: None,
            payload: None,
        };
        let range = |off: &str, size: &str| -> Result<Option<(usize, usize)>> {
            match (info.constant(off), info.constant(size)) {
                (Some(o), Some(s)) => {
                    be::slice(b, o as usize, s as usize, "bootinfo payload")?;
                    Ok(Some((o as usize, s as usize)))
                }
                _ => Ok(None),
            }
        };
        let elf = range("elf-offset", "elf-size")?;
        let payload = match range("parcels-offset", "parcels-size")? {
            Some(r) => Some(r),
            None => range("lzss-offset", "lzss-size")?,
        };
        info.elf = elf;
        info.payload = payload.map(|(o, s)| {
            let kind = if b[o..o + s].starts_with(PRCL) {
                PayloadKind::Parcels
            } else {
                PayloadKind::Lzss
            };
            (o, s, kind)
        });
        Ok(info)
    }
}

fn find(hay: &[u8], needle: &[u8]) -> Option<usize> {
    hay.windows(needle.len()).position(|w| w == needle)
}

fn constants(script: &[u8]) -> Vec<Constant> {
    let words: Vec<&[u8]> = script
        .split(|c| c.is_ascii_whitespace())
        .filter(|w| !w.is_empty())
        .collect();
    let mut out = Vec::new();
    for w in words.windows(4) {
        if w[0] == b"h#" && w[2] == b"constant" {
            let hex = be::text(w[1]);
            if let Ok(value) = u64::from_str_radix(&hex, 16) {
                out.push(Constant {
                    name: be::text(w[3]),
                    value,
                });
            }
        }
    }
    out
}

/// One parcel child: a property or a binary of a parcel.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Child {
    /// Its four-character type (`prop`, `cstr`, `rom `...).
    pub ostype: [u8; 4],
    /// Its flags.
    pub flags: u32,
    /// Its compression: `lzss` or zeros for none.
    pub compress: [u8; 4],
    /// The unpacked length.
    pub unpacked_len: u32,
    /// The stored CRC-32 of the packed bytes (when flag 4 is set).
    pub cksum: u32,
    /// The packed length.
    pub packed_len: u32,
    /// The packed bytes' offset in the parcel blob.
    pub ptr: u32,
    /// The property name.
    pub name: String,
}

impl Child {
    /// Whether the data is LZSS-compressed.
    pub fn lzss(&self) -> bool {
        &self.compress == b"lzss"
    }

    /// The packed bytes.
    ///
    /// # Errors
    ///
    /// They lie outside the blob.
    pub fn packed<'a>(&self, blob: &'a [u8]) -> Result<&'a [u8]> {
        be::slice(
            blob,
            self.ptr as usize,
            self.packed_len as usize,
            "parcel data",
        )
    }

    /// The unpacked bytes.
    ///
    /// # Errors
    ///
    /// They lie outside the blob, or do not unpack to `unpacked_len` bytes.
    pub fn data(&self, blob: &[u8]) -> Result<Vec<u8>> {
        let p = self.packed(blob)?;
        let v = if self.lzss() {
            lzss::decompress(p, (self.unpacked_len as usize).min(MAX_UNPACKED))?
        } else {
            p.to_vec()
        };
        if v.len() != self.unpacked_len as usize {
            return Err(Error::Malformed(format!(
                "parcel child {}: {} bytes, unpackedLen says {}",
                self.name,
                v.len(),
                self.unpacked_len
            )));
        }
        Ok(v)
    }

    /// Whether the stored checksum matches, when flag 4 asks for one.
    ///
    /// # Errors
    ///
    /// The packed bytes lie outside the blob.
    pub fn checksum_ok(&self, blob: &[u8]) -> Result<Option<bool>> {
        if self.flags & 4 == 0 {
            return Ok(None);
        }
        Ok(Some(crc32(self.packed(blob)?) == self.cksum))
    }
}

/// One parcel node.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Parcel {
    /// Its offset in the blob.
    pub offset: usize,
    /// Its four-character type (`prop`, `node`, `rom `, `psum`).
    pub ostype: [u8; 4],
    /// Its flags.
    pub flags: u32,
    /// The first match string (`a`).
    pub a: String,
    /// The second match string (`b`).
    pub b: String,
    /// Its children.
    pub children: Vec<Child>,
}

/// A `prcl` parcel blob.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Parcels {
    /// The word after the magic.
    pub version: u32,
    /// The header size word.
    pub header_size: u32,
    /// The parcels in chain order.
    pub parcels: Vec<Parcel>,
}

impl Parcels {
    /// Walk the parcel chain of `blob`.
    ///
    /// # Errors
    ///
    /// The magic is wrong, a node or child lies outside the blob, the
    /// chain loops, or a child entry is smaller than the known layout.
    pub fn parse(blob: &[u8]) -> Result<Parcels> {
        if !blob.starts_with(PRCL) {
            return Err(Error::Unsupported("not a prcl parcel blob".into()));
        }
        let version = be::u32(blob, 4, "prcl header")?;
        let header_size = be::u32(blob, 8, "prcl header")?;
        let mut next = be::u32(blob, 12, "prcl header")? as usize;
        let mut parcels = Vec::new();
        while next != 0 {
            if parcels.len() > blob.len() / NODE_LEN {
                return Err(Error::Malformed("the parcel chain loops".into()));
            }
            let at = next;
            let node = be::slice(blob, at, NODE_LEN, "parcel node")?;
            let link = be::u32(node, 0, "parcel link")? as usize;
            let hdr_size = be::u32(node, 8, "parcel header size")? as usize;
            let child_size = be::u32(node, 20, "parcel child size")? as usize;
            let n_children = be::u32(node, 16, "parcel child count")? as usize;
            if n_children > 0 && child_size < CHILD_LEN {
                return Err(Error::Malformed(format!(
                    "parcel at {at:#x}: child size {child_size}"
                )));
            }
            if NODE_LEN + n_children.saturating_mul(child_size) > hdr_size {
                return Err(Error::Malformed(format!(
                    "parcel at {at:#x}: {n_children} children do not fit its header"
                )));
            }
            let mut children = Vec::with_capacity(n_children);
            for k in 0..n_children {
                let c = be::slice(
                    blob,
                    at + NODE_LEN + k * child_size,
                    CHILD_LEN,
                    "parcel child",
                )?;
                children.push(Child {
                    ostype: be::tag(c, 0, "child type")?,
                    flags: be::u32(c, 4, "child flags")?,
                    compress: be::tag(c, 8, "child compression")?,
                    unpacked_len: be::u32(c, 12, "child unpacked length")?,
                    cksum: be::u32(c, 16, "child checksum")?,
                    packed_len: be::u32(c, 20, "child packed length")?,
                    ptr: be::u32(c, 24, "child pointer")?,
                    name: be::padded(&c[28..60]),
                });
            }
            parcels.push(Parcel {
                offset: at,
                ostype: be::tag(node, 4, "parcel type")?,
                flags: be::u32(node, 12, "parcel flags")?,
                a: be::padded(&node[24..56]),
                b: be::padded(&node[56..88]),
                children,
            });
            next = link;
        }
        Ok(Parcels {
            version,
            header_size,
            parcels,
        })
    }
}

/// The CRC-32 of `b` (the IEEE polynomial, reflected, as zlib computes it).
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
