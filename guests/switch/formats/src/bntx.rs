//! BNTX texture archives of the Switch 2 (platform "Ounc"): each texture's
//! name, format, size and where its level 0 lies, read and written in the
//! Switch 2's block-linear layout. Formats: ASTC 4x4 (RGBA) and BC4 (one
//! channel), the ones a game's UI pictures use.
//!
//! A texture's blocks lie in GOBs of 64 bytes by 8 block rows, stacked
//! `block_gobs` high; inside a GOB the Switch 2 swaps offset bits 5 and 6 of
//! the Tegra X1's order.

use crate::error::{Error, Result};
use crate::texenc;

/// ASTC 4x4 (format high byte).
pub const FORMAT_ASTC_4X4: u32 = 0x2D;
/// BC4 (format high byte).
pub const FORMAT_BC4: u32 = 0x1D;

/// A texture of the archive.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Texture {
    /// Its name.
    pub name: String,
    /// Its format word (type in the high byte, kind in the low: 6 sRGB).
    pub format: u32,
    /// Width in pixels.
    pub width: u32,
    /// Height in pixels.
    pub height: u32,
    /// GOBs per block (1, 2, 4, 8, 16 or 32).
    pub block_gobs: u32,
    /// The offset of level 0 in the file.
    pub data: usize,
}

fn u16_at(b: &[u8], at: usize) -> Result<u16> {
    b.get(at..at + 2)
        .map(|s| u16::from_le_bytes([s[0], s[1]]))
        .ok_or_else(|| Error::Format(format!("bntx: offset {at:#x} past the end")))
}

fn u32_at(b: &[u8], at: usize) -> Result<u32> {
    b.get(at..at + 4)
        .map(|s| u32::from_le_bytes([s[0], s[1], s[2], s[3]]))
        .ok_or_else(|| Error::Format(format!("bntx: offset {at:#x} past the end")))
}

fn off_at(b: &[u8], at: usize) -> Result<usize> {
    let lo = u64::from(u32_at(b, at)?);
    let hi = u64::from(u32_at(b, at + 4)?);
    usize::try_from(hi << 32 | lo).map_err(|_| Error::Format("bntx: offset too large".into()))
}

/// The textures of a BNTX file.
///
/// # Errors
///
/// The bytes are not a BNTX or an offset points outside them.
pub fn textures(b: &[u8]) -> Result<Vec<Texture>> {
    if b.get(..4) != Some(b"BNTX") {
        return Err(Error::Format("bntx: no BNTX magic".into()));
    }
    let count = u32_at(b, 0x24)? as usize;
    let info = off_at(b, 0x28)?;
    let mut out = Vec::with_capacity(count);
    for i in 0..count {
        let p = off_at(b, info + 8 * i)?;
        if b.get(p..p + 4) != Some(b"BRTI") {
            return Err(Error::Format(format!("bntx: texture {i} has no BRTI")));
        }
        let name_at = off_at(b, p + 0x60)?;
        let n = usize::from(u16_at(b, name_at)?);
        let name = b
            .get(name_at + 2..name_at + 2 + n)
            .and_then(|s| std::str::from_utf8(s).ok())
            .ok_or_else(|| Error::Format(format!("bntx: texture {i}'s name")))?
            .to_string();
        let bh = u32_at(b, p + 0x34)?;
        if bh > 5 {
            return Err(Error::Format(format!("bntx: {name}: block height 2^{bh}")));
        }
        out.push(Texture {
            name,
            format: u32_at(b, p + 0x1C)?,
            width: u32_at(b, p + 0x24)?,
            height: u32_at(b, p + 0x28)?,
            block_gobs: 1 << bh,
            data: off_at(b, off_at(b, p + 0x70)?)?,
        });
    }
    Ok(out)
}

/// Where a BNTX's texture data begins (its BRTD block's contents), which the game may hand its GPU alone.
pub fn data_start(b: &[u8]) -> Option<usize> {
    b.windows(4).position(|w| w == b"BRTD").map(|p| p + 16)
}

impl Texture {
    /// Bytes per 4x4 block; None for a format these writers do not handle.
    pub fn block_bytes(&self) -> Option<usize> {
        match self.format >> 8 {
            FORMAT_ASTC_4X4 => Some(16),
            FORMAT_BC4 => Some(8),
            _ => None,
        }
    }

