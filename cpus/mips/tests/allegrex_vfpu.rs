//! Known answers of the Allegrex VFPU, part A (`gen/vfpu.sail`): the
//! register file and its addressing, the prefixes, the loads and stores,
//! the moves, the condition code and its branches, and the plain
//! arithmetic. The values are worked out here from the layouts the overlay
//! documents; the edge rules (prefix consumption, lanes outside the size,
//! LVL.Q and LVR.Q, VMIN of the two zeros) are those a console's recorded
//! results show.

use relift_cpu_mips::allegrex::decode::{self, Encoding};
use relift_cpu_mips::allegrex::lift::{self, LiftError};
use relift_cpu_mips::allegrex::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, Outcome, State};

const PC: u32 = 0x0880_0000;
const NOP: u32 = 0;
const CU2: u128 = 0x4000_0000;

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
                bytes: vec![0; 0x1_0000],
            },
        }
    }
    fn run(&mut self, word: u32, slot: u32) -> Outcome {
        let l = lift::lift(PC, word, slot).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut Rt).expect("runs")
    }
    fn all(&mut self, words: &[u32]) {
        for w in words {
            self.run(*w, NOP);
        }
    }
    fn v(&self, n: u8) -> u32 {
        self.st.regs[regs::vr(n).index()] as u32
    }
    fn setv(&mut self, n: u8, x: u32) {
        self.st.regs[regs::vr(n).index()] = u128::from(x);
    }
    fn setvf(&mut self, n: u8, x: f32) {
        self.setv(n, x.to_bits());
    }
    fn vf(&self, n: u8) -> f32 {
        f32::from_bits(self.v(n))
    }
    fn col(&self, m: u8, c: u8) -> [u32; 4] {
        [0, 1, 2, 3].map(|r| self.v(m * 16 + c * 4 + r))
    }
    fn gpr(&self, n: u8) -> u32 {
        self.st.regs[regs::gpr(n).index()] as u32
    }
    fn set(&mut self, n: u8, v: u32) {
        self.st.regs[regs::gpr(n).index()] = u128::from(v);
    }
    fn word(&self, a: usize) -> u32 {
        u32::from_le_bytes(self.mem.bytes[a..a + 4].try_into().unwrap())
    }
    fn set_word(&mut self, a: usize, v: u32) {
        self.mem.bytes[a..a + 4].copy_from_slice(&v.to_le_bytes());
    }
    fn cc(&self) -> u32 {
        self.st.regs[regs::VFPU_CC.index()] as u32
    }
    /// M000 holds 1..16 by column, M100 101..116.
    fn matrices() -> Psp {
        let mut e = Psp::new();
        for i in 0..16u8 {
            e.setvf(i, f32::from(i + 1));
            e.setvf(16 + i, f32::from(101 + u16::from(i)));
        }
        e
    }
}

/// A single register: matrix m, column c, row r.
fn s(m: u32, c: u32, r: u32) -> u32 {
    (r << 5) | (m << 2) | c
}

/// A column vector starting at row `r` (0 or 2 for a pair, 0 or 1 for a
/// triple, 0 for a quad).
fn c(m: u32, c: u32, r: u32, n: u32) -> u32 {
    let start = match n {
        2 => r >> 1,
        3 => r,
        _ => 0,
    };
    (start << 6) | (m << 2) | c
}

/// A row vector: row `r`, starting at column `c`.
fn r(m: u32, c: u32, r: u32, n: u32) -> u32 {
    let start = match n {
        2 => c >> 1,
        3 => c,
        _ => 0,
    };
    (start << 6) | 0x20 | (m << 2) | r
}

fn size(n: u32) -> u32 {
    (((n - 1) >> 1) << 15) | (((n - 1) & 1) << 7)
}

fn v3(base: u32, vt: u32, vs: u32, vd: u32, n: u32) -> u32 {
    base | (vt << 16) | (vs << 8) | vd | size(n)
}

fn v2(sub: u32, vs: u32, vd: u32, n: u32) -> u32 {
    0xd000_0000 | (sub << 16) | (vs << 8) | vd | size(n)
}

