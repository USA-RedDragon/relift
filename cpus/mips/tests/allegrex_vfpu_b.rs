//! Known answers of the Allegrex VFPU, part B (`gen/vfpu-b.sail`): the
//! transcendental unit, the conversions and packing, the sorts and
//! butterflies, the matrix operations and VROT. The values are worked out
//! here from the operations' definitions; where the console's unit is not
//! exact the inputs are ones whose result is exact, and the edge rules
//! (the 22-bit results, the NaN signs, VROT's two writes) are those a
//! console's recorded results show.

use relift_cpu_mips::allegrex::decode;
use relift_cpu_mips::allegrex::lift::{self, LiftError};
use relift_cpu_mips::allegrex::regs;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

const PC: u32 = 0x0880_0000;
const CU2: u128 = 0x4000_0000;
const ONE: u32 = 0x3f80_0000;
const NAN: u32 = 0x7f80_0001;

struct Rt;

impl Intrinsics for Rt {
    fn call(&mut self, _name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Ok(0)
    }
}

struct Psp {
    st: State,
    mem: FlatMemory,
}

impl Psp {
    fn new() -> Psp {
        let mut st = State::new(regs::regs().len());
        st.regs[regs::STATUS.index()] = CU2;
        Psp {
            st,
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x1000],
            },
        }
    }
    fn run(&mut self, word: u32) {
        let l = lift::lift(PC, word, 0).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut Rt).expect("runs");
    }
    fn v(&self, n: u8) -> u32 {
        self.st.regs[regs::vr(n).index()] as u32
    }
    fn setv(&mut self, n: u8, x: u32) {
        self.st.regs[regs::vr(n).index()] = u128::from(x);
    }
    fn setq(&mut self, n: u8, x: [u32; 4]) {
        for (i, v) in x.into_iter().enumerate() {
            self.setv(n + i as u8, v);
        }
    }
    fn q(&self, n: u8) -> [u32; 4] {
        [0, 1, 2, 3].map(|i| self.v(n + i))
    }
}

fn f(x: f32) -> u32 {
    x.to_bits()
}

fn size(n: u32) -> u32 {
    (((n - 1) >> 1) << 15) | (((n - 1) & 1) << 7)
}

/// A word of the unary group: sub-operation, vs, vd, lanes.
fn un(sub: u32, vs: u32, vd: u32, n: u32) -> u32 {
    0xd000_0000 | (sub << 16) | (vs << 8) | vd | size(n)
}

/// VF2IN (0) to VF2ID (3) and VI2F (4) with scale `imm`.
fn cvt(op: u32, imm: u32, vs: u32, vd: u32, n: u32) -> u32 {
    0xd200_0000 | (op << 21) | (imm << 16) | (vs << 8) | vd | size(n)
}

/// One lane of the unary group on S100, read back from S000.
fn one(sub: u32, x: u32) -> u32 {
    let mut e = Psp::new();
    e.setv(16, x);
    e.run(un(sub, 4, 0, 1));
    e.v(0)
}

const VRCP: u32 = 0x10;
const VRSQ: u32 = 0x11;
const VSIN: u32 = 0x12;
const VCOS: u32 = 0x13;
const VEXP2: u32 = 0x14;
const VLOG2: u32 = 0x15;
const VSQRT: u32 = 0x16;
const VASIN: u32 = 0x17;
const VNRCP: u32 = 0x18;
const VNSIN: u32 = 0x1a;
const VREXP2: u32 = 0x1c;

#[test]
fn every_part_b_word_decodes_and_lifts() {
    let words = [
        un(VSIN, 0, 0, 4),
        un(0x32, 0, 0, 4),
        un(0x33, 0, 0, 2),
        un(0x36, 0, 0, 1),
        un(0x3c, 0, 0, 4),
        un(0x40, 0, 0, 4),
        un(0x45, 0, 0, 2),
        un(0x59, 0, 0, 4),
        cvt(1, 3, 0, 0, 4),
        cvt(4, 0, 0, 0, 4),
        0xf004_a088,
        0xf184_8088,
        0xf280_8080,
        0xf383_8080,
        0xf3a0_8480,
    ];
    for w in words {
        let e = decode::decode(w).unwrap_or_else(|| panic!("{w:#010x} decodes"));
        assert!(lift::has_template(e), "{}", e.name());
    }
}