    fn blocks(&self) -> (u32, u32) {
        (self.width.div_ceil(4), self.height.div_ceil(4))
    }

    /// The file offset of block (bx, by).
    pub fn block_offset(&self, bx: u32, by: u32) -> usize {
        let bpe = self.block_bytes().unwrap_or(16);
        let (bw, _) = self.blocks();
        let pitch = (bw as usize * bpe).div_ceil(64);
        let (x, y, g) = (bx as usize * bpe, by as usize, self.block_gobs as usize);
        let a = (y / (8 * g)) * 512 * g * pitch + (x / 64) * 512 * g + (y % (8 * g) / 8) * 512;
        self.data
            + a
            + ((x & 63) >> 5 << 8
                | (y & 7) >> 2 << 7
                | (x & 31) >> 4 << 6
                | (y >> 1 & 1) << 5
                | (y & 1) << 4
                | (x & 15))
    }

    /// A BC4 texture's pixels (one byte each, row-major), from the file `b`.
    ///
    /// # Errors
    ///
    /// The texture is not BC4 or lies outside `b`.
    pub fn decode_bc4(&self, b: &[u8]) -> Result<Vec<u8>> {
        if self.format >> 8 != FORMAT_BC4 {
            return Err(Error::Unsupported(format!(
                "bntx: {} is not BC4",
                self.name
            )));
        }
        let (w, h) = (self.width as usize, self.height as usize);
        let (bw, bh) = self.blocks();
        let mut out = vec![0u8; w * h];
        for by in 0..bh {
            for bx in 0..bw {
                let at = self.block_offset(bx, by);
                let blk: [u8; 8] = b
                    .get(at..at + 8)
                    .and_then(|s| s.try_into().ok())
                    .ok_or_else(|| Error::Format(format!("bntx: {} past the end", self.name)))?;
                let px = texenc::bc4_decode(&blk);
                for (i, &v) in px.iter().enumerate() {
                    let (x, y) = (bx as usize * 4 + i % 4, by as usize * 4 + i / 4);
                    if x < w && y < h {
                        out[y * w + x] = v;
                    }
                }
            }
        }
        Ok(out)
    }

