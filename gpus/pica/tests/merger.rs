//! Known answers for the output merger and the framebuffer formats:
//! register decoding, blending per equation and factor, the 16 logic
//! ops, stencil and depth cases, the Vulkan state mapping, pixel round
//! trips and the 8x8 tiling; expected values worked by hand from 3dbrew
//! and README.md ("Output merger").

use relift_gpu_pica::framebuffer::{self as fb, ColorFormat, DepthFormat};
use relift_gpu_pica::merger::{self, BlendEq, Merger, Pixel, Stencil};
use relift_gpu_pica::regs::{Regs, id};

fn w(r: &mut Regs, reg: u16, v: u32) {
    r.write(reg, v, 15);
}

fn blending(rgb: BlendEq, alpha: BlendEq, constant: [u8; 4]) -> Merger {
    Merger {
        blend: true,
        rgb,
        alpha,
        blend_color: constant,
        color_mask: [true; 4],
        color_read: true,
        color_write: true,
        depth_read: [true; 2],
        depth_access: [true; 2],
        ..Merger::default()
    }
}

fn eq(op: u8, src: u8, dst: u8) -> BlendEq {
    BlendEq { op, src, dst }
}

/// Register fields as citro3d writes them (`C3D_AlphaBlend`,
/// `C3D_StencilTest`, `C3D_DepthTest`, the framebuffer registers).
#[test]
fn decode() {
    let mut r = Regs::default();
    w(&mut r, id::COLOR_OPERATION, 0x00e4_0100);
    w(&mut r, id::BLEND_FUNC, 0x7676_0102);
    w(&mut r, id::LOGIC_OP, 11);
    w(&mut r, id::BLEND_COLOR, 0x4030_2010);
    w(&mut r, id::STENCIL_TEST, 0x0f80_3c51);
    w(&mut r, id::STENCIL_OP, 0x0000_0352);
    w(&mut r, id::DEPTH_COLOR_MASK, 0x1f41);
    w(&mut r, id::COLORBUFFER_READ, 15);
    w(&mut r, id::COLORBUFFER_WRITE, 15);
    w(&mut r, id::DEPTHBUFFER_READ, 3);
    w(&mut r, id::DEPTHBUFFER_WRITE, 2);
    w(&mut r, id::DEPTHBUFFER_FORMAT, 3);
    w(&mut r, id::COLORBUFFER_FORMAT, 2 << 16);
    w(&mut r, id::FRAMEBUFFER_DIM, 240 | 399 << 12 | 1 << 24);
    w(&mut r, id::COLORBUFFER_LOC, 0x1800_0000 >> 3);
    w(&mut r, id::EARLYDEPTH_TEST1, 1);
    w(&mut r, id::EARLYDEPTH_FUNC, 3);
    let m = Merger::of(&r);
    assert!(m.blend && m.mode == 0);
    assert_eq!((m.rgb, m.alpha), (eq(2, 6, 7), eq(1, 6, 7)));
    assert_eq!(m.logic_op, 11);
    assert_eq!(m.blend_color, [0x10, 0x20, 0x30, 0x40]);
    assert_eq!(
        m.stencil,
        Stencil {
            enabled: true,
            func: 5,
            write_mask: 0x3c,
            reference: 0x80,
            mask: 0x0f,
            fail: 2,
            zfail: 5,
            zpass: 3,
        }
    );
    assert!(m.depth_test && m.depth_func == 4 && m.depth_write);
    assert_eq!(m.color_mask, [true, true, true, true]);
    assert!(m.writes_depth() && !m.writes_stencil());
    assert_eq!(m.color_format, Some(ColorFormat::Rgba5551));
    assert_eq!(m.depth_format, Some(DepthFormat::D24S8));
    assert_eq!((m.width, m.height), (240, 400));
    assert_eq!(m.color_addr, 0x1800_0000);
    assert!(m.early_depth && m.early_func == 3);
}