#[test]
fn vsbn_and_vwbn_stay_reserved() {
    for w in [0x6140_2000u32, 0xd305_2000] {
        assert_eq!(lift::lift(PC, w, 0).err(), Some(LiftError::Reserved(w)));
    }
}

fn rcx(e: &Psp) -> Vec<u32> {
    (0..8)
        .map(|i| e.st.regs[regs::vfpu_rcx(i).index()] as u32)
        .collect()
}

#[test]
fn vrnds_spreads_the_seed_over_the_state() {
    let mut e = Psp::new();
    e.setv(16, 0x1234_5678);
    e.run(0xd020_0400);
    assert_eq!(
        rcx(&e),
        [
            0x8_5678, 0x7_5678, 0x6_5678, 0x5_5678, 0x4_1234, 0x3_1234, 0x2_1234, 0x1_1234
        ]
    );
}

#[test]
fn vrndi_draws_the_consoles_sequence() {
    let mut e = Psp::new();
    e.setv(16, 0x1234_5678);
    e.run(0xd020_0400);
    e.run(0xd021_0000);
    assert_eq!(e.v(0), 0x632f_0a9e);
    assert_eq!(
        rcx(&e),
        [
            0x0_5619, 0x0_5aa5, 0x0_5678, 0x0_59e0, 0x0_92c5, 0x0_8798, 0x0_1234, 0x0_48d1
        ]
    );
    e.run(0xd021_0000);
    assert_eq!(e.v(0), 0x9cb0_65e1);
}

#[test]
fn vrnd_lanes_take_the_draws_last_lane_first_and_floats_their_mantissas() {
    let mut e = Psp::new();
    e.setv(16, 1);
    e.run(0xd020_0400);
    e.run(0xd021_8080);
    assert_eq!(e.q(0), [0x4068_a3e1, 0x6125_e0a7, 0x2061_8a01, 0x0005_2df3]);
    let mut e = Psp::new();
    e.setv(16, 1);
    e.run(0xd020_0400);
    e.run(0xd022_0000);
    assert_eq!(e.v(0), 0x3f85_2df3);
    e.run(0xd023_0000);
    assert_eq!(e.v(0), 0x4061_8a01);
}

#[test]
fn transcendentals_of_exact_values() {
    let cases = [
        (VRCP, f(2.0), f(0.5)),
        (VNRCP, f(4.0), f(-0.25)),
        (VRSQ, f(4.0), f(0.5)),
        (VSQRT, f(16.0), f(4.0)),
        (VSIN, f(1.0), ONE),
        (VSIN, f(-1.0), f(-1.0)),
        (VNSIN, f(1.0), f(-1.0)),
        (VCOS, f(0.0), ONE),
        (VCOS, f(2.0), f(-1.0)),
        (VEXP2, f(3.0), f(8.0)),
        (VEXP2, f(-2.0), 0x3e7f_fffc),
        (VLOG2, f(8.0), f(3.0)),
        (VLOG2, f(0.5), f(-1.0)),
        (VASIN, ONE, ONE),
        (VASIN, f(0.0), f(0.0)),
    ];
    for (sub, x, want) in cases {
        assert_eq!(one(sub, x), want, "{sub:#x} of {x:#010x}");
    }
}

#[test]
fn transcendentals_cut_their_results_to_22_bits() {
    assert_eq!(one(VRCP, f(3.0)), 0x3eaa_aaa8);
    assert_eq!(one(VSQRT, f(2.0)), 0x3fb5_04f0);
    assert_eq!(one(VSIN, f(0.5)), 0x3f35_04f0);
}

