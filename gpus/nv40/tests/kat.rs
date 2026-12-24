//! Known answers: hand-assembled programs translated in the known-answer
//! form and run on relift-gpu-spvi. Each expected value is computed by
//! hand from the rule cited at the test (see the README's exactness
//! table for which rules are documented and which inferred).

mod common;

use common::run;
use relift_gpu_nv40::translate::{KAT_KILLED, KAT_OUT};
use relift_gpu_nv40::{Error, Options, fp, translate_fp, translate_vp, vp};

const INF: f32 = f32::INFINITY;

fn v_src(file: u8, index: u16) -> vp::Src {
    vp::Src {
        file,
        index,
        swz: [0, 1, 2, 3],
        ..vp::Src::default()
    }
}

fn vt(n: u16) -> vp::Src {
    v_src(vp::FILE_TEMP, n)
}

fn vi(n: u16) -> vp::Src {
    v_src(vp::FILE_INPUT, n)
}

fn vc(n: u16) -> vp::Src {
    v_src(vp::FILE_CONST, n)
}

fn swz(mut s: vp::Src, w: [u8; 4]) -> vp::Src {
    s.swz = w;
    s
}

fn vbase() -> vp::Inst {
    vp::Inst {
        cond: 7,
        cc_swz: [0, 1, 2, 3],
        ..vp::Inst::default()
    }
}

/// A vector instruction writing output `o` (`None`: temp `t`).
fn vec(op: u8, out: Option<u8>, temp: Option<u8>, srcs: [vp::Src; 3]) -> vp::Inst {
    vp::Inst {
        vec_op: op,
        vec: vp::Dst {
            temp,
            out,
            mask: 15,
        },
        src: srcs,
        ..vbase()
    }
}

fn sca(op: u8, out: Option<u8>, temp: Option<u8>, s: vp::Src) -> vp::Inst {
    let mut i = vp::Inst {
        sca_op: op,
        sca: vp::Dst {
            temp,
            out,
            mask: 15,
        },
        ..vbase()
    };
    i.src[2] = s;
    i
}

fn none() -> vp::Src {
    vp::Src::default()
}

/// Runs vertex instructions (the last gets the last bit) with inputs
/// and constants; returns the outputs o[0..15].
fn vrun(mut insts: Vec<vp::Inst>, io: &[(u32, [f32; 4])], k: &[(u32, [f32; 4])]) -> Vec<[u32; 4]> {
    if !insts.iter().any(|i| i.last) {
        insts.last_mut().unwrap().last = true;
    }
    let p = vp::decode(&vp::assemble(&insts)).expect("decode");
    for (a, b) in p.insts.iter().zip(&insts) {
        assert_eq!(vp::encode_inst(a), vp::encode_inst(b), "round trip");
    }
    let spv = translate_vp(&p, &Options::kat()).expect("translate");
    let out = run(&spv, io, k);
    out[KAT_OUT as usize..KAT_OUT as usize + 16].to_vec()
}

/// One vector op on c0, c1, c2 into o[1].
fn vop(op: u8, a: [f32; 4], b: [f32; 4], c: [f32; 4]) -> [u32; 4] {
    let srcs = [vi(0), vi(1), vi(2)];
    let mut insts = vec![vec(op, Some(1), None, srcs)];
    if vp::vec_slots(op) & 6 != 0 {
        insts = vec![
            vec(vp::VEC_MOV, None, Some(1), [vi(1), none(), none()]),
            vec(vp::VEC_MOV, None, Some(2), [vi(2), none(), none()]),
            vec(op, Some(1), None, [vi(0), vt(1), vt(2)]),
        ];
    }
    vrun(insts, &[(0, a), (1, b), (2, c)], &[])[1]
}

/// One scalar op on `x` (in v[0].x) into o[1].
fn sop(op: u8, x: f32) -> [u32; 4] {
    vrun(
        vec![sca(op, Some(1), None, vi(0))],
        &[(0, [x, 0.0, 0.0, 0.0])],
        &[],
    )[1]
}

fn b(v: [f32; 4]) -> [u32; 4] {
    v.map(f32::to_bits)
}

const Z: [f32; 4] = [0.0; 4];

