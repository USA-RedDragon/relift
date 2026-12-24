//! Known answers of the Allegrex FPU (`gen/allegrex-fpu.sail`): single
//! precision COP1 only. The values are IEEE 754 results worked out here, or
//! follow the rules the overlay documents (flush to zero, NaN results, FCR31
//! cause and flag bits), each of which a console's recorded results confirm.

use relift_cpu_mips::allegrex::decode::{self, Encoding};
use relift_cpu_mips::allegrex::lift::{self, EXC_GUARD, Exc};
use relift_cpu_mips::allegrex::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, Outcome, State};

const PC: u32 = 0x0880_0000;
const NOP: u32 = 0;
const CU1: u128 = 0x2000_0000;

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
        st.regs[regs::STATUS.index()] = CU1;
        Psp {
            st,
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x10_0000],
            },
        }
    }
    fn run(&mut self, word: u32, slot: u32) -> Outcome {
        let l = lift::lift(PC, word, slot).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut Rt).expect("runs")
    }
    fn gpr(&self, n: u8) -> u32 {
        self.st.regs[regs::gpr(n).index()] as u32
    }
    fn set(&mut self, n: u8, v: u32) {
        self.st.regs[regs::gpr(n).index()] = u128::from(v);
    }
    fn f(&self, n: u8) -> u32 {
        self.st.regs[regs::fpr(n).index()] as u32
    }
    fn setf(&mut self, n: u8, v: u32) {
        self.st.regs[regs::fpr(n).index()] = u128::from(v);
    }
    fn fcr(&self) -> u32 {
        self.st.regs[regs::FCR31.index()] as u32
    }
    fn setfcr(&mut self, v: u32) {
        self.st.regs[regs::FCR31.index()] = u128::from(v);
    }
}

fn cop1(fmt: u32, ft: u32, fs: u32, fd: u32, funct: u32) -> u32 {
    (0x11 << 26) | (fmt << 21) | (ft << 16) | (fs << 11) | (fd << 6) | funct
}

fn s_op(funct: u32, ft: u32, fs: u32, fd: u32) -> u32 {
    cop1(0x10, ft, fs, fd, funct)
}

const ADD: u32 = 0;
const SUB: u32 = 1;
const MUL: u32 = 2;
const DIV: u32 = 3;
const SQRT: u32 = 4;
const ABS: u32 = 5;
const MOV: u32 = 6;
const NEG: u32 = 7;
const ROUND: u32 = 12;
const TRUNC: u32 = 13;
const CEIL: u32 = 14;
const FLOOR: u32 = 15;
const CVT_W: u32 = 36;

fn bin(funct: u32, a: u32, b: u32, fcr: u32) -> (u32, u32) {
    let mut e = Psp::new();
    e.setf(1, a);
    e.setf(2, b);
    e.setfcr(fcr);
    e.run(s_op(funct, 2, 1, 3), NOP);
    (e.f(3), e.fcr())
}

fn un(funct: u32, a: u32, fcr: u32) -> (u32, u32) {
    let mut e = Psp::new();
    e.setf(1, a);
    e.setfcr(fcr);
    e.run(s_op(funct, 0, 1, 3), NOP);
    (e.f(3), e.fcr())
}

fn cvt_s_w(x: i32, fcr: u32) -> (u32, u32) {
    let mut e = Psp::new();
    e.setf(1, x as u32);
    e.setfcr(fcr);
    e.run(cop1(0x14, 0, 1, 3, 0x20), NOP);
    (e.f(3), e.fcr())
}

fn cmp(cond: u32, a: u32, b: u32, fcr: u32) -> u32 {
    let mut e = Psp::new();
    e.setf(1, a);
    e.setf(2, b);
    e.setfcr(fcr);
    e.run(s_op(0x30 + cond, 2, 1, 0), NOP);
    e.fcr()
}

fn bits(f: f32) -> u32 {
    f.to_bits()
}

const QNAN: u32 = 0x7FC0_0000;
const INF: u32 = 0x7F80_0000;
const NINF: u32 = 0xFF80_0000;
const FS: u32 = 0x0100_0000;
const C: u32 = 0x0080_0000;