const VADD: u32 = 0x6000_0000;
const VSUB: u32 = 0x6080_0000;
const VDIV: u32 = 0x6380_0000;
const VMUL: u32 = 0x6400_0000;
const VDOT: u32 = 0x6480_0000;
const VSCL: u32 = 0x6500_0000;
const VHDP: u32 = 0x6600_0000;
const VCRS: u32 = 0x6680_0000;
const VDET: u32 = 0x6700_0000;
const VCMP: u32 = 0x6c00_0000;
const VMIN: u32 = 0x6d00_0000;
const VMAX: u32 = 0x6d80_0000;
const VSCMP: u32 = 0x6e80_0000;
const VSGE: u32 = 0x6f00_0000;
const VSLT: u32 = 0x6f80_0000;
const VCRSP: u32 = 0xf280_0000;

fn mem(op: u32, rs: u32, vt: u32, off: i32) -> u32 {
    op | (rs << 21) | ((vt & 31) << 16) | (((off as u32) & 0x3fff) << 2) | (vt >> 5)
}

fn vpfx(k: u32, imm: u32) -> u32 {
    0xdc00_0000 | (k << 24) | imm
}

/// A source prefix: lanes as (swizzle, abs, constant, negate).
fn pfx(l: [(u32, bool, bool, bool); 4]) -> u32 {
    let mut v = 0;
    for (i, (sw, a, k, n)) in l.into_iter().enumerate() {
        v |= sw << (2 * i);
        v |= u32::from(a) << (8 + i);
        v |= u32::from(k) << (12 + i);
        v |= u32::from(n) << (16 + i);
    }
    v
}

const ONE: u32 = 0x3f80_0000;

#[test]
fn every_part_a_word_decodes_and_lifts() {
    let words = [
        v3(VADD, 0, 0, 0, 4),
        v3(VCMP, 0, 0, 2, 1),
        v2(0, 0, 0, 3),
        v2(0x60 | 9, 0, 0, 4),
        0xd2a0_0000,
        mem(0xd800_0000, 4, 0, 0),
        0x4868_0061,
        0xdc00_00e4,
        0xdf61_fffe,
        0xffff_0320,
        0xd050_8361,
    ];
    for w in words {
        let e = decode::decode(w).unwrap_or_else(|| panic!("{w:#010x} decodes"));
        assert!(lift::has_template(e), "{}", e.name());
    }
    assert_eq!(decode::decode(0x6000_8080), Some(Encoding::Vadd));
    assert_eq!(decode::decode(0x4901_0000), Some(Encoding::Bvt));
}

#[test]
fn part_b_words_are_reserved() {
    let part_b = [
        0xd012_8080u32,
        0xd010_0000,
        0xd220_8080,
        0xf000_8080,
        0xf380_8080,
        0xf3a0_8080,
        0xd021_8080,
        0xd032_8080,
        0xd036_0000,
    ];
    for w in part_b {
        assert_eq!(lift::lift(PC, w, NOP).err(), Some(LiftError::Reserved(w)));
    }
}

#[test]
fn the_slot_of_a_register_follows_its_name() {
    let mut e = Psp::new();
    for i in 0..128u8 {
        e.setv(i, u32::from(i));
    }
    let cases = [
        (s(0, 1, 0), 4),
        (s(0, 0, 1), 1),
        (s(1, 0, 0), 16),
        (s(7, 0, 0), 112),
        (s(0, 0, 3), 3),
        (s(5, 2, 3), 91),
    ];
    for (f, slot) in cases {
        e.run(0x4860_0000 | (8 << 16) | f, NOP);
        assert_eq!(e.gpr(8), slot, "field {f:#x}");
    }
}

#[test]
fn vectors_address_columns_rows_and_starts() {
    let mut e = Psp::new();
    for i in 0..128u8 {
        e.setv(i, u32::from(i) + 1000);
    }
    e.run(v2(0, c(1, 2, 0, 4), c(0, 0, 0, 4), 4), NOP);
    assert_eq!(e.col(0, 0), [1024, 1025, 1026, 1027]);
    e.run(v2(0, r(1, 0, 1, 4), c(0, 1, 0, 4), 4), NOP);
    assert_eq!(e.col(0, 1), [1017, 1021, 1025, 1029]);
    e.run(v2(0, c(2, 3, 2, 2), c(0, 2, 0, 2), 2), NOP);
    assert_eq!(e.col(0, 2)[..2], [1046, 1047]);
    e.run(v2(0, r(2, 1, 3, 3), c(0, 3, 1, 3), 3), NOP);
    assert_eq!(e.col(0, 3)[1..], [1039, 1043, 1047]);
}

