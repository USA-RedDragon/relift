//! The ARMv6K VFP templates on the IR interpreter: hand-checked results
//! for rounding, flush-to-zero, default NaN and the cumulative flags, the
//! short-vector rules qemu-arm does not follow (single precision with
//! STRIDE 11, two-operand double-precision vectors), the vector-mode
//! guard, FPEXC's hooks, and the encodings that are UNDEFINED on the
//! VFP11. `tests/qemu/v6k_vfp.py` checks every class against qemu-arm.

use relift_cpu_arm32::decode::{Encoding, Profile, decode_a32_for};
use relift_cpu_arm32::lift::{self, LiftError, VFP_VECTOR, VecMode};
use relift_cpu_arm32::regs;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Op};

const PC: u32 = 0x0010_0100;
const MEM: u32 = 0x0800_0000;

#[derive(Default)]
struct Hooks {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Hooks {
    fn call(&mut self, name: &'static str, args: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, args.to_vec()));
        Ok(if name == "arm.fpexc_read" {
            0x4000_0000
        } else {
            0
        })
    }
}

struct Cpu {
    st: State,
    mem: FlatMemory,
    hooks: Hooks,
}

impl Cpu {
    fn new() -> Cpu {
        let mut st = State::new(regs::regs_v6k().len());
        st.regs[regs::M.index()] = 0x10;
        Cpu {
            st,
            mem: FlatMemory {
                base: u64::from(MEM),
                bytes: vec![0; 0x100],
            },
            hooks: Hooks::default(),
        }
    }
    fn d(&self, n: u32) -> u64 {
        self.st.regs[regs::d(n).index()] as u64
    }
    fn set_d(&mut self, n: u32, v: u64) {
        self.st.regs[regs::d(n).index()] = u128::from(v);
    }
    fn s(&self, n: u32) -> u32 {
        (self.d(n / 2) >> (32 * (n % 2))) as u32
    }
    fn set_s(&mut self, n: u32, v: u32) {
        let d = self.d(n / 2);
        let sh = 32 * (n % 2);
        self.set_d(n / 2, d & !(0xffff_ffff << sh) | u64::from(v) << sh);
    }
    fn fpscr(&self) -> u32 {
        (self.st.regs[regs::FPSCR_CTRL.index()] | self.st.regs[regs::FPSCR_STAT.index()]) as u32
    }
    fn set_fpscr(&mut self, v: u32) {
        self.st.regs[regs::FPSCR_CTRL.index()] = u128::from(v & regs::FPSCR_CTRL_MASK);
        self.st.regs[regs::FPSCR_STAT.index()] = u128::from(v & regs::FPSCR_STAT_MASK);
    }
    /// Runs `word` for the vector mode of FPSCR; gives the trap code if
    /// the block left through a guard.
    fn run(&mut self, word: u32) -> Option<u32> {
        let vec = VecMode::of(self.fpscr()).expect("a valid stride");
        let l = lift::lift_vec(word, PC, false, Profile::V6k, vec)
            .unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        let out = interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.hooks)
            .unwrap_or_else(|e| panic!("{word:#010x} runs: {e}"));
        match out.flow {
            Flow::Trap(c) => Some(c),
            _ => None,
        }
    }
}

/// The A32 word of a VFP data-processing instruction on single registers
/// `d`, `n` and `m` (`base` with the register fields clear).
fn sp(base: u32, d: u32, n: u32, m: u32) -> u32 {
    base | (d >> 1) << 12 | (d & 1) << 22 | (n >> 1) << 16 | (n & 1) << 7 | (m >> 1) | (m & 1) << 5
}

/// The same on double registers.
fn dp(base: u32, d: u32, n: u32, m: u32) -> u32 {
    base | 0x100
        | (d & 15) << 12
        | (d >> 4) << 22
        | (n & 15) << 16
        | (n >> 4) << 7
        | (m & 15)
        | (m >> 4) << 5
}

const VADD: u32 = 0xee30_0a00;
const VMUL: u32 = 0xee20_0a00;
const VDIV: u32 = 0xee80_0a00;
const VSQRT: u32 = 0xeeb1_0ac0;
const VABS: u32 = 0xeeb0_0ac0;
const VCVT_S32: u32 = 0xeebd_0ac0;
const VCVTR_S32: u32 = 0xeebd_0a40;
const VCVT_DS: u32 = 0xeeb7_0ac0;
const VCMPE: u32 = 0xeeb4_0ac0;

