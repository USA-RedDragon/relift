//! Texture block encoders for images relift writes into a game's own
//! textures: BC4 (one channel) and ASTC 4x4 LDR (RGBA).
//!
//! The ASTC encoder makes one kind of block: one partition, colour endpoint
//! mode 12 (RGBA direct) with its endpoints at 192 levels (trits and 6
//! bits, the most that fits beside the weights) and a 4x4 weight grid at 8
//! levels. That covers flat-shaded art such as a controller picture well;
//! it is not a general-purpose quality encoder.

/// A BC4 block (8 bytes) for 16 texels (row-major 4x4): the block's lightest and darkest as its two levels, the
/// six between them interpolated, each texel the nearest.
pub fn bc4_block(v: &[u8; 16]) -> [u8; 8] {
    let hi = *v.iter().max().unwrap_or(&0);
    let lo = *v.iter().min().unwrap_or(&0);
    let mut out = [0u8; 8];
    out[0] = hi;
    out[1] = lo;
    let mut idx = 0u64;
    for (i, &p) in v.iter().enumerate() {
        // (code 0 the lightest, 1 the darkest, 2..7 between, as hi > lo makes them)
        let code = if hi == lo {
            0
        } else {
            let t = ((u32::from(p - lo) * 7 + u32::from(hi - lo) / 2) / u32::from(hi - lo)) as u64;
            match t {
                7 => 0,
                0 => 1,
                t => 8 - t,
            }
        };
        idx |= code << (3 * i);
    }
    out[2..].copy_from_slice(&idx.to_le_bytes()[..6]);
    out
}

/// The 16 texels of a BC4 block.
pub fn bc4_decode(b: &[u8; 8]) -> [u8; 16] {
    let (r0, r1) = (u32::from(b[0]), u32::from(b[1]));
    let mut lv = [0u32; 8];
    lv[0] = r0;
    lv[1] = r1;
    for (i, l) in lv.iter_mut().enumerate().skip(2) {
        *l = if r0 > r1 {
            ((8 - i as u32) * r0 + (i as u32 - 1) * r1) / 7
        } else if i < 6 {
            ((6 - i as u32) * r0 + (i as u32 - 1) * r1) / 5
        } else if i == 6 {
            0
        } else {
            255
        };
    }
    let mut idx = [0u8; 8];
    idx[..6].copy_from_slice(&b[2..8]);
    let idx = u64::from_le_bytes(idx);
    let mut out = [0u8; 16];
    for (i, o) in out.iter_mut().enumerate() {
        *o = lv[(idx >> (3 * i) & 7) as usize] as u8;
    }
    out
}

/// The five trits a trit block's 8 bits T hold (ASTC integer sequence encoding).
fn trits_of(t: u32) -> [u32; 5] {
    let bit = |n: u32| t >> n & 1;
    let (c, t4, t3) = if t >> 2 & 7 == 7 {
        ((t >> 5 & 7) << 2 | (t & 3), 2, 2)
    } else {
        let c = t & 0x1F;
        if t >> 5 & 3 == 3 {
            (c, 2, bit(7))
        } else {
            (c, bit(7), t >> 5 & 3)
        }
    };
    let cb = |n: u32| c >> n & 1;
    let (t2, t1, t0) = if c & 3 == 3 {
        (2, cb(4), cb(3) << 1 | (cb(2) & !cb(3) & 1))
    } else if c >> 2 & 3 == 3 {
        (2, 2, c & 3)
    } else {
        (cb(4), c >> 2 & 3, cb(1) << 1 | (cb(0) & !cb(1) & 1))
    };
    [t0, t1, t2, t3, t4]
}

/// The smallest T that holds the five trits.
fn t_of(trits: [u32; 5]) -> u32 {
    (0..256).find(|&t| trits_of(t) == trits).unwrap_or(0)
}

/// The colour value (0..255) endpoint level q (0..191: trit q / 64, bits q % 64) stands for.
fn unquant192(q: u32) -> u32 {
    let (d, m) = (q >> 6, q & 63);
    let a = if m & 1 != 0 { 0x1FF } else { 0 };
    let f = m >> 5 & 1;
    let b = (m >> 1) << 4 | f;
    let t = (d * 5 + b) ^ a;
    (a & 0x80) | (t >> 2)
}

