//! Texture formats: hand-built tiles, byte round trips, and ETC1 against
//! an ETC1 decoder written here from the Khronos Data Format
//! Specification ("ETC1 Compressed Texture Image Formats").

use relift_gpu_pica::texture::{
    Error, FACES, FORMATS, Face, Format, cube_face, decode, decode_sampled, encode, etc1_block,
    etc1a4_alpha, morton, nearest, tile_etc1,
};

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        self.0
    }
    fn bytes(&mut self, n: usize) -> Vec<u8> {
        (0..n).map(|_| self.next() as u8).collect()
    }
}

fn px(img: &[u8], w: u32, x: u32, y: u32) -> [u8; 4] {
    let o = 4 * (y * w + x) as usize;
    img[o..o + 4].try_into().unwrap()
}

/// The Z order inside a tile: x in bits 0, 2, 4 and y in bits 1, 3, 5.
#[test]
fn morton_order() {
    let row0: Vec<u32> = (0..8).map(|x| morton(x, 0)).collect();
    assert_eq!(row0, [0, 1, 4, 5, 16, 17, 20, 21]);
    let col0: Vec<u32> = (0..8).map(|y| morton(0, y)).collect();
    assert_eq!(col0, [0, 2, 8, 10, 32, 34, 40, 42]);
    assert_eq!(morton(7, 7), 63);
    let mut all: Vec<u32> = (0..64).map(|i| morton(i % 8, i / 8)).collect();
    all.sort();
    assert_eq!(all, (0..64).collect::<Vec<_>>());
}

/// RGBA8 texels are the bytes A, B, G, R; texel 1 is (1, 0), texel 2 is
/// (0, 1), and the second tile of a 16-wide texture starts at x = 8.
#[test]
fn rgba8_tiles() {
    let mut d = vec![0u8; 16 * 8 * 4];
    d[0..4].copy_from_slice(&[0x44, 0x33, 0x22, 0x11]);
    d[4..8].copy_from_slice(&[1, 2, 3, 4]);
    d[8..12].copy_from_slice(&[5, 6, 7, 8]);
    d[256..260].copy_from_slice(&[9, 10, 11, 12]);
    d[63 * 4..64 * 4].copy_from_slice(&[13, 14, 15, 16]);
    let img = decode(Format::Rgba8, 16, 8, &d).unwrap();
    assert_eq!(px(&img, 16, 0, 0), [0x11, 0x22, 0x33, 0x44]);
    assert_eq!(px(&img, 16, 1, 0), [4, 3, 2, 1]);
    assert_eq!(px(&img, 16, 0, 1), [8, 7, 6, 5]);
    assert_eq!(px(&img, 16, 8, 0), [12, 11, 10, 9]);
    assert_eq!(px(&img, 16, 7, 7), [16, 15, 14, 13]);
}

/// One hand-made texel 0 (and texel 1 for the 4-bit formats) per format.
#[test]
fn texel_layouts() {
    let one = |t: Format, head: &[u8]| {
        let mut d = vec![0u8; t.size(8, 8)];
        d[..head.len()].copy_from_slice(head);
        let img = decode(t, 8, 8, &d).unwrap();
        (px(&img, 8, 0, 0), px(&img, 8, 1, 0))
    };
    assert_eq!(
        one(Format::Rgb8, &[0x30, 0x20, 0x10]).0,
        [0x10, 0x20, 0x30, 255]
    );
    assert_eq!(one(Format::Rgba5551, &[0x01, 0xf8]).0, [255, 0, 0, 255]);
    assert_eq!(one(Format::Rgba5551, &[0x3e, 0x00]).0, [0, 0, 255, 0]);
    assert_eq!(one(Format::Rgba5551, &[0x40, 0x08]).0, [8, 8, 0, 0]);
    assert_eq!(one(Format::Rgb565, &[0xe0, 0x07]).0, [0, 255, 0, 255]);
    assert_eq!(one(Format::Rgb565, &[0x20, 0x00]).0, [0, 4, 0, 255]);
    assert_eq!(
        one(Format::Rgba4, &[0x34, 0x12]).0,
        [0x11, 0x22, 0x33, 0x44]
    );
    assert_eq!(one(Format::Ia8, &[0x80, 0x40]).0, [0x40, 0x40, 0x40, 0x80]);
    assert_eq!(one(Format::Hilo8, &[0x11, 0x22]).0, [0x22, 0x11, 0, 255]);
    assert_eq!(one(Format::I8, &[0x7f]).0, [0x7f, 0x7f, 0x7f, 255]);
    assert_eq!(one(Format::A8, &[0x7f]).0, [0, 0, 0, 0x7f]);
    assert_eq!(one(Format::Ia4, &[0x5a]).0, [0x55, 0x55, 0x55, 0xaa]);
    let (a, b) = one(Format::I4, &[0x21]);
    assert_eq!((a, b), ([0x11, 0x11, 0x11, 255], [0x22, 0x22, 0x22, 255]));
    let (a, b) = one(Format::A4, &[0xf3]);
    assert_eq!((a, b), ([0, 0, 0, 0x33], [0, 0, 0, 0xff]));
}

