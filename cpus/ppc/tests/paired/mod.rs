//! Paired-single instruction checks for the 750 profiles.

use super::{Cpu, PC};
use relift_cpu_ppc::{Profile, regs};
use relift_ir::Flow;

fn x(op: u32, t: u32, a: u32, b: u32, xo: u32) -> u32 {
    (op << 26) | (t << 21) | (a << 16) | (b << 11) | (xo << 1)
}

fn a_form(t: u32, a: u32, b: u32, c: u32, xo: u32) -> u32 {
    (4 << 26) | (t << 21) | (a << 16) | (b << 11) | (c << 6) | (xo << 1)
}

fn cpu(input: u64, ni: u32, rn: u32) -> Cpu {
    let mut c = Cpu::new(Profile::Broadway);
    c.mem.bytes[0x8000..0x8008].copy_from_slice(&input.to_be_bytes());
    c.set_gpr(3, 0x8000);
    c.st.regs[regs::FPSCR.index()] = u128::from(ni << 2 | rn);
    for f in [1, 4] {
        c.set_fpr(f, 1.0f64.to_bits());
        c.st.regs[regs::ps1(f).index()] = u128::from(1.0f64.to_bits());
    }
    c
}

fn run(c: &mut Cpu, words: &[u32]) {
    let (_, flow) = c.run(words).expect("lifts");
    assert_eq!(flow, Flow::Jump, "falls through");
}

// Independent examples from the IBM 750CL User's Manual, Appendix B.
fn put_pair(cpu: &mut Cpu, reg: u8, words: [u64; 2]) {
    cpu.set_fpr(reg, words[0]);
    cpu.st.regs[regs::ps1(reg).index()] = u128::from(words[1]);
}

fn get_pair(cpu: &Cpu, reg: u8) -> [u64; 2] {
    [cpu.fpr(reg), cpu.st.regs[regs::ps1(reg).index()] as u64]
}

fn bits(pair: [f64; 2]) -> [u64; 2] {
    pair.map(f64::to_bits)
}

fn single_bits(pair: [u32; 2]) -> [u64; 2] {
    pair.map(|word| f64::from(f32::from_bits(word)).to_bits())
}

#[test]
fn paired_arithmetic_obeys_fpscr_rounding_in_both_lanes() {
    // Both exact results sit between single-precision numbers, with the
    // smaller magnitude odd. Opposite signs distinguish RN=2 from RN=3.
    let odd = f64::from(f32::from_bits(0x3f80_0001));
    let half_ulp = 1.0 / 16_777_216.0;
    for (rn, increase_magnitude) in [
        (0, [true, true]),   // nearest, ties to even
        (1, [false, false]), // toward zero
        (2, [true, false]),  // toward +infinity
        (3, [false, true]),  // toward -infinity
    ] {
        let mut c = cpu(0, 0, rn);
        put_pair(&mut c, 6, bits([odd, -odd]));
        put_pair(&mut c, 7, bits([half_ulp, -half_ulp]));
        put_pair(&mut c, 8, bits([1.5, 1.5]));
        run(
            &mut c,
            &[
                a_form(18, 6, 7, 0, 21), // ps_add
                a_form(19, 6, 0, 8, 25), // ps_mul
            ],
        );
        let [pos, neg] = increase_magnitude.map(u32::from);
        assert_eq!(
            get_pair(&c, 18),
            single_bits([0x3f80_0001 + pos, 0xbf80_0001 + neg]),
            "ps_add RN={rn}"
        );
        assert_eq!(
            get_pair(&c, 19),
            single_bits([0x3fc0_0001 + pos, 0xbfc0_0001 + neg]),
            "ps_mul RN={rn}"
        );
    }
}

#[test]
fn paired_halfway_underflow_checks_tininess_before_rounding_in_ni_mode() {
    // min_normal * (1 - 2^-24) lands halfway between the largest
    // subnormal and min_normal (even). Neither operand is subnormal.
    let min_normal = f64::from(f32::MIN_POSITIVE);
    let below_one = f64::from(f32::from_bits(0x3f7f_ffff));
    for (ni, expected) in [(0, [0x0080_0000, 0x8080_0000]), (1, [0, 0x8000_0000])] {
        let mut c = cpu(0, ni, 0);
        put_pair(&mut c, 6, bits([min_normal, -min_normal]));
        put_pair(&mut c, 7, bits([below_one, below_one]));
        run(&mut c, &[a_form(18, 6, 0, 7, 25)]); // ps_mul
        assert_eq!(get_pair(&c, 18), single_bits(expected), "NI={ni}");
    }
}

