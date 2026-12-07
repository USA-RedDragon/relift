//! GX2 surface size and alignment, and tiling.
//!
//! Latte is configured as 2 pipes, 4 banks, 256-byte pipe interleave,
//! 2 KiB rows. A *micro tile* is 8x8 elements; a *macro tile* groups
//! micro tiles across pipes and banks. Sizes follow the layout the AMD
//! R6xx/R7xx tile modes define; the numbers are checked against what Cemu's
//! GX2 reports for the scan and DRC buffers (tests below, from
//! `gx2out/tri.log`).

pub const PIPES: u32 = 2;
pub const BANKS: u32 = 4;
pub const PIPE_INTERLEAVE: u32 = 256;

/// `GX2TileMode`.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u32)]
pub enum TileMode {
    Default = 0,
    LinearAligned = 1,
    Tiled1dThin1 = 2,
    Tiled1dThick = 3,
    Tiled2dThin1 = 4,
    Tiled2dThin2 = 5,
    Tiled2dThin4 = 6,
    Tiled2dThick = 7,
    Tiled2bThin1 = 8,
    Tiled2bThin2 = 9,
    Tiled2bThin4 = 10,
    Tiled2bThick = 11,
    Tiled3dThin1 = 12,
    Tiled3dThick = 13,
    Tiled3bThin1 = 14,
    Tiled3bThick = 15,
    LinearSpecial = 16,
}

impl TileMode {
    pub fn from_u32(v: u32) -> Option<Self> {
        use TileMode::*;
        Some(match v {
            0 => Default,
            1 => LinearAligned,
            2 => Tiled1dThin1,
            3 => Tiled1dThick,
            4 => Tiled2dThin1,
            5 => Tiled2dThin2,
            6 => Tiled2dThin4,
            7 => Tiled2dThick,
            8 => Tiled2bThin1,
            9 => Tiled2bThin2,
            10 => Tiled2bThin4,
            11 => Tiled2bThick,
            12 => Tiled3dThin1,
            13 => Tiled3dThick,
            14 => Tiled3bThin1,
            15 => Tiled3bThick,
            16 => LinearSpecial,
            _ => return None,
        })
    }

    /// Micro tile thickness in slices (4 for the thick modes).
    pub fn thickness(self) -> u32 {
        use TileMode::*;
        match self {
            Tiled1dThick | Tiled2dThick | Tiled2bThick | Tiled3dThick | Tiled3bThick => 4,
            _ => 1,
        }
    }

    pub fn is_linear(self) -> bool {
        matches!(
            self,
            TileMode::Default | TileMode::LinearAligned | TileMode::LinearSpecial
        )
    }

    pub fn is_1d(self) -> bool {
        matches!(self, TileMode::Tiled1dThin1 | TileMode::Tiled1dThick)
    }

    /// Macro tile aspect ratio (1, 2 or 4) of a macro tiled mode.
    pub fn aspect(self) -> u32 {
        use TileMode::*;
        match self {
            Tiled2dThin2 | Tiled2bThin2 => 2,
            Tiled2dThin4 | Tiled2bThin4 => 4,
            _ => 1,
        }
    }
}

/// What a size calculation is asked about (mip level 0 only).
#[derive(Clone, Copy, Debug)]
pub struct Surface {
    pub width: u32,
    pub height: u32,
    /// Depth or array slices.
    pub depth: u32,
    /// Bits per element (per 4x4 block for block-compressed formats).
    pub bpp: u32,
    /// Block width/height in pixels: 1, or 4 for BC formats.
    pub block: u32,
    pub mode: TileMode,
}

/// The result of [`calc`].
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Layout {
    /// Pitch in elements after alignment.
    pub pitch: u32,
    /// Height in elements after alignment.
    pub height: u32,
    pub depth: u32,
    pub size: u64,
    pub align: u32,
}

fn up(v: u32, a: u32) -> u32 {
    v.div_ceil(a) * a
}

