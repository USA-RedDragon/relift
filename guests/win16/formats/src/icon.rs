//! `RT_GROUP_ICON` and `RT_GROUP_CURSOR`: the directory that lists the
//! images of an icon or cursor.

use crate::error::Result;
use crate::reader::Reader;

/// One image of the group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct GroupEntry {
    /// Width in pixels.
    pub width: u16,
    /// Height in pixels.
    pub height: u16,
    /// Colour count of an icon (0 for 256 or more, and for cursors).
    pub color_count: u8,
    /// Planes.
    pub planes: u16,
    /// Bits per pixel.
    pub bit_count: u16,
    /// Size of the image resource in bytes.
    pub bytes: u32,
    /// The id of the `RT_ICON` or `RT_CURSOR` resource.
    pub id: u16,
}

fn group(data: &[u8], kind: &'static str, want: u16, icon: bool) -> Result<Vec<GroupEntry>> {
    let mut r = Reader::new(data, kind);
    r.u16()?;
    if r.u16()? != want {
        return Err(r.fail("type"));
    }
    let count = r.u16()?;
    let mut out = Vec::new();
    for _ in 0..count {
        let (width, height, color_count) = if icon {
            let w = u16::from(r.u8()?);
            let h = u16::from(r.u8()?);
            let c = r.u8()?;
            r.u8()?;
            (w, h, c)
        } else {
            (r.u16()?, r.u16()?, 0)
        };
        out.push(GroupEntry {
            width,
            height,
            color_count,
            planes: r.u16()?,
            bit_count: r.u16()?,
            bytes: r.u32()?,
            id: r.u16()?,
        });
    }
    Ok(out)
}

/// Read an icon group.
///
/// coverage: win16/resources 14
pub fn parse_group_icon(data: &[u8]) -> Result<Vec<GroupEntry>> {
    group(data, "icon group", 1, true)
}

/// Read a cursor group.
///
/// coverage: win16/resources 12
pub fn parse_group_cursor(data: &[u8]) -> Result<Vec<GroupEntry>> {
    group(data, "cursor group", 2, false)
}