#[test]
fn sizes_and_errors() {
    let bits: Vec<usize> = FORMATS.iter().map(|t| t.bits()).collect();
    assert_eq!(bits, [32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8]);
    for (i, t) in FORMATS.iter().enumerate() {
        assert_eq!(Format::from_raw(i as u32), Some(*t));
        assert_eq!(t.raw(), i as u32);
    }
    assert_eq!(Format::from_raw(14), None);
    assert_eq!(decode(Format::I8, 12, 8, &[0; 96]), Err(Error::Size(12, 8)));
    assert_eq!(
        decode(Format::I8, 8, 8, &[0; 63]),
        Err(Error::Short { need: 64, have: 63 })
    );
    assert_eq!(
        encode(Format::Etc1, 8, 8, &[0; 256]),
        Err(Error::Compressed(Format::Etc1))
    );
}

/// Every byte pattern of every uncompressed format decodes and encodes
/// back to itself, and encoding is the inverse of decoding on decoded
/// images.
#[test]
fn round_trips() {
    let mut r = Rng(0x9e37_79b9_7f4a_7c15);
    for t in FORMATS {
        if matches!(t, Format::Etc1 | Format::Etc1a4) {
            continue;
        }
        for (w, h) in [(8, 8), (16, 8), (8, 32), (32, 16)] {
            let d = r.bytes(t.size(w, h));
            let img = decode(t, w, h, &d).unwrap();
            assert_eq!(encode(t, w, h, &img).unwrap(), d, "{t:?} {w}x{h}");
            let rgba = r.bytes(4 * (w * h) as usize);
            let e = encode(t, w, h, &rgba).unwrap();
            let back = decode(t, w, h, &e).unwrap();
            assert_eq!(encode(t, w, h, &back).unwrap(), e, "{t:?} {w}x{h}");
        }
    }
}

const MODIFIERS: [[i32; 2]; 8] = [
    [2, 8],
    [5, 17],
    [9, 29],
    [13, 42],
    [18, 60],
    [24, 80],
    [33, 106],
    [47, 183],
];

/// An ETC1 block (standard big-endian bytes): texel (x, y) at y * 4 + x.
fn etc1_reference(b: &[u8; 8]) -> [[u8; 4]; 16] {
    let diff = b[3] & 2 != 0;
    let flip = b[3] & 1 != 0;
    let cw = [b[3] >> 5, b[3] >> 2 & 7];
    let mut base = [[0i32; 3]; 2];
    for c in 0..3 {
        if diff {
            let v = i32::from(b[c] >> 3);
            let d = i32::from(b[c] & 7);
            let d = if d >= 4 { d - 8 } else { d };
            let e5 = |x: i32| (x << 3) | (x >> 2);
            base[0][c] = e5(v);
            base[1][c] = e5((v + d) & 31);
        } else {
            base[0][c] = i32::from(b[c] >> 4) * 17;
            base[1][c] = i32::from(b[c] & 15) * 17;
        }
    }
    let lo = u32::from_be_bytes([b[4], b[5], b[6], b[7]]);
    let mut out = [[0u8; 4]; 16];
    for y in 0..4 {
        for x in 0..4 {
            let p = x * 4 + y;
            let idx = (lo >> (16 + p) & 1) << 1 | (lo >> p & 1);
            let sub = usize::from(if flip { y >= 2 } else { x >= 2 });
            let m = MODIFIERS[cw[sub] as usize];
            let delta = match idx {
                0 => m[0],
                1 => m[1],
                2 => -m[0],
                _ => -m[1],
            };
            let c = base[sub].map(|v| (v + delta).clamp(0, 255) as u8);
            out[(y * 4 + x) as usize] = [c[0], c[1], c[2], 255];
        }
    }
    out
}

fn pica(b: &[u8; 8]) -> [u8; 8] {
    let mut r = *b;
    r.reverse();
    r
}