/// Each equation with ONE/ONE on s = 200, d = 100: add 255 (300
/// clamped), subtract 100, reverse subtract 0 (−100 clamped), min 100,
/// max 200; 5-7 act as add.
#[test]
fn equations() {
    let s = [200; 4];
    let d = [100; 4];
    for (op, v) in [(0, 255), (1, 100), (2, 0), (3, 100), (4, 200), (6, 255)] {
        let m = blending(eq(op, 1, 1), eq(op, 1, 1), [0; 4]);
        assert_eq!(merger::blend(&m, s, d), [v; 4], "equation {op}");
    }
    let m = blending(eq(3, 0, 0), eq(4, 0, 0), [0; 4]);
    assert_eq!(merger::blend(&m, s, d), [100, 100, 100, 200]);
}

/// Every factor as the source factor (destination ZERO) with s = (200,
/// 100, 50, 128), d = (60, 120, 180, 64), constant (10, 20, 30, 40):
/// result = (s · f + 127) / 255.
#[test]
fn factors() {
    let s = [200u8, 100, 50, 128];
    let d = [60u8, 120, 180, 64];
    let c = [10u8, 20, 30, 40];
    let f: [[u32; 4]; 15] = [
        [0; 4],
        [255; 4],
        [200, 100, 50, 128],
        [55, 155, 205, 127],
        [60, 120, 180, 64],
        [195, 135, 75, 191],
        [128; 4],
        [127; 4],
        [64; 4],
        [191; 4],
        [10, 20, 30, 40],
        [245, 235, 225, 215],
        [40; 4],
        [215; 4],
        [128, 128, 128, 255],
    ];
    for (n, fac) in f.iter().enumerate() {
        let m = blending(eq(0, n as u8, 0), eq(0, n as u8, 0), c);
        let want: [u8; 4] =
            core::array::from_fn(|k| ((u32::from(s[k]) * fac[k] + 127) / 255) as u8);
        assert_eq!(merger::blend(&m, s, d), want, "factor {n}");
    }
    let m = blending(eq(0, 6, 7), eq(0, 1, 0), [0; 4]);
    assert_eq!(merger::blend(&m, s, d), [130, 110, 115, 128]);
}

/// The 16 logic ops on s = 0xcc, d = 0xaa.
#[test]
fn logic_ops() {
    let want = [
        0x00, 0x88, 0x44, 0xcc, 0xff, 0x33, 0xaa, 0x55, 0x77, 0xee, 0x11, 0x66, 0x99, 0x22, 0xdd,
        0xbb,
    ];
    for (op, &v) in want.iter().enumerate() {
        assert_eq!(merger::logic(op as u8, 0xcc, 0xaa), v, "logic op {op}");
        let mut m = blending(eq(0, 1, 0), eq(0, 1, 0), [0; 4]);
        m.blend = false;
        m.logic_op = op as u8;
        let o = merger::merge(
            &m,
            [0xcc; 4],
            0,
            Pixel {
                color: [0xaa; 4],
                ..Pixel::default()
            },
        );
        assert_eq!(o.pixel.color, [v; 4]);
    }
}

fn depth_stencil(func: u8, stencil: Stencil) -> Merger {
    let mut m = blending(eq(0, 1, 0), eq(0, 1, 0), [0; 4]);
    m.depth_test = true;
    m.depth_func = func;
    m.depth_write = true;
    m.stencil = stencil;
    m
}

/// Depth functions with fragment z 100 against stored 100 and 200; a
/// failing test keeps colour and depth; the depth test bit off acts as
/// always yet still writes depth; the write bit off keeps the depth.
#[test]
fn depth() {
    let at = |m: &Merger, stored: u32| {
        merger::merge(
            m,
            [9; 4],
            100,
            Pixel {
                color: [1; 4],
                depth: stored,
                stencil: 0,
            },
        )
    };
    let want = [
        [false, false],
        [true, true],
        [true, false],
        [false, true],
        [false, true],
        [true, true],
        [false, false],
        [true, false],
    ];
    for (func, w) in want.iter().enumerate() {
        let m = depth_stencil(func as u8, Stencil::default());
        for (k, stored) in [100, 200].into_iter().enumerate() {
            let o = at(&m, stored);
            assert_eq!(o.depth_pass, w[k], "func {func} stored {stored}");
            let (c, z) = if w[k] { (9, 100) } else { (1, stored) };
            assert_eq!((o.pixel.color, o.pixel.depth), ([c; 4], z));
        }
    }
    let mut m = depth_stencil(0, Stencil::default());
    m.depth_test = false;
    assert_eq!(at(&m, 200).pixel.depth, 100);
    m.depth_write = false;
    assert_eq!(
        at(&m, 200).pixel,
        Pixel {
            color: [9; 4],
            depth: 200,
            stencil: 0
        }
    );
}

