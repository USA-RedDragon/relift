//! Known answers for the SH-4 FPSCR modes that SingleStepTests sh4 does
//! not cover, on the `relift-ir` interpreter: the suite only has RM = 00
//! (round to nearest) and its generator never flushes denormals, so round
//! to zero (RM = 01) and DN = 1 are checked here, each against round to
//! nearest and DN = 0 on the same operands, with the run-time mode guard
//! and the FPU disabled exception.
//!
//! Every expected value is the exact result (a rational, the operands
//! being exact) rounded as IEEE 754 says: to nearest even, or toward zero,
//! which is the nearest-even result one unit smaller in magnitude whenever
//! that one is above the exact value; an overflow of finite operands is
//! infinity to nearest and the largest finite number toward zero. DN = 1
//! (the manual's "denormalized number treated as zero") reads a denormal
//! operand as a zero of its sign and writes a denormal result as a zero
//! of its sign. The values were worked out with exact rational arithmetic.

use relift_cpu_sh::{
    FPSCR_MODE, FPU_DISABLED, Options, SLOT_FPU_DISABLED, Variant, lift_bytes, regs,
};
use relift_ir::interp::{self, Devices, Error, Fault, GuestMemory, Intrinsics, Outcome, State};
use relift_ir::{Endian, Flow, IoMap, Reg};

/// FPSCR.RM = 01: round to zero.
const RZ: u32 = 1;
/// FPSCR.DN: denormals are zero.
const DN: u32 = 1 << 18;
/// FPSCR.PR: double precision.
const PR: u32 = 1 << 19;

struct Mem;

impl GuestMemory for Mem {
    fn read(&mut self, _addr: u64, buf: &mut [u8]) -> Result<(), Fault> {
        buf.fill(0);
        Ok(())
    }

    fn write(&mut self, _addr: u64, _data: &[u8]) -> Result<(), Fault> {
        Ok(())
    }
}

struct Dev;

impl Devices for Dev {
    fn tick(&mut self, _cycles: u64) {}

    fn map(&self) -> &IoMap {
        static MAP: IoMap = IoMap::memory();
        &MAP
    }

    fn io_read(&mut self, m: &mut dyn GuestMemory, addr: u64, b: &mut [u8]) -> Result<(), Fault> {
        m.read(addr, b)
    }

    fn io_write(&mut self, m: &mut dyn GuestMemory, addr: u64, d: &[u8]) -> Result<(), Fault> {
        m.write(addr, d)
    }

    fn sync(
        &mut self,
        _s: &mut State,
        _m: &mut dyn GuestMemory,
        _n: u64,
    ) -> Result<Option<u64>, Error> {
        Ok(None)
    }
}

struct NoCalls;