#[test]
fn an_overlapping_destination_sees_the_old_sources() {
    let mut e = Psp::matrices();
    e.run(
        v3(VADD, c(1, 0, 0, 4), c(0, 0, 0, 4), r(0, 0, 0, 4), 4),
        NOP,
    );
    assert_eq!(
        [e.vf(0), e.vf(4), e.vf(8), e.vf(12)],
        [102.0, 104.0, 106.0, 108.0]
    );
    assert_eq!(e.vf(1), 2.0);
    let mut e = Psp::matrices();
    e.run(v2(0, c(0, 0, 0, 3), c(0, 0, 1, 3), 3), NOP);
    assert_eq!([e.vf(0), e.vf(1), e.vf(2), e.vf(3)], [1.0, 1.0, 2.0, 3.0]);
    let mut e = Psp::matrices();
    e.run(
        v3(VCRS, c(1, 0, 0, 3), c(0, 0, 0, 3), c(0, 0, 0, 3), 3),
        NOP,
    );
    assert_eq!(
        [e.vf(0), e.vf(1), e.vf(2)],
        [2.0 * 103.0, 3.0 * 101.0, 102.0]
    );
}

#[test]
fn swizzle_abs_negate_and_constants() {
    let mut e = Psp::new();
    for (i, x) in [1.5f32, -2.5, 3.5, -4.5].into_iter().enumerate() {
        e.setvf(16 + i as u8, x);
    }
    let p = pfx([
        (1, false, false, true),
        (3, true, false, false),
        (2, false, true, false),
        (1, true, true, true),
    ]);
    e.all(&[vpfx(0, p), v2(0, c(1, 0, 0, 4), c(0, 0, 0, 4), 4)]);
    assert_eq!(
        [e.vf(0), e.vf(1), e.vf(2), e.vf(3)],
        [2.5, 4.5, 2.0, -1.0 / 3.0]
    );
    let consts = [0.0f32, 1.0, 2.0, 0.5, 3.0, 1.0 / 3.0, 0.25, 1.0 / 6.0];
    for (k, want) in consts.into_iter().enumerate() {
        let k = k as u32;
        let p = pfx([(k & 3, k >= 4, true, false); 4]);
        let mut e = Psp::new();
        e.all(&[vpfx(1, p), v3(VADD, c(1, 0, 0, 1), c(1, 1, 0, 1), 0, 1)]);
        assert_eq!(e.vf(0), want, "constant {k}");
    }
}

#[test]
fn the_destination_prefix_saturates_and_masks() {
    let mut e = Psp::new();
    for (i, x) in [1.5f32, -0.25, -3.0, 0.5].into_iter().enumerate() {
        e.setvf(16 + i as u8, x);
    }
    for i in 0..4 {
        e.setvf(i, 9.0);
    }
    e.all(&[
        vpfx(2, 0x01 | (0x1 << 2) | (0x3 << 4) | (1 << 11)),
        v2(0, c(1, 0, 0, 4), c(0, 0, 0, 4), 4),
    ]);
    assert_eq!([e.vf(0), e.vf(1), e.vf(2), e.vf(3)], [1.0, 0.0, -1.0, 9.0]);
}

#[test]
fn an_operation_consumes_the_prefixes_and_a_load_does_not() {
    let mut e = Psp::new();
    e.all(&[vpfx(0, 0x000f_00b1), vpfx(1, 0xf40d), vpfx(2, 0x55)]);
    e.run(mem(0xd800_0000, 0, c(2, 0, 0, 4), 0), NOP);
    e.run(0x4868_0080, NOP);
    assert_eq!(e.gpr(8), 0x000f_00b1);
    e.run(v3(VADD, 0, 0, 0, 4), NOP);
    for (k, want) in [(0x80, 0xe4), (0x81, 0xe4), (0x82, 0)] {
        e.run(0x4868_0000 | k, NOP);
        assert_eq!(e.gpr(8), want, "control {k:#x}");
    }
}