const IOC: u32 = 1;
const DZC: u32 = 2;
const OFC: u32 = 4;
const UFC: u32 = 8;
const IXC: u32 = 0x10;
const IDC: u32 = 0x80;
const FZ: u32 = 1 << 24;
const DN: u32 = 1 << 25;

#[test]
fn rounding_modes_round_one_third() {
    let want = [
        (0, 0x3eaa_aaab),
        (1 << 22, 0x3eaa_aaab),
        (2 << 22, 0x3eaa_aaaa),
        (3 << 22, 0x3eaa_aaaa),
    ];
    for (mode, bits) in want {
        let mut c = Cpu::new();
        c.set_fpscr(mode);
        c.set_s(1, 1.0f32.to_bits());
        c.set_s(2, 3.0f32.to_bits());
        c.run(sp(VDIV, 0, 1, 2));
        assert_eq!(c.s(0), bits, "RMode {}", mode >> 22);
        assert_eq!(c.fpscr(), mode | IXC);
    }
    let mut c = Cpu::new();
    c.set_fpscr(1 << 22);
    c.set_s(1, (-1.0f32).to_bits());
    c.set_s(2, 3.0f32.to_bits());
    c.run(sp(VDIV, 0, 1, 2));
    assert_eq!(c.s(0), 0xbeaa_aaaa, "toward plus infinity of -1/3");
}

#[test]
fn flush_to_zero_flushes_inputs_and_tiny_results() {
    let mut c = Cpu::new();
    c.set_fpscr(FZ);
    c.set_s(1, 0x0000_0001);
    c.set_s(2, 1.0f32.to_bits());
    c.run(sp(VADD, 0, 1, 2));
    assert_eq!(c.s(0), 1.0f32.to_bits());
    assert_eq!(
        c.fpscr(),
        FZ | IDC,
        "an input denormal flushed raises IDC only"
    );
    let mut c = Cpu::new();
    c.set_fpscr(FZ);
    c.set_s(1, 0x0080_0000);
    c.set_s(2, 0.5f32.to_bits());
    c.run(sp(VMUL, 0, 1, 2));
    assert_eq!(c.s(0), 0, "a tiny product is +0");
    assert_eq!(c.fpscr(), FZ | UFC, "and raises UFC, not IXC");
    let mut c = Cpu::new();
    c.set_s(1, 0x0080_0000);
    c.set_s(2, 0.5f32.to_bits());
    c.run(sp(VMUL, 0, 1, 2));
    assert_eq!(c.s(0), 0x0040_0000, "without FZ the denormal is exact");
    assert_eq!(c.fpscr(), 0, "an exact tiny result raises nothing");
}

#[test]
fn nans_quiet_propagate_and_default() {
    let mut c = Cpu::new();
    c.set_s(1, 0x7f80_0001);
    c.set_s(2, 0x7fc0_1234);
    c.run(sp(VADD, 0, 1, 2));
    assert_eq!(c.s(0), 0x7fc0_0001, "the signaling NaN wins, quieted");
    assert_eq!(c.fpscr(), IOC);
    let mut c = Cpu::new();
    c.set_fpscr(DN);
    c.set_s(1, 0xffc0_1234);
    c.set_s(2, 1.0f32.to_bits());
    c.run(sp(VADD, 0, 1, 2));
    assert_eq!(c.s(0), 0x7fc0_0000, "default NaN");
    assert_eq!(c.fpscr(), DN);
    let mut c = Cpu::new();
    c.set_s(1, (-4.0f32).to_bits());
    c.run(sp(VSQRT, 0, 0, 1));
    assert_eq!(c.s(0), 0x7fc0_0000);
    assert_eq!(c.fpscr(), IOC);
    let mut c = Cpu::new();
    c.set_s(1, 0xff80_0001);
    c.run(sp(VABS, 0, 0, 1));
    assert_eq!(
        c.s(0),
        0x7f80_0001,
        "VABS clears the sign of a NaN, nothing else"
    );
    assert_eq!(c.fpscr(), 0);
}