#[test]
fn vp_mov_swizzle_neg_abs_mask() {
    let mut s = swz(vi(0), [3, 2, 1, 0]);
    s.neg = true;
    assert_eq!(
        vop(vp::VEC_MOV, [1.0, 2.0, 3.0, 4.0], Z, Z),
        b([1.0, 2.0, 3.0, 4.0])
    );
    let r = vrun(
        vec![vec(vp::VEC_MOV, Some(1), None, [s, none(), none()])],
        &[(0, [1.0, 2.0, 3.0, 4.0])],
        &[],
    );
    assert_eq!(r[1], b([-4.0, -3.0, -2.0, -1.0]));
    let mut s = vi(0);
    s.abs = true;
    s.neg = true;
    let mut i = vec(vp::VEC_MOV, Some(1), None, [s, none(), none()]);
    i.vec.mask = 0b0101;
    let r = vrun(vec![i], &[(0, [-1.0, 2.0, -3.0, 4.0])], &[]);
    assert_eq!(r[1], b([-1.0, 0.0, -3.0, 0.0]));
}

/// NV_vertex_program, "Vertex Program Floating Point Requirements":
/// 0.0 * x = 0.0 for all x, infinity and NaN included; affects MUL, MAD,
/// DP3, DP4, DST and LIT.
#[test]
fn vp_mul_mad_zero_rule() {
    assert_eq!(
        vop(
            vp::VEC_MUL,
            [0.0, -0.0, 2.0, 0.0],
            [INF, f32::NAN, 3.0, -2.0],
            Z
        ),
        b([0.0, 0.0, 6.0, 0.0])
    );
    assert_eq!(
        vop(
            vp::VEC_MAD,
            [0.0, 2.0, 1.5, -1.0],
            [INF, 3.0, 2.0, 1.0],
            [1.0, 1.0, 0.5, 0.0]
        ),
        b([1.0, 7.0, 3.5, -1.0])
    );
    assert_eq!(
        vop(vp::VEC_ADD, [1.0, 2.0, 3.0, 4.0], Z, [0.5, 0.5, -3.0, INF]),
        b([1.5, 2.5, 0.0, INF])
    );
}

#[test]
fn vp_dot_products_and_dst() {
    let a = [1.0, 2.0, 3.0, 4.0];
    let c = [5.0, 6.0, 7.0, 8.0];
    assert_eq!(vop(vp::VEC_DP3, a, c, Z), b([38.0; 4]));
    assert_eq!(vop(vp::VEC_DP4, a, c, Z), b([70.0; 4]));
    assert_eq!(vop(vp::VEC_DPH, a, c, Z), b([46.0; 4]));
    assert_eq!(
        vop(vp::VEC_DP3, [0.0, 1.0, 1.0, 0.0], [INF, 2.0, 3.0, 0.0], Z),
        b([5.0; 4])
    );
    assert_eq!(vop(vp::VEC_DST, a, c, Z), b([1.0, 12.0, 3.0, 8.0]));
}

/// MIN and MAX of a NaN and a number give the number (inferred).
#[test]
fn vp_min_max_nan() {
    let n = f32::NAN;
    assert_eq!(
        vop(vp::VEC_MIN, [1.0, n, 3.0, -0.0], [2.0, 5.0, n, 0.0], Z)[..3],
        b([1.0, 5.0, 3.0, 0.0])[..3]
    );
    assert_eq!(
        vop(vp::VEC_MAX, [1.0, n, 3.0, 0.0], [2.0, 5.0, n, 0.0], Z),
        b([2.0, 5.0, 3.0, 0.0])
    );
}

#[test]
fn vp_set_ops() {
    let a = [1.0, 2.0, 3.0, f32::NAN];
    let c = [2.0, 2.0, 2.0, 2.0];
    assert_eq!(vop(vp::VEC_SLT, a, c, Z), b([1.0, 0.0, 0.0, 0.0]));
    assert_eq!(vop(vp::VEC_SGE, a, c, Z), b([0.0, 1.0, 1.0, 0.0]));
    assert_eq!(vop(vp::VEC_SEQ, a, c, Z), b([0.0, 1.0, 0.0, 0.0]));
    assert_eq!(vop(vp::VEC_SGT, a, c, Z), b([0.0, 0.0, 1.0, 0.0]));
    assert_eq!(vop(vp::VEC_SLE, a, c, Z), b([1.0, 1.0, 0.0, 0.0]));
    assert_eq!(vop(vp::VEC_SNE, a, c, Z), b([1.0, 0.0, 1.0, 1.0]));
    assert_eq!(vop(vp::VEC_SFL, a, c, Z), b([0.0; 4]));
    assert_eq!(vop(vp::VEC_STR, a, c, Z), b([1.0; 4]));
}