#[test]
fn the_function_unit_gives_the_consoles_last_bits() {
    let cases = [
        (VRCP, 0x44cf_ea35, 0x3a1d_9a5c),
        (VRCP, 0xc11f_ce39, 0xbdcd_0c98),
        (VNRCP, 0x44cf_ea35, 0xba1d_9a5c),
        (VNRCP, 0xc11f_ce39, 0x3dcd_0c98),
        (VRSQ, 0x3abd_2fe1, 0x41d2_9244),
        (VRSQ, 0x3d64_17b8, 0x4087_9ac0),
        (VRSQ, 0x3f80_0001, ONE),
        (VSQRT, 0x4049_0fdb, 0x3fe2_dfc0),
        (VSQRT, 0x44f1_1a1f, 0x422f_ac50),
        (VEXP2, 0x41cd_6968, 0x4c4c_928c),
        (VEXP2, 0xbc7b_f610, 0x3f7d_491c),
        (VEXP2, 0x8000_0000, ONE),
        (VREXP2, 0x42cc_da46, 0x0c3e_8140),
        (VREXP2, 0xbee3_c8d3, 0x3fae_3c2c),
        (VLOG2, 0x3b03_907d, 0xc10f_5dc0),
        (VLOG2, 0x3d64_17b8, 0xc085_5400),
        (VLOG2, 0x7f7f_ffff, 0x42ff_fffe),
        (VSIN, 0xbee3_c8d3, 0xbf24_b0f4),
        (VSIN, 0x3b03_907d, 0x3b4e_a880),
        (VSIN, 0x7149_f2ca, 0x3f54_2204),
        (VCOS, 0xc3b9_6fcb, 0xbe4a_52d0),
        (VCOS, 0x3d64_17b8, 0x3f7f_056c),
        (VCOS, 0x7149_f2ca, 0x3f0f_4d70),
        (VNSIN, 0xbee3_c8d3, 0x3f24_b0f4),
        (VNSIN, 0x3b03_907d, 0xbb4e_a880),
        (VASIN, 0x3b03_907d, 0x3aa7_8320),
        (VASIN, 0x3d64_17b8, 0x3d11_4880),
    ];
    for (sub, x, want) in cases {
        assert_eq!(one(sub, x), want, "{sub:#x} of {x:#010x}");
    }
}

#[test]
fn transcendentals_at_the_edges() {
    assert_eq!(one(VRCP, 0), 0x7f80_0000);
    assert_eq!(one(VRCP, 0x8000_0000), 0xff80_0000);
    assert_eq!(one(VRCP, 0x0000_0001), 0x7f80_0000);
    assert_eq!(one(VRSQ, f(-1.0)), 0xff80_0001);
    assert_eq!(one(VSQRT, f(-1.0)), NAN);
    assert_eq!(one(VSQRT, 0x8000_0000), 0);
    assert_eq!(one(VLOG2, 0), 0xff80_0000);
    assert_eq!(one(VLOG2, f(-2.0)), NAN);
    assert_eq!(one(VEXP2, 0xff80_0000), 0);
    assert_eq!(one(VREXP2, 0xff80_0000), 0x7f80_0000);
    assert_eq!(one(VSIN, 0x7f80_0000), NAN);
    assert_eq!(one(VSIN, 0xff80_0000), 0xff80_0001);
    assert_eq!(one(VNSIN, 0xff80_0000), NAN);
    assert_eq!(one(VCOS, 0xffc0_0000), NAN);
    assert_eq!(one(VASIN, f(-2.0)), 0xff80_0001);
    assert_eq!(one(VSIN, f(16_777_216.0)), 0);
    assert_eq!(one(VCOS, f(16_777_218.0)), f(-1.0));
}