#[test]
fn mtvc_keeps_the_prefix_and_cc_bits() {
    let mut e = Psp::new();
    e.set(8, 0xffff_ffff);
    for (k, want) in [
        (0x80, 0x000f_ffff),
        (0x81, 0x000f_ffff),
        (0x82, 0xfff),
        (0x83, 0x3f),
    ] {
        e.run(0x48e8_0000 | k, NOP);
        e.run(0x4869_0000 | k, NOP);
        assert_eq!(e.gpr(9), want, "control {k:#x}");
    }
}

#[test]
fn a_swizzle_past_the_size_gives_zeros() {
    let mut e = Psp::new();
    e.setvf(16, 1.5);
    e.setvf(20, 10.0);
    e.all(&[
        vpfx(0, pfx([(1, false, false, false); 4])),
        v3(VADD, c(1, 1, 0, 1), c(1, 0, 0, 1), 0, 1),
    ]);
    assert_eq!(e.v(0), 0);
    let mut e = Psp::new();
    for i in 0..4 {
        e.setvf(16 + i, f32::from(i));
        e.setvf(20 + i, 10.0);
    }
    e.all(&[
        vpfx(
            0,
            pfx([
                (0, false, false, false),
                (1, false, false, false),
                (2, false, false, true),
                (3, true, false, false),
            ]),
        ),
        v3(VADD, c(1, 1, 0, 3), c(1, 0, 0, 3), 0, 3),
    ]);
    assert_eq!([e.vf(0), e.vf(1), e.vf(2)], [10.0, 11.0, 8.0]);
}

#[test]
fn quad_and_single_loads_and_stores() {
    let mut e = Psp::new();
    e.set(4, 0x100);
    for i in 0..8 {
        e.set_word(0x100 + 4 * i, 0x4000_0000 + i as u32);
    }
    e.run(mem(0xd800_0000, 4, r(3, 0, 2, 4), 4), NOP);
    assert_eq!(
        [e.v(48 + 2), e.v(48 + 6), e.v(48 + 10), e.v(48 + 14)],
        [0x4000_0004, 0x4000_0005, 0x4000_0006, 0x4000_0007]
    );
    e.run(mem(0xc800_0000, 4, s(0, 1, 3), 1), NOP);
    assert_eq!(e.v(7), 0x4000_0001);
    e.run(mem(0xe800_0000, 4, s(0, 1, 3), 9), NOP);
    assert_eq!(e.word(0x124), 0x4000_0001);
    e.run(mem(0xf800_0000, 4, r(3, 0, 2, 4), 12), NOP);
    assert_eq!(e.word(0x13c), 0x4000_0007);
    assert!(matches!(
        e.run(mem(0xd800_0000, 4, 0, 1), NOP).flow,
        Flow::Trap(_)
    ));
}

#[test]
fn lvl_and_lvr_fill_the_two_ends() {
    for j in 0..4u32 {
        let mut e = Psp::new();
        e.set(4, 0x200);
        for i in 0..4 {
            e.set_word(0x200 + 4 * i, 0x100 + i as u32);
            e.setv(i as u8, 0xaa);
            e.setv(4 + i as u8, 0xbb);
        }
        e.run(mem(0xd400_0000, 4, c(0, 0, 0, 4), j as i32), NOP);
        e.run(mem(0xd400_0002, 4, c(0, 1, 0, 4), j as i32), NOP);
        for lane in 0..4u32 {
            let l = if lane >= 3 - j {
                0x100 + lane + j - 3
            } else {
                0xaa
            };
            let rr = if lane + j <= 3 {
                0x100 + lane + j
            } else {
                0xbb
            };
            assert_eq!(e.v(lane as u8), l, "lvl j {j} lane {lane}");
            assert_eq!(e.v(4 + lane as u8), rr, "lvr j {j} lane {lane}");
        }
    }
}

#[test]
fn svl_and_svr_store_the_two_ends() {
    for j in 0..4u32 {
        let mut e = Psp::new();
        e.set(4, 0x200);
        for i in 0..4u8 {
            e.setv(i, 0x10 + u32::from(i));
        }
        e.run(mem(0xf400_0000, 4, c(0, 0, 0, 4), j as i32), NOP);
        e.run(mem(0xf400_0002, 4, c(0, 0, 0, 4), 4 + j as i32), NOP);
        for w in 0..4u32 {
            let l = if w <= j { 0x10 + w + 3 - j } else { 0 };
            let rr = if w >= j { 0x10 + w - j } else { 0 };
            assert_eq!(e.word(0x200 + 4 * w as usize), l, "svl j {j} word {w}");
            assert_eq!(e.word(0x210 + 4 * w as usize), rr, "svr j {j} word {w}");
        }
    }
}