#[test]
fn decodes_the_single_precision_set() {
    for (w, e) in [
        (0x4404_2800, Encoding::Mfc1),
        (0x4444_F800, Encoding::Cfc1),
        (0x4484_2800, Encoding::Mtc1),
        (0x44C4_F800, Encoding::Ctc1),
        (0xC483_0008, Encoding::Lwc1),
        (0xE483_0008, Encoding::Swc1),
        (0x4500_FFFF, Encoding::Bc1f),
        (0x4501_FFFF, Encoding::Bc1t),
        (0x4502_FFFF, Encoding::Bc1fl),
        (0x4503_FFFF, Encoding::Bc1tl),
        (s_op(ADD, 3, 2, 1), Encoding::AddS),
        (s_op(SUB, 3, 2, 1), Encoding::SubS),
        (s_op(MUL, 3, 2, 1), Encoding::MulS),
        (s_op(DIV, 3, 2, 1), Encoding::DivS),
        (s_op(SQRT, 0, 2, 1), Encoding::SqrtS),
        (s_op(ABS, 0, 2, 1), Encoding::AbsS),
        (s_op(MOV, 0, 2, 1), Encoding::MovS),
        (s_op(NEG, 0, 2, 1), Encoding::NegS),
        (s_op(ROUND, 0, 2, 1), Encoding::RoundWS),
        (s_op(TRUNC, 0, 2, 1), Encoding::TruncWS),
        (s_op(CEIL, 0, 2, 1), Encoding::CeilWS),
        (s_op(FLOOR, 0, 2, 1), Encoding::FloorWS),
        (s_op(CVT_W, 0, 2, 1), Encoding::CvtWS),
        (cop1(0x14, 0, 2, 1, 0x20), Encoding::CvtSW),
        (s_op(0x30, 3, 2, 0), Encoding::CFS),
        (s_op(0x3F, 3, 2, 0), Encoding::CNgtS),
    ] {
        assert_eq!(decode::decode(w), Some(e), "{w:#010x}");
    }
}

#[test]
fn doubles_and_the_other_formats_are_reserved() {
    for w in [
        cop1(0x11, 3, 2, 1, ADD),
        cop1(0x11, 0, 2, 1, 0x20),
        cop1(0x01, 4, 2, 0, 0),
        cop1(0x05, 4, 2, 0, 0),
        0xD483_0000,
        0xF483_0000,
        s_op(0x08, 0, 2, 1),
        s_op(0x11, 0, 2, 1),
        s_op(0x16, 0, 2, 1),
        s_op(0x24 + 1, 0, 2, 1),
        cop1(0x14, 0, 2, 1, 0x21),
    ] {
        assert!(decode::decode(w).is_none(), "{w:#010x} must be reserved");
    }
}

#[test]
fn moves_between_the_general_and_fpu_registers() {
    let mut e = Psp::new();
    e.set(4, 0x4049_0FDB);
    e.run(0x4484_2800, NOP);
    assert_eq!(e.f(5), 0x4049_0FDB);
    e.run(0x4406_2800, NOP);
    assert_eq!(e.gpr(6), 0x4049_0FDB);
    e.setf(7, 0xC000_0000);
    e.run(0x4405_3800, NOP);
    assert_eq!(e.gpr(5), 0xC000_0000);
}

#[test]
fn fcr0_reads_its_id_and_ignores_writes_and_fcr31_keeps_its_bits() {
    let mut e = Psp::new();
    e.run(0x4442_0000, NOP);
    assert_eq!(e.gpr(2), 0x0000_3351);
    e.set(3, 0xDEAD_BEEF);
    e.run(0x44C3_0000, NOP);
    e.run(0x4442_0000, NOP);
    assert_eq!(e.gpr(2), 0x0000_3351);
    for n in [25u32, 26, 27, 28] {
        e.run(0x4442_0000 | (n << 11), NOP);
        assert_eq!(e.gpr(2), 0, "FCR{n}");
    }
    for (v, kept) in [
        (0x0000_0003u32, 0x0000_0003u32),
        (0x0000_007C, 0x0000_007C),
        (0x0000_0F80, 0x0000_0F80),
        (0x0001_F000, 0x0001_F000),
        (0x0100_0000, 0x0100_0000),
        (0x0040_0000, 0),
        (0x0020_0000, 0),
        (0x0080_0000, 0x0080_0000),
        (0xFE00_0000, 0),
        (0x001C_0000, 0),
    ] {
        let mut e = Psp::new();
        e.set(3, v);
        e.run(0x44C3_F800, NOP);
        e.run(0x4442_F800, NOP);
        assert_eq!(e.gpr(2), kept, "FCR31 after writing {v:#010x}");
    }
}

