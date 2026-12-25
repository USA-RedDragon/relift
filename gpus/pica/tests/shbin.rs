//! SHBIN parsing, decoder errors, the f24 helpers and the vertex form.

mod common;

use common::*;
use relift_gpu_pica::decode::{Error as DecodeError, Kind};
use relift_gpu_pica::f24;
use relift_gpu_pica::isa::{CmpOp, Desc, Dst, Index, Op, Src};
use relift_gpu_pica::shbin::{Constant, Dvle, GshMode, Output, Semantic, Stage};
use relift_gpu_pica::translate::{Error, Options};
use relift_gpu_pica::{Program, decode_word, parse, translate};

fn le(ws: &[u32]) -> Vec<u8> {
    ws.iter().flat_map(|w| w.to_le_bytes()).collect()
}

/// A SHBIN with one DVLE laid out as picasso's frontend writes it.
fn shbin() -> Vec<u8> {
    let code = [0x4c00_0000 | 0x20 << 12, 0x8800_0000];
    let descs = [0x0000_036f_u32, 0];
    let mut f = le(&[0x424c_5644, 1, 0]);
    let dvlp_at = f.len();
    let dvlp = [
        0x504c_5644,
        0,
        40,
        code.len() as u32,
        40 + 4 * code.len() as u32,
        1,
        0,
        0,
        0,
        0,
    ];
    f.extend(le(&dvlp));
    f.extend(le(&code));
    f.extend(le(&descs));
    let dvle_at = f.len() as u32;
    f[8..12].copy_from_slice(&dvle_at.to_le_bytes());
    let _ = dvlp_at;
    let consts = 64;
    let outs = consts + 20 * 2;
    let unis = outs + 8 * 2;
    let syms = unis + 8;
    let mut e = le(&[0x454c_5644]);
    e.extend(0x1002u16.to_le_bytes());
    e.extend([0, 0]);
    e.extend(le(&[0, 2]));
    e.extend(1u16.to_le_bytes());
    e.extend(3u16.to_le_bytes());
    e.extend([0, 0, 0, 0]);
    e.extend(le(&[consts, 2, outs, 0, outs, 2, unis, 1, syms, 4]));
    e.extend(le(&[2 | 7 << 16, 0x3f_0000, 0x40_0000, 0, 0xbf_0000]));
    e.extend(le(&[1 | 2 << 16, 0x0001_0203, 0, 0, 0]));
    e.extend(le(&[0, 0xf]));
    e.extend(le(&[2 | 1 << 16, 0x7]));
    e.extend(le(&[0, 0]));
    e.extend(b"pos\0");
    f.extend(e);
    f
}

#[test]
fn parses_a_dvlb() {
    let sh = parse(&shbin()).expect("parse");
    assert_eq!(sh.program.code.len(), 2);
    assert_eq!(sh.program.descs, [0x36f]);
    let d = &sh.dvles[0];
    assert_eq!((d.stage, d.main, d.endmain), (Stage::Vertex, 0, 2));
    assert_eq!((d.input_mask, d.output_mask), (1, 3));
    assert_eq!(d.gsh_mode, GshMode::Point);
    assert_eq!(
        d.constants,
        [
            Constant::Float {
                reg: 7,
                value: [0x3f_0000, 0x40_0000, 0, 0xbf_0000]
            },
            Constant::Int {
                reg: 2,
                value: [3, 2, 1, 0]
            }
        ]
    );
    assert_eq!(
        d.outputs,
        [
            Output {
                semantic: Semantic::Position,
                reg: 0,
                mask: 0xf
            },
            Output {
                semantic: Semantic::Color,
                reg: 1,
                mask: 0x7
            }
        ]
    );
    assert_eq!(d.uniforms[0].name, "pos");
    assert_eq!(
        d.outmap(),
        (
            2,
            [
                0x0302_0100,
                0x1f0a_0908,
                0x1f1f_1f1f,
                0x1f1f_1f1f,
                0x1f1f_1f1f,
                0x1f1f_1f1f,
                0x1f1f_1f1f
            ]
        )
    );
}