#[test]
fn paired_subnormal_operands_can_be_moved_but_tiny_products_flush_in_ni_mode() {
    // A move bypasses arithmetic. The multiply stays tiny, independent
    // of whether NI zeros the operand or only flushes the result.
    let subnormal = single_bits([0x0008_0000, 0x8008_0000]);
    for (ni, expected) in [(0, [0x0018_0000, 0x8018_0000]), (1, [0, 0x8000_0000])] {
        let mut c = cpu(0, ni, 0);
        put_pair(&mut c, 6, subnormal);
        put_pair(&mut c, 7, bits([3.0, 3.0]));
        run(
            &mut c,
            &[
                x(4, 17, 0, 6, 72),      // ps_mr
                a_form(18, 6, 0, 7, 25), // ps_mul
            ],
        );
        assert_eq!(get_pair(&c, 17), subnormal, "ps_mr NI={ni}");
        assert_eq!(get_pair(&c, 18), single_bits(expected), "ps_mul NI={ni}");
    }
}

#[test]
fn paired_merge_routes_four_independent_lanes() {
    let mut c = cpu(0, 0, 0);
    let a = bits([6.25, -4.5]);
    let b = bits([-9.75, 13.5]);
    put_pair(&mut c, 10, a);
    put_pair(&mut c, 14, b);

    run(
        &mut c,
        &[
            x(4, 20, 10, 14, 560), // ps_merge01
            x(4, 21, 10, 14, 592), // ps_merge10
            x(4, 22, 10, 14, 528), // ps_merge00
            x(4, 14, 10, 14, 624), // ps_merge11, overwriting B
        ],
    );
    assert_eq!(get_pair(&c, 20), [a[0], b[1]]);
    assert_eq!(get_pair(&c, 21), [a[1], b[0]]);
    assert_eq!(get_pair(&c, 22), [a[0], b[0]]);
    assert_eq!(get_pair(&c, 14), [a[1], b[1]]);
}

#[test]
fn paired_sign_operations_do_not_do_arithmetic() {
    let mut c = cpu(0, 0, 0);
    let signed_zero = (-0.0_f64).to_bits();
    let pos_inf = f64::INFINITY.to_bits();
    let neg_inf = f64::NEG_INFINITY.to_bits();
    put_pair(&mut c, 12, [signed_zero, pos_inf]);
    run(
        &mut c,
        &[
            x(4, 16, 0, 12, 136), // ps_nabs
            x(4, 17, 0, 12, 72),  // ps_mr
            x(4, 18, 0, 12, 40),  // ps_neg
            x(4, 19, 0, 12, 264), // ps_abs
        ],
    );
    assert_eq!(get_pair(&c, 16), [signed_zero, neg_inf]);
    assert_eq!(get_pair(&c, 17), [signed_zero, pos_inf]);
    assert_eq!(get_pair(&c, 18), [0, neg_inf]);
    assert_eq!(get_pair(&c, 19), [0, pos_inf]);
}

#[test]
fn paired_select_treats_both_zeros_as_nonnegative_and_nans_as_unordered() {
    let mut c = cpu(0, 0, 0);
    let qnan = 0x7ff8_013a_4000_0000;
    let snan = 0xfff0_0235_6000_0000;
    let when_negative = bits([12.5, -17.0]);
    let when_nonnegative = bits([-21.5, 27.0]);
    put_pair(&mut c, 9, bits([0.0, -0.0]));
    put_pair(&mut c, 10, [qnan, snan]);
    put_pair(&mut c, 11, bits([f64::NEG_INFINITY, f64::INFINITY]));
    put_pair(&mut c, 12, when_negative);
    put_pair(&mut c, 13, when_nonnegative);
    run(
        &mut c,
        &[
            a_form(15, 9, 12, 13, 23),
            a_form(16, 10, 12, 13, 23),
            a_form(17, 11, 12, 13, 23),
        ],
    );
    assert_eq!(get_pair(&c, 15), when_nonnegative);
    assert_eq!(get_pair(&c, 16), when_negative);
    assert_eq!(get_pair(&c, 17), [when_negative[0], when_nonnegative[1]]);
}