#[test]
fn an_unimplemented_cause_or_an_enabled_cause_raises_the_exception_on_write() {
    let mut e = Psp::new();
    e.set(3, 0x0002_0000);
    let out = e.run(0x44C3_F800, NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::FPE.code()));
    let mut e = Psp::new();
    e.set(3, 0x0000_1000 | 0x0000_0080);
    let out = e.run(0x44C3_F800, NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::FPE.code()));
    let mut e = Psp::new();
    e.set(3, 0x0000_1000);
    let out = e.run(0x44C3_F800, NOP);
    assert_ne!(out.flow, Flow::Trap(EXC_GUARD + Exc::FPE.code()));
}

#[test]
fn coprocessor_one_unusable_without_its_status_bit() {
    let mut e = Psp::new();
    e.st.regs[regs::STATUS.index()] = 0;
    let out = e.run(s_op(ADD, 2, 1, 3), NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::CpU.code()));
    let out = e.run(0x4484_2800, NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::CpU.code()));
}

#[test]
fn loads_and_stores_move_a_word() {
    let mut e2 = Psp::new();
    e2.set(1, 0x2000);
    e2.mem.bytes[0x2008..0x200C].copy_from_slice(&0x3FC0_0000u32.to_le_bytes());
    e2.run((0x31 << 26) | (1 << 21) | (4 << 16) | 8, NOP);
    assert_eq!(e2.f(4), 0x3FC0_0000);
    e2.setf(5, 0xBF80_0000);
    e2.run((0x39 << 26) | (1 << 21) | (5 << 16) | 0x10, NOP);
    assert_eq!(&e2.mem.bytes[0x2010..0x2014], &0xBF80_0000u32.to_le_bytes());
    e2.run((0x39 << 26) | (1 << 21) | (5 << 16) | 0xFFF8, NOP);
    assert_eq!(&e2.mem.bytes[0x1FF8..0x1FFC], &0xBF80_0000u32.to_le_bytes());
}

#[test]
fn a_misaligned_load_or_store_is_an_address_error() {
    let mut e = Psp::new();
    e.set(1, 0x2002);
    let out = e.run((0x31 << 26) | (1 << 21) | (4 << 16), NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::AdEL.code()));
    let out = e.run((0x39 << 26) | (1 << 21) | (4 << 16), NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::AdES.code()));
}

#[test]
fn single_precision_arithmetic_is_ieee() {
    assert_eq!(bin(ADD, bits(1.5), bits(2.25), 0).0, bits(3.75));
    assert_eq!(bin(SUB, bits(1.5), bits(2.25), 0).0, bits(-0.75));
    assert_eq!(bin(MUL, bits(1.5), bits(-2.0), 0).0, bits(-3.0));
    assert_eq!(bin(DIV, bits(1.0), bits(4.0), 0).0, bits(0.25));
    assert_eq!(bin(DIV, bits(1.0), bits(3.0), 0).0, 0x3EAA_AAAB);
    assert_eq!(bin(ADD, bits(1.0), bits(-1.0), 0).0, 0);
    assert_eq!(un(SQRT, bits(2.0), 0).0, 0x3FB5_04F3);
    assert_eq!(un(SQRT, bits(9.0), 0).0, bits(3.0));
    assert_eq!(un(SQRT, 0x8000_0000, 0).0, 0x8000_0000);
    assert_eq!(un(SQRT, INF, 0).0, INF);
}