#[test]
fn vp_frc_flr_ssg() {
    let a = [-1.25, 2.5, 3.0, -0.0];
    assert_eq!(vop(vp::VEC_FRC, a, Z, Z), b([0.75, 0.5, 0.0, 0.0]));
    assert_eq!(vop(vp::VEC_FLR, a, Z, Z), b([-2.0, 2.0, 3.0, -0.0]));
    assert_eq!(
        vop(vp::VEC_SSG, [-3.0, 0.0, 7.0, -0.0], Z, Z),
        b([-1.0, 0.0, 1.0, 0.0])
    );
}

/// ARL floors into the address register; c[A0.x + 1] then reads the
/// constant it names. ARR rounds to nearest (inferred: ties to even).
#[test]
fn vp_arl_relative_constants() {
    let mut rel = vc(1);
    rel.rel = true;
    let mut arl = vec(vp::VEC_ARL, None, Some(0), [vi(0), none(), none()]);
    arl.vec.mask = 1;
    let k = [(1, [10.0; 4]), (3, [30.0; 4]), (4, [40.0; 4])];
    let r = vrun(
        vec![arl, vec(vp::VEC_MOV, Some(1), None, [rel, none(), none()])],
        &[(0, [2.75, 0.0, 0.0, 0.0])],
        &k,
    );
    assert_eq!(r[1], b([30.0; 4]));
    let mut arr = vec(vp::VEC_ARR, None, Some(0), [vi(0), none(), none()]);
    arr.vec.mask = 1;
    let r = vrun(
        vec![arr, vec(vp::VEC_MOV, Some(1), None, [rel, none(), none()])],
        &[(0, [2.75, 0.0, 0.0, 0.0])],
        &k,
    );
    assert_eq!(r[1], b([40.0; 4]));
}

/// RCP of +-0 is +-infinity (IEEE division).
#[test]
fn vp_rcp_rcc() {
    assert_eq!(sop(vp::SCA_RCP, 4.0), b([0.25; 4]));
    assert_eq!(sop(vp::SCA_RCP, 0.0), b([INF; 4]));
    assert_eq!(sop(vp::SCA_RCP, -0.0), b([-INF; 4]));
    assert_eq!(sop(vp::SCA_RCC, 0.0), [0x5f80_0000; 4]);
    assert_eq!(sop(vp::SCA_RCC, -1e30), [0x9f80_0000; 4]);
    assert_eq!(sop(vp::SCA_RCC, 2.0), b([0.5; 4]));
}

/// RSQ, LG2 and LOG work on |x| (NV_vertex_program: RSQ and LOG take the
/// absolute value; LG2 inferred to match).
#[test]
fn vp_rsq_lg2_ex2_exp_log() {
    assert_eq!(sop(vp::SCA_RSQ, 4.0), b([0.5; 4]));
    assert_eq!(sop(vp::SCA_RSQ, -4.0), b([0.5; 4]));
    assert_eq!(sop(vp::SCA_RSQ, 0.0), b([INF; 4]));
    assert_eq!(sop(vp::SCA_LG2, 8.0), b([3.0; 4]));
    assert_eq!(sop(vp::SCA_LG2, -8.0), b([3.0; 4]));
    assert_eq!(sop(vp::SCA_LG2, 0.0), b([-INF; 4]));
    assert_eq!(sop(vp::SCA_EX2, 3.0), b([8.0; 4]));
    assert_eq!(sop(vp::SCA_EX2, -INF), b([0.0; 4]));
    assert_eq!(sop(vp::SCA_EXP, 3.0), b([8.0, 0.0, 8.0, 1.0]));
    assert_eq!(sop(vp::SCA_LOG, -12.0), {
        let l = 12f32.log2();
        b([3.0, 1.5, l, 1.0])
    });
}

/// LIT: (1, max(x, 0), x > 0 ? max(y, 0)^w : 0, 1), w clamped to
/// +-127.9961 (NV_vertex_program).
#[test]
fn vp_lit_sin_cos() {
    let lit = |v: [f32; 4]| vrun(vec![sca(vp::SCA_LIT, Some(1), None, vi(0))], &[(0, v)], &[])[1];
    assert_eq!(lit([0.5, 0.5, 0.0, 2.0]), b([1.0, 0.5, 0.25, 1.0]));
    assert_eq!(lit([-0.5, 0.5, 0.0, 2.0]), b([1.0, 0.0, 0.0, 1.0]));
    assert_eq!(lit([0.5, 0.0, 0.0, 0.0]), b([1.0, 0.5, 1.0, 1.0]));
    assert_eq!(sop(vp::SCA_SIN, 0.0), b([0.0; 4]));
    assert_eq!(sop(vp::SCA_COS, 0.0), b([1.0; 4]));
    assert_eq!(sop(vp::SCA_MOV, -2.5), b([-2.5; 4]));
}