/// Stencil: reference 0x35, compare mask 0x0f (0x5 against stored & 0xf),
/// write mask 0xf0. EQUAL against stored 0x15 passes; with depth passing
/// the zpass op INCR gives 0x16, of which only the high nibble (1) lands:
/// 0x15 again. Against 0x16 the test fails: fail op REPLACE writes 0x35's high
/// nibble over 0x16: 0x36. Depth failing takes zfail (INVERT: 0xea → 0xe5).
#[test]
fn stencil() {
    let st = Stencil {
        enabled: true,
        func: 2,
        write_mask: 0xf0,
        reference: 0x35,
        mask: 0x0f,
        fail: 2,
        zfail: 5,
        zpass: 3,
    };
    let m = depth_stencil(1, st);
    let px = |s: u8, z: u32| Pixel {
        color: [0; 4],
        depth: z,
        stencil: s,
    };
    let o = merger::merge(&m, [7; 4], 50, px(0x15, 0));
    assert!(o.stencil_pass && o.depth_pass);
    assert_eq!(o.pixel.stencil, 0x15);
    let o = merger::merge(&m, [7; 4], 50, px(0x16, 0));
    assert!(!o.stencil_pass && !o.depth_pass);
    assert_eq!((o.pixel.stencil, o.pixel.color), (0x36, [0; 4]));
    let m = depth_stencil(0, st);
    let o = merger::merge(&m, [7; 4], 50, px(0x15, 0));
    assert!(o.stencil_pass && !o.depth_pass);
    assert_eq!(o.pixel.stencil, 0xe5);
    let m = depth_stencil(
        1,
        Stencil {
            write_mask: 0xff,
            ..st
        },
    );
    assert_eq!(
        merger::merge(&m, [7; 4], 50, px(0x15, 0)).pixel.stencil,
        0x16
    );
    let ops = [
        (0, 0xff, 0xff),
        (1, 0xff, 0),
        (2, 0xff, 0x35),
        (3, 0xff, 0xff),
        (4, 0, 0),
        (5, 0x0f, 0xf0),
        (6, 0xff, 0),
        (7, 0, 0xff),
    ];
    for (op, v, want) in ops {
        assert_eq!(merger::stencil_op(op, v, 0x35), want, "stencil op {op}");
    }
}

/// Colour write masks: only G and A change; COLORBUFFER_WRITE off writes
/// nothing.
#[test]
fn write_masks() {
    let mut m = blending(eq(0, 1, 0), eq(0, 1, 0), [0; 4]);
    m.color_mask = [false, true, false, true];
    let dst = Pixel {
        color: [1, 2, 3, 4],
        ..Pixel::default()
    };
    assert_eq!(merger::merge(&m, [9; 4], 0, dst).pixel.color, [1, 9, 3, 9]);
    m.color_write = false;
    assert_eq!(merger::merge(&m, [9; 4], 0, dst).pixel.color, [1, 2, 3, 4]);
}