#[test]
fn abs_neg_and_mov_work_on_the_sign_bit() {
    assert_eq!(un(ABS, bits(-3.5), 0).0, bits(3.5));
    assert_eq!(un(ABS, 0x8000_0000, 0).0, 0);
    assert_eq!(un(NEG, bits(3.5), 0).0, bits(-3.5));
    assert_eq!(un(NEG, 0, 0).0, 0x8000_0000);
    assert_eq!(un(NEG, 0x0000_0001, 0).0, 0x8000_0001);
    assert_eq!(un(MOV, 0x8000_0001, 0).0, 0x8000_0001);
    assert_eq!(un(MOV, 0x7F80_0001, 0).0, 0x7F80_0001);
    let (_, fcr) = un(MOV, 0x7F80_0001, 0);
    assert_eq!(fcr, 0, "MOV raises nothing");
    let (r, fcr) = un(ABS, 0x7FC0_0000, 0);
    assert_eq!(r, 0x7FC0_0000);
    assert_eq!(fcr, 0x0001_0040, "ABS of a NaN is invalid");
}

#[test]
fn the_four_rounding_modes_of_the_arithmetic() {
    let one = bits(1.0);
    let half_ulp = 0x3380_0000;
    let t = bits(1.0);
    assert_eq!(bin(ADD, one, half_ulp, 0).0, t);
    assert_eq!(bin(ADD, one, half_ulp, 1).0, t);
    assert_eq!(bin(ADD, one, half_ulp, 2).0, t + 1);
    assert_eq!(bin(ADD, one, half_ulp, 3).0, t);
    let n1 = bits(-1.0);
    let nh = 0xB380_0000;
    assert_eq!(bin(ADD, n1, nh, 0).0, n1);
    assert_eq!(bin(ADD, n1, nh, 1).0, n1);
    assert_eq!(bin(ADD, n1, nh, 2).0, n1);
    assert_eq!(bin(ADD, n1, nh, 3).0, n1 + 1);
    let x = 0.296_557_67_f32;
    for (rm, want) in [
        (0, 0x4193_17B5),
        (1, 0x4193_17B4),
        (2, 0x4193_17B5),
        (3, 0x4193_17B4),
    ] {
        let (r, _) = bin(MUL, bits(x), bits(62.0), rm);
        assert_eq!(r, want, "mode {rm}");
    }
    assert_eq!(bin(DIV, bits(1.0), bits(3.0), 1).0, 0x3EAA_AAAA);
    assert_eq!(bin(DIV, bits(1.0), bits(3.0), 2).0, 0x3EAA_AAAB);
    assert_eq!(bin(DIV, bits(1.0), bits(3.0), 3).0, 0x3EAA_AAAA);
    assert_eq!(bin(DIV, bits(-1.0), bits(3.0), 1).0, 0xBEAA_AAAA);
    assert_eq!(bin(DIV, bits(-1.0), bits(3.0), 2).0, 0xBEAA_AAAA);
    assert_eq!(bin(DIV, bits(-1.0), bits(3.0), 3).0, 0xBEAA_AAAB);
    assert_eq!(un(SQRT, bits(2.0), 1).0, 0x3FB5_04F3);
    assert_eq!(un(SQRT, bits(2.0), 2).0, 0x3FB5_04F4);
    assert_eq!(un(SQRT, bits(2.0), 3).0, 0x3FB5_04F3);
    assert_eq!(un(SQRT, bits(3.0), 0).0, 0x3FDD_B3D7);
}

#[test]
fn exact_zero_sums_take_the_sign_of_the_mode() {
    assert_eq!(bin(ADD, bits(1.0), bits(-1.0), 0).0, 0);
    assert_eq!(bin(ADD, bits(1.0), bits(-1.0), 3).0, 0x8000_0000);
    assert_eq!(bin(SUB, bits(1.0), bits(1.0), 0).0, 0);
    assert_eq!(bin(SUB, bits(1.0), bits(1.0), 3).0, 0x8000_0000);
    assert_eq!(bin(ADD, 0x8000_0000, 0x8000_0000, 0).0, 0x8000_0000);
    assert_eq!(bin(ADD, 0x8000_0000, 0, 0).0, 0);
    assert_eq!(bin(ADD, 0x8000_0000, 0, 3).0, 0x8000_0000);
}