#[test]
fn moves_between_the_files() {
    let mut e = Psp::new();
    e.set(8, 0x4040_0000);
    e.run(0x48e8_0000 | s(1, 2, 3), NOP);
    assert_eq!(e.v(16 + 8 + 3), 0x4040_0000);
    e.run(0xd050_8300 | s(0, 0, 0), NOP);
    assert_eq!(e.v(0), 0);
    e.setv(5, 0x15);
    e.run(0xd051_0083 | (s(0, 1, 1) << 8), NOP);
    assert_eq!(e.cc(), 0x15);
    e.run(0xd050_8300 | s(0, 0, 2), NOP);
    assert_eq!(e.v(2), 0x15);
}

#[test]
fn vcmp_sets_lanes_any_and_all() {
    let mut e = Psp::new();
    for (i, x) in [1.0f32, 2.0, 3.0, 4.0].into_iter().enumerate() {
        e.setvf(i as u8, x);
        e.setvf(4 + i as u8, 2.5);
    }
    let cond = |k: u32, n: u32| {
        let mut e2 = Psp::new();
        e2.st.regs = e.st.regs.clone();
        e2.run(v3(VCMP, c(0, 1, 0, n), c(0, 0, 0, n), k, n), NOP);
        e2.cc()
    };
    assert_eq!(cond(0, 4), 0);
    assert_eq!(cond(1, 4), 0);
    assert_eq!(cond(2, 4), 0b01_0011);
    assert_eq!(cond(3, 4), 0b01_0011);
    assert_eq!(cond(4, 4), 0b11_1111);
    assert_eq!(cond(5, 4), 0b11_1111);
    assert_eq!(cond(6, 4), 0b01_1100);
    assert_eq!(cond(7, 4), 0b01_1100);
    assert_eq!(cond(2, 2), 0b11_0011);
    assert_eq!(cond(12, 4), 0b11_1111);
    assert_eq!(cond(8, 4), 0);
    e.setv(1, 0x7fc0_0000);
    e.setv(2, 0x7f80_0000);
    e.setv(3, 0);
    let mut x = Psp::new();
    x.st.regs = e.st.regs.clone();
    x.run(v3(VCMP, 0, c(0, 0, 0, 4), 9, 4), NOP);
    assert_eq!(x.cc(), 0b01_0010);
    x.run(v3(VCMP, 0, c(0, 0, 0, 4), 10, 4), NOP);
    assert_eq!(x.cc(), 0b01_0100);
    x.run(v3(VCMP, 0, c(0, 0, 0, 4), 11, 4), NOP);
    assert_eq!(x.cc(), 0b01_0110);
    x.run(v3(VCMP, 0, c(0, 0, 0, 4), 8, 4), NOP);
    assert_eq!(x.cc(), 0b01_1000);
    x.run(v3(VCMP, c(0, 0, 0, 4), c(0, 0, 0, 4), 1, 4), NOP);
    assert_eq!(x.cc(), 0b01_1101);
}

#[test]
fn vcmov_moves_by_one_cc_bit_or_per_lane() {
    let mut e = Psp::new();
    for i in 0..4u8 {
        e.setv(i, 0x10 + u32::from(i));
        e.setv(4 + i, 0x20 + u32::from(i));
    }
    e.st.regs[regs::VFPU_CC.index()] = 0b00_0101;
    let mut a = Psp::new();
    a.st.regs = e.st.regs.clone();
    a.run(
        0xd2a0_0000 | (6 << 16) | (c(0, 1, 0, 4) << 8) | size(4),
        NOP,
    );
    assert_eq!(a.col(0, 0), [0x20, 0x11, 0x22, 0x13]);
    let mut b = Psp::new();
    b.st.regs = e.st.regs.clone();
    b.run(
        0xd2a8_0000 | (1 << 16) | (c(0, 1, 0, 4) << 8) | size(4),
        NOP,
    );
    assert_eq!(b.col(0, 0), [0x20, 0x21, 0x22, 0x23]);
}