#[test]
fn divide_by_zero_overflow_and_conversions() {
    let mut c = Cpu::new();
    c.set_d(1, 1.0f64.to_bits());
    c.set_d(2, (-0.0f64).to_bits());
    c.run(dp(VDIV, 0, 1, 2));
    assert_eq!(c.d(0), f64::NEG_INFINITY.to_bits());
    assert_eq!(c.fpscr(), DZC);
    let mut c = Cpu::new();
    c.set_fpscr(3 << 22);
    c.set_d(1, f64::MAX.to_bits());
    c.set_d(2, 2.0f64.to_bits());
    c.run(dp(VMUL, 0, 1, 2));
    assert_eq!(
        c.d(0),
        f64::MAX.to_bits(),
        "toward zero overflows to the largest"
    );
    assert_eq!(c.fpscr(), 3 << 22 | OFC | IXC);
    let mut c = Cpu::new();
    c.set_s(1, (-2.5f32).to_bits());
    c.run(sp(VCVTR_S32, 0, 0, 1));
    assert_eq!(
        c.s(0),
        (-2i32) as u32,
        "VCVTR rounds by FPSCR (ties to even)"
    );
    assert_eq!(c.fpscr(), IXC);
    let mut c = Cpu::new();
    c.set_s(1, 3e9f32.to_bits());
    c.run(sp(VCVT_S32, 0, 0, 1));
    assert_eq!(c.s(0), 0x7fff_ffff, "saturates");
    assert_eq!(c.fpscr(), IOC);
    let mut c = Cpu::new();
    c.set_d(1, 1e300f64.to_bits());
    c.run(VCVT_DS | 1 << 22 | 0x100 | 1);
    assert_eq!(
        c.s(1),
        f32::INFINITY.to_bits(),
        "double to single overflows"
    );
    assert_eq!(c.fpscr(), OFC | IXC);
}

#[test]
fn vcmpe_sets_fpscr_flags_and_ioc() {
    let mut c = Cpu::new();
    c.set_s(0, 1.0f32.to_bits());
    c.set_s(1, 0x7fc0_0000);
    c.run(sp(VCMPE, 0, 0, 1));
    assert_eq!(
        c.fpscr(),
        0x3000_0000 | IOC,
        "unordered, IOC for a quiet NaN"
    );
    let mut c = Cpu::new();
    c.set_s(0, (-0.0f32).to_bits());
    c.set_s(1, 0.0f32.to_bits());
    c.run(sp(VCMPE, 0, 0, 1));
    assert_eq!(c.fpscr(), 0x6000_0000, "-0 equals +0");
}

/// FPSCR with LEN `len - 1` and STRIDE for `stride`.
fn vec(len: u32, stride: u32) -> u32 {
    (len - 1) << 16 | if stride == 2 { 3 << 20 } else { 0 }
}

#[test]
fn single_precision_vectors_step_by_the_stride_within_the_bank() {
    let mut c = Cpu::new();
    c.set_fpscr(vec(4, 2));
    for i in 0..32 {
        c.set_s(i, (i as f32).to_bits());
    }
    c.run(sp(VADD, 12, 20, 30));
    for (k, d) in [12, 14, 8, 10].into_iter().enumerate() {
        let n = [20, 22, 16, 18][k];
        let m = [30, 24, 26, 28][k];
        assert_eq!(f32::from_bits(c.s(d)), (n + m) as f32, "element {k}");
    }
    assert_eq!(
        c.s(13),
        13f32.to_bits(),
        "registers between the elements stay"
    );
}

#[test]
fn mixed_scalar_vector_and_scalar_bank() {
    let mut c = Cpu::new();
    c.set_fpscr(vec(3, 1));
    for i in 0..32 {
        c.set_s(i, (i as f32).to_bits());
    }
    c.run(sp(VMUL, 8, 16, 2));
    for (k, d) in [8, 9, 10].into_iter().enumerate() {
        assert_eq!(
            f32::from_bits(c.s(d)),
            (16 + k) as f32 * 2.0,
            "scalar S2 in bank 0"
        );
    }
    c.run(sp(VMUL, 3, 16, 2));
    assert_eq!(
        f32::from_bits(c.s(3)),
        32.0,
        "a destination in bank 0 is scalar"
    );
    assert_eq!(c.s(4), 4f32.to_bits());
}