#[test]
fn rejects_truncation_and_bad_magic() {
    let f = shbin();
    for n in [0, 4, 11, 20, f.len() - 1] {
        assert!(parse(&f[..n]).is_err(), "{n} bytes");
    }
    let mut g = f.clone();
    g[0] = b'X';
    assert!(parse(&g).is_err());
}

#[test]
fn f24_encoding() {
    for (enc, val) in [
        (0x3f_0000, 1.0f32),
        (0xbf_0000, -1.0),
        (0x40_8000, 3.0),
        (0x01_0000, 2f32.powi(-62)),
        (0x7e_ffff, (2.0 - 2f32.powi(-16)) * 2f32.powi(63)),
        (0x00_0001, 2f32.powi(-78)),
    ] {
        assert_eq!(f24::to_f32(enc), val.to_bits(), "{enc:#x}");
        assert_eq!(f24::from_f32(val.to_bits()), Some(enc), "{val}");
    }
    assert_eq!(f24::to_f32(0x7f_0000), INF);
    assert_eq!(f24::to_f32(0x80_0000), 0);
    assert_eq!(f24::from_f32(fb(1.0 + 2f32.powi(-20))), None);
    assert_eq!(f24::round(1.0 + 2f64.powi(-17)), ONE);
    assert_eq!(f24::round(2f64.powi(64)), INF);
    assert_eq!(f24::round(-(2f64.powi(-63))), 0);
}

#[test]
fn decodes_fields() {
    let w = 0x08 << 26 | 0x13 << 21 | 2 << 19 | 0x25 << 12 | 0x03 << 7 | 5;
    let i = decode_word(w).unwrap();
    assert_eq!(i.op(), Op::Mul);
    let Kind::Arith { dst, src, desc } = i.kind else {
        panic!()
    };
    assert_eq!(dst, Dst::Temp(3));
    assert_eq!(src[0].unwrap().reg, Src::Const(5));
    assert_eq!(src[0].unwrap().index, Index::A0y);
    assert_eq!(src[1].unwrap().reg, Src::Input(3));
    assert_eq!(desc, 5);
    let i = decode_word(0x2E << 26 | 6 << 24 | 7 << 21).unwrap();
    let Kind::Cmp { x, y, .. } = i.kind else {
        panic!()
    };
    assert_eq!((x, y), (CmpOp::Lg, CmpOp::Or));
    let d = Desc(0b1010 | 1 << 4 | 0x1b << 5);
    assert_eq!(d.mask(), 0b0101);
    assert!(d.neg(0));
    assert_eq!(d.selectors(0), [0, 1, 2, 3]);
    for unk in [0x10, 0x11, 0x14, 0x17, 0x1c, 0x1f] {
        assert!(decode_word(unk << 26).is_none());
    }
}

#[test]
fn decode_all_reports_errors() {
    let p = Program::new(vec![0x10 << 26], vec![]);
    assert!(matches!(
        p.decode_all(),
        Err(DecodeError::Unknown { pc: 0, .. })
    ));
    let p = Program::new(vec![0x13 << 26 | 9], vec![0]);
    assert!(matches!(
        p.decode_all(),
        Err(DecodeError::Desc { desc: 9, .. })
    ));
    let p = Program::new(vec![0x21 << 26; 513], vec![]);
    assert!(matches!(p.decode_all(), Err(DecodeError::TooLong(513))));
    assert!(matches!(
        translate(&p, &Options::kat(0)),
        Err(Error::Decode(_))
    ));
}

#[test]
fn vertex_form_validates() {
    let sh = parse(&shbin()).expect("parse");
    let spv = translate(&sh.program, &Options::of(&sh.dvles[0], false)).expect("translate");
    spirv_val(&spv);
    let mut gs: Dvle = sh.dvles[0].clone();
    gs.stage = Stage::Geometry;
    spirv_val(&translate(&sh.program, &Options::of(&gs, false)).expect("geometry form"));
}

#[test]
fn emission_ends_a_vertex_program() {
    let mut a = Asm::default();
    a.setemit(0, false, false).plain(EMIT).plain(END);
    let mut o = Options::kat(0);
    o.form = relift_gpu_pica::translate::Form::Vertex;
    spirv_val(&translate(&a.program(), &o).expect("a vertex form with emission"));
}