#[test]
fn vbranch_tests_one_cc_bit_and_likely_annuls() {
    let slot = 0x2508_0001;
    for cc in [0u32, 0x3f, 0x01, 0x20, 0x15] {
        for imm in 0..8u32 {
            let bit = imm < 6 && cc >> imm & 1 == 1;
            for (k, likely, tf) in [
                (0, false, false),
                (1, false, true),
                (2, true, false),
                (3, true, true),
            ] {
                let mut e = Psp::new();
                e.st.regs[regs::VFPU_CC.index()] = u128::from(cc);
                let w = 0x4900_0000 | (imm << 18) | (k << 16) | 0x10;
                let o = e.run(w, slot);
                let taken = bit == tf;
                let ran = e.gpr(8) == 1;
                assert_eq!(ran, taken || !likely, "cc {cc:#x} imm {imm} k {k}");
                let target = u64::from(PC + 4 + 0x40);
                assert_eq!(o.next == target, taken, "cc {cc:#x} imm {imm} k {k}");
            }
        }
    }
}

fn vals(e: &Psp, n: u8) -> Vec<f32> {
    (0..n).map(|i| e.vf(i)).collect()
}

fn binop(op: u32, a: [f32; 4], b: [f32; 4], n: u32) -> [f32; 4] {
    let mut e = Psp::new();
    for i in 0..4 {
        e.setvf(16 + i, a[i as usize]);
        e.setvf(20 + i, b[i as usize]);
    }
    e.run(v3(op, c(1, 1, 0, n), c(1, 0, 0, n), 0, n), NOP);
    [e.vf(0), e.vf(1), e.vf(2), e.vf(3)]
}

#[test]
fn the_lane_arithmetic() {
    let a = [1.5, -2.0, 8.0, 0.25];
    let b = [0.5, 4.0, -2.0, 0.25];
    assert_eq!(binop(VADD, a, b, 4), [2.0, 2.0, 6.0, 0.5]);
    assert_eq!(binop(VSUB, a, b, 4), [1.0, -6.0, 10.0, 0.0]);
    assert_eq!(binop(VMUL, a, b, 4), [0.75, -8.0, -16.0, 0.0625]);
    assert_eq!(binop(VDIV, a, b, 4), [3.0, -0.5, -4.0, 1.0]);
    assert_eq!(binop(VMIN, a, b, 4), [0.5, -2.0, -2.0, 0.25]);
    assert_eq!(binop(VMAX, a, b, 4), [1.5, 4.0, 8.0, 0.25]);
    assert_eq!(binop(VSCMP, a, b, 4), [1.0, -1.0, 1.0, 0.0]);
    assert_eq!(binop(VSGE, a, b, 4), [1.0, 0.0, 1.0, 1.0]);
    assert_eq!(binop(VSLT, a, b, 4), [0.0, 1.0, 0.0, 0.0]);
    assert_eq!(binop(VADD, a, b, 2), [2.0, 2.0, 0.0, 0.0]);
    assert_eq!(binop(VDOT, a, b, 4)[0], 0.75 - 8.0 - 16.0 + 0.0625);
    assert_eq!(binop(VHDP, a, b, 4)[0], 0.75 - 8.0 - 16.0 + 0.25);
    assert_eq!(binop(VDET, a, b, 2)[0], 1.5 * 4.0 - (-2.0 * 0.5));
    assert_eq!(
        binop(VCRS, a, b, 3)[..3],
        [-2.0 * -2.0, 8.0 * 0.5, 1.5 * 4.0]
    );
    assert_eq!(
        binop(VCRSP, a, b, 3)[..3],
        [
            -2.0 * -2.0 - 8.0 * 4.0,
            8.0 * 0.5 - 1.5 * -2.0,
            1.5 * 4.0 + 2.0 * 0.5
        ]
    );
}

#[test]
fn min_max_give_t_on_a_tie() {
    let a = [0.0, -0.0, -0.0, 3.0];
    let b = [-0.0, 0.0, -0.0, 3.0];
    for op in [VMIN, VMAX] {
        let z = binop(op, a, b, 4);
        assert_eq!(
            z.map(f32::to_bits),
            [0x8000_0000, 0, 0x8000_0000, 0x4040_0000]
        );
    }
    let d = f32::from_bits(0x0001_16c2);
    assert_eq!(
        binop(VMIN, [d, -d, 1.0, -1.0], [0.0, 0.0, 2.0, -2.0], 4),
        [0.0, 0.0, 1.0, -2.0]
    );
}