impl Intrinsics for NoCalls {
    fn call(&mut self, name: &'static str, _args: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// Runs `words` (an instruction and the word after it) at 0x1000, lifted
/// for FPSCR `lifted`, on a state with FPSCR `fpscr` and the registers
/// `init`.
fn exec(words: [u16; 2], lifted: u32, fpscr: u32, init: &[(Reg, u32)]) -> (State, Outcome) {
    let mut o = Options::new(IoMap::memory(), Variant::Sh4);
    o.endian = Some(Endian::Little);
    o.fpscr = lifted;
    let mut bytes = words[0].to_le_bytes().to_vec();
    bytes.extend(words[1].to_le_bytes());
    let l = lift_bytes(&bytes, 0x1000, &o).expect("lifts");
    let mut st = State::new(regs::SH4_DECLS.len());
    st.regs[regs::FPSCR.index()] = u128::from(fpscr);
    for (r, v) in init {
        st.regs[r.index()] = u128::from(*v);
    }
    let out =
        interp::run_verified(&l.block, &mut st, &mut Mem, &mut NoCalls, &mut Dev).expect("runs");
    (st, out)
}

/// Runs `word` with FPSCR `fpscr` and gives register `out`.
fn run(word: u16, fpscr: u32, init: &[(Reg, u32)], out: Reg) -> u32 {
    let (st, o) = exec([word, 0x0009], fpscr, fpscr, init);
    assert!(
        !matches!(o.flow, Flow::Trap(_)),
        "{word:#06x}: {:?}",
        o.flow
    );
    st.regs[out.index()] as u32
}

fn fr(n: u16) -> Reg {
    regs::fr(n)
}

/// A single operation `FRn op FRm` (n = 0, m = 1) in every RM and DN mode:
/// `want` is the result for RM = 00 and 01, with DN = 0 and DN = 1.
fn single(word: u16, a: u32, b: u32, want: [[u32; 2]; 2]) {
    for (dn, w) in want.iter().enumerate() {
        for (rm, x) in w.iter().enumerate() {
            let fpscr = rm as u32 | if dn == 1 { DN } else { 0 };
            let got = run(word, fpscr, &[(fr(0), a), (fr(1), b)], fr(0));
            assert_eq!(
                got, *x,
                "{word:#06x} {a:#x} {b:#x} rm{rm} dn{dn}: {got:#x}, want {x:#x}"
            );
        }
    }
}

/// A double operation `DR0 op DR2` with PR = 1: `want` for RM = 00 and 01.
fn double(word: u16, a: u64, b: u64, want: [u64; 2]) {
    for (rm, x) in want.iter().enumerate() {
        let fpscr = PR | rm as u32;
        let init = [
            (fr(0), (a >> 32) as u32),
            (fr(1), a as u32),
            (fr(2), (b >> 32) as u32),
            (fr(3), b as u32),
        ];
        let (st, o) = exec([word, 0x0009], fpscr, fpscr, &init);
        assert!(!matches!(o.flow, Flow::Trap(_)));
        let got = (st.regs[fr(0).index()] as u64) << 32 | st.regs[fr(1).index()] as u64;
        assert_eq!(
            got, *x,
            "{word:#06x} {a:#x} {b:#x} rm{rm}: {got:#x}, want {x:#x}"
        );
    }
}

/// 1 + (2^-24 + 2^-47): the exact sum is just above the halfway point
/// between 1 and its successor, so nearest gives 1 + 2^-23 and zero gives
/// 1; the same negated for FSUB of a negative 1.
#[test]
fn add_and_sub_round_for_rm() {
    let same = |rn, rz| [[rn, rz], [rn, rz]];
    single(
        0xF010,
        0x3F80_0000,
        0x3380_0001,
        same(0x3F80_0001, 0x3F80_0000),
    );
    single(
        0xF011,
        0xBF80_0000,
        0x3380_0001,
        same(0xBF80_0001, 0xBF80_0000),
    );
}

/// The largest single doubled overflows: infinity to nearest, the largest
/// finite single toward zero.
#[test]
fn overflow_toward_zero_is_the_largest_finite() {
    let same = |rn, rz| [[rn, rz], [rn, rz]];
    single(
        0xF010,
        0x7F7F_FFFF,
        0x7F7F_FFFF,
        same(0x7F80_0000, 0x7F7F_FFFF),
    );
}

/// 2 / 3 = 0.101010...b: the bits after the 24th are 1010..., above half,
/// so nearest rounds up (0x3F2AAAAB) and zero truncates (0x3F2AAAAA); and
/// (1 + 1/3)^2 for FMUL, exactly 0x3FE38E39 plus more than half a unit.
#[test]
fn mul_and_div_round_for_rm() {
    let same = |rn, rz| [[rn, rz], [rn, rz]];
    single(
        0xF013,
        0x4000_0000,
        0x4040_0000,
        same(0x3F2A_AAAB, 0x3F2A_AAAA),
    );
    single(
        0xF013,
        0xC000_0000,
        0x4040_0000,
        same(0xBF2A_AAAB, 0xBF2A_AAAA),
    );
    single(
        0xF012,
        0x3FAA_AAAB,
        0x3FAA_AAAB,
        same(0x3FE3_8E3A, 0x3FE3_8E39),
    );
}

/// 2^-126 times 1/2 is the denormal 2^-127 (0x00400000), exact in every
/// rounding: DN = 1 writes it as a zero of its sign.
#[test]
fn dn_flushes_a_denormal_result() {
    single(
        0xF012,
        0x0080_0000,
        0x3F00_0000,
        [[0x0040_0000, 0x0040_0000], [0, 0]],
    );
    single(
        0xF012,
        0x8080_0000,
        0x3F00_0000,
        [[0x8040_0000, 0x8040_0000], [0x8000_0000, 0x8000_0000]],
    );
}

/// A denormal operand: 2^-127 + 0 is 2^-127 with DN = 0 and +0 with DN = 1,
/// and FCMP/EQ of 2^-127 against +0 is false with DN = 0 and true with
/// DN = 1 (both read as zeros).
#[test]
fn dn_reads_a_denormal_operand_as_zero() {
    single(
        0xF010,
        0x0040_0000,
        0x0000_0000,
        [[0x0040_0000, 0x0040_0000], [0, 0]],
    );
    let t = |fpscr| run(0xF014, fpscr, &[(fr(0), 0x0040_0000), (fr(1), 0)], regs::T);
    assert_eq!((t(0), t(RZ), t(DN), t(DN | RZ)), (0, 0, 1, 1));
}

/// sqrt(5) = 2.2360679774997896...: 0x400F1BBC is below it and
/// 0x400F1BBD the nearest; sqrt(10) likewise 0x404A62C1 and 0x404A62C2.
#[test]
fn sqrt_rounds_for_rm() {
    for (x, rn, rz) in [
        (0x40A0_0000, 0x400F_1BBD, 0x400F_1BBC),
        (0x4120_0000, 0x404A_62C2, 0x404A_62C1),
    ] {
        assert_eq!(run(0xF06D, 0, &[(fr(0), x)], fr(0)), rn);
        assert_eq!(run(0xF06D, RZ, &[(fr(0), x)], fr(0)), rz);
    }
}

/// FLOAT of 2^31 - 1 needs 31 bits: nearest gives 2^31 (0x4F000000), zero
/// gives 2^31 - 2^7 (0x4EFFFFFF). FCNVDS of 1 + 2^-24 + 2^-52 (just above
/// half a single unit) gives 1 + 2^-23 to nearest and 1 toward zero.
#[test]
fn conversions_round_for_rm() {
    let float = |fpscr| run(0xF02D, fpscr, &[(regs::FPUL, 0x7FFF_FFFF)], fr(0));
    assert_eq!((float(0), float(RZ)), (0x4F00_0000, 0x4EFF_FFFF));
    let cnv = |fpscr| {
        run(
            0xF0BD,
            PR | fpscr,
            &[(fr(0), 0x3FF0_0000), (fr(1), 0x1000_0001)],
            regs::FPUL,
        )
    };
    assert_eq!((cnv(0), cnv(RZ)), (0x3F80_0001, 0x3F80_0000));
}

/// Double: 1 + (2^-53 + 2^-105) just above half a unit; 1 / 10, whose
/// binary expansion 1.1001 1001... rounds up to nearest; sqrt(2); and the
/// largest double doubled.
#[test]
fn double_ops_round_for_rm() {
    double(
        0xF020,
        0x3FF0_0000_0000_0000,
        0x3CA0_0000_0000_0001,
        [0x3FF0_0000_0000_0001, 0x3FF0_0000_0000_0000],
    );
    double(
        0xF023,
        0x3FF0_0000_0000_0000,
        0x4024_0000_0000_0000,
        [0x3FB9_9999_9999_999A, 0x3FB9_9999_9999_9999],
    );
    double(
        0xF023,
        0xBFF0_0000_0000_0000,
        0x4024_0000_0000_0000,
        [0xBFB9_9999_9999_999A, 0xBFB9_9999_9999_9999],
    );
    double(
        0xF022,
        0x7FEF_FFFF_FFFF_FFFF,
        0x4000_0000_0000_0000,
        [0x7FF0_0000_0000_0000, 0x7FEF_FFFF_FFFF_FFFF],
    );
    double(
        0xF06D,
        0x4000_0000_0000_0000,
        0,
        [0x3FF6_A09E_667F_3BCD, 0x3FF6_A09E_667F_3BCC],
    );
}

/// FMAC rounds once: 3 x 0x3EAAAAAB - 1 is exactly 2^-25 (0x33000000),
/// where a rounded product (1.0) would give 0.
#[test]
fn fmac_rounds_once() {
    for fpscr in [0, RZ] {
        let got = run(
            0xF21E,
            fpscr,
            &[
                (fr(0), 0x4040_0000),
                (fr(1), 0x3EAA_AAAB),
                (fr(2), 0xBF80_0000),
            ],
            fr(2),
        );
        assert_eq!(got, 0x3300_0000);
    }
}

/// An invalid operation gives the SH-4's default qNaN, 0x7FBFFFFF; FTRC
/// gives 0x80000000 for a NaN and saturates out of range.
#[test]
fn nan_and_ftrc_rules() {
    for fpscr in [0, RZ, DN] {
        let inf = run(
            0xF010,
            fpscr,
            &[(fr(0), 0x7F80_0000), (fr(1), 0xFF80_0000)],
            fr(0),
        );
        assert_eq!(inf, 0x7FBF_FFFF);
        assert_eq!(
            run(0xF013, fpscr, &[(fr(0), 0), (fr(1), 0)], fr(0)),
            0x7FBF_FFFF
        );
    }
    let ftrc = |x| run(0xF03D, 0, &[(fr(0), x)], regs::FPUL);
    assert_eq!(ftrc(0x7FC0_0000), 0x8000_0000);
    assert_eq!(ftrc(0x5015_02F9), 0x7FFF_FFFF);
    assert_eq!(ftrc(0xD015_02F9), 0x8000_0000);
    assert_eq!(ftrc(0xC07F_FFFF), 0xFFFF_FFFD);
}

/// A block lifted for one FPSCR mode leaves before any effect when FPSCR
/// holds another (each of SZ, PR, DN and RM), and SR.FD gives the FPU
/// disabled exception; changing FR alone keeps the block.
#[test]
fn mode_guard_and_fpu_disabled() {
    for other in [1 << 20, PR, DN, RZ] {
        let (st, o) = exec([0xF010, 0x0009], 0, other, &[(fr(0), 0x3F80_0000)]);
        assert_eq!(o.flow, Flow::Trap(FPSCR_MODE));
        assert_eq!(st.regs[fr(0).index()], 0x3F80_0000);
    }
    let (_, o) = exec([0xF010, 0x0009], 0, 1 << 21, &[]);
    assert!(!matches!(o.flow, Flow::Trap(_)));
    let (_, o) = exec([0xF010, 0x0009], 0, 0, &[(regs::FD, 1)]);
    assert_eq!(o.flow, Flow::Trap(FPU_DISABLED));
}

/// An FPU instruction in a delay slot with SR.FD set: the block leaves for
/// the slot FPU disabled exception before the branch's effects (BSR keeps
/// PR).
#[test]
fn slot_fpu_disabled_is_checked_before_the_branch() {
    let (st, o) = exec([0xB010, 0xF010], 0, 0, &[(regs::FD, 1), (regs::PR, 0x1234)]);
    assert_eq!(o.flow, Flow::Trap(SLOT_FPU_DISABLED));
    assert_eq!(st.regs[regs::PR.index()], 0x1234);
    let (st, o) = exec([0xB010, 0xF010], 0, 0, &[(regs::PR, 0x1234)]);
    assert!(!matches!(o.flow, Flow::Trap(_)));
    assert_eq!(st.regs[regs::PR.index()], 0x1004);
}