/// Saturation clamps to [0, 1] and sends NaN to 0 (inferred).
#[test]
fn vp_saturate() {
    let mut i = vec(vp::VEC_MOV, Some(1), None, [vi(0), none(), none()]);
    i.sat = true;
    let r = vrun(vec![i], &[(0, [-1.0, 0.5, 2.0, f32::NAN])], &[]);
    assert_eq!(r[1], b([0.0, 0.5, 1.0, 0.0]));
}

/// The two units of one instruction run together: the vector unit
/// writes R1 and the scalar unit o[2] from the same inputs.
#[test]
fn vp_dual_issue() {
    let mut i = vec(vp::VEC_ADD, None, Some(1), [vi(0), none(), vi(0)]);
    i.sca_op = vp::SCA_RCP;
    i.sca = vp::Dst {
        temp: None,
        out: Some(2),
        mask: 15,
    };
    let r = vrun(
        vec![i, vec(vp::VEC_MOV, Some(1), None, [vt(1), none(), none()])],
        &[(0, [2.0, 3.0, 4.0, 5.0])],
        &[],
    );
    assert_eq!(r[1], b([4.0, 6.0, 8.0, 10.0]));
    assert_eq!(r[2], b([0.5; 4]));
}

/// The condition register takes the written values; a later write with a
/// condition test changes only the components where it holds.
#[test]
fn vp_condition_codes() {
    let mut set = vec(vp::VEC_MOV, None, None, [vi(0), none(), none()]);
    set.cc_update = true;
    let mut w = vec(vp::VEC_MOV, Some(1), None, [vi(1), none(), none()]);
    w.cc_test = true;
    w.cond = 1;
    let r = vrun(
        vec![
            vec(vp::VEC_MOV, Some(1), None, [vi(2), none(), none()]),
            set,
            w,
        ],
        &[(0, [-1.0, 0.0, 2.0, -3.0]), (1, [9.0; 4]), (2, [5.0; 4])],
        &[],
    );
    assert_eq!(r[1], b([9.0, 5.0, 5.0, 9.0]));
}

/// BRI jumps (TR: always; a test on the condition register when it
/// holds for any component); CAL pushes the next instruction and RET
/// returns to it.
#[test]
fn vp_branches() {
    let mut bri = vbase();
    bri.sca_op = vp::SCA_BRI;
    bri.target = 2;
    let r = vrun(
        vec![
            bri,
            vec(vp::VEC_MOV, Some(1), None, [vi(0), none(), none()]),
            vec(vp::VEC_MOV, Some(2), None, [vi(1), none(), none()]),
        ],
        &[(0, [1.0; 4]), (1, [2.0; 4])],
        &[],
    );
    assert_eq!(r[1], b(Z));
    assert_eq!(r[2], b([2.0; 4]));
    let mut cal = vbase();
    cal.sca_op = vp::SCA_CAL;
    cal.target = 3;
    let mut ret = vbase();
    ret.sca_op = vp::SCA_RET;
    let mut end = vec(vp::VEC_MOV, Some(2), None, [vi(1), none(), none()]);
    end.last = true;
    let mut sub = vec(vp::VEC_MOV, Some(1), None, [vi(0), none(), none()]);
    sub.sca_op = vp::SCA_RET;
    let r = vrun(
        vec![cal, end, ret, sub],
        &[(0, [1.0; 4]), (1, [2.0; 4])],
        &[],
    );
    assert_eq!(r[1], b([1.0; 4]));
    assert_eq!(r[2], b([2.0; 4]));
    let mut gated = vbase();
    gated.sca_op = vp::SCA_BRI;
    gated.target = 2;
    gated.cond = 4;
    let mut set = vec(vp::VEC_MOV, None, None, [vi(0), none(), none()]);
    set.cc_update = true;
    let r = vrun(
        vec![
            set,
            gated,
            vec(vp::VEC_MOV, Some(1), None, [vi(1), none(), none()]),
        ],
        &[(0, [-1.0; 4]), (1, [2.0; 4])],
        &[],
    );
    assert_eq!(r[1], b([2.0; 4]));
}