/// The weight (0..64) weight level w (0..7) stands for.
const WEIGHTS8: [u32; 8] = [0, 9, 18, 27, 37, 46, 55, 64];

struct Bits {
    b: u128,
    at: u32,
}

impl Bits {
    fn put(&mut self, v: u32, n: u32) {
        self.b |= u128::from(v & ((1 << n) - 1)) << self.at;
        self.at += n;
    }
}

/// The channel value endpoints e0, e1 (0..255) give at weight w (0..64), as the decoder makes it for 8 bits.
fn lerp(e0: u32, e1: u32, w: u32) -> u32 {
    let (c0, c1) = (e0 << 8 | e0, e1 << 8 | e1);
    ((c0 * (64 - w) + c1 * w + 32) / 64) >> 8
}

/// The block's error with endpoint levels q (8: r0 r1 g0 g1 b0 b1 a0 a1) and the best weight per texel.
fn fit(px: &[[u8; 4]; 16], q: &[u32; 8]) -> (u64, [u32; 16]) {
    let e: Vec<u32> = q.iter().map(|&v| unquant192(v)).collect();
    let mut err = 0u64;
    let mut w = [0u32; 16];
    for (i, p) in px.iter().enumerate() {
        let mut best = (u64::MAX, 0);
        for (k, &wv) in WEIGHTS8.iter().enumerate() {
            let mut d = 0u64;
            for c in 0..4 {
                let v = lerp(e[2 * c], e[2 * c + 1], wv) as i64 - i64::from(p[c]);
                d += (v * v) as u64;
            }
            if d < best.0 {
                best = (d, k as u32);
            }
        }
        err += best.0;
        w[i] = best.1;
    }
    (err, w)
}

/// The nearest endpoint level to a colour value.
fn quant192(v: f32, table: &[u32; 192]) -> u32 {
    (0..192u32)
        .min_by(|&a, &b| {
            (table[a as usize] as f32 - v)
                .abs()
                .total_cmp(&(table[b as usize] as f32 - v).abs())
        })
        .unwrap_or(0)
}

