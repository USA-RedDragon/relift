//! Known answers for vertex fetch through a fetch shader laid out as
//! GX2InitFetchShaderEx lays it out (one VTX_TC clause of SEMANTIC
//! fetches, then RETURN), run by CALL_FS (§10.3 VTX_WORD0..2).

mod common;

use common::*;
use relift_gpu_r700::decode::decode_fetch_shader;
use relift_gpu_r700::translate::{KAT_OUT, KAT_POSITION, Stage, ratio_f32};

/// One attribute stream as GX2AttribStream gives it.
#[derive(Clone, Copy)]
struct Attrib {
    location: u32,
    offset: u32,
    /// SQ DATA_FORMAT.
    format: u32,
    /// NUM_FORMAT_ALL: 0 NORM, 1 INT, 2 SCALED.
    num: u32,
    signed: bool,
    /// GX2's mask: X in bits 24..26, Y 16.., Z 8.., W 0..
    mask: u32,
    /// ENDIAN_SWAP.
    endian: u32,
}

const XYZW_MASK: u32 = 0x0001_0203;

fn fetch_shader(attribs: &[Attrib]) -> Vec<u32> {
    let n = attribs.len() as u32;
    let cf = n.div_ceil(16) + 1;
    let fetch_at = (8 * cf).div_ceil(16) * 16;
    let mut w = vec![0u32; (fetch_at / 4 + 4 * n) as usize];
    // VTX_TC (CF_INST 3), COUNT - 1 in [12:10] and COUNT_3 in 19.
    w[0] = fetch_at / 8;
    w[1] = ((n - 1) & 7) << 10 | ((n - 1) >> 3 & 1) << 19 | 3 << 23;
    // RETURN (CF_INST 20) with BARRIER.
    let r = 2 * (cf as usize - 1);
    w[r + 1] = 20 << 23 | 1 << 31;
    for (i, a) in attribs.iter().enumerate() {
        let b = (fetch_at / 4) as usize + 4 * i;
        let bytes = match a.format {
            1 => 1,
            5..=7 => 2,
            13..=16 | 26 => 4,
            29..=32 => 8,
            47 | 48 => 12,
            _ => 16,
        };
        // SEMANTIC (1), BUFFER_ID 160 (attribute buffer 0), SRC R0.x.
        w[b] = 1 | 160 << 8 | (bytes - 1) << 26;
        w[b + 1] = a.location
            | (a.mask >> 24 & 7) << 9
            | (a.mask >> 16 & 7) << 12
            | (a.mask >> 8 & 7) << 15
            | (a.mask & 7) << 18
            | a.format << 22
            | a.num << 28
            | u32::from(a.signed) << 30;
        w[b + 2] = a.offset | a.endian << 16 | 1 << 19;
    }
    w
}

/// Runs CALL_FS with `attribs` on buffer `data` (stride, vertex `index`)
/// and returns R1 (exported to POS0) and R2 (PARAM0).
fn fetch(
    attribs: &[Attrib],
    data: &[u8],
    stride: u32,
    index: u32,
    base: u32,
) -> ([u32; 4], [u32; 4]) {
    let fs = decode_fetch_shader(&fetch_shader(attribs)).expect("decodes");
    let w = assemble(&[
        Cf::Plain(19),
        Cf::Exp {
            ty: 1,
            base: 60,
            gpr: 1,
            swizzle: XYZW,
            burst: 0,
        },
        Cf::Exp {
            ty: 2,
            base: 0,
            gpr: 2,
            swizzle: XYZW,
            burst: 0,
        },
    ]);
    let mut o = kat_options(Stage::Vertex);
    o.vtx_semantics = vec![0, 1];
    o.fetch = Some(fs);
    let inp = Inputs {
        io: vec![(62, [index, 0, 0, 0])],
        fetch_consts: vec![
            (0, [0, data.len() as u32 - 1, stride << 8, 0]),
            (32, [base, 0, 0, 0]),
        ],
        fetch0: data.to_vec(),
        ..Inputs::default()
    };
    let out = run(&w, &o, &inp);
    (out[KAT_POSITION as usize], out[KAT_OUT as usize])
}

fn be(ws: &[u32]) -> Vec<u8> {
    ws.iter().flat_map(|w| w.to_be_bytes()).collect()
}

fn float4(location: u32, offset: u32) -> Attrib {
    Attrib {
        location,
        offset,
        format: 35,
        num: 2,
        signed: false,
        mask: XYZW_MASK,
        endian: 2,
    }
}

/// gx2_triangle's layout: two FLOAT_32_32_32_32 streams of big-endian
/// singles, swapped 8IN32, one vertex 16 bytes apart.
#[test]
fn big_endian_floats_by_vertex() {
    let data = be(&[
        1,
        2,
        3,
        4,
        0x3f80_0000,
        0xbf80_0000,
        0x4000_0000,
        0x7fc0_0001,
        9,
        9,
        9,
        9,
    ]);
    let (r1, _) = fetch(&[float4(0, 0)], &data, 16, 1, 0);
    assert_eq!(r1, [0x3f80_0000, 0xbf80_0000, 0x4000_0000, 0x7fc0_0001]);
    // Base vertex (SQ_VTX_BASE_VTX_LOC) adds to the index.
    let (r1, _) = fetch(&[float4(0, 0)], &data, 16, 0, 2);
    assert_eq!(r1, [9, 9, 9, 9]);
    // Two semantics, the second at an offset into the same buffer.
    let (r1, r2) = fetch(&[float4(0, 0), float4(1, 16)], &data, 16, 0, 0);
    assert_eq!(r1, [1, 2, 3, 4]);
    assert_eq!(r2, [0x3f80_0000, 0xbf80_0000, 0x4000_0000, 0x7fc0_0001]);
}