/// Size and alignment of one surface level, `GX2CalcSurfaceSizeAndAlignment`'s
/// level-0 part. `Default` is treated as linear aligned.
pub fn calc(s: &Surface) -> Layout {
    let bytes = (s.bpp / 8).max(1);
    let w = s.width.max(1).div_ceil(s.block);
    let h = s.height.max(1).div_ceil(s.block);
    let thick = s.mode.thickness();
    let (pitch_a, height_a, align) = if s.mode.is_linear() {
        (PIPE_INTERLEAVE.div_ceil(bytes).max(64), 1, PIPE_INTERLEAVE)
    } else if s.mode.is_1d() {
        (
            (PIPE_INTERLEAVE / (bytes * 8 * thick)).max(8),
            8,
            PIPE_INTERLEAVE,
        )
    } else {
        let a = s.mode.aspect();
        let macro_w = 8 * PIPES * a;
        let macro_h = 8 * BANKS / a;
        // A macro tile's bytes must cover every pipe and bank once.
        let align =
            (macro_w * macro_h * bytes * 8 * thick / 8 / 8).max(PIPES * BANKS * PIPE_INTERLEAVE);
        (macro_w, macro_h, align)
    };
    let d = if thick > 1 {
        up(s.depth.max(1), thick)
    } else {
        s.depth.max(1)
    };
    let pitch = up(w, pitch_a);
    let height = up(h, height_a);
    Layout {
        pitch,
        height,
        depth: d,
        size: pitch as u64 * height as u64 * d as u64 * bytes as u64,
        align,
    }
}

/// Element index inside an 8x8 thin micro tile (bit order of the R6xx
/// layout, least significant bit first, by element size).
pub fn micro_index(x: u32, y: u32, bpp: u32) -> u32 {
    let (x0, x1, x2) = (x & 1, (x >> 1) & 1, (x >> 2) & 1);
    let (y0, y1, y2) = (y & 1, (y >> 1) & 1, (y >> 2) & 1);
    let bits = match bpp {
        8 => [x0, x1, x2, y1, y0, y2],
        32 => [x0, x1, y0, x2, y1, y2],
        64 => [x0, y0, x1, x2, y1, y2],
        128 => [y0, x0, x1, x2, y1, y2],
        _ => [x0, x1, x2, y0, y1, y2],
    };
    bits.iter().enumerate().map(|(i, b)| b << i).sum()
}

/// Byte offset of element `(x, y)` of a thin surface (single slice,
/// single sample) in `layout`'s tiled memory.
pub fn tiled_offset(mode: TileMode, layout: &Layout, bpp: u32, x: u32, y: u32) -> u64 {
    let bytes = (bpp / 8).max(1) as u64;
    let micro_bytes = 64 * bytes;
    let (mx, my, ix, iy) = (x / 8, y / 8, x % 8, y % 8);
    let within = micro_index(ix, iy, bpp) as u64 * bytes;
    let tiles_per_row = (layout.pitch / 8) as u64;
    if mode.is_linear() {
        return (y as u64 * layout.pitch as u64 + x as u64) * bytes;
    }
    if mode.is_1d() {
        return (my as u64 * tiles_per_row + mx as u64) * micro_bytes + within;
    }
    // 2D: macro tiles of (8*PIPES*a) x (8*BANKS/a) elements, micro tiles
    // in row order inside a macro tile with a pipe swizzle. The exact
    // pipe/bank bit order is not yet checked against Cemu (see GAPS).
    let a = mode.aspect();
    let (tw, th) = (PIPES * a, BANKS / a);
    let (macx, macy) = (mx / tw, my / th);
    let (tx, ty) = (mx % tw, my % th);
    // Pipe swizzle: alternate rows swap neighbouring micro tiles (a
    // bijection inside the macro tile).
    let tx = tx ^ (ty & (PIPES - 1));
    let macro_bytes = micro_bytes * (tw * th) as u64;
    let macros_per_row = (layout.pitch / (8 * tw)) as u64;
    let in_macro = (ty as u64 * tw as u64 + tx as u64) * micro_bytes;
    (macy as u64 * macros_per_row + macx as u64) * macro_bytes + in_macro + within
}

/// Tile a linear surface (`linear` rows of `width` elements) into
/// `layout`'s memory.
pub fn tile(
    mode: TileMode,
    layout: &Layout,
    bpp: u32,
    width: u32,
    height: u32,
    linear: &[u8],
) -> Vec<u8> {
    let bytes = (bpp / 8).max(1) as usize;
    let mut out = vec![0u8; layout.size as usize];
    for y in 0..height {
        for x in 0..width {
            let o = tiled_offset(mode, layout, bpp, x, y) as usize;
            let i = (y as usize * width as usize + x as usize) * bytes;
            out[o..o + bytes].copy_from_slice(&linear[i..i + bytes]);
        }
    }
    out
}