fn fs(file: u8, index: u8) -> fp::Src {
    fp::Src {
        file,
        index,
        swz: [0, 1, 2, 3],
        ..fp::Src::default()
    }
}

fn ft(n: u8) -> fp::Src {
    fs(fp::FILE_TEMP, n)
}

fn fh(n: u8) -> fp::Src {
    let mut s = ft(n);
    s.half = true;
    s
}

fn fk() -> fp::Src {
    fs(fp::FILE_CONST, 0)
}

fn fins(op: u8, dst: u8, srcs: [fp::Src; 3]) -> fp::Inst {
    fp::Inst {
        op,
        dst: Some(dst),
        mask: 15,
        cond: 7,
        cc_swz: [0, 1, 2, 3],
        src: srcs,
        ..fp::Inst::default()
    }
}

/// Loads `v` into register `r` from an inline constant.
fn fload(r: u8, v: [f32; 4]) -> fp::Inst {
    let mut i = fins(fp::MOV, r, [fk(), ft(0), ft(0)]);
    i.constant = Some(b(v));
    i
}

fn frun(insts: Vec<fp::Inst>) -> Vec<[u32; 4]> {
    let p = fp::decode(&fp::assemble(&insts)).expect("decode");
    assert_eq!(p.insts.len(), insts.len());
    let spv = translate_fp(&p, &Options::kat()).expect("translate");
    run(&spv, &[], &[])
}

/// R0 after `op` on R1, R2, R3 loaded with a, b, c.
fn fop(op: u8, a: [f32; 4], bb: [f32; 4], c: [f32; 4]) -> [u32; 4] {
    frun(vec![
        fload(1, a),
        fload(2, bb),
        fload(3, c),
        fins(op, 0, [ft(1), ft(2), ft(3)]),
    ])[KAT_OUT as usize]
}

#[test]
fn fp_arith() {
    let a = [1.0, 2.0, 3.0, 4.0];
    let c = [5.0, 6.0, 7.0, 8.0];
    assert_eq!(fop(fp::MOV, a, c, Z), b(a));
    assert_eq!(fop(fp::ADD, a, c, Z), b([6.0, 8.0, 10.0, 12.0]));
    assert_eq!(fop(fp::MUL, a, c, Z), b([5.0, 12.0, 21.0, 32.0]));
    assert_eq!(fop(fp::MAD, a, c, [1.0; 4]), b([6.0, 13.0, 22.0, 33.0]));
    assert_eq!(fop(fp::DP3, a, c, Z), b([38.0; 4]));
    assert_eq!(fop(fp::DP4, a, c, Z), b([70.0; 4]));
    assert_eq!(fop(fp::DP2, a, c, Z), b([17.0; 4]));
    assert_eq!(fop(fp::DP2A, a, c, [0.0, 0.0, 3.0, 0.0]), b([20.0; 4]));
    assert_eq!(fop(fp::DST, a, c, Z), b([1.0, 12.0, 3.0, 8.0]));
    assert_eq!(fop(fp::LRP, [0.25; 4], [4.0; 4], [0.0; 4]), b([1.0; 4]));
    assert_eq!(fop(fp::DIV, a, [2.0; 4], Z), b([0.5, 1.0, 1.5, 2.0]));
    assert_eq!(fop(fp::DIVSQ, a, [4.0; 4], Z), b([0.5, 1.0, 1.5, 2.0]));
    assert_eq!(
        fop(fp::NRM, [3.0, 0.0, 4.0, 9.0], Z, Z),
        b([0.6, 0.0, 0.8, 1.0])
    );
}

/// In a fragment program 0 * infinity is NaN (IEEE; inferred).
#[test]
fn fp_mul_ieee() {
    let r = fop(fp::MUL, [0.0, 0.0, 1.0, 1.0], [INF, 2.0, 1.0, 1.0], Z);
    assert!(f32::from_bits(r[0]).is_nan());
    assert_eq!(r[1], 0);
}