/// The Vulkan state: compare, blend, logic and stencil numbers.
#[test]
fn vulkan_state() {
    assert_eq!(
        (0..8).map(merger::vk_compare).collect::<Vec<_>>(),
        [0, 7, 2, 5, 1, 3, 4, 6]
    );
    assert_eq!(
        (0..4).map(merger::vk_early_compare).collect::<Vec<_>>(),
        [6, 4, 3, 1]
    );
    let mut m = depth_stencil(
        4,
        Stencil {
            enabled: true,
            func: 7,
            write_mask: 0xf0,
            reference: 3,
            mask: 0xff,
            fail: 1,
            zfail: 6,
            zpass: 7,
        },
    );
    m.rgb = eq(2, 6, 7);
    m.alpha = eq(6, 1, 0);
    m.color_mask = [true, false, true, false];
    m.blend_color = [255, 0, 51, 255];
    let v = merger::vulkan(&m, true).expect("state");
    assert!(v.blend_enable && v.logic_op.is_none());
    assert_eq!((v.src_color, v.dst_color, v.color_op), (6, 7, 2));
    assert_eq!((v.src_alpha, v.dst_alpha, v.alpha_op), (1, 0, 0));
    assert_eq!(v.write_mask, 0b0101);
    assert_eq!(v.blend_constants, [1.0, 0.0, 0.2, 1.0]);
    assert!(v.depth_test && v.depth_write && v.depth_compare == 1);
    assert_eq!(
        (
            v.stencil.fail_op,
            v.stencil.depth_fail_op,
            v.stencil.pass_op
        ),
        (1, 6, 7)
    );
    assert_eq!((v.stencil.compare_op, v.stencil.write_mask), (6, 0xf0));
    m.depth_test = false;
    let v = merger::vulkan(&m, true).expect("state");
    assert!(v.depth_test && v.depth_write && v.depth_compare == 7);
    m.blend = false;
    m.logic_op = 13;
    assert_eq!(merger::vulkan(&m, true).expect("state").logic_op, Some(4));
    assert!(merger::vulkan(&m, false).is_err());
    m.logic_op = 3;
    let v = merger::vulkan(&m, false).expect("copy");
    assert!(!v.blend_enable && v.write_mask == 0b0101);
    m.logic_op = 6;
    assert_eq!(merger::vulkan(&m, false).expect("noop").write_mask, 0);
    m.logic_op = 0;
    let v = merger::vulkan(&m, false).expect("clear");
    assert!(v.blend_enable && v.src_color == 0 && v.dst_color == 0);
    m.mode = 1;
    assert!(merger::vulkan(&m, true).is_err());
    m.mode = 0;
    m.block32 = true;
    assert!(merger::vulkan(&m, true).is_err());
}

/// Colour pixels: RGBA8 (0x11223344) is bytes 44 33 22 11; RGB565 of
/// (255, 128, 64) is 0xfc08 → (255, 130, 66) by bit replication;
/// RGBA5551 alpha is bit 0; RGBA4 (0x12, 0x34, 0x56, 0x78) packs 0x1357.
#[test]
fn color_formats() {
    use ColorFormat::*;
    assert_eq!(
        fb::encode_color(Rgba8, [0x11, 0x22, 0x33, 0x44]),
        [0x44, 0x33, 0x22, 0x11]
    );
    assert_eq!(
        fb::encode_color(Rgb8, [0x11, 0x22, 0x33, 0x44]),
        [0x33, 0x22, 0x11]
    );
    assert_eq!(fb::pack(Rgb565, [255, 128, 64, 0]), 0xfc08);
    assert_eq!(fb::unpack(Rgb565, 0xfc08), [255, 130, 66, 255]);
    assert_eq!(fb::pack(Rgba5551, [255, 0, 255, 128]), 0xf83f);
    assert_eq!(fb::pack(Rgba5551, [255, 0, 255, 127]), 0xf83e);
    assert_eq!(fb::unpack(Rgba5551, 0xf83f), [255, 0, 255, 255]);
    assert_eq!(fb::pack(Rgba4, [0x12, 0x34, 0x56, 0x78]), 0x1357);
    assert_eq!(fb::unpack(Rgba4, 0x1357), [0x11, 0x33, 0x55, 0x77]);
    for f in [Rgba8, Rgb8, Rgba5551, Rgb565, Rgba4] {
        let b = f.bits();
        for v in 0..=255u8 {
            let c = [v, v.wrapping_mul(7), v.wrapping_mul(13), v ^ 0x5a];
            let back = fb::decode_color(f, &fb::encode_color(f, c));
            for k in 0..4 {
                if b[k] == 0 {
                    assert_eq!(back[k], 255);
                } else {
                    assert_eq!(fb::narrow(back[k], b[k]), fb::narrow(c[k], b[k]), "{f:?}");
                }
            }
            assert_eq!(fb::encode_color(f, back), fb::encode_color(f, c));
        }
    }
}