fn unop(sub: u32, a: [f32; 4], n: u32) -> Vec<f32> {
    let mut e = Psp::new();
    for i in 0..4 {
        e.setvf(16 + i, a[i as usize]);
        e.setvf(i, 7.0);
    }
    let vs = if matches!(sub, 3 | 6 | 7) || sub >= 0x60 {
        0
    } else {
        c(1, 0, 0, n)
    };
    e.run(v2(sub, vs, 0, n), NOP);
    vals(&e, 4)
}

#[test]
fn the_unary_and_constant_forms() {
    let a = [1.5, -2.0, 0.0, -0.25];
    assert_eq!(unop(0x00, a, 4), a);
    assert_eq!(unop(0x01, a, 4), [1.5, 2.0, 0.0, 0.25]);
    assert_eq!(unop(0x02, a, 4), [-1.5, 2.0, -0.0, 0.25]);
    assert_eq!(unop(0x04, a, 4), [1.0, 0.0, 0.0, 0.0]);
    assert_eq!(unop(0x05, a, 4), [1.0, -1.0, 0.0, -0.25]);
    assert_eq!(unop(0x06, a, 4), [0.0; 4]);
    assert_eq!(unop(0x07, a, 3), [1.0, 1.0, 1.0, 7.0]);
    assert_eq!(unop(0x4a, a, 4), [1.0, -1.0, 0.0, -1.0]);
    assert_eq!(unop(0x46, a, 4)[0], -0.75);
    assert_eq!(unop(0x47, a, 4)[0], -0.75 / 4.0);
    assert_eq!(unop(0x60 | 9, a, 1)[0], std::f32::consts::PI);
    assert_eq!(unop(0x60 | 1, a, 1)[0], f32::MAX);
    let mut e = Psp::new();
    e.run(v2(3, 0, c(0, 2, 0, 4), 4), NOP);
    assert_eq!(e.col(0, 2), [0, 0, ONE, 0]);
    e.run(v2(3, 0, c(0, 3, 2, 2), 2), NOP);
    assert_eq!(e.col(0, 3)[2..], [0, ONE]);
}

#[test]
fn vscl_scales_by_one_lane_of_t() {
    let mut e = Psp::new();
    for i in 0..4u8 {
        e.setvf(16 + i, f32::from(i + 1));
    }
    e.setvf(40, 3.0);
    e.run(v3(VSCL, s(2, 2, 0), c(1, 0, 0, 4), 0, 4), NOP);
    assert_eq!(vals(&e, 4), [3.0, 6.0, 9.0, 12.0]);
}

#[test]
fn viim_and_vfim() {
    let mut e = Psp::new();
    e.run(0xdf00_0000 | (s(0, 1, 3) << 16) | 0xfffe, NOP);
    assert_eq!(e.vf(7), -2.0);
    for (h, want) in [
        (0x3c00, 0x3f80_0000u32),
        (0x0400, 0x3880_0000),
        (0x03ff, 0),
        (0x8090, 0x8000_0000),
        (0x7bff, 0x477f_e000),
        (0xfc00, 0xff80_0000),
        (0x7e00, 0x7f80_0200),
    ] {
        e.run(0xdf80_0000 | (s(0, 0, 0) << 16) | h, NOP);
        assert_eq!(e.v(0), want, "half {h:#06x}");
    }
}

#[test]
fn denormals_are_zero_in_the_arithmetic() {
    let d = f32::from_bits(0x0000_0010);
    let z = binop(VADD, [d, -d, 1.0, d], [0.0, -0.0, d, d], 4);
    assert_eq!(z[0].to_bits(), 0);
    assert_eq!(z[1].to_bits(), 0x8000_0000);
    assert_eq!(z[2], 1.0);
    let m = binop(VMUL, [1.0e-20, 1.0, 1.0, 1.0], [1.0e-20, 1.0, 1.0, 1.0], 4);
    assert_eq!(m[0].to_bits(), 0);
}