#[test]
fn paired_sums_route_lanes_and_round_midpoints_to_even() {
    let mut c = cpu(0, 0, 0);
    // 2^-23 is half a binary32 ULP at 2.0. Below, the low lane of A
    // and high lane of B are deliberately unrelated to the cross-lane sum.
    put_pair(&mut c, 6, bits([2.0, 41.0]));
    put_pair(&mut c, 7, bits([-31.0, 1.0 / 8_388_608.0]));
    put_pair(&mut c, 9, bits([-6.5, 11.25]));
    run(
        &mut c,
        &[
            a_form(18, 6, 7, 9, 11), // ps_sum1: (C0, A0 + B1)
            a_form(19, 6, 7, 9, 10), // ps_sum0: (A0 + B1, C1)
        ],
    );
    assert_eq!(get_pair(&c, 18), bits([-6.5, 2.0]));
    assert_eq!(get_pair(&c, 19), bits([2.0, 11.25]));

    // Move the addition to the odd-significand midpoint. The tie now
    // rounds up to the next even significand (two ULPs above 2.0).
    put_pair(
        &mut c,
        6,
        bits([f64::from(f32::from_bits(0x4000_0001)), 41.0]),
    );
    run(&mut c, &[a_form(19, 6, 7, 9, 10)]);
    assert_eq!(
        get_pair(&c, 19),
        bits([f64::from(f32::from_bits(0x4000_0002)), 11.25])
    );
}

#[test]
fn paired_estimates_satisfy_manual_error_bound_and_special_values() {
    let mut c = cpu(0, 0, 0);
    put_pair(&mut c, 6, bits([7.0, -13.5]));
    put_pair(&mut c, 7, bits([36.0, 100.0]));
    put_pair(&mut c, 8, bits([f64::NEG_INFINITY, 0.0]));
    put_pair(&mut c, 9, bits([-0.0, f64::INFINITY]));
    put_pair(&mut c, 10, [0x7ff0_042d_a000_0000, 0xfff8_032b_2000_0000]);
    run(
        &mut c,
        &[
            a_form(21, 0, 7, 0, 26), // ps_rsqrte
            a_form(22, 0, 6, 0, 24), // ps_res
            a_form(23, 0, 8, 0, 24),
            a_form(24, 0, 9, 0, 26),
            a_form(25, 0, 10, 0, 24),
        ],
    );

    for (reg, expected) in [(21, [1.0 / 6.0, 0.1]), (22, [1.0 / 7.0, -2.0 / 27.0])] {
        for (lane, (actual, exact)) in get_pair(&c, reg)
            .map(f64::from_bits)
            .into_iter()
            .zip(expected)
            .enumerate()
        {
            assert!(
                (actual - exact).abs() <= exact.abs() / 4096.0,
                "f{reg} lane {lane}: estimated {actual}, exact {exact}"
            );
        }
    }
    assert_eq!(get_pair(&c, 23), bits([-0.0, f64::INFINITY]));
    assert_eq!(get_pair(&c, 24), bits([f64::NEG_INFINITY, 0.0]));
    for v in get_pair(&c, 25) {
        assert!(f64::from_bits(v).is_nan());
        assert_ne!(v & (1 << 51), 0, "estimate must return a quiet NaN");
    }
}

#[test]
fn scalar_estimates_meet_their_own_error_bound() {
    let mut c = cpu(0, 0, 0);
    c.set_gpr(5, 0x3e0);
    c.mem.bytes[0x3e0..0x3e8].copy_from_slice(&19.0_f64.to_be_bytes());
    c.set_fpr(9, 196.0_f64.to_bits());
    run(
        &mut c,
        &[
            (50 << 26) | (8 << 21) | (5 << 16), // lfd f8,0(r5)
            x(59, 18, 0, 8, 24),                // fres f18,f8
            x(63, 19, 0, 9, 26),                // frsqrte f19,f9
        ],
    );
    assert_eq!(c.fpr(8), 19.0_f64.to_bits());
    for (reg, exact) in [(18, 1.0_f64 / 19.0), (19, 1.0_f64 / 14.0)] {
        let actual = f64::from_bits(c.fpr(reg));
        assert!(
            (actual - exact).abs() <= exact / 4096.0,
            "f{reg}: estimated {actual}, exact {exact}"
        );
    }
}