/// The inverse of [`tile`].
pub fn detile(
    mode: TileMode,
    layout: &Layout,
    bpp: u32,
    width: u32,
    height: u32,
    tiled: &[u8],
) -> Vec<u8> {
    let bytes = (bpp / 8).max(1) as usize;
    let mut out = vec![0u8; width as usize * height as usize * bytes];
    for y in 0..height {
        for x in 0..width {
            let o = tiled_offset(mode, layout, bpp, x, y) as usize;
            let i = (y as usize * width as usize + x as usize) * bytes;
            out[i..i + bytes].copy_from_slice(&tiled[o..o + bytes]);
        }
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    fn rgba8(w: u32, h: u32, mode: TileMode) -> Layout {
        calc(&Surface {
            width: w,
            height: h,
            depth: 1,
            bpp: 32,
            block: 1,
            mode,
        })
    }

    // Sizes Cemu's GX2 logs for the wut triangle sample (gx2out/tri.log):
    // the TV scan buffer is two 1920x1080 RGBA8 2D-tiled surfaces
    // (GX2SetTVBuffer size 16711680, each 8355840 in GX2Invalidate), the
    // DRC one two 854x480 surfaces (3317760, each 1658880).
    #[test]
    fn tv_1080p_rgba8() {
        let l = rgba8(1920, 1080, TileMode::Tiled2dThin1);
        assert_eq!((l.pitch, l.height), (1920, 1088));
        assert_eq!(l.size, 8_355_840);
        assert_eq!(2 * l.size, 16_711_680);
    }

    #[test]
    fn drc_854x480_rgba8() {
        let l = rgba8(854, 480, TileMode::Tiled2dThin1);
        assert_eq!((l.pitch, l.height), (864, 480));
        assert_eq!(l.size, 1_658_880);
        assert_eq!(2 * l.size, 3_317_760);
    }

    #[test]
    fn depth_d24s8_matches_color() {
        // fmt 0x080e depth buffers of 1920x1080 and 854x480 log the same sizes.
        assert_eq!(rgba8(1920, 1080, TileMode::Tiled2dThin1).size, 8_355_840);
        assert_eq!(rgba8(854, 480, TileMode::Tiled2dThin1).size, 1_658_880);
    }

    #[test]
    fn linear_and_1d() {
        let l = rgba8(100, 10, TileMode::LinearAligned);
        assert_eq!((l.pitch, l.size), (128, 128 * 10 * 4));
        let l = rgba8(100, 10, TileMode::Tiled1dThin1);
        assert_eq!((l.pitch, l.height), (104, 16));
    }

    #[test]
    fn micro_index_is_a_bijection() {
        for bpp in [8, 16, 32, 64, 128] {
            let mut seen = [false; 64];
            for y in 0..8 {
                for x in 0..8 {
                    seen[micro_index(x, y, bpp) as usize] = true;
                }
            }
            assert!(seen.iter().all(|s| *s), "bpp {bpp}");
        }
    }

    #[test]
    fn tile_detile_round_trip_and_bijective() {
        for mode in [
            TileMode::LinearAligned,
            TileMode::Tiled1dThin1,
            TileMode::Tiled2dThin1,
            TileMode::Tiled2dThin2,
            TileMode::Tiled2dThin4,
        ] {
            for (w, h, bpp) in [
                (70u32, 45u32, 32u32),
                (128, 64, 8),
                (33, 40, 16),
                (64, 64, 64),
            ] {
                let l = calc(&Surface {
                    width: w,
                    height: h,
                    depth: 1,
                    bpp,
                    block: 1,
                    mode,
                });
                let bytes = (bpp / 8) as usize;
                let src: Vec<u8> = (0..w as usize * h as usize * bytes)
                    .map(|i| (i * 7 + i / 251) as u8)
                    .collect();
                let t = tile(mode, &l, bpp, w, h, &src);
                assert_eq!(
                    detile(mode, &l, bpp, w, h, &t),
                    src,
                    "{mode:?} {w}x{h}@{bpp}"
                );
                let mut seen = std::collections::HashSet::new();
                for y in 0..l.height {
                    for x in 0..l.pitch {
                        let o = tiled_offset(mode, &l, bpp, x, y);
                        assert!(o + bytes as u64 <= l.size);
                        assert!(seen.insert(o), "{mode:?} collision");
                    }
                }
            }
        }
    }
}