/// Depth pixels: D16 little-endian, D24 three bytes, D24S8 stencil in the
/// top byte; quantization rounds `z (2^n - 1)`.
#[test]
fn depth_formats() {
    use DepthFormat::*;
    assert_eq!(fb::encode_depth(D16, 0x1234, 9), [0x34, 0x12]);
    assert_eq!(fb::encode_depth(D24, 0xab_cdef, 9), [0xef, 0xcd, 0xab]);
    assert_eq!(
        fb::encode_depth(D24S8, 0xab_cdef, 0x5a),
        [0xef, 0xcd, 0xab, 0x5a]
    );
    assert_eq!(
        fb::decode_depth(D24S8, &[0xef, 0xcd, 0xab, 0x5a]),
        (0xab_cdef, 0x5a)
    );
    assert_eq!(fb::decode_depth(D16, &[0x34, 0x12]), (0x1234, 0));
    assert_eq!(D16.quantize(1.0), 0xffff);
    assert_eq!(D16.quantize(0.5), 0x8000);
    assert_eq!(D24.quantize(0.25), 0x40_0000);
    assert_eq!(D24.quantize(-1.0), 0);
    assert_eq!(
        [0, 2, 3].map(DepthFormat::from_raw),
        [Some(D16), Some(D24), Some(D24S8)]
    );
    assert_eq!(DepthFormat::from_raw(1), None);
}

/// 8x8 tiling: pixel (x, y) of a 16-wide RGBA8 buffer is at tile
/// (y/8)·2 + x/8, Z order inside: (1, 0) → 1, (0, 1) → 2, (2, 0) → 4,
/// (7, 7) → 63, (8, 0) → 64, (0, 8) → 128 pixels; 32x32 blocks refused.
#[test]
fn tiling() {
    let o = |x, y| fb::offset(x, y, 16, 4, false).expect("8x8") / 4;
    assert_eq!(
        [
            o(0, 0),
            o(1, 0),
            o(0, 1),
            o(2, 0),
            o(7, 7),
            o(8, 0),
            o(0, 8),
            o(9, 9)
        ],
        [0, 1, 2, 4, 63, 64, 128, 195]
    );
    assert_eq!(fb::offset(0, 0, 16, 4, true), None);
    let (w, h) = (16, 24);
    let rgba: Vec<u8> = (0..w * h * 4).map(|i| (i * 7 + i / 5) as u8).collect();
    for f in [ColorFormat::Rgba8, ColorFormat::Rgb8] {
        let t = fb::tile_color(f, w, h, &rgba);
        assert_eq!(t.len(), (w * h) as usize * f.bytes());
        let back = fb::untile_color(f, w, h, &t);
        for i in 0..(w * h) as usize {
            assert_eq!(back[4 * i..4 * i + 3], rgba[4 * i..4 * i + 3]);
        }
    }
    let px: Vec<(u32, u8)> = (0..w * h)
        .map(|i| ((i * 40_009) & 0xff_ffff, i as u8))
        .collect();
    let t = fb::tile_depth(DepthFormat::D24S8, w, h, &px);
    assert_eq!(fb::untile_depth(DepthFormat::D24S8, w, h, &t), px);
    let second_from_top = ((h - 2) * w) as usize;
    assert_eq!(
        &t[4 * 2..4 * 3],
        &fb::encode_depth(
            DepthFormat::D24S8,
            px[second_from_top].0,
            px[second_from_top].1
        )[..]
    );
}