#[test]
fn the_transcendental_unit_ignores_the_s_and_d_prefixes() {
    let mut e = Psp::new();
    e.setq(16, [f(2.0), f(4.0), f(8.0), f(16.0)]);
    e.run(0xdc00_00e4 | 0x000f_0000);
    e.run(0xde00_0f00);
    e.run(un(VRCP, 4, 0, 4));
    assert_eq!(e.q(0), [f(0.5), f(0.25), f(0.125), f(0.0625)]);
    assert_eq!(e.st.regs[regs::VFPU_PFXS.index()], 0);
}

#[test]
fn float_to_integer_rounds_four_ways_and_scales() {
    let mut e = Psp::new();
    e.setq(16, [f(1.5), f(-1.5), f(2.5), f(-2.5)]);
    let mut q = |op, imm| {
        e.run(cvt(op, imm, 4, 0, 4));
        e.q(0)
    };
    assert_eq!(q(0, 0), [2, -2i32 as u32, 2, -2i32 as u32]);
    assert_eq!(q(1, 0), [1, -1i32 as u32, 2, -2i32 as u32]);
    assert_eq!(q(2, 0), [2, -1i32 as u32, 3, -2i32 as u32]);
    assert_eq!(q(3, 0), [1, -2i32 as u32, 2, -3i32 as u32]);
    assert_eq!(q(1, 2), [6, -6i32 as u32, 10, -10i32 as u32]);
}

#[test]
fn float_to_integer_saturates_and_a_nan_is_the_maximum() {
    let mut e = Psp::new();
    e.setq(16, [0x7fc0_0000, 0xffc0_0000, 0x7f80_0000, 0xff80_0000]);
    e.run(cvt(1, 0, 4, 0, 4));
    assert_eq!(e.q(0), [0x7fff_ffff, 0x7fff_ffff, 0x7fff_ffff, 0x8000_0000]);
    e.setq(16, [f(3e9), f(-3e9), f(1e30), f(-1e30)]);
    e.run(cvt(0, 0, 4, 0, 4));
    assert_eq!(e.q(0), [0x7fff_ffff, 0x8000_0000, 0x7fff_ffff, 0x8000_0000]);
}

#[test]
fn integer_to_float_divides_by_the_scale() {
    let mut e = Psp::new();
    e.setq(16, [3, -4i32 as u32, 0x8000_0000, 16]);
    e.run(cvt(4, 0, 4, 0, 4));
    assert_eq!(e.q(0), [f(3.0), f(-4.0), f(-2_147_483_648.0), f(16.0)]);
    e.run(cvt(4, 4, 4, 0, 4));
    assert_eq!(e.q(0), [f(0.1875), f(-0.25), f(-134_217_728.0), ONE]);
}

#[test]
fn halves_pack_and_unpack() {
    let mut e = Psp::new();
    e.setq(16, [ONE, f(-2.0), f(0.5), f(65504.0)]);
    e.run(un(0x32, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0xc000_3c00, 0x7bff_3800]);
    e.setq(16, [f(1e-6), f(1e6), 0x7f80_0000, 0x7f80_0003]);
    e.run(un(0x32, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0x7c00_0000, 0x7c03_7c00]);
    e.setv(16, 0xbc00_3c00);
    e.setv(17, 0x7c00_0001);
    e.run(un(0x33, 4, 0, 2));
    assert_eq!(e.q(0), [ONE, f(-1.0), 0, 0x7f80_0000]);
}

#[test]
fn bytes_and_shorts_widen_to_the_top_of_a_word() {
    let mut e = Psp::new();
    e.setv(16, 0x80ff_0102);
    e.run(un(0x39, 4, 0, 4));
    assert_eq!(e.q(0), [0x0200_0000, 0x0100_0000, 0xff00_0000, 0x8000_0000]);
    e.run(un(0x38, 4, 0, 4));
    assert_eq!(e.q(0), [0x0101_0101, 0x0080_8080, 0x7fff_ffff, 0x4040_4040]);
    e.setq(16, [0x1234_8765, 0xabcd_0001, 0, 0]);
    e.run(un(0x3b, 4, 0, 2));
    assert_eq!(e.q(0), [0x8765_0000, 0x1234_0000, 0x0001_0000, 0xabcd_0000]);
    e.run(un(0x3a, 4, 0, 1));
    assert_eq!([e.v(0), e.v(1)], [0x43b2_8000, 0x091a_0000]);
}