/// Runs `op` (vs = C100, vt = C110, vd = C000) with S [-y, -x, -w, -z], T
/// [1, 1/2, 3, 0] and D [0:1] x 4 pending, s = (1.5, -2.5, 3.5, -4.5) and
/// t = (10, 20, 30, 40).
fn with_prefixes(op: u32) -> [u32; 4] {
    let mut e = Psp::new();
    for (i, (a, b)) in [(1.5f32, 10.0f32), (-2.5, 20.0), (3.5, 30.0), (-4.5, 40.0)]
        .into_iter()
        .enumerate()
    {
        e.setvf(16 + i as u8, a);
        e.setvf(20 + i as u8, b);
    }
    let s = pfx([
        (1, false, false, true),
        (0, false, false, true),
        (3, false, false, true),
        (2, false, false, true),
    ]);
    let t = pfx([
        (1, false, true, false),
        (3, false, true, false),
        (0, true, true, false),
        (0, false, true, false),
    ]);
    e.all(&[vpfx(0, s), vpfx(1, t), vpfx(2, 0x55), op]);
    e.col(0, 0)
}

#[test]
fn operations_that_force_or_ignore_prefixes() {
    let q = |base: u32| v3(base, c(1, 1, 0, 4), c(1, 0, 0, 4), 0, 4);
    let un = |sub: u32| v2(sub, c(1, 0, 0, 4), 0, 4);
    assert_eq!(with_prefixes(q(VADD)), [ONE, 0, ONE, 0]);
    assert_eq!(with_prefixes(un(0x02)), [ONE, 0, ONE, 0]);
    assert_eq!(with_prefixes(un(0x01)), [0; 4]);
    assert_eq!(
        with_prefixes(un(0x05)),
        [ONE, 0xbf80_0000, ONE, 0xbf80_0000]
    );
    assert_eq!(with_prefixes(v2(0x07, 0, 0, 4)), [0; 4]);
    assert_eq!(with_prefixes(v2(0x03, 0, 0, 4)), [0; 4]);
    assert_eq!(
        with_prefixes(q(VDIV))[0],
        (1.5f32 / 10.0).to_bits(),
        "VDIV reads its sources plain"
    );
    assert_eq!(
        with_prefixes(v3(VCRS, c(1, 1, 0, 3), c(1, 0, 0, 3), 0, 3)),
        [ONE, 0, 0, 0]
    );
    assert_eq!(
        with_prefixes(v3(VCRSP, c(1, 1, 0, 3), c(1, 0, 0, 3), 0, 3))[..2],
        [(-145.0f32).to_bits(), (-10.0f32).to_bits()]
    );
}

#[test]
fn constant_lanes_past_the_size_join_a_dot_product() {
    let run = |sp: Option<u32>, tp: Option<u32>, op: u32| {
        let mut e = Psp::new();
        for (i, (a, b)) in [(1.0f32, 1.0f32), (2.0, 1.0), (3.0, 1.0), (9.0, 5.0)]
            .into_iter()
            .enumerate()
        {
            e.setvf(16 + i as u8, a);
            e.setvf(20 + i as u8, b);
        }
        let mut w = Vec::new();
        if let Some(p) = sp {
            w.push(vpfx(0, p));
        }
        if let Some(p) = tp {
            w.push(vpfx(1, p));
        }
        w.push(op);
        e.all(&w);
        e.vf(0)
    };
    let xyz = |k: (u32, bool)| {
        pfx([
            (0, false, false, false),
            (1, false, false, false),
            (2, false, false, false),
            (k.0, k.1, true, false),
        ])
    };
    let dot = v3(VDOT, c(1, 1, 0, 3), c(1, 0, 0, 3), 0, 3);
    assert_eq!(run(None, None, dot), 6.0);
    assert_eq!(run(Some(xyz((0, true))), Some(xyz((3, false))), dot), 7.5);
    assert_eq!(run(Some(xyz((0, true))), None, dot), 6.0);
    let fad = v2(0x46, c(1, 0, 0, 3), 0, 3);
    assert_eq!(run(Some(xyz((0, true))), None, fad), 9.0);
    let avg = v2(0x47, c(1, 0, 0, 3), 0, 3);
    assert_eq!(run(Some(xyz((0, true))), None, avg), 3.0);
}