#[test]
fn block32_tiles_are_morton_ordered_inside_row_major_blocks() {
    let at = |x, y| fb::offset(x, y, 64, 4, true).expect("aligned block32") / 4;
    assert_eq!(
        [
            at(0, 0),
            at(8, 0),
            at(0, 8),
            at(8, 8),
            at(16, 0),
            at(0, 16),
            at(31, 31),
            at(32, 0),
            at(0, 32),
            at(63, 63)
        ],
        [0, 64, 128, 192, 256, 512, 1023, 1024, 2048, 4095]
    );
    assert_eq!(fb::offset(64, 0, 64, 4, true), None);
}

/// Window row 0 (the bottom, y up) is the last row in memory and the top
/// row is the first, as in textures: a buffer with only its bottom row
/// lit holds it in the last tile row, and pixel (0, h - 1) is byte 0.
#[test]
fn the_first_row_in_memory_is_the_top_of_the_window() {
    let (w, h) = (16u32, 24u32);
    let mut rgba = vec![0u8; (4 * w * h) as usize];
    for x in 0..w {
        rgba[4 * x as usize..4 * x as usize + 4].copy_from_slice(&[255, 0, 0, 255]);
    }
    let top = 4 * (w * (h - 1)) as usize;
    rgba[top..top + 4].copy_from_slice(&[0, 0, 255, 255]);
    let t = fb::tile_color(ColorFormat::Rgba8, w, h, &rgba);
    let lit: Vec<usize> = (0..(w * h) as usize)
        .filter(|&i| t[4 * i..4 * i + 4] != [0; 4])
        .collect();
    let last_tile_row = (64 * (w / 8) * (h / 8 - 1)) as usize;
    assert_eq!(lit.len(), w as usize + 1, "{lit:?}");
    assert_eq!(lit[0], 0, "the window's top-left pixel is first in memory");
    assert_eq!(
        &t[..4],
        &fb::encode_color(ColorFormat::Rgba8, [0, 0, 255, 255])[..]
    );
    assert!(
        lit[1..].iter().all(|&i| i >= last_tile_row),
        "the bottom row is in the last tile row: {lit:?}"
    );
    let o = fb::offset(0, h - 1, w, 4, false).expect("8x8");
    assert_eq!(
        &t[o..o + 4],
        &fb::encode_color(ColorFormat::Rgba8, [255, 0, 0, 255])[..]
    );
}

/// Host formats: each colour format renders in the packed Vulkan format of
/// its own widths first (RGBA8 for RGBA8 and RGB8), every list ends with
/// RGBA8, and each depth format starts with its own width.
#[test]
fn host_formats() {
    use ColorFormat::*;
    use fb::vk;
    assert_eq!(Rgba8.host_formats(), [vk::R8G8B8A8]);
    assert_eq!(Rgb8.host_formats(), [vk::R8G8B8A8]);
    assert_eq!(Rgb565.host_formats()[0], vk::R5G6B5);
    assert_eq!(Rgba5551.host_formats()[0], vk::R5G5B5A1);
    assert_eq!(Rgba4.host_formats()[0], vk::R4G4B4A4);
    for f in [Rgba8, Rgb8, Rgba5551, Rgb565, Rgba4] {
        assert_eq!(f.host_formats().last(), Some(&vk::R8G8B8A8));
        for &h in f.host_formats() {
            let (n, widths, _) = fb::host_layout(h).expect("a known layout");
            assert_eq!(fb::host_bytes(h), n);
            assert!(h == vk::R8G8B8A8 || widths == f.bits(), "{f:?} {h}");
        }
    }
    assert_eq!(DepthFormat::D16.host_formats()[0], vk::D16);
    assert_eq!(DepthFormat::D24.host_formats()[0], vk::X8_D24);
    assert_eq!(DepthFormat::D24S8.host_formats(), [vk::D24S8, vk::D32S8]);
    assert!(fb::host_has_stencil(vk::D24S8) && !fb::host_has_stencil(vk::D16));
}