/// texture2ddecoder's block decoder, given the PICA200's little-endian
/// block, matches the reference on random blocks of both modes.
#[test]
fn etc1_against_reference() {
    let mut r = Rng(0x1234_5678_9abc_def1);
    for _ in 0..20000 {
        let b: [u8; 8] = r.next().to_le_bytes();
        assert_eq!(etc1_block(&pica(&b)), etc1_reference(&b), "{b:02x?}");
    }
}

/// Individual mode, colours (15, 0, 0) and (0, 15, 0), table 0, every
/// index 0 (modifier +2), no flip: the left two columns are
/// (255, 2, 2), the right two (2, 255, 2). Stored as the little-endian
/// u64 of the standard bytes F0 0F 00 00 00 00 00 00.
#[test]
fn etc1_hand_block() {
    let std = [0xf0, 0x0f, 0, 0, 0, 0, 0, 0];
    let stored = [0, 0, 0, 0, 0, 0, 0x0f, 0xf0];
    assert_eq!(pica(&std), stored);
    let px = etc1_block(&stored);
    for y in 0..4 {
        for x in 0..4 {
            let want = if x < 2 {
                [255, 2, 2, 255]
            } else {
                [2, 255, 2, 255]
            };
            assert_eq!(px[y * 4 + x], want, "({x}, {y})");
        }
    }
    let flipped = [0, 0, 0, 0, 1, 0, 0x0f, 0xf0];
    let px = etc1_block(&flipped);
    assert_eq!(px[0], [255, 2, 2, 255]);
    assert_eq!(px[3], [255, 2, 2, 255]);
    assert_eq!(px[8], [2, 255, 2, 255]);
}

/// A 16x16 ETC1 texture: blocks tiled four to an 8x8 tile in Z order
/// decode to the blocks' texels at their places.
#[test]
fn etc1_tiling() {
    let mut r = Rng(0x0dd_ba11);
    let (w, h) = (16u32, 16u32);
    let blocks: Vec<[u8; 8]> = (0..16).map(|_| r.next().to_le_bytes()).collect();
    let alphas: Vec<u64> = (0..16).map(|_| r.next()).collect();
    for alpha in [None, Some(alphas.as_slice())] {
        let t = if alpha.is_some() {
            Format::Etc1a4
        } else {
            Format::Etc1
        };
        let d = tile_etc1(w, h, &blocks, alpha);
        assert_eq!(d.len(), t.size(w, h));
        let img = decode(t, w, h, &d).unwrap();
        for by in 0..4u32 {
            for bx in 0..4u32 {
                let i = (by * 4 + bx) as usize;
                let want = etc1_reference(&blocks[i]);
                for y in 0..4 {
                    for x in 0..4 {
                        let mut p = want[(y * 4 + x) as usize];
                        if let Some(a) = alpha {
                            p[3] = etc1a4_alpha(a[i], x, y);
                        }
                        assert_eq!(px(&img, w, bx * 4 + x, by * 4 + y), p);
                    }
                }
            }
        }
    }
    let d = tile_etc1(w, h, &blocks, None);
    assert_eq!(&d[8..16], &pica(&blocks[1]));
    assert_eq!(&d[16..24], &pica(&blocks[4]));
    assert_eq!(&d[32..40], &pica(&blocks[2]));
}

