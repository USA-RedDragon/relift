//! A disc as the runtime's RLFLOPPY file (`runtime/chips/floppy/floppy_file.md`):
//! FM, ten sectors of 256 bytes a track with the IDs the DFS reads (C is the
//! track, H the side, R the sector 0 to 9, N 1). This stands in for the
//! SSD and DSD readers of `core/diskimg` until it has them.

use crate::disc::{Disc, SECTOR, TRACK_SECTORS};
use crate::error::{Error, Result};

const HEADER: usize = 32;
const TRACK_ENTRY: usize = 32;
const SECTOR_ENTRY: usize = 28;
const FM_CELL: u32 = 4000;

fn put16(out: &mut [u8], at: usize, v: u16) {
    out[at..at + 2].copy_from_slice(&v.to_le_bytes());
}

fn put32(out: &mut [u8], at: usize, v: u32) {
    out[at..at + 4].copy_from_slice(&v.to_le_bytes());
}

/// The RLFLOPPY file of `disc`: a 5.25 inch disc of as many cylinders as
/// the image covers and one head per side, 300 rpm, every track FM sectors.
///
/// # Errors
///
/// The disc has no side.
pub fn to_rlfloppy(disc: &Disc) -> Result<Vec<u8>> {
    let heads = usize::from(disc.side_count());
    let cyls = disc.tracks.max(1);
    let tracks = cyls * heads;
    let secs_at = HEADER + tracks * TRACK_ENTRY;
    let data_at = secs_at + tracks * TRACK_SECTORS * SECTOR_ENTRY;
    let mut out = vec![0u8; data_at + tracks * TRACK_SECTORS * SECTOR];
    out[..8].copy_from_slice(b"RLFLOPPY");
    put32(&mut out, 8, 1);
    put16(&mut out, 12, cyls as u16);
    out[14] = heads as u8;
    out[15] = 1;
    put32(&mut out, 20, HEADER as u32);
    put16(&mut out, 24, 300);
    for c in 0..cyls {
        for h in 0..heads {
            let side = disc.side(h as u8)?;
            let t = c * heads + h;
            let e = HEADER + t * TRACK_ENTRY;
            out[e] = 2;
            out[e + 1] = 0;
            put16(&mut out, e + 2, TRACK_SECTORS as u16);
            put32(&mut out, e + 4, FM_CELL);
            put32(
                &mut out,
                e + 8,
                (secs_at + t * TRACK_SECTORS * SECTOR_ENTRY) as u32,
            );
            out[e + 24] = 16;
            out[e + 25] = 16;
            out[e + 26] = 11;
            out[e + 27] = 16;
            out[e + 28] = 0xFF;
            for r in 0..TRACK_SECTORS {
                let s = secs_at + (t * TRACK_SECTORS + r) * SECTOR_ENTRY;
                out[s] = c as u8;
                out[s + 1] = h as u8;
                out[s + 2] = r as u8;
                out[s + 3] = 1;
                out[s + 5] = 1;
                put32(&mut out, s + 8, u32::MAX);
                put32(&mut out, s + 12, SECTOR as u32);
                let d = data_at + (t * TRACK_SECTORS + r) * SECTOR;
                put32(&mut out, s + 16, d as u32);
                let src = (c * TRACK_SECTORS + r) * SECTOR;
                out[d..d + SECTOR].copy_from_slice(&side[src..src + SECTOR]);
            }
        }
    }
    Ok(out)
}

/// The sides of a RLFLOPPY file made by [`to_rlfloppy`] (sector tracks
/// only): the bytes of each side, whole tracks of ten sectors.
///
/// # Errors
///
/// The file is not an RLFLOPPY of FM sector tracks laid out by
/// [`to_rlfloppy`]. A disc the guest wrote to is saved as cells, which this
/// does not decode.
pub fn from_rlfloppy(bytes: &[u8]) -> Result<Vec<Vec<u8>>> {
    let bad = |m: &str| Error::BadCatalogue(format!("RLFLOPPY: {m}"));
    if bytes.len() < HEADER || &bytes[..8] != b"RLFLOPPY" {
        return Err(bad("no magic"));
    }
    let rd16 = |at: usize| -> Result<usize> {
        bytes
            .get(at..at + 2)
            .map(|b| usize::from(u16::from_le_bytes([b[0], b[1]])))
            .ok_or_else(|| bad("short"))
    };
    let rd32 = |at: usize| -> Result<usize> {
        bytes
            .get(at..at + 4)
            .map(|b| u32::from_le_bytes([b[0], b[1], b[2], b[3]]) as usize)
            .ok_or_else(|| bad("short"))
    };
    let cyls = rd16(12)?;
    let heads = usize::from(*bytes.get(14).ok_or_else(|| bad("short"))?);
    let table = rd32(20)?;
    let mut sides = vec![vec![0u8; cyls * TRACK_SECTORS * SECTOR]; heads];
    for c in 0..cyls {
        for (h, side) in sides.iter_mut().enumerate() {
            let e = table + (c * heads + h) * TRACK_ENTRY;
            let kind = *bytes.get(e).ok_or_else(|| bad("short"))?;
            if kind != 2 || bytes[e + 1] != 0 {
                return Err(bad("a track is not FM sectors"));
            }
            let count = rd16(e + 2)?;
            let tab = rd32(e + 8)?;
            for i in 0..count {
                let s = tab + i * SECTOR_ENTRY;
                let id = bytes.get(s..s + 4).ok_or_else(|| bad("short"))?;
                let r = usize::from(id[2]);
                if r >= TRACK_SECTORS || rd32(s + 12)? != SECTOR {
                    return Err(bad("a sector is not 256 bytes of the DFS layout"));
                }
                let d = rd32(s + 16)?;
                let data = bytes.get(d..d + SECTOR).ok_or_else(|| bad("short"))?;
                let at = (c * TRACK_SECTORS + r) * SECTOR;
                side[at..at + SECTOR].copy_from_slice(data);
            }
        }
    }
    Ok(sides)
}