#[test]
fn overflow_gives_infinity_or_the_largest_number_by_mode() {
    let max = 0x7F7F_FFFF;
    assert_eq!(bin(MUL, max, max, 0), (INF, 0x0000_5014));
    assert_eq!(bin(MUL, max, max, 1).0, max);
    assert_eq!(bin(MUL, max, max, 2).0, INF);
    assert_eq!(bin(MUL, max, max, 3).0, max);
    let nmax = 0xFF7F_FFFF;
    assert_eq!(bin(MUL, nmax, max, 3).0, NINF);
    assert_eq!(bin(MUL, nmax, max, 2).0, nmax);
}

#[test]
fn flags_and_causes_of_the_operations() {
    assert_eq!(un(SQRT, 0xBF80_0000, 0), (QNAN, 0x0001_0040));
    assert_eq!(bin(DIV, 0, 0, 0), (QNAN, 0x0001_0040));
    assert_eq!(bin(DIV, bits(1.0), 0, 0), (INF, 0x0000_8020));
    assert_eq!(bin(DIV, bits(-1.0), 0, 0), (NINF, 0x0000_8020));
    assert_eq!(
        bin(DIV, bits(1.0), 0x7F7F_FFFF, 0),
        (0x0020_0000, 0x0000_300C)
    );
    assert_eq!(bin(DIV, bits(1.0), bits(3.0), 0).1, 0x0000_1004);
    assert_eq!(bin(ADD, bits(1.0), bits(2.0), 0).1, 0);
    let (_, fcr) = bin(DIV, bits(1.0), bits(3.0), 0x0000_0040);
    assert_eq!(fcr, 0x0000_1044, "flags stay, the cause is the operation's");
    let (_, fcr) = bin(ADD, bits(1.0), bits(2.0), 0x0001_F07C);
    assert_eq!(fcr, 0x0000_007C, "an exact operation clears the cause bits");
}

#[test]
fn nan_operands_pass_through_quieted() {
    assert_eq!(bin(ADD, QNAN, bits(1.0), 0).0, QNAN);
    assert_eq!(bin(ADD, 0xFFC0_0000, bits(1.0), 0).0, 0xFFC0_0000);
    assert_eq!(bin(ADD, 0x7F80_0001, bits(1.0), 0).0, 0x7FC0_0001);
    assert_eq!(bin(MUL, bits(1.0), 0xFFC0_0000, 0).0, 0xFFC0_0000);
    assert_eq!(bin(SUB, QNAN, 0xFFC0_0000, 0).0, QNAN);
    assert_eq!(un(SQRT, 0xFFC0_0000, 0).0, 0xFFC0_0000);
    assert_eq!(un(SQRT, 0x7F80_0001, 0).0, 0x7FC0_0001);
    assert_eq!(bin(ADD, QNAN, bits(1.0), 0).1, 0x0001_0040);
}

#[test]
fn nans_made_from_scratch_are_positive_quiet() {
    let z = 0;
    let nz = 0x8000_0000;
    assert_eq!(bin(DIV, z, z, 0).0, QNAN);
    assert_eq!(bin(DIV, INF, INF, 0).0, QNAN);
    assert_eq!(bin(MUL, INF, z, 0).0, QNAN);
    assert_eq!(bin(MUL, z, NINF, 0).0, QNAN);
    assert_eq!(bin(ADD, NINF, INF, 0).0, QNAN);
    assert_eq!(bin(SUB, INF, INF, 0).0, QNAN);
    assert_eq!(bin(SUB, z, nz, 0).0, z);
    assert_eq!(bin(ADD, INF, INF, 0).0, INF);
    assert_eq!(bin(DIV, INF, z, 0).0, INF);
    assert_eq!(bin(DIV, z, NINF, 0).0, nz);
}