#[test]
fn integers_narrow_to_bytes_and_shorts() {
    let mut e = Psp::new();
    e.setq(16, [0x7f00_0000, 0x8100_0000, 0x0100_0000, 0x4000_0000]);
    e.run(un(0x3d, 4, 0, 4));
    assert_eq!(e.v(0), 0x4001_817f);
    e.run(un(0x3c, 4, 0, 4));
    assert_eq!(e.v(0), 0x8002_00fe);
    e.setq(16, [0x1234_5678, 0xfedc_ba98, 0x7fff_0000, 0x8000_ffff]);
    e.run(un(0x3f, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0xfedc_1234, 0x8000_7fff]);
    e.run(un(0x3e, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0x0000_2468, 0x0000_fffe]);
}

#[test]
fn colors_pack_to_sixteen_bits() {
    let mut e = Psp::new();
    e.setq(16, [0xf0e0_d0c0, 0x8010_2030, 0, 0xffff_ffff]);
    e.run(un(0x59, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0x8123_fedc, 0xffff_0000]);
    e.run(un(0x5a, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0x8886_f358, 0xffff_0000]);
    e.run(un(0x5b, 4, 0, 4));
    assert_eq!([e.v(0), e.v(1)], [0x1106_e698, 0xffff_0000]);
}

#[test]
fn sorts_and_butterflies() {
    let mut e = Psp::new();
    e.setq(16, [f(4.0), f(1.0), f(3.0), f(2.0)]);
    let mut q = |sub| {
        e.run(un(sub, 4, 0, 4));
        e.q(0)
    };
    assert_eq!(q(0x40), [f(1.0), f(4.0), f(2.0), f(3.0)]);
    assert_eq!(q(0x41), [f(2.0), f(1.0), f(3.0), f(4.0)]);
    assert_eq!(q(0x48), [f(4.0), f(1.0), f(3.0), f(2.0)]);
    assert_eq!(q(0x49), [f(4.0), f(3.0), f(1.0), f(2.0)]);
    assert_eq!(q(0x42), [f(5.0), f(3.0), f(5.0), f(1.0)]);
    assert_eq!(q(0x43), [f(7.0), f(3.0), f(1.0), f(-1.0)]);
}

#[test]
fn one_minus_and_its_saturated_pair() {
    let mut e = Psp::new();
    e.setq(16, [f(0.25), f(2.0), f(-1.0), 0]);
    e.run(un(0x44, 4, 0, 4));
    assert_eq!(e.q(0), [f(0.75), f(-1.0), f(2.0), ONE]);
    e.run(un(0x45, 4, 0, 2));
    assert_eq!(e.q(0), [f(0.75), f(0.25), 0, ONE]);
}

#[test]
fn mantissa_and_exponent() {
    assert_eq!(one(0x36, f(-12.0)), f(-1.5));
    assert_eq!(one(0x36, 0), 0);
    assert_eq!(one(0x37, f(12.0)), f(3.0));
    assert_eq!(one(0x37, f(0.25)), f(-2.0));
    assert_eq!(one(0x37, 0), 0xff80_0000);
}

/// Matrix `m` with element (row r, column c) = `x(r, c)`.
fn set_m(e: &mut Psp, m: u8, x: impl Fn(u8, u8) -> f32) {
    for c in 0..4 {
        for r in 0..4 {
            e.setv(m * 16 + c * 4 + r, f(x(r, c)));
        }
    }
}