#[test]
fn estimate_instructions_match_750_black_box_bits() {
    // Frozen results from the 750 sections of the black-box SPEC/data in
    // 3de4e2941, not guaranteed by the documented relative error bound.
    let reciprocal = [19.09375, -13.5234375];
    let square_root = [14.281494140625, 27.23583984375];
    // The rsqrte inputs select opposite exponent-parity banks. Both raw
    // estimates have fraction bits that round up under round-to-nearest
    // but are dropped by the paired single-precision result conversion.
    for rn in 0..4 {
        let mut c = cpu(0, 0, rn);
        put_pair(&mut c, 6, bits(reciprocal));
        put_pair(&mut c, 7, bits(square_root));
        c.set_fpr(8, reciprocal[1].to_bits());
        c.set_fpr(9, square_root[1].to_bits());
        run(
            &mut c,
            &[
                a_form(18, 0, 6, 0, 24), // ps_res
                a_form(19, 0, 7, 0, 26), // ps_rsqrte
                x(59, 20, 0, 8, 24),     // fres
                x(63, 21, 0, 9, 26),     // frsqrte
            ],
        );
        assert_eq!(
            get_pair(&c, 18),
            single_bits([0x3d56_8680, 0xbd97_6cf0]),
            "ps_res RN={rn}"
        );
        assert_eq!(
            get_pair(&c, 19),
            single_bits([0x3e87_7d23, 0x3e44_3762]),
            "ps_rsqrte RN={rn}"
        );
        assert_eq!(c.fpr(20), 0xbfb2_ed9e_0000_0000, "fres RN={rn}");
        assert_eq!(c.fpr(21), 0x3fc8_86ec_5800_0000, "frsqrte RN={rn}");
    }
}

#[test]
fn quantized_indexed_pair_uses_independent_load_and_store_scales() {
    let mut c = cpu(0, 0, 0);
    c.set_gpr(5, 0x320);
    c.set_gpr(6, 4);
    c.set_gpr(7, 0x360);
    c.set_gpr(8, 2);
    // GQR3: load signed 16-bit at scale +3, store signed 8-bit at scale -1.
    c.set_gpr(9, (3 << 24) | (7 << 16) | (63 << 8) | 6);
    c.mem.bytes[0x324..0x328].copy_from_slice(&[0xff, 0xd9, 0x08, 0x10]);
    c.mem.bytes[0x362..0x366].fill(0x5a);

    // XW-form suffix consists of W, I, the six-bit XO and a reserved zero.
    let xw = |f: u32, ra: u32, rb: u32, w: u32, xo: u32| {
        (4 << 26) | (f << 21) | (ra << 16) | (rb << 11) | (w << 10) | (3 << 7) | (xo << 1)
    };
    // The non-update forms must leave their base registers intact.
    run(
        &mut c,
        &[mtspr(915, 9), xw(20, 5, 6, 0, 6), xw(20, 7, 8, 0, 7)],
    );
    assert_eq!(c.gpr(5), 0x320);
    assert_eq!(c.gpr(7), 0x360);
    assert_eq!(get_pair(&c, 20), bits([-4.875, 258.0]));
    assert_eq!(&c.mem.bytes[0x362..0x366], &[0xfe, 0x7f, 0x5a, 0x5a]);

    // Reset both bytes: W=1 must write PS0 but leave the second byte alone.
    c.mem.bytes[0x362..0x364].fill(0x5a);
    run(&mut c, &[xw(21, 5, 6, 1, 38), xw(21, 7, 8, 1, 39)]);
    assert_eq!(get_pair(&c, 21), bits([-4.875, 1.0]));
    assert_eq!(c.gpr(5), 0x324);
    assert_eq!(c.gpr(7), 0x362);
    assert_eq!(&c.mem.bytes[0x362..0x366], &[0xfe, 0x5a, 0x5a, 0x5a]);
}

#[test]
fn quantized_float_load_preserves_a_subnormal_despite_nonzero_scale() {
    let mut c = cpu(0, 0, 0);
    c.set_gpr(5, 0x390);
    c.set_gpr(9, (13 << 24) | (57 << 8)); // type zero in both halves
    c.mem.bytes[0x390..0x398].copy_from_slice(&[0x00, 0x20, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00]);
    let load = (4 << 26) | (12 << 21) | (5 << 16) | (3 << 7) | (6 << 1);
    run(&mut c, &[mtspr(915, 9), load]);
    assert_eq!(
        get_pair(&c, 12),
        bits([f64::from(f32::from_bits(0x0020_0000)), -0.0])
    );
}

fn mtspr(spr: u32, rs: u32) -> u32 {
    (31 << 26) | (rs << 21) | (((spr & 31) << 5 | spr >> 5) << 11) | (467 << 1)
}

fn psq(op: u32, t: u32, w: u32, i: u32, d: u32) -> u32 {
    (op << 26) | (t << 21) | (3 << 16) | (w << 15) | (i << 12) | d
}