#[test]
fn flush_to_zero_applies_to_tiny_results_only() {
    let min = 0x0080_0000;
    assert_eq!(bin(MUL, min, bits(0.5), 0).0, 0x0040_0000);
    assert_eq!(bin(MUL, min, bits(0.5), FS).0, 0);
    assert_eq!(bin(MUL, 0x8080_0000, bits(0.5), FS).0, 0x8000_0000);
    assert_eq!(bin(MUL, min, bits(0.5), FS).1, FS | 0x0000_300C);
    assert_eq!(
        bin(MUL, 0x0100_0000, bits(0.5), FS).0,
        min,
        "a normal result stays"
    );
    assert_eq!(
        bin(MUL, 0x00FF_FFFF, bits(0.5), FS).0,
        0,
        "FS flushes before rounding up to the smallest normal"
    );
    assert_eq!(
        bin(ADD, 0x0000_0001, 0, FS).0,
        1,
        "a denormal operand passes through addition"
    );
    assert_eq!(bin(ADD, 0x0000_0001, 0, 0).0, 1);
    assert_eq!(bin(ADD, 0x0040_0000, 0x0040_0000, FS).0, min);
    assert_eq!(bin(SUB, 0x0040_0000, 0x0040_0000, FS).0, 0);
    assert_eq!(bin(SUB, 0x0040_0000, bits(1.0), 0).0, 0xBF80_0000);
}

#[test]
fn denormal_operands_are_used_as_they_are() {
    assert_eq!(bin(MUL, 0x0040_0000, bits(1.0), 0).0, 0x0040_0000);
    assert_eq!(bin(MUL, 0x0040_0000, 0x4B80_0000, 0).0, 0x0C00_0000);
    assert_eq!(bin(DIV, bits(1.0), 0x0040_0000, 0).0, 0x7F00_0000);
    assert_eq!(un(SQRT, 0x0040_0000, 0).0, 0x1FB5_04F3);
    assert_eq!(un(SQRT, 0x0000_0001, 0).0, 0x1A35_04F3);
    assert_eq!(un(ABS, 0x8000_0001, 0).0, 1);
}

#[test]
fn float_to_word_conversions() {
    let w = |f: u32, v: f32, fcr: u32| un(f, bits(v), fcr).0 as i32;
    assert_eq!(
        (
            w(ROUND, 2.5, 0),
            w(TRUNC, 2.5, 0),
            w(CEIL, 2.5, 0),
            w(FLOOR, 2.5, 0)
        ),
        (2, 2, 3, 2)
    );
    assert_eq!(
        (
            w(ROUND, 1.5, 0),
            w(TRUNC, 1.5, 0),
            w(CEIL, 1.5, 0),
            w(FLOOR, 1.5, 0)
        ),
        (2, 1, 2, 1)
    );
    assert_eq!(
        (
            w(ROUND, -2.5, 0),
            w(TRUNC, -2.5, 0),
            w(CEIL, -2.5, 0),
            w(FLOOR, -2.5, 0)
        ),
        (-2, -2, -2, -3)
    );
    assert_eq!(
        (w(ROUND, 0.5, 0), w(CEIL, 0.5, 0), w(FLOOR, -0.5, 0)),
        (0, 1, -1)
    );
    assert_eq!(w(ROUND, 3.7, 3), 4, "ROUND ignores FCR31");
    assert_eq!(w(TRUNC, 3.7, 2), 3, "TRUNC ignores FCR31");
    for (rm, want) in [
        (0, [0, 2, 2, 0, -2, -2]),
        (1, [0, 1, 2, 0, -1, -2]),
        (2, [1, 2, 3, 0, -1, -2]),
        (3, [0, 1, 2, -1, -2, -3]),
    ] {
        let vs = [0.5f32, 1.5, 2.5, -0.5, -1.5, -2.5];
        for (v, want) in vs.iter().zip(want) {
            assert_eq!(w(CVT_W, *v, rm), want, "cvt.w.s {v} mode {rm}");
        }
    }
    assert_eq!(un(CVT_W, bits(1.5), 0), (2, 0x0000_1004));
    assert_eq!(un(CVT_W, bits(2.0), 0), (2, 0));
}