#[test]
fn fp_compare_min_max() {
    let a = [1.0, 2.0, 3.0, f32::NAN];
    let c = [2.0; 4];
    assert_eq!(fop(fp::SLT, a, c, Z), b([1.0, 0.0, 0.0, 0.0]));
    assert_eq!(fop(fp::SGE, a, c, Z), b([0.0, 1.0, 1.0, 0.0]));
    assert_eq!(fop(fp::SLE, a, c, Z), b([1.0, 1.0, 0.0, 0.0]));
    assert_eq!(fop(fp::SGT, a, c, Z), b([0.0, 0.0, 1.0, 0.0]));
    assert_eq!(fop(fp::SNE, a, c, Z), b([1.0, 0.0, 1.0, 1.0]));
    assert_eq!(fop(fp::SEQ, a, c, Z), b([0.0, 1.0, 0.0, 0.0]));
    assert_eq!(fop(fp::SFL, a, c, Z), b(Z));
    assert_eq!(fop(fp::STR, a, c, Z), b([1.0; 4]));
    assert_eq!(fop(fp::MIN, a, c, Z), b([1.0, 2.0, 2.0, 2.0]));
    assert_eq!(fop(fp::MAX, a, c, Z), b([2.0, 2.0, 3.0, 2.0]));
    assert_eq!(
        fop(fp::FRC, [-1.25, 2.5, 0.0, 7.0], Z, Z),
        b([0.75, 0.5, 0.0, 0.0])
    );
    assert_eq!(
        fop(fp::FLR, [-1.25, 2.5, 0.0, 7.0], Z, Z),
        b([-2.0, 2.0, 0.0, 7.0])
    );
}

#[test]
fn fp_scalar_ops() {
    let one = |op: u8, x: f32| fop(op, [x, 9.0, 9.0, 9.0], [2.0; 4], Z);
    assert_eq!(one(fp::RCP, 0.0), b([INF; 4]));
    assert_eq!(one(fp::RCP, -4.0), b([-0.25; 4]));
    assert_eq!(one(fp::RSQ, -16.0), b([0.25; 4]));
    assert_eq!(one(fp::RSQ, 0.0), b([INF; 4]));
    assert_eq!(one(fp::EX2, -2.0), b([0.25; 4]));
    assert_eq!(one(fp::LG2, -0.25), b([-2.0; 4]));
    assert_eq!(one(fp::POW, 3.0), b([9.0; 4]));
    assert_eq!(one(fp::SIN, 0.0), b([0.0; 4]));
    assert_eq!(one(fp::COS, 0.0), b([1.0; 4]));
    assert_eq!(
        fop(fp::LIT, [0.5, 0.5, 0.0, 3.0], Z, Z),
        b([1.0, 0.5, 0.125, 1.0])
    );
}

/// Scale (x2 .. /8) applies before saturation; saturation sends NaN to 0.
#[test]
fn fp_scale_saturate() {
    let mut i = fins(fp::MOV, 0, [ft(1), ft(0), ft(0)]);
    i.scale = 1;
    let r = frun(vec![fload(1, [0.25, 1.0, -1.0, 3.0]), i]);
    assert_eq!(r[KAT_OUT as usize], b([0.5, 2.0, -2.0, 6.0]));
    i.scale = 5;
    i.sat = true;
    let r = frun(vec![fload(1, [0.25, 4.0, -1.0, f32::NAN]), i]);
    assert_eq!(r[KAT_OUT as usize], b([0.125, 1.0, 0.0, 0.0]));
}

/// H precision: results round to fp16, nearest even, overflow to
/// infinity (inferred); X precision clamps to [-2, 2) in steps of 2^-10
/// (inferred).
#[test]
fn fp_precision() {
    let mut i = fins(fp::MOV, 0, [ft(1), ft(0), ft(0)]);
    i.prec = 1;
    let r = frun(vec![
        fload(1, [1.0 + 1.0 / 4096.0, 65520.0, 2049.0, 3.0e-8]),
        i,
    ]);
    assert_eq!(r[KAT_OUT as usize], b([1.0, INF, 2048.0, 5.960_464_5e-8]));
    i.prec = 2;
    let r = frun(vec![fload(1, [3.0, -5.0, 0.3, 1.0 / 4096.0]), i]);
    assert_eq!(
        r[KAT_OUT as usize],
        b([2.0 - 1.0 / 1024.0, -2.0, 307.0 / 1024.0, 0.0])
    );
}

/// H(2n) is R(n).xy and H(2n+1) R(n).zw, two fp16 values per component,
/// the even component in the low half (inferred order): writing H4 and H5
/// fills R2's bits, and reading H5 gives the values back.
#[test]
fn fp_h_aliases_r() {
    let mut h4 = fins(fp::MOV, 4, [ft(1), ft(0), ft(0)]);
    h4.dst_half = true;
    let mut h5 = h4;
    h5.dst = Some(5);
    let r = frun(vec![
        fload(1, [1.0, 2.0, -2.0, 0.5]),
        h4,
        h5,
        fins(fp::MOV, 0, [fh(5), ft(0), ft(0)]),
    ]);
    assert_eq!(r[KAT_OUT as usize], b([1.0, 2.0, -2.0, 0.5]));
    assert_eq!(
        r[KAT_OUT as usize + 1],
        [0x4000_3c00, 0x3800_c000, 0x4000_3c00, 0x3800_c000]
    );
}