/// ETC1A4: the alpha word comes first; texel (x, y) is the nibble at
/// 4 * (x * 4 + y), so nibble 1 is (0, 1) and nibble 4 is (1, 0).
#[test]
fn etc1a4_alpha_layout() {
    let mut d = vec![0u8; Format::Etc1a4.size(8, 8)];
    d[0..8].copy_from_slice(&0x0000_0000_000f_0a00u64.to_le_bytes());
    let img = decode(Format::Etc1a4, 8, 8, &d).unwrap();
    assert_eq!(px(&img, 8, 0, 0)[3], 0);
    assert_eq!(px(&img, 8, 0, 2)[3], 0xaa);
    assert_eq!(px(&img, 8, 1, 0)[3], 0xff);
    assert_eq!(px(&img, 8, 1, 1)[3], 0);
}
/// An asymmetric texture: texel 0 in memory (the image's top-left as
/// tex3ds stores it) red, everything else black. In sampling order it is
/// the last row, read at t = 1, for every format.
#[test]
fn the_first_texel_is_sampled_at_the_top_left() {
    let (w, h) = (16, 8);
    let mut img = vec![0u8; 4 * (w * h) as usize];
    for p in img.chunks_mut(4) {
        p[3] = 255;
    }
    img[..4].copy_from_slice(&[255, 0, 0, 255]);
    let d = encode(Format::Rgba8, w, h, &img).unwrap();
    assert_eq!(&d[..4], &[255, 0, 0, 255], "texel 0 is the first word");
    let s = decode_sampled(Format::Rgba8, w, h, &d).unwrap();
    assert_eq!(nearest(&s, w, h, 0.0, 1.0), [255, 0, 0, 255]);
    assert_eq!(nearest(&s, w, h, 0.99 / 16.0, 0.99), [255, 0, 0, 255]);
    for (u, v) in [(0.0, 0.0), (1.0, 1.0), (1.0, 0.0), (0.5, 0.5), (0.0, 0.8)] {
        assert_eq!(nearest(&s, w, h, u, v), [0, 0, 0, 255], "({u}, {v})");
    }
    assert_eq!(
        decode(Format::Rgba8, w, h, &d).unwrap()[..4],
        [255, 0, 0, 255]
    );
    for t in [Format::Rgb565, Format::I8, Format::Rgba4] {
        let s = decode_sampled(t, w, h, &encode(t, w, h, &img).unwrap()).unwrap();
        assert_eq!(nearest(&s, w, h, 0.0, 1.0)[0], 255, "{t:?}");
        assert_eq!(nearest(&s, w, h, 0.0, 0.0)[0], 0, "{t:?}");
    }
}

/// The face and coordinates of each axis direction and of a point off
/// centre on each face, worked by hand from the major-axis table.
#[test]
fn cube_faces_by_major_axis() {
    let c = |d| cube_face(d);
    assert_eq!(c([1.0, 0.0, 0.0]), (Face::PosX, 0.5, 0.5));
    assert_eq!(c([-1.0, 0.0, 0.0]), (Face::NegX, 0.5, 0.5));
    assert_eq!(c([0.0, 1.0, 0.0]), (Face::PosY, 0.5, 0.5));
    assert_eq!(c([0.0, -1.0, 0.0]), (Face::NegY, 0.5, 0.5));
    assert_eq!(c([0.0, 0.0, 1.0]), (Face::PosZ, 0.5, 0.5));
    assert_eq!(c([0.0, 0.0, -1.0]), (Face::NegZ, 0.5, 0.5));
    assert_eq!(c([2.0, 1.0, 1.0]), (Face::PosX, 0.25, 0.25));
    assert_eq!(c([-2.0, 1.0, 1.0]), (Face::NegX, 0.75, 0.25));
    assert_eq!(c([1.0, 2.0, 1.0]), (Face::PosY, 0.75, 0.75));
    assert_eq!(c([1.0, -2.0, 1.0]), (Face::NegY, 0.75, 0.25));
    assert_eq!(c([1.0, 1.0, 2.0]), (Face::PosZ, 0.75, 0.25));
    assert_eq!(c([1.0, 1.0, -2.0]), (Face::NegZ, 0.25, 0.25));
    assert_eq!(c([1.0, 1.0, 1.0]).0, Face::PosX);
    assert_eq!(c([0.5, 1.0, 1.0]).0, Face::PosY);
    assert_eq!(FACES.map(|f| f as u32), [0, 1, 2, 3, 4, 5]);
}

/// A cube of six solid faces: each axis direction reads its own face.
#[test]
fn each_cube_face_answers_its_direction() {
    let dirs = [
        [1.0, 0.1, -0.2],
        [-1.0, 0.3, 0.2],
        [0.2, 1.0, 0.1],
        [-0.1, -1.0, 0.3],
        [0.3, -0.2, 1.0],
        [0.1, 0.2, -1.0],
    ];
    let faces: Vec<Vec<u8>> = (0..6u8)
        .map(|k| {
            let img: Vec<u8> = [40 * k, 255 - 40 * k, k, 255].repeat(64);
            decode_sampled(
                Format::Rgba8,
                8,
                8,
                &encode(Format::Rgba8, 8, 8, &img).unwrap(),
            )
            .unwrap()
        })
        .collect();
    for (k, d) in dirs.into_iter().enumerate() {
        let (f, s, t) = cube_face(d);
        assert_eq!(f, FACES[k]);
        let k = k as u8;
        assert_eq!(
            nearest(&faces[f as usize], 8, 8, s, t),
            [40 * k, 255 - 40 * k, k, 255]
        );
    }
}