/// A pixel goes to its own packed host format unchanged: an RGBA4 word
/// 0x1357 is the R4G4B4A4 word 0x1357 and the B4G4R4A4 word 0x5317, RGB565
/// 0xfc08 is R5G6B5 0xfc08, RGBA5551 0xf83f is A1R5G5B5 0xfc1f; RGB8 in
/// RGBA8 reads alpha 255; every format and host format round-trips.
#[test]
fn host_pixels() {
    use ColorFormat::*;
    use fb::vk;
    let one = |f: ColorFormat, h: u32, word: u32| {
        let tiled: Vec<u8> = (0..64)
            .flat_map(|_| word.to_le_bytes()[..f.bytes()].to_vec())
            .collect();
        let host = fb::untile_host(f, h, 8, 8, false, &tiled).expect("known");
        assert_eq!(
            fb::tile_host(f, h, 8, 8, false, &host).expect("known"),
            tiled
        );
        host[..fb::host_bytes(h)].to_vec()
    };
    assert_eq!(one(Rgba4, vk::R4G4B4A4, 0x1357), 0x1357u16.to_le_bytes());
    assert_eq!(one(Rgba4, vk::B4G4R4A4, 0x1357), 0x5317u16.to_le_bytes());
    assert_eq!(one(Rgb565, vk::R5G6B5, 0xfc08), 0xfc08u16.to_le_bytes());
    assert_eq!(one(Rgb565, vk::B5G6R5, 0xf800), 0x001fu16.to_le_bytes());
    assert_eq!(one(Rgba5551, vk::A1R5G5B5, 0xf83f), 0xfc1fu16.to_le_bytes());
    assert_eq!(one(Rgb8, vk::R8G8B8A8, 0x11_2233), [0x11, 0x22, 0x33, 255]);
    assert_eq!(one(Rgb565, vk::R8G8B8A8, 0xfc08), [255, 130, 66, 255]);
    let (w, h) = (16u32, 8u32);
    for f in [Rgba8, Rgb8, Rgba5551, Rgb565, Rgba4] {
        let tiled: Vec<u8> = (0..w * h * f.bytes() as u32)
            .map(|i| (i * 29 + i / 7) as u8)
            .collect();
        for &hf in f.host_formats() {
            let host = fb::untile_host(f, hf, w, h, false, &tiled).expect("known");
            assert_eq!(host.len(), (w * h) as usize * fb::host_bytes(hf));
            assert_eq!(
                fb::tile_host(f, hf, w, h, false, &host).expect("known"),
                tiled,
                "{f:?} {hf}"
            );
        }
        assert_eq!(
            fb::untile_host(f, fb::vk::R8G8B8A8, w, h, false, &tiled).expect("known"),
            fb::untile_color(f, w, h, &tiled),
            "the RGBA8 host image is the old RGBA8 image"
        );
    }
    assert_eq!(fb::untile_host(Rgba4, 999, w, h, false, &[0; 256]), None);
}

/// Depth in host formats: the same width keeps the value, D16 in D32 is
/// `v / 65535`, D16 in X8_D24 is scaled, and all come back exactly with
/// the stencil.
#[test]
fn host_depth() {
    use DepthFormat::*;
    use fb::vk;
    let (w, h) = (8u32, 8u32);
    for f in [D16, D24, D24S8] {
        let px: Vec<(u32, u8)> = (0..w * h)
            .map(|i| {
                (
                    (i * 40_009 + 7) & f.max(),
                    if f.has_stencil() { i as u8 } else { 0 },
                )
            })
            .collect();
        let tiled = fb::tile_depth(f, w, h, &px);
        for &hf in f.host_formats() {
            let (z, s) = fb::untile_depth_host(f, hf, w, h, false, &tiled).expect("known");
            assert_eq!(z.len(), (w * h) as usize * fb::host_bytes(hf));
            let back = fb::tile_depth_host(f, hf, w, h, false, &z, &s).expect("known");
            assert_eq!(back, tiled, "{f:?} {hf}");
            let mut b = [0u8; 4];
            b[..fb::host_bytes(hf)].copy_from_slice(&z[..fb::host_bytes(hf)]);
            let first = u32::from_le_bytes(b);
            let v = px[0].0;
            match hf {
                vk::D32 | vk::D32S8 => {
                    assert_eq!(f32::from_bits(first), v as f32 / f.max() as f32)
                }
                vk::D16 => assert_eq!(first, v),
                _ if f.depth_bits() == 24 => assert_eq!(first & 0xff_ffff, v),
                _ => {}
            }
        }
    }
    let one = fb::tile_depth(D16, 8, 8, &[(0x1234, 0); 64]);
    let (z, _) = fb::untile_depth_host(D16, vk::X8_D24, 8, 8, false, &one).expect("known");
    assert_eq!(
        &z[..4],
        &((0x1234u64 * 0xff_ffff + 0x7fff) / 0xffff).to_le_bytes()[..4]
    );
}

