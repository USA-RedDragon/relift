//! Decoders for the resource data of CE programs: string tables, dialogs,
//! menus, accelerators, bitmaps, icons and cursors, version information, the
//! aygshell menu bar data and the `.lnk` shortcut text. Every decoder reads
//! bytes only, checks every length against the data and names what is wrong;
//! none panics on malformed input.

pub mod accel;
pub mod dialog;
pub mod dib;
pub mod lnk;
pub mod menu;
pub mod menubar;
pub mod strings;
pub mod version;

mod reader;

use crate::pe::{Image, ResId, Resource};
use std::fmt;

pub const RT_CURSOR: u16 = 1;
pub const RT_BITMAP: u16 = 2;
pub const RT_ICON: u16 = 3;
pub const RT_MENU: u16 = 4;
pub const RT_DIALOG: u16 = 5;
pub const RT_STRING: u16 = 6;
pub const RT_RCDATA: u16 = 10;
pub const RT_GROUP_CURSOR: u16 = 12;
pub const RT_GROUP_ICON: u16 = 14;
pub const RT_ACCELERATOR: u16 = 9;
pub const RT_VERSION: u16 = 16;
pub const SHMENUBAR_TYPE: &str = "SHMENUBAR";

/// Why a resource was refused. Every malformed input maps to one of these.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Error {
    Truncated {
        what: &'static str,
    },
    Malformed {
        what: &'static str,
        why: &'static str,
    },
    Unsupported {
        what: &'static str,
        value: u32,
    },
    Limit {
        what: &'static str,
    },
    NotFound {
        what: &'static str,
    },
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Truncated { what } => write!(f, "{what} is cut short"),
            Self::Malformed { what, why } => write!(f, "malformed {what}: {why}"),
            Self::Unsupported { what, value } => write!(f, "unsupported {what} {value:#x}"),
            Self::Limit { what } => write!(f, "too many {what}"),
            Self::NotFound { what } => write!(f, "no {what} in the image"),
        }
    }
}

impl std::error::Error for Error {}

/// A name or ordinal that a template may leave empty.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Ref {
    None,
    Id(u16),
    Name(String),
}

/// A decoded resource of any supported kind.
#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Decoded {
    Strings(Vec<strings::Entry>),
    Dialog(dialog::Dialog),
    Menu(menu::Menu),
    Accelerators(Vec<accel::Accel>),
    Bitmap {
        width: u32,
        height: u32,
        bpp: u16,
    },
    IconGroup(Vec<dib::GroupEntry>),
    CursorGroup(Vec<dib::GroupEntry>),
    Icon {
        width: u32,
        height: u32,
        png: bool,
    },
    Cursor {
        width: u32,
        height: u32,
        hotspot: (u16, u16),
    },
    Version(version::Info),
    MenuBar(menubar::MenuBar),
    RcData {
        len: usize,
    },
    Other {
        len: usize,
    },
}

/// The bytes of one resource of the image.
///
/// # Errors
/// [`Error::Truncated`] when the data lies outside the image.
pub fn data<'a>(img: &Image<'a>, r: &Resource) -> Result<&'a [u8], Error> {
    img.bytes_at(r.rva, r.size as usize)
        .ok_or(Error::Truncated {
            what: "resource data",
        })
}

/// Finds a resource by type and ordinal name; the first language wins.
#[must_use]
pub fn find<'i>(img: &'i Image<'_>, kind: u16, name: u16) -> Option<&'i Resource> {
    img.resources
        .iter()
        .find(|r| r.kind == ResId::Id(kind) && r.name == ResId::Id(name))
}