#[test]
fn double_precision_two_operand_vectors_step_the_source() {
    let mut c = Cpu::new();
    c.set_fpscr(vec(2, 1));
    for i in 0..16 {
        c.set_d(i, (-(i as f64)).to_bits());
    }
    c.run(dp(VABS, 5, 0, 13));
    assert_eq!(f64::from_bits(c.d(5)), 13.0);
    assert_eq!(
        f64::from_bits(c.d(6)),
        14.0,
        "the source steps with the destination"
    );
}

#[test]
fn vector_blocks_guard_the_mode_they_are_lifted_for() {
    let word = sp(VADD, 8, 16, 24);
    let l = lift::lift_vec(word, PC, false, Profile::V6k, VecMode { len: 2, stride: 1 }).unwrap();
    assert!(
        l.block
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Guard(_, VFP_VECTOR)))
    );
    let mut c = Cpu::new();
    c.set_fpscr(vec(3, 1));
    let out = interp::run(&l.block, &mut c.st, &mut c.mem, &mut c.hooks).unwrap();
    assert_eq!(out.flow, Flow::Trap(VFP_VECTOR), "another mode leaves");
    let scalar = lift::lift_for(sp(VADD, 0, 16, 24), PC, false, Profile::V6k).unwrap();
    assert!(
        !scalar
            .block
            .insts
            .iter()
            .any(|i| matches!(i.op, Op::Guard(_, VFP_VECTOR))),
        "a bank 0 destination does not depend on the mode"
    );
    assert_eq!(
        lift::lift_vec(word, PC, false, Profile::V6k, VecMode { len: 8, stride: 2 }).err(),
        Some(LiftError::Unpredictable(Encoding::VADD_f_A2)),
        "a vector that wraps onto itself"
    );
}

#[test]
fn fpexc_goes_to_the_runtime() {
    let mut c = Cpu::new();
    c.run(0xeef8_3a10);
    assert_eq!(c.st.regs[3], 0x4000_0000);
    c.st.regs[4] = 0x4000_0000;
    let l = lift::lift_for(0xeee8_4a10, PC, false, Profile::V6k).unwrap();
    interp::run(&l.block, &mut c.st, &mut c.mem, &mut c.hooks).unwrap();
    assert!(
        c.hooks
            .calls
            .iter()
            .any(|(n, a)| *n == "arm.fpexc_write" && a[0] == 0x4000_0000)
    );
    assert!(l.block.insts.iter().any(|i| matches!(i.op, Op::Sync)));
}

#[test]
fn vfp11_lacks_the_vfpv3_and_half_precision_forms() {
    for (word, what) in [
        (0xeeb0_0a00u32, "VMOV immediate (VFPv3)"),
        (0xeeba_0ac0, "VCVT fixed point (VFPv3)"),
        (0xeeb2_0a40, "VCVTB (half precision)"),
        (0xee30_0900, "VADD.F16"),
        (0xf200_0d00, "Advanced SIMD VADD"),
    ] {
        let r = match decode_a32_for(word, Profile::V6k) {
            None => Err(LiftError::Unallocated(word)),
            Some(_) => lift::lift_for(word, PC, false, Profile::V6k).map(|_| ()),
        };
        assert!(
            matches!(r, Err(LiftError::Undefined(_) | LiftError::Unallocated(_))),
            "{what}: {r:?}"
        );
    }
}

#[test]
fn vldm_and_vstm_move_the_registers_in_order() {
    let mut c = Cpu::new();
    for (i, v) in [0x1111_1111u32, 0x2222_2222, 0x3333_3333, 0x4444_4444]
        .into_iter()
        .enumerate()
    {
        let o = 4 * i;
        c.mem.bytes[o..o + 4].copy_from_slice(&v.to_le_bytes());
    }
    c.st.regs[2] = u128::from(MEM);
    c.run(0xecb2_1b04);
    assert_eq!(c.d(1), 0x2222_2222_1111_1111);
    assert_eq!(c.d(2), 0x4444_4444_3333_3333);
    assert_eq!(c.st.regs[2], u128::from(MEM + 16), "writeback");
    c.st.regs[3] = u128::from(MEM + 0x40);
    c.run(0xec83_1a03);
    let w = |o: usize| u32::from_le_bytes(c.mem.bytes[o..o + 4].try_into().unwrap());
    assert_eq!(
        [w(0x40), w(0x44), w(0x48)],
        [0x1111_1111, 0x2222_2222, 0x3333_3333]
    );
}