/// Quantized loads convert exactly; stores round to single, scale,
/// truncate and saturate; a NaN to an integer type leaves the block.
#[test]
fn quantized_loads_and_stores() {
    let gqr = |ld_ty: u32, ld_sc: u32, st_ty: u32, st_sc: u32| {
        u64::from((ld_sc << 24) | (ld_ty << 16) | (st_sc << 8) | st_ty)
    };
    let load = |g: u64, bytes: &[u8], w: u32| {
        let mut c = cpu(0, 0, 0);
        c.mem.bytes[0x8000..0x8000 + bytes.len()].copy_from_slice(bytes);
        c.set_gpr(5, g);
        run(&mut c, &[mtspr(914, 5), psq(56, 7, w, 2, 0)]);
        (
            f64::from_bits(c.fpr(7)),
            f64::from_bits(c.st.regs[regs::ps1(7).index()] as u64),
        )
    };
    assert_eq!(
        load(gqr(4, 0, 0, 0), &[0x80, 0x7f], 0),
        (128.0, 127.0),
        "u8"
    );
    assert_eq!(
        load(gqr(6, 0, 0, 0), &[0x80, 0x7f], 0),
        (-128.0, 127.0),
        "s8"
    );
    assert_eq!(
        load(gqr(5, 4, 0, 0), &[0x00, 0x18, 0xff, 0xff], 0),
        (1.5, 4095.9375),
        "u16 scale 4"
    );
    assert_eq!(
        load(gqr(7, 60, 0, 0), &[0xff, 0xfe, 0, 1], 0),
        (-32.0, 16.0),
        "s16 scale -4"
    );
    assert_eq!(
        load(gqr(6, 0, 0, 0), &[0xff], 1),
        (-1.0, 1.0),
        "W = 1 gives ps1 = 1.0"
    );
    assert_eq!(
        load(gqr(0, 0, 0, 0), &[0x40, 0x40, 0, 0, 0xbf, 0x80, 0, 0], 0),
        (3.0, -1.0),
        "float"
    );

    let store = |g: u64, p0: f64, p1: f64, w: u32| {
        let mut c = cpu(0, 0, 0);
        c.set_gpr(5, g);
        c.set_fpr(7, p0.to_bits());
        c.st.regs[regs::ps1(7).index()] = u128::from(p1.to_bits());
        let flow = c.run(&[mtspr(914, 5), psq(60, 7, w, 2, 0)]).expect("lifts");
        (flow, c.mem.bytes[0x8000..0x8008].to_vec())
    };
    let ok = (PC + 8, Flow::Jump);
    assert_eq!(
        store(gqr(0, 0, 7, 2), 3.75, -2.9, 0),
        (ok, vec![0, 15, 0xff, 0xf5, 0, 0, 0, 0]),
        "s16 scale 2"
    );
    assert_eq!(
        store(gqr(0, 0, 7, 0), 1e10, -1e10, 0),
        (ok, vec![0x7f, 0xff, 0x80, 0, 0, 0, 0, 0]),
        "s16 saturates"
    );
    assert_eq!(
        store(gqr(0, 0, 4, 0), -1.9, 255.7, 0),
        (ok, vec![0, 255, 0, 0, 0, 0, 0, 0]),
        "u8"
    );
    assert_eq!(
        store(gqr(0, 0, 6, 0), -1.9, 300.0, 0),
        (ok, vec![0xff, 0x7f, 0, 0, 0, 0, 0, 0]),
        "s8"
    );
    assert_eq!(
        store(gqr(0, 0, 4, 0), f64::INFINITY, 0.5, 1),
        (ok, vec![255, 0, 0, 0, 0, 0, 0, 0]),
        "W = 1, +inf"
    );
    assert_eq!(
        store(gqr(0, 0, 5, 60), 40.0, 256.0, 0),
        (ok, vec![0, 2, 0, 16, 0, 0, 0, 0]),
        "u16 scale -4"
    );
    assert_eq!(
        store(gqr(0, 0, 0, 0), 1.0, -1e-40, 0),
        (ok, vec![0x3f, 0x80, 0, 0, 0x80, 0, 0, 0]),
        "float: a value under the single normal range stores as zero"
    );
    let (flow, _) = store(gqr(0, 0, 4, 0), f64::NAN, 1.0, 0);
    assert_eq!(
        flow,
        (PC + 4, Flow::Trap(relift_cpu_ppc::lift::FP_UNKNOWN)),
        "NaN to u8"
    );
}

