//! BNTX texture archives of the Switch 2 (platform "Ounc") and the Switch
//! ("NX  "): each texture's name, format, size and where its level 0 lies,
//! read and written in the console's block-linear layout. Formats: ASTC 4x4
//! (RGBA), BC4 (one channel) and BC5 (two), the ones a game's UI pictures use.
//!
//! A texture's blocks lie in GOBs of 64 bytes by 8 block rows, stacked
//! `block_gobs` high; inside a GOB the Switch 2 swaps offset bits 5 and 6 of
//! the Tegra X1's order, which the Switch keeps.

use crate::error::{Error, Result};
use crate::texenc;

/// ASTC 4x4 (format high byte).
pub const FORMAT_ASTC_4X4: u32 = 0x2D;
/// BC4 (format high byte).
pub const FORMAT_BC4: u32 = 0x1D;
/// BC5 (format high byte): two BC4 blocks, the first channel and the second.
pub const FORMAT_BC5: u32 = 0x1E;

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
    /// The archive is the Switch 2's (platform `Ounc`): its GOBs swap offset bits 5 and 6.
    pub switch2: bool,
}

fn u32_at(b: &[u8], at: usize) -> Result<u32> {
    crate::bytes::u32_at(b, at, "bntx")
}

fn off_at(b: &[u8], at: usize) -> Result<usize> {
    crate::bytes::to_usize(crate::bytes::u64_at(b, at, "bntx")?, "bntx")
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
    let switch2 = b.get(0x20..0x24) == Some(b"Ounc");
    let count = u32_at(b, 0x24)? as usize;
    let info = off_at(b, 0x28)?;
    let len = count
        .checked_mul(8)
        .ok_or_else(|| Error::Format("bntx: table size overflow".into()))?;
    crate::bytes::slice(b, info, len, "bntx texture table")?;
    let mut out = Vec::new();
    out.try_reserve_exact(count)
        .map_err(|e| Error::Format(format!("bntx: texture table: {e}")))?;
    for i in 0..count {
        let p = off_at(b, info + 8 * i)?;
        if !crate::bytes::slice(b, p, 0x78, "bntx texture")?.starts_with(b"BRTI") {
            return Err(Error::Format(format!("bntx: texture {i} has no BRTI")));
        }
        let name_at = off_at(b, p + 0x60)?;
        let n = usize::from(crate::bytes::u16_at(b, name_at, "bntx name")?);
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
            switch2,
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
            FORMAT_BC5 => Some(16),
            _ => None,
        }
    }

    fn blocks(&self) -> (u32, u32) {
        (self.width.div_ceil(4), self.height.div_ceil(4))
    }

    /// The file offset of block (bx, by).
    pub fn block_offset(&self, bx: u32, by: u32) -> usize {
        self.checked_block_offset(bx, by).unwrap_or(usize::MAX)
    }

    fn checked_block_offset(&self, bx: u32, by: u32) -> Option<usize> {
        let bpe = self.block_bytes()? as u64;
        let (bw, _) = self.blocks();
        let pitch = (u64::from(bw) * bpe).div_ceil(64);
        let (x, y, g) = (
            u64::from(bx) * bpe,
            u64::from(by),
            u64::from(self.block_gobs),
        );
        if !g.is_power_of_two() || g > 32 {
            return None;
        }
        let a = (y / (8 * g)) * 512 * g * pitch + (x / 64) * 512 * g + (y % (8 * g) / 8) * 512;
        let inside = if self.switch2 {
            (x & 63) >> 5 << 8
                | (y & 7) >> 2 << 7
                | (x & 31) >> 4 << 6
                | (y >> 1 & 1) << 5
                | (y & 1) << 4
                | (x & 15)
        } else {
            (x & 63) >> 5 << 8 | (y & 7) >> 1 << 6 | (x & 31) >> 4 << 5 | (y & 1) << 4 | (x & 15)
        };
        self.data.checked_add(usize::try_from(a + inside).ok()?)
    }

    fn pixels(&self, b: &[u8], channels: usize) -> Result<Vec<u8>> {
        let (bw, bh) = self.blocks();
        let bad = || Error::Format(format!("bntx: {}: invalid texture extent", self.name));
        let last = self
            .checked_block_offset(
                bw.checked_sub(1).ok_or_else(bad)?,
                bh.checked_sub(1).ok_or_else(bad)?,
            )
            .ok_or_else(bad)?;
        crate::bytes::slice(b, last, 8 * channels, "bntx last block")?;
        let len = (self.width as usize)
            .checked_mul(self.height as usize)
            .and_then(|n| n.checked_mul(channels))
            .ok_or_else(bad)?;
        crate::bytes::buffer(len, "bntx pixels")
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
        let mut out = self.pixels(b, 1)?;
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

    /// A BC5 texture's pixels (two bytes each, the first channel then the second, row-major), from the file `b`.
    ///
    /// # Errors
    ///
    /// The texture is not BC5 or lies outside `b`.
    pub fn decode_bc5(&self, b: &[u8]) -> Result<Vec<u8>> {
        if self.format >> 8 != FORMAT_BC5 {
            return Err(Error::Unsupported(format!(
                "bntx: {} is not BC5",
                self.name
            )));
        }
        let (w, h) = (self.width as usize, self.height as usize);
        let (bw, bh) = self.blocks();
        let mut out = self.pixels(b, 2)?;
        for by in 0..bh {
            for bx in 0..bw {
                let at = self.block_offset(bx, by);
                for c in 0..2 {
                    let blk: [u8; 8] = b
                        .get(at + 8 * c..at + 8 * c + 8)
                        .and_then(|s| s.try_into().ok())
                        .ok_or_else(|| {
                            Error::Format(format!("bntx: {} past the end", self.name))
                        })?;
                    for (i, &v) in texenc::bc4_decode(&blk).iter().enumerate() {
                        let (x, y) = (bx as usize * 4 + i % 4, by as usize * 4 + i / 4);
                        if x < w && y < h {
                            out[(y * w + x) * 2 + c] = v;
                        }
                    }
                }
            }
        }
        Ok(out)
    }

    /// The file's bytes for an image of the texture's size (RGBA, 4 bytes a pixel, row-major), encoded in the
    /// texture's format, as (offset, bytes) runs: only the blocks inside `region` (pixels x0, y0, x1, y1; all of
    /// the texture when None). A BC4 texture takes the image's first channel; a BC5 texture its first and its alpha.
    ///
    /// # Errors
    ///
    /// The image is not the texture's size or the format is not one these writers handle.
    pub fn encode(&self, rgba: &[u8], region: Option<[u32; 4]>) -> Result<Vec<(usize, Vec<u8>)>> {
        let bpe = self.block_bytes().ok_or_else(|| {
            Error::Unsupported(format!("bntx: {}: format {:#x}", self.name, self.format))
        })?;
        let (w, h) = (self.width as usize, self.height as usize);
        if w.checked_mul(h).and_then(|n| n.checked_mul(4)) != Some(rgba.len()) {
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
                let bytes = if self.format >> 8 == FORMAT_BC5 {
                    let mut v = texenc::bc4_block(&texels.map(|p| p[0])).to_vec();
                    v.extend_from_slice(&texenc::bc4_block(&texels.map(|p| p[3])));
                    v
                } else if bpe == 16 {
                    texenc::astc4x4_block(&texels).to_vec()
                } else {
                    texenc::bc4_block(&texels.map(|p| p[0])).to_vec()
                };
                let at = self
                    .checked_block_offset(bx, by)
                    .filter(|at| at.checked_add(bytes.len()).is_some())
                    .ok_or_else(|| Error::Format("bntx: block offset overflow".into()))?;
                pieces.push((at, bytes));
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
        b[0x20..0x24].copy_from_slice(b"Ounc");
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
    fn malformed_texture_table_is_rejected_before_reserving() {
        let mut b = one(0x1D01, 4, 4, 0, 8);
        b[0x28..0x30].copy_from_slice(&u64::MAX.to_le_bytes());
        assert!(textures(&b).is_err());
    }

    #[test]
    fn encoded_blocks_must_have_representable_offsets() {
        let b = one(FORMAT_BC4 << 8, 8, 4, 0, 16);
        let mut texture = textures(&b).unwrap().remove(0);
        texture.data = usize::MAX - 7;
        assert!(texture.encode(&[0; 128], None).is_err());
    }

    #[test]
    fn bc4_rejects_impossible_pixel_counts() {
        let b = one(FORMAT_BC4 << 8, u32::MAX, u32::MAX, 0, 8);
        assert!(textures(&b).unwrap()[0].decode_bc4(&b).is_err());
    }

    #[test]
    fn bc5_rejects_impossible_pixel_counts() {
        let b = one(FORMAT_BC5 << 8, u32::MAX, u32::MAX, 0, 16);
        assert!(textures(&b).unwrap()[0].decode_bc5(&b).is_err());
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
    fn a_switch_1_archive_uses_the_tegra_x1_order() {
        let mut b = one(0x1E01, 64, 64, 1, 0x4000);
        b[0x20..0x24].copy_from_slice(b"NX  ");
        let t = &textures(&b).expect("bntx")[0];
        assert!(!t.switch2);
        assert_eq!(t.block_offset(1, 0) - t.data, 0x20);
        assert_eq!(t.block_offset(2, 0) - t.data, 0x100);
        assert_eq!(t.block_offset(0, 1) - t.data, 0x10);
        assert_eq!(t.block_offset(0, 2) - t.data, 0x40);
        let mut seen = std::collections::BTreeSet::new();
        for by in 0..16 {
            for bx in 0..16 {
                assert!(seen.insert(t.block_offset(bx, by)));
            }
        }
    }

    #[test]
    fn an_encoded_bc5_image_reads_back_in_both_channels() {
        let mut b = one(0x1E01, 52, 70, 1, 0x4000);
        b[0x20..0x24].copy_from_slice(b"NX  ");
        let t = textures(&b).expect("bntx")[0].clone();
        let img: Vec<u8> = (0..52 * 70)
            .flat_map(|i| {
                let x = i % 52;
                [
                    if x < 26 { 0 } else { 255 },
                    9,
                    9,
                    if x % 2 == 0 { 255 } else { 0 },
                ]
            })
            .collect();
        for (at, bytes) in t.encode(&img, None).expect("encode") {
            b[at..at + bytes.len()].copy_from_slice(&bytes);
        }
        let back = t.decode_bc5(&b).expect("decode");
        assert_eq!(back.len(), 52 * 70 * 2);
        for i in 0..52 * 70 {
            let x = i % 52;
            assert_eq!(back[i * 2], if x < 26 { 0 } else { 255 }, "r at {x}");
            assert_eq!(
                back[i * 2 + 1],
                if x % 2 == 0 { 255 } else { 0 },
                "a at {x}"
            );
        }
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