/// A fetch past the buffer reads zeros (relift's choice; see README).
#[test]
fn past_the_end_reads_zero() {
    let data = be(&[1, 2, 3, 4]);
    let (r1, _) = fetch(&[float4(0, 0)], &data, 16, 1, 0);
    assert_eq!(r1, [0, 0, 0, 0]);
}

/// NORM 8-bit fields are the singles nearest v / 255 and max(v / 127, -1);
/// missing components read 0, 0, 0, 1; DST_SEL picks and fills.
#[test]
fn normalized_bytes_and_selects() {
    let a = Attrib {
        location: 0,
        offset: 0,
        format: 26,
        num: 0,
        signed: false,
        mask: XYZW_MASK,
        endian: 0,
    };
    let data = [0u8, 128, 255, 1];
    let (r1, _) = fetch(&[a], &data, 4, 0, 0);
    assert_eq!(r1, [0, 0x3f00_8081, 0x3f80_0000, 0x3b80_8081]);
    let s = Attrib {
        signed: true,
        format: 7,
        // X = Y, Y = X, Z = 0, W = 1
        mask: 0x0100_0405,
        ..a
    };
    let (r1, _) = fetch(&[s], &[0x80, 0x81], 2, 0, 0);
    assert_eq!(r1, [0xbf80_0000, 0xbf80_0000, 0, 0x3f80_0000]);
    let (r1, _) = fetch(&[s], &[0x01, 0x7f], 2, 0, 0);
    assert_eq!(r1, [0x3f80_0000, 0x3c01_0204, 0, 0x3f80_0000]);
}

/// INT keeps the bits (sign extended), W fills with integer 1; SCALED
/// converts the integer.
#[test]
fn integer_and_scaled() {
    let a = Attrib {
        location: 0,
        offset: 0,
        format: 15,
        num: 1,
        signed: true,
        mask: XYZW_MASK,
        endian: 1,
    };
    let data = [0xff, 0xfe, 0x00, 0x05];
    let (r1, _) = fetch(&[a], &data, 4, 0, 0);
    assert_eq!(r1, [0xffff_fffe, 5, 0, 1]);
    let sc = Attrib { num: 2, ..a };
    let (r1, _) = fetch(&[sc], &data, 4, 0, 0);
    assert_eq!(r1, [0xc000_0000, 0x40a0_0000, 0, 0x3f80_0000]);
}

/// Halves convert exactly, denormals and infinities included, at an
/// offset that is not a multiple of 4.
#[test]
fn half_floats_unaligned() {
    let a = Attrib {
        location: 0,
        offset: 2,
        format: 32,
        num: 2,
        signed: false,
        mask: XYZW_MASK,
        endian: 1,
    };
    let data = [0, 0, 0x3c, 0x00, 0x00, 0x01, 0xfc, 0x00, 0x83, 0xff, 0, 0];
    let (r1, _) = fetch(&[a], &data, 12, 0, 0);
    assert_eq!(r1, [0x3f80_0000, 0x3380_0000, 0xff80_0000, 0xb87f_c000]);
}

#[test]
fn ratios_are_the_nearest_singles() {
    for (n, d, want) in [
        (1, 255, 0x3b80_8081),
        (128, 255, 0x3f00_8081),
        (255, 255, 0x3f80_0000),
        (1, 127, 0x3c01_0204),
        (100, 65535, 0x3ac8_00c8),
        (1, 1023, 0x3a80_2008),
        (511, 1023, 0x3eff_bff0),
        (1, 3, 0x3eaa_aaab),
    ] {
        assert_eq!(ratio_f32(n, d), want, "{n}/{d}");
    }
}

/// Linking: a pixel input whose semantic no vertex output has reads its
/// DEFAULT_VAL; listed semantics read their assigned location.
#[test]
fn pixel_inputs_link_by_semantic() {
    use relift_gpu_r700::translate::PsInput;
    let w = assemble(&[Cf::Exp {
        ty: 0,
        base: 0,
        gpr: 0,
        swizzle: XYZW,
        burst: 1,
    }]);
    let mut o = kat_options(Stage::Pixel);
    // Input 0: semantic 5, DEFAULT_VAL 1; input 1: semantic 9, DEFAULT_VAL 2.
    o.ps_inputs = vec![PsInput::of(5 | 1 << 8), PsInput::of(9 | 2 << 8)];
    o.locations = Some([(9, 2)].into_iter().collect());
    let inp = Inputs {
        io: vec![(2, [7, 8, 9, 10]), (5, [1, 1, 1, 1])],
        ..Inputs::default()
    };
    let out = run(&w, &o, &inp);
    assert_eq!(out[KAT_OUT as usize], [0, 0, 0, 0x3f80_0000]);
    assert_eq!(out[KAT_OUT as usize + 1], [7, 8, 9, 10]);
}