/// The hardware's precision between draws: two additive draws of 24 into
/// an RGBA4 pixel of 0 store 2 (each draw blends at 8 bits and is written
/// back at 4: 0 + 24 = 24 -> 1, 17 + 24 = 41 -> 2), not the 3 of blending
/// twice at 8 bits (48) and quantizing once; RGB565's red 28 gives 6, not 7.
#[test]
fn blending_is_written_back_at_the_target_precision_each_draw() {
    let one = eq(0, 1, 1);
    let m = blending(one, one, [0; 4]);
    let draw = |f: ColorFormat, stored: Vec<u8>, src: [u8; 4]| {
        let c = merger::blend(&m, src, fb::decode_color(f, &stored));
        fb::encode_color(f, c)
    };
    let mut p = fb::encode_color(ColorFormat::Rgba4, [0; 4]);
    for _ in 0..2 {
        p = draw(ColorFormat::Rgba4, p, [24, 40, 56, 24]);
    }
    assert_eq!(
        fb::pack(ColorFormat::Rgba4, fb::decode_color(ColorFormat::Rgba4, &p)),
        0x2462
    );
    let once = merger::blend(&m, [48, 80, 112, 48], [0; 4]);
    assert_eq!(fb::pack(ColorFormat::Rgba4, once), 0x3573);
    let mut p = fb::encode_color(ColorFormat::Rgb565, [0, 0, 0, 255]);
    for _ in 0..2 {
        p = draw(ColorFormat::Rgb565, p, [28, 22, 36, 255]);
    }
    assert_eq!(
        fb::pack(
            ColorFormat::Rgb565,
            fb::decode_color(ColorFormat::Rgb565, &p)
        ),
        6 << 11 | 10 << 5 | 8
    );
}

/// RGB8 has no alpha: its Vulkan state masks alpha writes, so the RGBA8
/// image standing for it keeps alpha 255; RGBA8 keeps all four.
#[test]
fn an_rgb8_target_masks_alpha_writes() {
    let mut m = blending(eq(0, 1, 0), eq(0, 1, 0), [0; 4]);
    m.color_format = Some(ColorFormat::Rgb8);
    assert_eq!(merger::vulkan(&m, false).expect("ok").write_mask, 7);
    m.color_format = Some(ColorFormat::Rgba8);
    assert_eq!(merger::vulkan(&m, false).expect("ok").write_mask, 15);
}

#[test]
fn block32_requires_aligned_dimensions_and_known_formats() {
    let mut m = Merger {
        block32: true,
        width: 64,
        height: 32,
        color_format: Some(ColorFormat::Rgba8),
        depth_format: Some(DepthFormat::D24S8),
        ..Merger::default()
    };
    merger::vulkan(&m, true).expect("aligned block32 target");
    for (width, height) in [(0, 32), (32, 0), (40, 32), (32, 40)] {
        m.width = width;
        m.height = height;
        let error = merger::vulkan(&m, true).expect_err("invalid block32 dimensions");
        assert!(error.0.contains("unaligned dimensions"));
    }
    m.width = 32;
    m.height = 32;
    m.color_format = None;
    let error = merger::vulkan(&m, true).expect_err("unknown block32 color format");
    assert!(error.0.contains("color format"));
    m.color_format = Some(ColorFormat::Rgba8);
    m.depth_format = None;
    let error = merger::vulkan(&m, true).expect_err("unknown block32 depth format");
    assert!(error.0.contains("depth format"));
}