/// The arithmetic of each half, single-precision results in both, and the
/// 750's rounding of a multiply's C operand (Xenon multiplies it whole).
#[test]
fn paired_arithmetic() {
    let pair = |c: &mut Cpu, f: u32, p0: f64, p1: f64| {
        c.set_fpr(f as u8, p0.to_bits());
        c.st.regs[regs::ps1(f as u8).index()] = u128::from(p1.to_bits());
    };
    let get = |c: &Cpu, f: u8| {
        (
            f64::from_bits(c.fpr(f)),
            f64::from_bits(c.st.regs[regs::ps1(f).index()] as u64),
        )
    };
    let mut c = cpu(0, 0, 0);
    pair(&mut c, 1, 1.0, 2.0);
    pair(&mut c, 2, 3.0, 4.0);
    pair(&mut c, 3, 0.5, 10.0);
    run(
        &mut c,
        &[
            a_form(5, 1, 2, 0, 21),
            a_form(6, 1, 2, 3, 14),
            a_form(7, 1, 2, 3, 10),
            a_form(8, 2, 0, 3, 13),
        ],
    );
    assert_eq!(get(&c, 5), (4.0, 6.0), "ps_add");
    assert_eq!(get(&c, 6), (3.5, 5.0), "ps_madds0");
    assert_eq!(get(&c, 7), (5.0, 10.0), "ps_sum0");
    assert_eq!(get(&c, 8), (30.0, 40.0), "ps_muls1");
    run(&mut c, &[a_form(9, 1, 2, 0, 18)]);
    assert_eq!(
        get(&c, 9),
        (f64::from(1.0f32 / 3.0f32), 0.5),
        "ps_div is single precision"
    );

    let c_word = 0x3ff0_0000_1040_0000;
    for (p, want) in [
        (Profile::Broadway, 1.0),
        (Profile::Xenon, 1.0 + 2f64.powi(-23)),
    ] {
        let mut c = Cpu::new(p);
        c.set_fpr(1, 1.0f64.to_bits());
        c.set_fpr(2, c_word);
        c.run(&[(59 << 26) | (3 << 21) | (1 << 16) | (2 << 6) | (25 << 1)])
            .expect("fmuls");
        assert_eq!(
            f64::from_bits(c.fpr(3)),
            want,
            "{p:?} fmuls rounds C to 25 bits on the 750 only"
        );
    }
    let mut c = cpu(0, 0, 0);
    pair(&mut c, 1, 1.0, 1.0);
    pair(&mut c, 2, f64::from_bits(c_word), f64::from_bits(c_word));
    run(&mut c, &[a_form(3, 1, 0, 2, 25)]);
    assert_eq!(get(&c, 3), (1.0, 1.0), "ps_mul rounds C");

    let mut c = cpu(0, 0, 0);
    pair(&mut c, 1, 1.0, 2.0);
    pair(&mut c, 2, 1.0, 1.0);
    run(&mut c, &[x(4, 3 << 2, 1, 2, 64)]);
    assert_eq!(c.cr_field(3), 0b0100, "ps_cmpu1: 2 > 1");
    run(&mut c, &[x(4, 3 << 2, 1, 2, 0)]);
    assert_eq!(c.cr_field(3), 0b0010, "ps_cmpu0: 1 = 1");

    let mut c = cpu(0, 0, 0);
    c.mem.bytes[0x8000..0x8004].copy_from_slice(&1.5f32.to_bits().to_be_bytes());
    run(&mut c, &[(48 << 26) | (5 << 21) | (3 << 16)]);
    assert_eq!(get(&c, 5), (1.5, 1.5), "lfs fills both halves on the 750");
}

/// Paired singles are the 750's: Xenon gives their opcodes to VMX, so the
/// word of `ps_add` is `vsel` there, and a VMX word is no instruction on
/// the 750.
#[test]
fn paired_singles_are_not_on_xenon() {
    use relift_cpu_ppc::{DecodeError, Encoding, decode};
    let w = a_form(5, 1, 2, 0, 21);
    assert_eq!(decode(w, Profile::Gekko), Ok(Encoding::PsAdd));
    assert_eq!(decode(w, Profile::Xenon), Ok(Encoding::Vsel));
    let vand = 0x1001_1404;
    assert!(matches!(
        decode(vand, Profile::Broadway),
        Err(DecodeError::NotOnProfile(_, Encoding::Vand))
    ));
}