/// An ASTC 4x4 LDR block (16 bytes) for 16 RGBA texels (row-major).
pub fn astc4x4_block(px: &[[u8; 4]; 16]) -> [u8; 16] {
    let table: [u32; 192] = std::array::from_fn(|q| unquant192(q as u32));
    // endpoints: the ends of the texels along their main axis (power iteration on the covariance), or the box's
    let mean: [f32; 4] =
        std::array::from_fn(|c| px.iter().map(|p| f32::from(p[c])).sum::<f32>() / 16.0);
    let mut cov = [[0f32; 4]; 4];
    for p in px {
        for i in 0..4 {
            for j in 0..4 {
                cov[i][j] += (f32::from(p[i]) - mean[i]) * (f32::from(p[j]) - mean[j]);
            }
        }
    }
    let mut axis = [1f32, 1.0, 1.0, 1.0];
    for _ in 0..8 {
        let n: [f32; 4] = std::array::from_fn(|i| (0..4).map(|j| cov[i][j] * axis[j]).sum());
        let len = n.iter().map(|v| v * v).sum::<f32>().sqrt();
        if len < 1e-6 {
            break;
        }
        axis = n.map(|v| v / len);
    }
    let proj = |p: &[u8; 4]| {
        (0..4)
            .map(|c| (f32::from(p[c]) - mean[c]) * axis[c])
            .sum::<f32>()
    };
    let (lo, hi) = px.iter().fold((f32::MAX, f32::MIN), |(lo, hi), p| {
        let t = proj(p);
        (lo.min(t), hi.max(t))
    });
    let along: [[f32; 4]; 2] = [
        std::array::from_fn(|c| (mean[c] + axis[c] * lo).clamp(0.0, 255.0)),
        std::array::from_fn(|c| (mean[c] + axis[c] * hi).clamp(0.0, 255.0)),
    ];
    let boxed: [[f32; 4]; 2] = [
        std::array::from_fn(|c| px.iter().map(|p| f32::from(p[c])).fold(255.0, f32::min)),
        std::array::from_fn(|c| px.iter().map(|p| f32::from(p[c])).fold(0.0, f32::max)),
    ];
    let mut best: Option<(u64, [u32; 8], [u32; 16])> = None;
    for ends in [along, boxed] {
        let mut q: [u32; 8] = std::array::from_fn(|i| quant192(ends[i & 1][i >> 1], &table));
        // (endpoint 1's RGB sum must not be below endpoint 0's, or the decoder swaps and blue-contracts them)
        let sum =
            |q: &[u32; 8], e: usize| (0..3).map(|c| table[q[2 * c + e] as usize]).sum::<u32>();
        if sum(&q, 1) < sum(&q, 0) {
            for c in 0..4 {
                q.swap(2 * c, 2 * c + 1);
            }
        }
        let (err, w) = fit(px, &q);
        if best.as_ref().is_none_or(|b| err < b.0) {
            best = Some((err, q, w));
        }
    }
    let (_, q, w) = best.unwrap_or((0, [0; 8], [0; 16]));
    let mut bits = Bits { b: 0, at: 0 };
    // block mode: a 4x4 weight grid at 8 levels, one plane; one partition; endpoint mode 12
    bits.put(0x53, 11);
    bits.put(0, 2);
    bits.put(12, 4);
    // endpoints, ISE with trits: per 5 values m0 T[1:0] m1 T[3:2] m2 T[4] m3 T[6:5] m4 T[7] (6-bit m)
    for group in q.chunks(5) {
        let mut tr = [0u32; 5];
        for (i, &v) in group.iter().enumerate() {
            tr[i] = v >> 6;
        }
        let t = t_of(tr);
        let tbits = [(0, 2), (2, 2), (4, 1), (5, 2), (7, 1)];
        for (i, &v) in group.iter().enumerate() {
            bits.put(v & 63, 6);
            bits.put(t >> tbits[i].0, tbits[i].1);
        }
    }
    // weights from the block's top bit down, 3 bits each, the lowest bit first
    let mut b = bits.b;
    for (i, &wv) in w.iter().enumerate() {
        for k in 0..3 {
            if wv >> k & 1 != 0 {
                b |= 1u128 << (127 - (3 * i + k));
            }
        }
    }
    b.to_le_bytes()
}