/// KIL discards where the condition holds for any component.
#[test]
fn fp_kil() {
    let mut set = fload(1, [1.0, -1.0, 1.0, 1.0]);
    set.cc_update = true;
    let mut k = fins(fp::KIL, 0, [ft(0); 3]);
    k.dst = None;
    k.cond = 1;
    let r = frun(vec![set, k]);
    assert_eq!(r[KAT_KILLED as usize][0], 1f32.to_bits());
    let mut set = fload(1, [1.0, 1.0, 1.0, 1.0]);
    set.cc_update = true;
    let r = frun(vec![set, k]);
    assert_eq!(r[KAT_KILLED as usize][0], 0);
}

/// A write with a condition test changes only where it holds.
#[test]
fn fp_conditional_write() {
    let mut set = fload(1, [-1.0, 0.0, 2.0, -3.0]);
    set.cc_update = true;
    let mut w = fload(0, [9.0; 4]);
    w.cond = 1;
    let r = frun(vec![fload(0, [5.0; 4]), set, w]);
    assert_eq!(r[KAT_OUT as usize], b([9.0, 5.0, 5.0, 9.0]));
}

/// Inputs are read through the instruction's input field.
#[test]
fn fp_input() {
    let mut i = fins(fp::MUL, 0, [fs(fp::FILE_INPUT, 0), fk(), ft(0)]);
    i.input = fp::IN_TEX0;
    i.constant = Some(b([2.0; 4]));
    let p = fp::decode(&fp::assemble(&[i])).unwrap();
    let spv = translate_fp(&p, &Options::kat()).unwrap();
    let r = run(&spv, &[(4, [1.0, 2.0, 3.0, 4.0])], &[]);
    assert_eq!(r[KAT_OUT as usize], b([2.0, 4.0, 6.0, 8.0]));
}

enum Item {
    I(fp::Inst),
    F { op: u8, cond: u8, w2: u32, w3: u32 },
}

/// Assembles instructions and flow control instructions (targets as word
/// offsets); the last instruction gets the end bit.
fn fasm(items: &[Item]) -> Vec<u8> {
    let mut words = Vec::new();
    for (n, it) in items.iter().enumerate() {
        match it {
            Item::I(i) => {
                let mut i = *i;
                i.end = n + 1 == items.len();
                words.extend(fp::encode_inst(&i));
                if (0..fp::nsrc(i.op)).any(|k| i.src[k].file == fp::FILE_CONST) {
                    words.extend(i.constant.unwrap_or_default());
                }
            }
            Item::F { op, cond, w2, w3 } => words.extend([
                (u32::from(*op) << 24) | (0xf << 9),
                (u32::from(*cond) << 18) | (0xe4 << 21),
                (1 << 31) | w2,
                *w3,
            ]),
        }
    }
    words
        .into_iter()
        .flat_map(|w| w.rotate_left(16).to_be_bytes())
        .collect()
}

fn frun_bytes(bytes: &[u8]) -> [u32; 4] {
    let p = fp::decode(bytes).expect("decode");
    let spv = translate_fp(&p, &Options::kat()).expect("translate");
    run(&spv, &[], &[])[KAT_OUT as usize]
}

fn fadd_k(dst: Option<u8>, src: u8, k: f32) -> fp::Inst {
    let mut i = fins(fp::ADD, 0, [ft(src), fk(), ft(0)]);
    i.dst = dst;
    i.constant = Some(b([k; 4]));
    i
}

/// IFE runs the then part when the condition holds for any component
/// (inferred), else the else part, then continues at the end target.
#[test]
fn fp_if_else() {
    let prog = |x: f32| {
        let mut set = fload(1, [x; 4]);
        set.cc_update = true;
        fasm(&[
            Item::I(set),
            Item::F {
                op: fp::IFE,
                cond: 4,
                w2: 20,
                w3: 28,
            },
            Item::I(fload(0, [1.0; 4])),
            Item::I(fload(0, [2.0; 4])),
            Item::I(fadd_k(Some(0), 0, 10.0)),
        ])
    };
    let p = fp::decode(&prog(1.0)).unwrap();
    assert_eq!((p.insts[1].else_target, p.insts[1].end_target), (3, 4));
    assert!(fp::disasm(&p).contains("IF (GT) else L3 end L4"));
    assert_eq!(frun_bytes(&prog(1.0)), b([11.0; 4]));
    assert_eq!(frun_bytes(&prog(-1.0)), b([12.0; 4]));
}