#[test]
fn vmmul_multiplies_the_named_matrices() {
    let mut e = Psp::new();
    let a = |r: u8, c: u8| f32::from(r * 4 + c + 1);
    let b = |r: u8, c: u8| f32::from(r + 2 * c) - 3.0;
    set_m(&mut e, 0, a);
    set_m(&mut e, 1, b);
    e.run(0xf004_a088);
    for i in 0..4u8 {
        for j in 0..4u8 {
            let want: f32 = (0..4u8).map(|k| a(j, k) * b(k, i)).sum();
            assert_eq!(e.v(32 + i * 4 + j), f(want), "row {j} column {i}");
        }
    }
}

#[test]
fn vtfm_and_vhtfm_transform_a_vector() {
    let mut e = Psp::new();
    let a = |r: u8, c: u8| f32::from(r * 4 + c + 1);
    set_m(&mut e, 0, a);
    e.setq(16, [ONE, f(2.0), f(3.0), f(4.0)]);
    e.run(0xf184_8088);
    let want = [0, 1, 2, 3].map(|r| f((0..4u8).map(|c| a(r, c) * f32::from(c + 1)).sum()));
    assert_eq!(e.q(32), want);
    e.run(0xf184_8008);
    let want =
        [0, 1, 2].map(|r| f((0..3u8).map(|c| a(r, c) * f32::from(c + 1)).sum::<f32>() + a(r, 3)));
    assert_eq!(&e.q(32)[..3], &want);
}

#[test]
fn whole_matrix_moves_and_constants() {
    let mut e = Psp::new();
    set_m(&mut e, 1, |r, c| f32::from(r + 10 * c));
    e.run(0xf380_8480);
    assert_eq!(e.q(4), e.q(20));
    let mut e2 = Psp::new();
    e2.setv(64, f(2.0));
    set_m(&mut e2, 1, |r, c| f32::from(r + 10 * c));
    e2.run(0xf200_8080 | (16 << 16) | (4 << 8) | 8);
    assert_eq!(e2.v(32 + 4 + 2), f(24.0));
    e.run(0xf383_8000);
    assert_eq!(&e.q(0)[..3], &[ONE, 0, 0]);
    assert_eq!(&e.q(8)[..3], &[0, 0, ONE]);
    e.run(0xf387_8080);
    assert_eq!(e.q(12), [ONE; 4]);
    e.run(0xf386_8080);
    assert_eq!(e.q(12), [0; 4]);
}

#[test]
fn quaternion_product() {
    let mut e = Psp::new();
    e.setq(16, [0, ONE, 0, 0]);
    e.setq(20, [0, 0, ONE, 0]);
    e.run(0xf285_8480);
    assert_eq!(e.q(0), [ONE, 0, 0, 0]);
    e.setq(16, [ONE, f(2.0), f(3.0), f(4.0)]);
    e.setq(20, [f(5.0), f(6.0), f(7.0), f(8.0)]);
    e.run(0xf285_8480);
    assert_eq!(e.q(0), [f(24.0), f(48.0), f(48.0), f(-6.0)]);
}

#[test]
fn vrot_places_cos_and_sin() {
    let mut e = Psp::new();
    e.setv(16, ONE);
    e.setq(0, [7, 7, 7, 7]);
    e.run(0xf3a0_8480 | (0b00100 << 16));
    assert_eq!(e.q(0), [0x8000_0000, ONE, 0, 0]);
    e.run(0xf3a0_8480 | (0b10000 << 16));
    assert_eq!(e.q(0), [0x8000_0000, f(-1.0), f(-1.0), f(-1.0)]);
    e.setv(16, f(2.0));
    e.run(0xf3a0_8480 | (0b01001 << 16));
    assert_eq!(e.q(0), [0, f(-1.0), 0x8000_0000, 0]);
}

#[test]
fn vrot_reads_the_angle_again_for_the_cosine() {
    let mut e = Psp::new();
    e.setq(0, [f(1.0), 0, 0, 0]);
    e.run(0xf3a0_8080 | (0b00100 << 16));
    assert_eq!(e.q(0), [ONE, ONE, 0, 0]);
}