#[test]
fn word_conversions_saturate() {
    assert_eq!(un(TRUNC, 0x4F00_0000, 0), (0x7FFF_FFFF, 0x0001_0040));
    assert_eq!(un(TRUNC, 0x4EFF_FFFF, 0), (0x7FFF_FF80, 0));
    assert_eq!(un(TRUNC, 0xCF00_0000, 0), (0x8000_0000, 0));
    assert_eq!(un(TRUNC, 0xCF00_0001, 0), (0x8000_0000, 0x0001_0040));
    assert_eq!(un(CVT_W, INF, 0), (0x7FFF_FFFF, 0x0001_0040));
    assert_eq!(un(CVT_W, NINF, 0), (0x8000_0000, 0x0001_0040));
    assert_eq!(un(CVT_W, QNAN, 0).0, 0x7FFF_FFFF);
    assert_eq!(un(CVT_W, 0xFFC0_0000, 0).0, 0x7FFF_FFFF);
    assert_eq!(un(FLOOR, 0x7F80_0001, 0).0, 0x7FFF_FFFF);
}

#[test]
fn word_to_float_rounds_by_mode() {
    assert_eq!(cvt_s_w(0, 0), (0, 0));
    assert_eq!(cvt_s_w(1, 0), (bits(1.0), 0));
    assert_eq!(cvt_s_w(-100, 0).0, bits(-100.0));
    assert_eq!(cvt_s_w(16_777_217, 0), (0x4B80_0000, 0x0000_1004));
    assert_eq!(cvt_s_w(16_777_217, 1).0, 0x4B80_0000);
    assert_eq!(cvt_s_w(16_777_217, 2).0, 0x4B80_0001);
    assert_eq!(cvt_s_w(16_777_217, 3).0, 0x4B80_0000);
    assert_eq!(cvt_s_w(-16_777_217, 2).0, 0xCB80_0000);
    assert_eq!(cvt_s_w(-16_777_217, 3).0, 0xCB80_0001);
    assert_eq!(cvt_s_w(16_777_219, 0).0, 0x4B80_0002);
    assert_eq!(cvt_s_w(i32::MAX, 0).0, 0x4F00_0000);
    assert_eq!(cvt_s_w(i32::MAX, 1).0, 0x4EFF_FFFF);
    assert_eq!(cvt_s_w(i32::MIN, 0), (0xCF00_0000, 0));
}

#[test]
fn compares_set_the_condition_bit() {
    let names = [
        "f", "un", "eq", "ueq", "olt", "ult", "ole", "ule", "sf", "ngle", "seq", "ngl", "lt",
        "nge", "le", "ngt",
    ];
    let cases: [(u32, u32, [bool; 8]); 4] = [
        (
            bits(1.0),
            bits(2.0),
            [false, false, false, false, true, true, true, true],
        ),
        (
            bits(2.0),
            bits(2.0),
            [false, false, true, true, false, false, true, true],
        ),
        (
            bits(3.0),
            bits(2.0),
            [false, false, false, false, false, false, false, false],
        ),
        (
            QNAN,
            bits(2.0),
            [false, true, false, true, false, true, false, true],
        ),
    ];
    for (a, b, want) in cases {
        for c in 0..16u32 {
            let got = cmp(c, a, b, 0) & C != 0;
            assert_eq!(
                got,
                want[(c & 7) as usize],
                "c.{}.s {a:#x} {b:#x}",
                names[c as usize]
            );
        }
    }
    assert_eq!(cmp(2, bits(-0.0), 0, 0) & C, C, "-0 equals 0");
    assert_eq!(cmp(4, bits(-1.0), bits(1.0), 0) & C, C);
    assert_eq!(cmp(4, NINF, bits(-3.0e38), 0) & C, C);
    assert_eq!(cmp(2, INF, INF, 0) & C, C);
    assert_eq!(cmp(4, bits(1.0), QNAN, 0) & C, 0);
    assert_eq!(cmp(5, bits(1.0), QNAN, 0) & C, C);
    assert_eq!(
        cmp(0, bits(1.0), bits(1.0), C) & C,
        0,
        "c.f clears a set condition"
    );
}

#[test]
fn compare_leaves_the_other_bits_and_signals_by_cond_and_nan_kind() {
    assert_eq!(cmp(2, bits(1.0), bits(1.0), 0x0000_007C), 0x0080_007C);
    assert_eq!(cmp(1, QNAN, bits(1.0), 0), C);
    assert_eq!(cmp(9, QNAN, bits(1.0), 0), C | 0x0001_0040);
    assert_eq!(cmp(1, 0x7F80_0001, bits(1.0), 0), C | 0x0001_0040);
    assert_eq!(cmp(2, bits(1.0), 0x7F80_0001, 0) & 0x0001_0040, 0x0001_0040);
    assert_eq!(cmp(12, bits(1.0), bits(2.0), 0x0001_F000) & 0x0001_F000, 0);
}