    /// The file's bytes for an image of the texture's size (RGBA, 4 bytes a pixel, row-major), encoded in the
    /// texture's format, as (offset, bytes) runs: only the blocks inside `region` (pixels x0, y0, x1, y1; all of
    /// the texture when None). A BC4 texture takes the image's first channel.
    ///
    /// # Errors
    ///
    /// The image is not the texture's size or the format is not one these writers handle.
    pub fn encode(&self, rgba: &[u8], region: Option<[u32; 4]>) -> Result<Vec<(usize, Vec<u8>)>> {
        let bpe = self.block_bytes().ok_or_else(|| {
            Error::Unsupported(format!("bntx: {}: format {:#x}", self.name, self.format))
        })?;
        let (w, h) = (self.width as usize, self.height as usize);
        if rgba.len() != w * h * 4 {
            return Err(Error::Format(format!(
                "bntx: {}: the image is {} bytes, the texture {w}x{h}",
                self.name,
                rgba.len()
            )));
        }
        let (bw, bh) = self.blocks();
        let [x0, y0, x1, y1] = region.unwrap_or([0, 0, self.width, self.height]);
        let px = |x: usize, y: usize| -> [u8; 4] {
            let (x, y) = (x.min(w - 1), y.min(h - 1));
            let i = (y * w + x) * 4;
            [rgba[i], rgba[i + 1], rgba[i + 2], rgba[i + 3]]
        };
        let mut pieces: Vec<(usize, Vec<u8>)> = Vec::new();
        for by in (y0 / 4)..y1.div_ceil(4).min(bh) {
            for bx in (x0 / 4)..x1.div_ceil(4).min(bw) {
                let texels: [[u8; 4]; 16] =
                    std::array::from_fn(|i| px(bx as usize * 4 + i % 4, by as usize * 4 + i / 4));
                let bytes = if bpe == 16 {
                    texenc::astc4x4_block(&texels).to_vec()
                } else {
                    texenc::bc4_block(&texels.map(|p| p[0])).to_vec()
                };
                pieces.push((self.block_offset(bx, by), bytes));
            }
        }
        pieces.sort_by_key(|p| p.0);
        let mut out: Vec<(usize, Vec<u8>)> = Vec::new();
        for (at, bytes) in pieces {
            match out.last_mut() {
                Some((o, b)) if *o + b.len() == at => b.extend_from_slice(&bytes),
                _ => out.push((at, bytes)),
            }
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    /// A BNTX of one texture (format, w, h, block height log2) with its data at 0x1000.
    pub(crate) fn one(format: u32, w: u32, h: u32, bh: u32, data_len: usize) -> Vec<u8> {
        let mut b = vec![0u8; 0x1000 + data_len];
        b[..4].copy_from_slice(b"BNTX");
        b[0x24..0x28].copy_from_slice(&1u32.to_le_bytes());
        b[0x28..0x30].copy_from_slice(&0x100u64.to_le_bytes());
        b[0x100..0x108].copy_from_slice(&0x200u64.to_le_bytes());
        let p = 0x200;
        b[p..p + 4].copy_from_slice(b"BRTI");
        b[p + 0x1C..p + 0x20].copy_from_slice(&format.to_le_bytes());
        b[p + 0x24..p + 0x28].copy_from_slice(&w.to_le_bytes());
        b[p + 0x28..p + 0x2C].copy_from_slice(&h.to_le_bytes());
        b[p + 0x34..p + 0x38].copy_from_slice(&bh.to_le_bytes());
        b[p + 0x60..p + 0x68].copy_from_slice(&0x400u64.to_le_bytes());
        b[p + 0x70..p + 0x78].copy_from_slice(&0x500u64.to_le_bytes());
        b[0x400..0x402].copy_from_slice(&3u16.to_le_bytes());
        b[0x402..0x405].copy_from_slice(b"Pic");
        b[0x500..0x508].copy_from_slice(&0x1000u64.to_le_bytes());
        b
    }

    #[test]
    fn reads_a_texture_and_places_its_blocks_in_distinct_gob_slots() {
        let b = one(0x1D01, 64, 64, 1, 0x4000);
        let t = &textures(&b).expect("bntx")[0];
        assert_eq!(
            (t.name.as_str(), t.width, t.block_gobs, t.data),
            ("Pic", 64, 2, 0x1000)
        );
        let mut seen = std::collections::BTreeSet::new();
        for by in 0..16 {
            for bx in 0..16 {
                let o = t.block_offset(bx, by);
                assert_eq!(o % 8, 0);
                assert!(seen.insert(o), "({bx}, {by}) shares {o:#x}");
            }
        }
        // the Switch 2 order: x bit 4 (of bytes) at offset bit 6, y bit 1 at bit 5
        assert_eq!(t.block_offset(2, 0) - t.data, 0x40);
        assert_eq!(t.block_offset(0, 2) - t.data, 0x20);
    }

    #[test]
    fn an_encoded_bc4_image_reads_back() {
        let mut b = one(0x1D01, 40, 24, 0, 0x2000);
        let t = textures(&b).expect("bntx")[0].clone();
        let img: Vec<u8> = (0..40 * 24)
            .flat_map(|i| [if i % 40 < 20 { 0 } else { 255 }, 0, 0, 0])
            .collect();
        for (at, bytes) in t.encode(&img, None).expect("encode") {
            b[at..at + bytes.len()].copy_from_slice(&bytes);
        }
        let back = t.decode_bc4(&b).expect("decode");
        assert!(
            back.iter()
                .enumerate()
                .all(|(i, &v)| v == if i % 40 < 20 { 0 } else { 255 })
        );
    }

    #[test]
    fn a_region_writes_only_its_blocks() {
        let b = one(0x2D06, 32, 32, 0, 0x2000);
        let t = &textures(&b).expect("bntx")[0];
        let img = vec![255u8; 32 * 32 * 4];
        let runs = t.encode(&img, Some([4, 4, 8, 8])).expect("encode");
        let n: usize = runs.iter().map(|r| r.1.len()).sum();
        assert_eq!(n, 16);
        assert_eq!(runs[0].0, t.block_offset(1, 1));
    }
}