/// REP runs its body `count` times.
#[test]
fn fp_rep() {
    let bytes = fasm(&[
        Item::I(fload(0, [0.0; 4])),
        Item::F {
            op: fp::REP,
            cond: 7,
            w2: 3 << 2,
            w3: 20,
        },
        Item::I(fadd_k(Some(0), 0, 1.0)),
        Item::I(fins(fp::MOV, 0, [ft(0), ft(0), ft(0)])),
    ]);
    assert_eq!(frun_bytes(&bytes), b([3.0; 4]));
}

/// BRK leaves the innermost LOOP when its condition holds.
#[test]
fn fp_loop_brk() {
    let bytes = fasm(&[
        Item::I(fload(0, [0.0; 4])),
        Item::F {
            op: fp::LOOP,
            cond: 7,
            w2: (10 << 2) | (1 << 19),
            w3: 32,
        },
        Item::I(fadd_k(Some(0), 0, 1.0)),
        Item::I({
            let mut i = fadd_k(None, 0, -4.0);
            i.cc_update = true;
            i
        }),
        Item::F {
            op: fp::BRK,
            cond: 2,
            w2: 0,
            w3: 0,
        },
        Item::I(fins(fp::MOV, 0, [ft(0), ft(0), ft(0)])),
    ]);
    let p = fp::decode(&bytes).unwrap();
    assert_eq!(p.insts[1].loop_count, 10);
    assert_eq!(p.insts[1].end_target, 5);
    assert_eq!(frun_bytes(&bytes), b([4.0; 4]));
}

/// CAL and RET are not translated yet: translation stops with the named
/// error, never dropping the code.
#[test]
fn fp_call_is_a_named_stop() {
    let bytes = fasm(&[
        Item::F {
            op: fp::CAL,
            cond: 7,
            w2: 4,
            w3: 0,
        },
        Item::I(fins(fp::MOV, 0, [ft(1), ft(0), ft(0)])),
    ]);
    let p = fp::decode(&bytes).unwrap();
    assert_eq!(p.insts[0].else_target, 1);
    assert_eq!(
        translate_fp(&p, &Options::kat()),
        Err(Error::Unsupported {
            unit: "fp",
            pc: 0,
            op: "CAL"
        })
    );
    let mut idx = fins(fp::MOV, 0, [fs(fp::FILE_INPUT, 0), ft(0), ft(0)]);
    idx.input = fp::IN_TEX0;
    let mut words = fp::encode_inst(&idx);
    words[0] |= 1;
    words[3] |= 1 << 30;
    let bytes: Vec<u8> = words
        .into_iter()
        .flat_map(|w| w.rotate_left(16).to_be_bytes())
        .collect();
    let p = fp::decode(&bytes).unwrap();
    assert!(matches!(
        translate_fp(&p, &Options::kat()),
        Err(Error::Unsupported {
            op: "indexed input",
            ..
        })
    ));
}

/// Graphics form: the vertex and fragment translations of hand-assembled
/// programs validate.
#[test]
fn graphics_forms_validate() {
    let mut i = vec(vp::VEC_MOV, Some(0), None, [vi(0), none(), none()]);
    i.last = true;
    let p = vp::decode(&vp::assemble(&[
        i,
        vec(vp::VEC_DP4, Some(7), None, [vi(3), vc(4), none()]),
    ]))
    .unwrap();
    let spv = translate_vp(&p, &Options::default()).unwrap();
    common::spirv_val(&spv);
    let mut t = fins(fp::TEX, 0, [fs(fp::FILE_INPUT, 0), ft(0), ft(0)]);
    t.input = fp::IN_TEX0;
    t.tex_unit = 3;
    let mut k = fins(fp::KIL, 0, [ft(0); 3]);
    k.dst = None;
    k.cond = 1;
    let mut txp = t;
    txp.op = fp::TXP;
    txp.dst = Some(1);
    let p = fp::decode(&fp::assemble(&[t, txp, k, fload(2, [1.0; 4])])).unwrap();
    let o = Options {
        fp_colors: 2,
        fp_depth: true,
        ..Options::default()
    };
    let spv = translate_fp(&p, &o).unwrap();
    common::spirv_val(&spv);
}