/// Decodes one resource by its type.
///
/// coverage: wince/resources type.2 type.3 type.4 type.5 type.6 type.9 type.10 type.12 type.14 type.16 type.shmenubar
///
/// # Errors
/// The named error of the decoder for the type.
pub fn decode(img: &Image<'_>, r: &Resource) -> Result<Decoded, Error> {
    let bytes = data(img, r)?;
    match &r.kind {
        ResId::Id(RT_STRING) => {
            let ResId::Id(block) = r.name else {
                return Err(Error::Malformed {
                    what: "string table",
                    why: "block is not numbered",
                });
            };
            Ok(Decoded::Strings(strings::parse_block(block, bytes)?))
        }
        ResId::Id(RT_DIALOG) => Ok(Decoded::Dialog(dialog::parse(bytes)?)),
        ResId::Id(RT_MENU) => Ok(Decoded::Menu(menu::parse(bytes)?)),
        ResId::Id(RT_ACCELERATOR) => Ok(Decoded::Accelerators(accel::parse(bytes)?)),
        ResId::Id(RT_BITMAP) => {
            let b = dib::Bitmap::parse(bytes)?;
            Ok(Decoded::Bitmap {
                width: b.width(),
                height: b.height(),
                bpp: b.bit_count(),
            })
        }
        ResId::Id(RT_GROUP_ICON) => Ok(Decoded::IconGroup(
            dib::parse_group(bytes, dib::GroupKind::Icon)?.entries,
        )),
        ResId::Id(RT_GROUP_CURSOR) => Ok(Decoded::CursorGroup(
            dib::parse_group(bytes, dib::GroupKind::Cursor)?.entries,
        )),
        ResId::Id(RT_ICON) => match dib::decode_icon(bytes)? {
            dib::Picture::Png(p) => {
                let (width, height) = dib::png_size(&p)?;
                Ok(Decoded::Icon {
                    width,
                    height,
                    png: true,
                })
            }
            dib::Picture::Rgba(p) => Ok(Decoded::Icon {
                width: p.width,
                height: p.height,
                png: false,
            }),
        },
        ResId::Id(RT_CURSOR) => {
            let c = dib::decode_cursor(bytes)?;
            Ok(Decoded::Cursor {
                width: c.image.width,
                height: c.image.height,
                hotspot: c.hotspot,
            })
        }
        ResId::Id(RT_VERSION) => Ok(Decoded::Version(version::parse(bytes)?)),
        ResId::Name(n) if n.eq_ignore_ascii_case(SHMENUBAR_TYPE) => {
            Ok(Decoded::MenuBar(menubar::parse(bytes)?))
        }
        ResId::Id(RT_RCDATA) => Ok(Decoded::RcData { len: bytes.len() }),
        _ => Ok(Decoded::Other { len: bytes.len() }),
    }
}

/// Decodes every resource of the image, each with its own result.
#[must_use]
pub fn decode_all<'i>(img: &'i Image<'_>) -> Vec<(&'i Resource, Result<Decoded, Error>)> {
    img.resources.iter().map(|r| (r, decode(img, r))).collect()
}

/// The strings of every block of the image, ordered by string id.
///
/// # Errors
/// The first malformed block.
pub fn string_table(img: &Image<'_>) -> Result<Vec<strings::Entry>, Error> {
    let mut out = Vec::new();
    for r in &img.resources {
        if let (ResId::Id(RT_STRING), ResId::Id(block)) = (&r.kind, &r.name) {
            out.extend(strings::parse_block(*block, data(img, r)?)?);
        }
    }
    out.sort_by_key(|e| e.id);
    Ok(out)
}

/// The images of an icon or cursor group, each decoded.
///
/// # Errors
/// [`Error::NotFound`] when a member image is missing, or the member's error.
pub fn group_images(img: &Image<'_>, group: &dib::Group) -> Result<Vec<dib::GroupImage>, Error> {
    let member = match group.kind {
        dib::GroupKind::Icon => RT_ICON,
        dib::GroupKind::Cursor => RT_CURSOR,
    };
    let mut out = Vec::new();
    for e in &group.entries {
        let Some(r) = find(img, member, e.id) else {
            return Err(Error::NotFound {
                what: "group member",
            });
        };
        let bytes = data(img, r)?;
        out.push(match group.kind {
            dib::GroupKind::Icon => dib::GroupImage::Icon(dib::decode_icon(bytes)?),
            dib::GroupKind::Cursor => dib::GroupImage::Cursor(dib::decode_cursor(bytes)?),
        });
    }
    Ok(out)
}