/// The 16 RGBA texels of a block [`astc4x4_block`] made (its own kind of block only; for tests).
pub fn astc4x4_decode_own(block: &[u8; 16]) -> Option<[[u8; 4]; 16]> {
    let b = u128::from_le_bytes(*block);
    if b & 0x7FF != 0x53 || b >> 11 & 3 != 0 || b >> 13 & 0xF != 12 {
        return None;
    }
    let mut at = 17;
    let mut take = |n: u32| {
        let v = (b >> at) as u32 & ((1 << n) - 1);
        at += n;
        v
    };
    let mut q = [0u32; 8];
    let tbits = [(0, 2), (2, 2), (4, 1), (5, 2), (7, 1)];
    for g in 0..2 {
        let n = if g == 0 { 5 } else { 3 };
        let mut m = [0u32; 5];
        let mut t = 0u32;
        for i in 0..n {
            m[i] = take(6);
            t |= take(tbits[i].1) << tbits[i].0;
        }
        let tr = trits_of(t);
        for i in 0..n {
            q[g * 5 + i] = tr[i] << 6 | m[i];
        }
    }
    let e: Vec<u32> = q.iter().map(|&v| unquant192(v)).collect();
    let mut out = [[0u8; 4]; 16];
    for (i, o) in out.iter_mut().enumerate() {
        let mut wv = 0;
        for k in 0..3 {
            wv |= (((b >> (127 - (3 * i + k))) & 1) as usize) << k;
        }
        for c in 0..4 {
            o[c] = lerp(e[2 * c], e[2 * c + 1], WEIGHTS8[wv]) as u8;
        }
    }
    Some(out)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_trit_quintuple_has_an_encoding_that_reads_back() {
        for n in 0..243u32 {
            let tr = [n % 3, n / 3 % 3, n / 9 % 3, n / 27 % 3, n / 81];
            assert_eq!(trits_of(t_of(tr)), tr, "{tr:?}");
        }
        // (unused trits of a short group are zero: their T bits past the stored ones must be zero too)
        for n in 0..27u32 {
            let t = t_of([n % 3, n / 3 % 3, n / 9, 0, 0]);
            assert!(t < 32, "{n}: {t:#x}");
        }
    }

    #[test]
    fn the_192_endpoint_levels_cover_0_to_255() {
        let mut v: Vec<u32> = (0..192).map(unquant192).collect();
        v.sort_unstable();
        v.dedup();
        assert_eq!(v.len(), 192);
        assert_eq!((v[0], v[191]), (0, 255));
        assert!(v.windows(2).all(|w| w[1] - w[0] <= 3));
        // (levels as an ASTC decoder reads them: an odd low bit mirrors the value, each trit adds one)
        let some: Vec<u32> = [1, 2, 3, 64, 65, 129, 190, 191]
            .iter()
            .map(|&q| unquant192(q))
            .collect();
        assert_eq!(some, [255, 4, 251, 1, 254, 253, 126, 129]);
    }

    /// RELIFT_ASTC_DUMP=<file>: writes 4096 pseudo-random blocks' encodings followed by this module's reading of
    /// each (64 bytes), for checking against another ASTC decoder.
    #[test]
    fn dump_blocks_for_another_decoder() {
        let Some(path) = std::env::var_os("RELIFT_ASTC_DUMP") else {
            return;
        };
        let mut s = 0x1234_5678u32;
        let mut next = || {
            s ^= s << 13;
            s ^= s >> 17;
            s ^= s << 5;
            s
        };
        let (mut enc, mut dec) = (Vec::new(), Vec::new());
        for _ in 0..4096 {
            let (a, b) = (next().to_le_bytes(), next().to_le_bytes());
            let px: [[u8; 4]; 16] = std::array::from_fn(|_| {
                let t = next() % 9;
                std::array::from_fn(|c| {
                    ((u32::from(a[c]) * (8 - t) + u32::from(b[c]) * t) / 8) as u8
                })
            });
            let blk = astc4x4_block(&px);
            enc.extend_from_slice(&blk);
            dec.extend(astc4x4_decode_own(&blk).expect("own").iter().flatten());
        }
        enc.extend_from_slice(&dec);
        relift_cache::write_if_changed(std::path::Path::new(&path), &enc).expect("write");
    }

    #[test]
    fn bc4_blocks_read_back_within_a_level() {
        let v: [u8; 16] = std::array::from_fn(|i| (i * 13 + 20) as u8);
        let d = bc4_decode(&bc4_block(&v));
        for i in 0..16 {
            assert!(
                (i32::from(d[i]) - i32::from(v[i])).abs() <= 14,
                "{i}: {} {}",
                d[i],
                v[i]
            );
        }
        assert_eq!(bc4_decode(&bc4_block(&[77; 16])), [77; 16]);
    }

    #[test]
    fn an_astc_block_of_two_colours_reads_back_close() {
        let (a, b) = ([0x33, 0x33, 0x33, 0xFF], [0xC8, 0xA0, 0x40, 0x80]);
        let px: [[u8; 4]; 16] = std::array::from_fn(|i| if i % 3 == 0 { a } else { b });
        let d = astc4x4_decode_own(&astc4x4_block(&px)).expect("own block");
        for i in 0..16 {
            for c in 0..4 {
                assert!(
                    (i32::from(d[i][c]) - i32::from(px[i][c])).abs() <= 2,
                    "{i} {c}: {:?} {:?}",
                    d[i],
                    px[i]
                );
            }
        }
        let flat = astc4x4_decode_own(&astc4x4_block(&[[10, 200, 30, 255]; 16])).expect("own");
        assert!(flat.iter().all(|p| {
            p.iter()
                .zip([10, 200, 30, 255])
                .all(|(&x, y)| (i32::from(x) - y).abs() <= 2)
        }));
    }
}