#[test]
fn a_denormal_is_ordered_and_compares_by_value() {
    assert_eq!(cmp(2, 0x0000_0001, 0, 0) & C, 0, "a denormal is not zero");
    assert_eq!(cmp(4, 0x0000_0001, 0x007F_FFFF, 0) & C, C);
    assert_eq!(cmp(4, 0x80000001, 0, FS) & C, C);
    assert_eq!(cmp(4, 0x007F_FFFF, 0x0080_0000, 0) & C, C);
}

#[test]
fn an_enabled_cause_raises_before_the_result_is_written() {
    let mut e = Psp::new();
    e.setf(1, bits(1.0));
    e.setf(2, bits(3.0));
    e.setf(3, 0x1234);
    e.setfcr(0x0000_0080);
    let out = e.run(s_op(DIV, 2, 1, 3), NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::FPE.code()));
    assert_eq!(e.f(3), 0x1234, "no register write");
}

fn branch(kind: u32, fcr: u32, slot_taken: u32) -> (u64, u32) {
    let mut e = Psp::new();
    e.setfcr(fcr);
    let out = e.run((0x11 << 26) | (0x08 << 21) | (kind << 16) | 4, slot_taken);
    (out.next, e.gpr(10))
}

#[test]
fn branches_on_the_condition_and_likely_forms_annul() {
    let slot = (0x09 << 26) | (10 << 16) | 7;
    let target = u64::from(PC) + 4 + 16;
    let fall = u64::from(PC) + 8;
    assert_eq!(branch(0, 0, slot), (target, 7), "bc1f on false");
    assert_eq!(branch(0, C, slot), (fall, 7), "bc1f on true runs the slot");
    assert_eq!(branch(1, C, slot), (target, 7), "bc1t on true");
    assert_eq!(branch(1, 0, slot), (fall, 7), "bc1t on false runs the slot");
    assert_eq!(branch(2, 0, slot), (target, 7), "bc1fl taken runs the slot");
    assert_eq!(
        branch(2, C, slot),
        (fall, 0),
        "bc1fl not taken annuls the slot"
    );
    assert_eq!(branch(3, C, slot), (target, 7), "bc1tl taken runs the slot");
    assert_eq!(
        branch(3, 0, slot),
        (fall, 0),
        "bc1tl not taken annuls the slot"
    );
}

#[test]
fn a_compare_feeds_a_branch() {
    let mut e = Psp::new();
    e.setf(1, bits(1.0));
    e.setf(2, bits(1.0));
    e.run(s_op(0x32, 2, 1, 0), NOP);
    let out = e.run(0x4501_0004, NOP);
    assert_eq!(out.next, u64::from(PC) + 4 + 16);
    e.setf(2, QNAN);
    e.run(s_op(0x32, 2, 1, 0), NOP);
    let out = e.run(0x4501_0004, NOP);
    assert_eq!(out.next, u64::from(PC) + 8, "NaN is never equal");
}

#[test]
fn a_branch_on_the_condition_is_refused_in_a_delay_slot() {
    let beq = (0x04 << 26) | 1;
    assert!(lift::lift(PC, beq, 0x4500_0001).is_err());
}

#[test]
fn single_precision_arithmetic_leaves_other_registers_alone() {
    let mut e = Psp::new();
    e.setf(1, bits(1.0));
    e.setf(2, bits(2.0));
    e.setf(4, 0xAAAA_AAAA);
    e.run(s_op(ADD, 2, 1, 3), NOP);
    assert_eq!(
        (e.f(1), e.f(2), e.f(3), e.f(4)),
        (bits(1.0), bits(2.0), bits(3.0), 0xAAAA_AAAA)
    );
    e.run(s_op(ADD, 2, 1, 1), NOP);
    assert_eq!(e.f(1), bits(3.0), "the destination may be a source");
}
