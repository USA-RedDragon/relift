//! The R5900 profile on the IR interpreter: its decode table, the 128-bit
//! register file and the `int` and `mmi` templates, with known answers.
//!
//! The answers are hand-worked from the EE Core Instruction Set Manual's
//! definitions. Where a reference interpreter gives a result the manual
//! does not (the PHMSBH odd words, the divide corner cases, QFSRV's
//! funnel), the case says so; `.work/design/ps2-ee.md` lists the cases
//! where the model and that interpreter differ (PMADDW, PMSUBW).

use relift_cpu_mips::r5900::decode::{self, Encoding};
use relift_cpu_mips::r5900::lift::{self, EXC_GUARD, Exc, has_template};
use relift_cpu_mips::r5900::regs;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};
use relift_ir::{Flow, Width};

const PC: u32 = 0x0010_0000;

fn special(rs: u32, rt: u32, rd: u32, sa: u32, funct: u32) -> u32 {
    (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct
}

fn i_type(op: u32, rs: u32, rt: u32, imm: u16) -> u32 {
    (op << 26) | (rs << 21) | (rt << 16) | u32::from(imm)
}

/// An MMI word: opcode 0x1C, `sub` in the sa field, `funct` the low six
/// bits (0x08 MMI0, 0x28 MMI1, 0x09 MMI2, 0x29 MMI3, or the instruction's
/// own funct).
fn mmi(rs: u32, rt: u32, rd: u32, sub: u32, funct: u32) -> u32 {
    (0x1C << 26) | (rs << 21) | (rt << 16) | (rd << 11) | (sub << 6) | funct
}
fn mmi0(sub: u32) -> u32 {
    mmi(1, 2, 3, sub, 0x08)
}
fn mmi1(sub: u32) -> u32 {
    mmi(1, 2, 3, sub, 0x28)
}
fn mmi2(sub: u32) -> u32 {
    mmi(1, 2, 3, sub, 0x09)
}
fn mmi3(sub: u32) -> u32 {
    mmi(1, 2, 3, sub, 0x29)
}

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

/// The machine before and after one instruction.
#[derive(Clone, Default)]
struct M {
    gpr: [u128; 32],
    hi: u64,
    lo: u64,
    hi1: u64,
    lo1: u64,
    sa: u32,
}

impl M {
    fn with(regs: &[(usize, u128)]) -> M {
        let mut m = M::default();
        for &(n, v) in regs {
            m.gpr[n] = v;
        }
        m
    }
    fn hilo(mut self, hi: u128, lo: u128) -> M {
        self.hi = hi as u64;
        self.hi1 = (hi >> 64) as u64;
        self.lo = lo as u64;
        self.lo1 = (lo >> 64) as u64;
        self
    }
    fn hi128(&self) -> u128 {
        (u128::from(self.hi1) << 64) | u128::from(self.hi)
    }
    fn lo128(&self) -> u128 {
        (u128::from(self.lo1) << 64) | u128::from(self.lo)
    }
}

/// Runs `word` from `m`; gives the machine after it, or the guard code it
/// left with.
fn run(word: u32, m: &M) -> Result<M, u32> {
    let l = lift::lift(PC, word, 0).expect("lifts");
    l.block.verify().expect("verifies");
    let mut st = State::new(regs::regs().len());
    for n in 0..32u8 {
        st.regs[regs::gpr(n).index()] = m.gpr[n as usize];
    }
    st.regs[regs::HI.index()] = u128::from(m.hi);
    st.regs[regs::LO.index()] = u128::from(m.lo);
    st.regs[regs::HI1.index()] = u128::from(m.hi1);
    st.regs[regs::LO1.index()] = u128::from(m.lo1);
    st.regs[regs::SA.index()] = u128::from(m.sa);
    let mut mem = FlatMemory {
        base: 0,
        bytes: Vec::new(),
    };
    let out = interp::run(&l.block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
    if let Flow::Trap(code) = out.flow {
        return Err(code);
    }
    assert_eq!(out.next, u64::from(PC) + 4);
    let mut r = M::default();
    for n in 0..32u8 {
        r.gpr[n as usize] = st.regs[regs::gpr(n).index()];
    }
    r.hi = st.regs[regs::HI.index()] as u64;
    r.lo = st.regs[regs::LO.index()] as u64;
    r.hi1 = st.regs[regs::HI1.index()] as u64;
    r.lo1 = st.regs[regs::LO1.index()] as u64;
    r.sa = st.regs[regs::SA.index()] as u32;
    assert_eq!(r.gpr[0], 0, "r0 stays 0");
    Ok(r)
}

/// `rd` (r3) after `word` with rs = r1 = `a` and rt = r2 = `b`.
fn rd(word: u32, a: u128, b: u128) -> u128 {
    run(word, &M::with(&[(1, a), (2, b)]))
        .expect("no exception")
        .gpr[3]
}

/// 128 bits from words, word 0 first.
fn w4(w: [u32; 4]) -> u128 {
    w.iter()
        .enumerate()
        .fold(0, |a, (i, &x)| a | (u128::from(x) << (32 * i)))
}
/// 128 bits from halfwords, halfword 0 first.
fn h8(h: [u16; 8]) -> u128 {
    h.iter()
        .enumerate()
        .fold(0, |a, (i, &x)| a | (u128::from(x) << (16 * i)))
}
/// 128 bits from bytes, byte 0 first.
fn b16(b: [u8; 16]) -> u128 {
    u128::from_le_bytes(b)
}

const UPPER: u128 = 0xDEAD_BEEF_0123_4567_0000_0000_0000_0000;

// ---- the register file and the decode table

#[test]
fn register_file_is_128_bit() {
    let f = regs::regs();
    for i in 0..32 {
        assert_eq!(f.width(regs::gpr(i)), Width::W128);
    }
    for r in [regs::HI, regs::LO, regs::HI1, regs::LO1] {
        assert_eq!(f.width(r), Width::W64);
    }
    assert_eq!(f.width(regs::SA), Width::W32);
}

#[test]
fn decodes_r5900_words() {
    for (w, e) in [
        (0x0000_0000, Encoding::Sll),
        (special(1, 2, 3, 0, 0x18), Encoding::Mult),
        (special(1, 2, 0, 0, 0x19), Encoding::Multu),
        (special(1, 2, 3, 0, 0x0A), Encoding::Movz),
        (special(1, 2, 3, 0, 0x0B), Encoding::Movn),
        (special(0, 0, 3, 0, 0x28), Encoding::Mfsa),
        (special(1, 0, 0, 0, 0x29), Encoding::Mtsa),
        (i_type(1, 1, 0x18, 3), Encoding::Mtsab),
        (i_type(1, 1, 0x19, 3), Encoding::Mtsah),
        (i_type(0x33, 1, 0, 0), Encoding::Pref),
        (mmi(1, 2, 3, 0, 0x00), Encoding::Madd),
        (mmi(1, 2, 3, 0, 0x04), Encoding::Plzcw),
        (mmi(1, 2, 3, 0, 0x18), Encoding::Mult1),
        (mmi0(0), Encoding::Paddw),
        (mmi1(27), Encoding::Qfsrv),
        (mmi2(18), Encoding::Pand),
        (mmi3(18), Encoding::Por),
        (mmi(1, 2, 3, 3, 0x30), Encoding::PmfhlLh),
        (i_type(0x37, 1, 2, 0), Encoding::Ld),
        (i_type(0x16, 1, 0, 4), Encoding::Blezl),
    ] {
        assert_eq!(decode::decode(w), Some(e), "{w:#010x}");
    }
    for (w, what) in [
        (special(1, 2, 0, 0, 0x1C), "DMULT"),
        (special(1, 2, 0, 0, 0x1E), "DDIV"),
        (i_type(0x30, 1, 2, 0), "LL"),
        (i_type(0x38, 1, 2, 0), "SC"),
        (
            mmi(1, 2, 3, 0, 0x02),
            "MUL (SPECIAL2 slot the MMI leaves empty)",
        ),
        (mmi0(11), "an empty MMI0 slot"),
        (mmi(1, 2, 3, 5, 0x30), "PMFHL with fmt 5"),
        (mmi(1, 2, 3, 1, 0x31), "PMTHL with fmt 1"),
    ] {
        assert_eq!(decode::decode(w), None, "{what} {w:#010x}");
    }
}

#[test]
fn every_int_and_mmi_encoding_has_a_template() {
    let mut n = 0;
    for &(e, _, _, class) in decode::forms() {
        if class == "int" || class == "mmi" {
            assert!(has_template(e), "{}", e.name());
            n += 1;
        }
    }
    assert_eq!(n, 156);
}

// ---- 64-bit instructions keep the upper half

#[test]
fn integer_ops_keep_bits_127_to_64() {
    let r = run(
        special(1, 2, 3, 0, 0x2D),
        &M::with(&[(1, 5), (2, 7), (3, UPPER | 0x1234)]),
    )
    .unwrap();
    assert_eq!(r.gpr[3], UPPER | 12, "DADDU");
    let r = run(
        special(0, 2, 3, 4, 0x00),
        &M::with(&[(2, UPPER | 0x8000_0001), (3, UPPER)]),
    )
    .unwrap();
    assert_eq!(
        r.gpr[3],
        UPPER | 0x0000_0000_0000_0010,
        "SLL drops bit 31 and keeps rd's upper half"
    );
    let r = run(
        special(1, 2, 3, 0, 0x21),
        &M::with(&[(1, UPPER | 0x7FFF_FFFF), (2, 1)]),
    )
    .unwrap();
    assert_eq!(
        r.gpr[3], 0xFFFF_FFFF_8000_0000,
        "ADDU sign-extends; rd's upper half was 0"
    );
    let r = run(i_type(0x0F, 0, 3, 0x8000), &M::with(&[(3, UPPER)])).unwrap();
    assert_eq!(r.gpr[3], UPPER | 0xFFFF_FFFF_8000_0000, "LUI");
}

#[test]
fn add_overflow_traps_and_writes_nothing() {
    let e = run(
        special(1, 2, 3, 0, 0x20),
        &M::with(&[(1, 0x7FFF_FFFF), (2, 1), (3, 9)]),
    );
    assert_eq!(e.err(), Some(EXC_GUARD + Exc::Ov.code()));
    let e = run(
        special(1, 2, 3, 0, 0x2C),
        &M::with(&[(1, 0x7FFF_FFFF_FFFF_FFFF), (2, 1)]),
    );
    assert_eq!(e.err(), Some(EXC_GUARD + Exc::Ov.code()), "DADD");
}

#[test]
fn movn_movz() {
    let m = M::with(&[(1, 0x55), (2, 0), (3, UPPER | 9)]);
    assert_eq!(
        run(special(1, 2, 3, 0, 0x0A), &m).unwrap().gpr[3],
        UPPER | 0x55,
        "MOVZ moves"
    );
    assert_eq!(
        run(special(1, 2, 3, 0, 0x0B), &m).unwrap().gpr[3],
        UPPER | 9,
        "MOVN does not"
    );
}

// ---- multiply and divide, both pipelines

#[test]
fn mult_writes_hi_lo_and_rd() {
    // -3 * 0x40000001 = -0xC0000003 = 0xFFFFFFFF_3FFFFFFD
    let r = run(
        special(1, 2, 3, 0, 0x18),
        &M::with(&[(1, 0xFFFF_FFFD), (2, 0x4000_0001)]),
    )
    .unwrap();
    assert_eq!(r.lo, 0x0000_0000_3FFF_FFFD);
    assert_eq!(r.hi, 0xFFFF_FFFF_FFFF_FFFF);
    assert_eq!(r.gpr[3], 0x3FFF_FFFD);
    assert_eq!((r.hi1, r.lo1), (0, 0), "pipeline 1 untouched");
    // MULTU 0xFFFFFFFF^2 = 0xFFFFFFFE_00000001; both halves sign-extended
    let r = run(
        special(1, 2, 3, 0, 0x19),
        &M::with(&[(1, 0xFFFF_FFFF), (2, 0xFFFF_FFFF)]),
    )
    .unwrap();
    assert_eq!(r.lo, 1);
    assert_eq!(r.hi, 0xFFFF_FFFF_FFFF_FFFE);
    assert_eq!(r.gpr[3], 1);
    // MULT1 goes to pipeline 1
    let r = run(
        mmi(1, 2, 3, 0, 0x18),
        &M::with(&[(1, 0x10000), (2, 0x30000)]),
    )
    .unwrap();
    assert_eq!((r.hi1, r.lo1, r.gpr[3]), (3, 0, 0));
    assert_eq!((r.hi, r.lo), (0, 0));
}

#[test]
fn div_corner_cases() {
    let div = |f: u32, a: u128, b: u128| {
        let r = run(special(1, 2, 0, 0, f), &M::with(&[(1, a), (2, b)])).unwrap();
        (r.lo, r.hi)
    };
    assert_eq!(
        div(0x1A, 7, 0xFFFF_FFFE),
        (0xFFFF_FFFF_FFFF_FFFD, 1),
        "7 / -2"
    );
    assert_eq!(
        div(0x1A, 0xFFFF_FFF9, 2),
        (0xFFFF_FFFF_FFFF_FFFD, 0xFFFF_FFFF_FFFF_FFFF),
        "-7 / 2"
    );
    assert_eq!(
        div(0x1A, 0x8000_0000, 0xFFFF_FFFF),
        (0xFFFF_FFFF_8000_0000, 0),
        "MIN / -1"
    );
    assert_eq!(div(0x1A, 5, 0), (0xFFFF_FFFF_FFFF_FFFF, 5), "5 / 0");
    assert_eq!(
        div(0x1A, 0xFFFF_FFFB, 0),
        (1, 0xFFFF_FFFF_FFFF_FFFB),
        "-5 / 0"
    );
    assert_eq!(
        div(0x1B, 0xFFFF_FFFB, 0),
        (0xFFFF_FFFF_FFFF_FFFF, 0xFFFF_FFFF_FFFF_FFFB),
        "DIVU by 0"
    );
    assert_eq!(div(0x1B, 0xFFFF_FFFF, 2), (0x7FFF_FFFF, 1), "DIVU");
    // DIV1 and DIVU1 into pipeline 1
    let r = run(mmi(1, 2, 0, 0, 0x1A), &M::with(&[(1, 100), (2, 7)])).unwrap();
    assert_eq!((r.lo1, r.hi1, r.lo, r.hi), (14, 2, 0, 0));
    let r = run(mmi(1, 2, 0, 0, 0x1B), &M::with(&[(1, 0x8000_0000), (2, 0)])).unwrap();
    assert_eq!(
        (r.lo1, r.hi1),
        (0xFFFF_FFFF_FFFF_FFFF, 0xFFFF_FFFF_8000_0000)
    );
}

#[test]
fn madd_accumulates_hi_lo() {
    // HI:LO = 0x00000001_FFFFFFFF, + 2 * 3 = 0x00000002_00000005
    let m = M::with(&[(1, 2), (2, 3)]).hilo(1, 0xFFFF_FFFF);
    let r = run(mmi(1, 2, 3, 0, 0x00), &m).unwrap();
    assert_eq!((r.hi, r.lo, r.gpr[3]), (2, 5, 5));
    // MADDU1 uses pipeline 1: 0xFFFFFFFF * 0xFFFFFFFF + 0
    let r = run(
        mmi(1, 2, 3, 0, 0x21),
        &M::with(&[(1, 0xFFFF_FFFF), (2, 0xFFFF_FFFF)]),
    )
    .unwrap();
    assert_eq!((r.hi1, r.lo1, r.gpr[3]), (0xFFFF_FFFF_FFFF_FFFE, 1, 1));
    assert_eq!((r.hi, r.lo), (0, 0));
}

#[test]
fn hi1_lo1_moves() {
    let r = run(mmi(1, 0, 0, 0, 0x11), &M::with(&[(1, UPPER | 0x77)])).unwrap();
    assert_eq!(r.hi1, 0x77, "MTHI1 takes the low 64 bits");
    let r = run(mmi(1, 0, 0, 0, 0x13), &M::with(&[(1, 0x66)])).unwrap();
    assert_eq!(r.lo1, 0x66, "MTLO1");
    let mut m = M::with(&[(3, UPPER)]);
    m.hi1 = 0xAA;
    m.lo1 = 0xBB;
    assert_eq!(
        run(mmi(0, 0, 3, 0, 0x10), &m).unwrap().gpr[3],
        UPPER | 0xAA,
        "MFHI1"
    );
    assert_eq!(
        run(mmi(0, 0, 3, 0, 0x12), &m).unwrap().gpr[3],
        UPPER | 0xBB,
        "MFLO1"
    );
}

// ---- SA and QFSRV

#[test]
fn sa_moves() {
    let r = run(i_type(1, 1, 0x18, 0x0005), &M::with(&[(1, 0x0C)])).unwrap();
    assert_eq!(r.sa, 0x09, "MTSAB: (0xC ^ 5) & 15");
    let r = run(i_type(1, 1, 0x19, 0x0001), &M::with(&[(1, 0x06)])).unwrap();
    assert_eq!(r.sa, 0x0E, "MTSAH: ((6 ^ 1) & 7) * 2");
    let r = run(
        special(1, 0, 0, 0, 0x29),
        &M::with(&[(1, 0x1234_5678_0000_0003)]),
    )
    .unwrap();
    assert_eq!(r.sa, 3, "MTSA");
    let mut m = M::with(&[(3, UPPER)]);
    m.sa = 0xA;
    assert_eq!(
        run(special(0, 0, 3, 0, 0x28), &m).unwrap().gpr[3],
        UPPER | 0xA,
        "MFSA"
    );
}

#[test]
fn qfsrv_funnel_shifts_rs_rt_right_by_sa_bytes() {
    let a = 0x1F1E_1D1C_1B1A_1918_1716_1514_1312_1110u128;
    let b = 0x0F0E_0D0C_0B0A_0908_0706_0504_0302_0100u128;
    let q = |sa: u32| {
        let mut m = M::with(&[(1, a), (2, b)]);
        m.sa = sa;
        run(mmi1(27), &m).unwrap().gpr[3]
    };
    assert_eq!(q(0), b);
    assert_eq!(q(1), 0x100F_0E0D_0C0B_0A09_0807_0605_0403_0201);
    assert_eq!(q(8), 0x1716_1514_1312_1110_0F0E_0D0C_0B0A_0908);
    assert_eq!(q(15), 0x1E1D_1C1B_1A19_1817_1615_1413_1211_100F);
}

// ---- MMI0

#[test]
fn mmi0_add_sub_compare() {
    let a = w4([1, 0xFFFF_FFFF, 0x8000_0000, 5]);
    let b = w4([2, 1, 0x8000_0000, 7]);
    assert_eq!(rd(mmi0(0), a, b), w4([3, 0, 0, 12]), "PADDW");
    assert_eq!(
        rd(mmi0(1), a, b),
        w4([0xFFFF_FFFF, 0xFFFF_FFFE, 0, 0xFFFF_FFFE]),
        "PSUBW"
    );
    assert_eq!(rd(mmi0(2), a, b), w4([0, 0, 0, 0]), "PCGTW");
    assert_eq!(rd(mmi0(2), b, a), w4([!0, !0, 0, !0]), "PCGTW reversed");
    assert_eq!(rd(mmi0(3), a, b), w4([2, 1, 0x8000_0000, 7]), "PMAXW");
    let ha = h8([0x7FFF, 0x8000, 1, 0xFFFF, 0, 2, 3, 4]);
    let hb = h8([1, 0xFFFF, 0xFFFF, 0xFFFF, 0, 2, 4, 3]);
    assert_eq!(
        rd(mmi0(4), ha, hb),
        h8([0x8000, 0x7FFF, 0, 0xFFFE, 0, 4, 7, 7]),
        "PADDH"
    );
    assert_eq!(
        rd(mmi0(5), ha, hb),
        h8([0x7FFE, 0x8001, 2, 0, 0, 0, 0xFFFF, 1]),
        "PSUBH"
    );
    assert_eq!(
        rd(mmi0(6), ha, hb),
        h8([!0, 0, !0, 0, 0, 0, 0, !0]),
        "PCGTH"
    );
    assert_eq!(
        rd(mmi0(7), ha, hb),
        h8([0x7FFF, 0xFFFF, 1, 0xFFFF, 0, 2, 4, 4]),
        "PMAXH"
    );
    let ba = b16([0x7F, 0x80, 0xFF, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13]);
    let bb = b16([1, 0xFF, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0x80]);
    assert_eq!(
        rd(mmi0(8), ba, bb),
        b16([0x80, 0x7F, 0, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 0x8D]),
        "PADDB"
    );
    assert_eq!(
        rd(mmi0(9), ba, bb),
        b16([0x7E, 0x81, 0xFE, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x8D]),
        "PSUBB"
    );
    assert_eq!(
        rd(mmi0(10), ba, bb),
        b16([
            0xFF, 0, 0, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF
        ]),
        "PCGTB"
    );
}

#[test]
fn mmi0_saturating() {
    let a = w4([0x7FFF_FFFF, 0x8000_0000, 0xFFFF_FFFF, 100]);
    let b = w4([1, 0xFFFF_FFFF, 0xFFFF_FFFF, 0xFFFF_FF9C]);
    assert_eq!(
        rd(mmi0(16), a, b),
        w4([0x7FFF_FFFF, 0x8000_0000, 0xFFFF_FFFE, 0]),
        "PADDSW"
    );
    assert_eq!(
        rd(mmi0(17), a, b),
        w4([0x7FFF_FFFE, 0x8000_0001, 0, 200]),
        "PSUBSW"
    );
    assert_eq!(
        rd(mmi0(17), b, a),
        w4([0x8000_0002, 0x7FFF_FFFF, 0, 0xFFFF_FF38]),
        "PSUBSW reversed"
    );
    let ha = h8([0x7FFF, 0x8000, 0x4000, 0xC000, 0, 1, 0x7FFF, 0x8000]);
    let hb = h8([1, 0xFFFF, 0x4000, 0xC000, 0, 0xFFFF, 0x8000, 0x7FFF]);
    assert_eq!(
        rd(mmi0(20), ha, hb),
        h8([0x7FFF, 0x8000, 0x7FFF, 0x8000, 0, 0, 0xFFFF, 0xFFFF]),
        "PADDSH"
    );
    assert_eq!(
        rd(mmi0(21), ha, hb),
        h8([0x7FFE, 0x8001, 0, 0, 0, 2, 0x7FFF, 0x8000]),
        "PSUBSH"
    );
    let ba = b16([
        0x7F, 0x80, 0x40, 0xC0, 0, 1, 0x7F, 0x80, 0, 0, 0, 0, 0, 0, 0, 0,
    ]);
    let bb = b16([
        1, 0xFF, 0x40, 0xC0, 0, 0xFF, 0x80, 0x7F, 0, 0, 0, 0, 0, 0, 0, 0,
    ]);
    assert_eq!(
        rd(mmi0(24), ba, bb),
        b16([
            0x7F, 0x80, 0x7F, 0x80, 0, 0, 0xFF, 0xFF, 0, 0, 0, 0, 0, 0, 0, 0
        ]),
        "PADDSB"
    );
    assert_eq!(
        rd(mmi0(25), ba, bb),
        b16([0x7E, 0x81, 0, 0, 0, 2, 0x7F, 0x80, 0, 0, 0, 0, 0, 0, 0, 0]),
        "PSUBSB"
    );
}

#[test]
fn mmi0_extend_and_pack() {
    let a = w4([0xA0, 0xA1, 0xA2, 0xA3]);
    let b = w4([0xB0, 0xB1, 0xB2, 0xB3]);
    assert_eq!(rd(mmi0(18), a, b), w4([0xB0, 0xA0, 0xB1, 0xA1]), "PEXTLW");
    assert_eq!(rd(mmi0(19), a, b), w4([0xB0, 0xB2, 0xA0, 0xA2]), "PPACW");
    let ha = h8([0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7]);
    let hb = h8([0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7]);
    assert_eq!(
        rd(mmi0(22), ha, hb),
        h8([0xB0, 0xA0, 0xB1, 0xA1, 0xB2, 0xA2, 0xB3, 0xA3]),
        "PEXTLH"
    );
    assert_eq!(
        rd(mmi0(23), ha, hb),
        h8([0xB0, 0xB2, 0xB4, 0xB6, 0xA0, 0xA2, 0xA4, 0xA6]),
        "PPACH"
    );
    let ba = b16(core::array::from_fn(|i| 0xA0 + i as u8));
    let bb = b16(core::array::from_fn(|i| 0xB0 + i as u8));
    assert_eq!(
        rd(mmi0(26), ba, bb),
        b16([
            0xB0, 0xA0, 0xB1, 0xA1, 0xB2, 0xA2, 0xB3, 0xA3, 0xB4, 0xA4, 0xB5, 0xA5, 0xB6, 0xA6,
            0xB7, 0xA7
        ]),
        "PEXTLB"
    );
    assert_eq!(
        rd(mmi0(27), ba, bb),
        b16([
            0xB0, 0xB2, 0xB4, 0xB6, 0xB8, 0xBA, 0xBC, 0xBE, 0xA0, 0xA2, 0xA4, 0xA6, 0xA8, 0xAA,
            0xAC, 0xAE
        ]),
        "PPACB"
    );
    // 1-5-5-5: A=1, B=0x15, G=0x0A, R=0x1F
    let c = 0x8000 | (0x15 << 10) | (0x0A << 5) | 0x1F;
    assert_eq!(
        rd(mmi0(30), 0, w4([c, 0, 0xFFFF, 0])),
        w4([0x80A8_50F8, 0, 0x80F8_F8F8, 0]),
        "PEXT5"
    );
    assert_eq!(
        rd(mmi0(31), 0, w4([0x80A8_50F8, 0, 0xFFFF_FFFF, 0])),
        w4([c, 0, 0xFFFF, 0]),
        "PPAC5"
    );
}

// ---- MMI1

#[test]
fn mmi1_abs_compare_min() {
    let b = w4([0x8000_0000, 0xFFFF_FFFF, 5, 0]);
    assert_eq!(rd(mmi1(1), 0, b), w4([0x7FFF_FFFF, 1, 5, 0]), "PABSW");
    let hb = h8([0x8000, 0xFFFF, 5, 0, 0x8001, 1, 0x7FFF, 0xFFFE]);
    assert_eq!(
        rd(mmi1(5), 0, hb),
        h8([0x7FFF, 1, 5, 0, 0x7FFF, 1, 0x7FFF, 2]),
        "PABSH"
    );
    let a = w4([1, 0xFFFF_FFFF, 3, 4]);
    let b = w4([1, 1, 2, 5]);
    assert_eq!(rd(mmi1(2), a, b), w4([!0, 0, 0, 0]), "PCEQW");
    assert_eq!(rd(mmi1(3), a, b), w4([1, 0xFFFF_FFFF, 2, 4]), "PMINW");
    let ha = h8([1, 0x8000, 3, 4, 5, 6, 7, 8]);
    let hb = h8([1, 1, 2, 5, 5, 0, 0, 0]);
    assert_eq!(rd(mmi1(6), ha, hb), h8([!0, 0, 0, 0, !0, 0, 0, 0]), "PCEQH");
    assert_eq!(
        rd(mmi1(7), ha, hb),
        h8([1, 0x8000, 2, 4, 5, 0, 0, 0]),
        "PMINH"
    );
    assert_eq!(
        rd(mmi1(4), ha, hb),
        h8([0, 0x7FFF, 1, 0xFFFF, 10, 6, 7, 8]),
        "PADSBH"
    );
    let ba = b16([1, 2, 3, 4, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 9]);
    let bb = b16([1, 0, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 8]);
    assert_eq!(
        rd(mmi1(10), ba, bb),
        b16([
            0xFF, 0, 0xFF, 0, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0
        ]),
        "PCEQB"
    );
}

#[test]
fn mmi1_unsigned_saturating_and_extend() {
    let a = w4([0xFFFF_FFFF, 1, 5, 0x8000_0000]);
    let b = w4([1, 2, 5, 0x8000_0000]);
    assert_eq!(
        rd(mmi1(16), a, b),
        w4([0xFFFF_FFFF, 3, 10, 0xFFFF_FFFF]),
        "PADDUW"
    );
    assert_eq!(rd(mmi1(17), a, b), w4([0xFFFF_FFFE, 0, 0, 0]), "PSUBUW");
    assert_eq!(
        rd(mmi1(18), a, b),
        w4([5, 5, 0x8000_0000, 0x8000_0000]),
        "PEXTUW"
    );
    let ha = h8([0xFFFF, 1, 5, 0x8000, 9, 9, 9, 9]);
    let hb = h8([1, 2, 5, 0x8000, 1, 2, 3, 4]);
    assert_eq!(
        rd(mmi1(20), ha, hb),
        h8([0xFFFF, 3, 10, 0xFFFF, 10, 11, 12, 13]),
        "PADDUH"
    );
    assert_eq!(
        rd(mmi1(21), ha, hb),
        h8([0xFFFE, 0, 0, 0, 8, 7, 6, 5]),
        "PSUBUH"
    );
    assert_eq!(rd(mmi1(22), ha, hb), h8([1, 9, 2, 9, 3, 9, 4, 9]), "PEXTUH");
    let ba = b16([
        0xFF, 1, 5, 0x80, 0, 0, 0, 0, 0xA8, 0xA9, 0xAA, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF,
    ]);
    let bb = b16([
        1, 2, 5, 0x80, 0, 0, 0, 0, 0xB8, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF,
    ]);
    let add = rd(mmi1(24), ba, bb).to_le_bytes();
    assert_eq!(&add[..4], &[0xFF, 3, 10, 0xFF], "PADDUB");
    assert_eq!(add[8], 0xFF, "PADDUB 0xA8 + 0xB8 saturates");
    let sub = rd(mmi1(25), ba, bb).to_le_bytes();
    assert_eq!(&sub[..4], &[0xFE, 0, 0, 0], "PSUBUB");
    assert_eq!(
        rd(mmi1(26), ba, bb),
        b16([
            0xB8, 0xA8, 0xB9, 0xA9, 0xBA, 0xAA, 0xBB, 0xAB, 0xBC, 0xAC, 0xBD, 0xAD, 0xBE, 0xAE,
            0xBF, 0xAF
        ]),
        "PEXTUB"
    );
}

// ---- MMI2 and MMI3: logic, copies and permutes

#[test]
fn logic_copy_permute() {
    let a = w4([0xF0F0_F0F0, 0x1234_5678, 0, 0xFFFF_FFFF]);
    let b = w4([0xFF00_FF00, 0x0F0F_0F0F, 0xAAAA_AAAA, 0]);
    assert_eq!(rd(mmi2(18), a, b), a & b, "PAND");
    assert_eq!(rd(mmi2(19), a, b), a ^ b, "PXOR");
    assert_eq!(rd(mmi3(18), a, b), a | b, "POR");
    assert_eq!(rd(mmi3(19), a, b), !(a | b), "PNOR");
    let a = w4([0xA0, 0xA1, 0xA2, 0xA3]);
    let b = w4([0xB0, 0xB1, 0xB2, 0xB3]);
    assert_eq!(rd(mmi2(14), a, b), w4([0xB0, 0xB1, 0xA0, 0xA1]), "PCPYLD");
    assert_eq!(rd(mmi3(14), a, b), w4([0xA2, 0xA3, 0xB2, 0xB3]), "PCPYUD");
    assert_eq!(rd(mmi2(30), 0, b), w4([0xB2, 0xB1, 0xB0, 0xB3]), "PEXEW");
    assert_eq!(rd(mmi2(31), 0, b), w4([0xB1, 0xB2, 0xB0, 0xB3]), "PROT3W");
    assert_eq!(rd(mmi3(30), 0, b), w4([0xB0, 0xB2, 0xB1, 0xB3]), "PEXCW");
    let ha = h8([0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7]);
    let hb = h8([0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7]);
    assert_eq!(
        rd(mmi2(10), ha, hb),
        h8([0xB0, 0xA4, 0xB1, 0xA5, 0xB2, 0xA6, 0xB3, 0xA7]),
        "PINTH"
    );
    assert_eq!(
        rd(mmi3(10), ha, hb),
        h8([0xB0, 0xA0, 0xB2, 0xA2, 0xB4, 0xA4, 0xB6, 0xA6]),
        "PINTEH"
    );
    assert_eq!(
        rd(mmi2(26), 0, hb),
        h8([0xB2, 0xB1, 0xB0, 0xB3, 0xB6, 0xB5, 0xB4, 0xB7]),
        "PEXEH"
    );
    assert_eq!(
        rd(mmi2(27), 0, hb),
        h8([0xB3, 0xB2, 0xB1, 0xB0, 0xB7, 0xB6, 0xB5, 0xB4]),
        "PREVH"
    );
    assert_eq!(
        rd(mmi3(26), 0, hb),
        h8([0xB0, 0xB2, 0xB1, 0xB3, 0xB4, 0xB6, 0xB5, 0xB7]),
        "PEXCH"
    );
    assert_eq!(
        rd(mmi3(27), 0, hb),
        h8([0xB0, 0xB0, 0xB0, 0xB0, 0xB4, 0xB4, 0xB4, 0xB4]),
        "PCPYH"
    );
}

// ---- shifts

#[test]
fn shifts() {
    let sh = |fun: u32, sa: u32, b: u128| rd(mmi(0, 2, 3, sa, fun), 0, b);
    let hb = h8([0x8001, 0x0001, 0xFFFF, 0x7FFF, 0, 0, 0, 0x4000]);
    assert_eq!(
        sh(0x34, 4, hb),
        h8([0x0010, 0x0010, 0xFFF0, 0xFFF0, 0, 0, 0, 0]),
        "PSLLH"
    );
    assert_eq!(
        sh(0x36, 4, hb),
        h8([0x0800, 0, 0x0FFF, 0x07FF, 0, 0, 0, 0x0400]),
        "PSRLH"
    );
    assert_eq!(
        sh(0x37, 4, hb),
        h8([0xF800, 0, 0xFFFF, 0x07FF, 0, 0, 0, 0x0400]),
        "PSRAH"
    );
    assert_eq!(
        sh(0x34, 0x11, hb),
        sh(0x34, 1, hb),
        "PSLLH uses sa's low 4 bits"
    );
    let wb = w4([0x8000_0001, 1, 0xFFFF_FFFF, 0x7FFF_FFFF]);
    assert_eq!(
        sh(0x3C, 31, wb),
        w4([0x8000_0000, 0x8000_0000, 0x8000_0000, 0x8000_0000]),
        "PSLLW"
    );
    assert_eq!(sh(0x3E, 31, wb), w4([1, 0, 1, 0]), "PSRLW");
    assert_eq!(sh(0x3F, 31, wb), w4([!0, 0, !0, 0]), "PSRAW");
    // the variable shifts: words 0 and 2, results sign-extended to 64 bits
    let a = w4([4, 0, 0x21, 0]);
    let b = w4([0x8000_0001, 9, 0x4000_0000, 9]);
    assert_eq!(
        rd(mmi2(2), a, b),
        w4([0x0000_0010, 0, 0x8000_0000, 0xFFFF_FFFF]),
        "PSLLVW"
    );
    assert_eq!(
        rd(mmi2(3), a, b),
        w4([0x0800_0000, 0, 0x2000_0000, 0]),
        "PSRLVW"
    );
    assert_eq!(
        rd(mmi3(3), a, b),
        w4([0xF800_0000, 0xFFFF_FFFF, 0x2000_0000, 0]),
        "PSRAVW"
    );
}

#[test]
fn plzcw_counts_sign_bits() {
    let r = |x: u64| rd(mmi(1, 0, 3, 0, 0x04), u128::from(x), 0);
    assert_eq!(r(0x0000_0001_FFFF_FFFF), w4([31, 30, 0, 0]));
    assert_eq!(r(0x8000_0000_0000_0000), w4([31, 0, 0, 0]));
    assert_eq!(r(0x0000_FFFF_FFFF_0000), w4([15, 15, 0, 0]));
}

// ---- HI/LO as 128 bits

#[test]
fn hi_lo_128_moves() {
    let v = w4([0x10, 0x11, 0x12, 0x13]);
    let r = run(mmi3(8), &M::with(&[(1, v)])).unwrap();
    assert_eq!(r.hi128(), v, "PMTHI");
    let r = run(mmi3(9), &M::with(&[(1, v)])).unwrap();
    assert_eq!(r.lo128(), v, "PMTLO");
    let hi = w4([0x20, 0x21, 0x22, 0x23]);
    let lo = w4([0x30, 0x31, 0x32, 0x33]);
    let m = M::default().hilo(hi, lo);
    assert_eq!(run(mmi2(8), &m).unwrap().gpr[3], hi, "PMFHI");
    assert_eq!(run(mmi2(9), &m).unwrap().gpr[3], lo, "PMFLO");
    let pmfhl = |fmt: u32, m: &M| run(mmi(0, 0, 3, fmt, 0x30), m).unwrap().gpr[3];
    assert_eq!(pmfhl(0, &m), w4([0x30, 0x20, 0x32, 0x22]), "PMFHL.LW");
    assert_eq!(pmfhl(1, &m), w4([0x31, 0x21, 0x33, 0x23]), "PMFHL.UW");
    let hh = h8([0xA0, 0xA1, 0xA2, 0xA3, 0xA4, 0xA5, 0xA6, 0xA7]);
    let lh = h8([0xB0, 0xB1, 0xB2, 0xB3, 0xB4, 0xB5, 0xB6, 0xB7]);
    assert_eq!(
        pmfhl(3, &M::default().hilo(hh, lh)),
        h8([0xB0, 0xB2, 0xA0, 0xA2, 0xB4, 0xB6, 0xA4, 0xA6]),
        "PMFHL.LH"
    );
    // SLW: HI:LO word pairs saturated to a signed word
    let m = M::default().hilo(
        w4([0, 0, 0xFFFF_FFFF, 0]),
        w4([0x8000_0000, 0, 0x7FFF_FFFF, 0]),
    );
    assert_eq!(
        pmfhl(2, &m),
        w4([0x7FFF_FFFF, 0, 0x8000_0000, 0xFFFF_FFFF]),
        "PMFHL.SLW"
    );
    let m = M::default().hilo(w4([0xFFFF_FFFF, 0, 0, 0]), w4([0xFFFF_FFFE, 0, 0, 0]));
    assert_eq!(
        pmfhl(2, &m),
        w4([0xFFFF_FFFE, 0xFFFF_FFFF, 0, 0]),
        "PMFHL.SLW in range: HI=-1 LO=-2"
    );
    let m = M::default().hilo(
        w4([0x8000, 0xFFFF_7FFF, 0, 0]),
        w4([0x7FFF, 0xFFFF_8000, 0x0001_0000, 0xFFFE_FFFF]),
    );
    assert_eq!(
        pmfhl(4, &m),
        h8([0x7FFF, 0x8000, 0x7FFF, 0x8000, 0x7FFF, 0x8000, 0, 0]),
        "PMFHL.SH"
    );
    let r = run(mmi(1, 0, 0, 0, 0x31), &M::with(&[(1, v)]).hilo(!0, !0)).unwrap();
    assert_eq!(r.lo128(), w4([0x10, !0, 0x12, !0]), "PMTHL.LW");
    assert_eq!(r.hi128(), w4([0x11, !0, 0x13, !0]), "PMTHL.LW");
}

// ---- parallel multiply, multiply-add and divide

#[test]
fn pmultw_pmultuw() {
    let a = w4([0xFFFF_FFFF, 9, 0x10000, 9]);
    let b = w4([0xFFFF_FFFF, 9, 0x30000, 9]);
    let r = run(mmi2(12), &M::with(&[(1, a), (2, b)])).unwrap();
    assert_eq!(
        r.gpr[3],
        w4([1, 0, 0, 3]),
        "PMULTW: (-1)(-1), 0x10000 * 0x30000"
    );
    assert_eq!((r.lo, r.hi, r.lo1, r.hi1), (1, 0, 0, 3));
    let r = run(mmi3(12), &M::with(&[(1, a), (2, b)])).unwrap();
    assert_eq!(r.gpr[3], w4([1, 0xFFFF_FFFE, 0, 3]), "PMULTUW");
    assert_eq!((r.lo, r.hi), (1, 0xFFFF_FFFF_FFFF_FFFE));
}

#[test]
fn pmaddw_pmsubw_pmadduw() {
    let a = w4([3, 0, 0xFFFF_FFFF, 0]);
    let b = w4([5, 0, 0xFFFF_FFFF, 0]);
    let m = M::with(&[(1, a), (2, b)]).hilo(w4([1, 0, 0, 0]), w4([0xFFFF_FFFF, 0, 0, 0]));
    let r = run(mmi2(0), &m).unwrap();
    assert_eq!(
        r.gpr[3],
        w4([0x0E, 2, 1, 0]),
        "PMADDW: 0x1_FFFFFFFF + 15, 0 + 1"
    );
    assert_eq!((r.hi, r.lo, r.hi1, r.lo1), (2, 0x0E, 0, 1));
    let r = run(mmi2(4), &m).unwrap();
    assert_eq!(
        r.gpr[3],
        w4([0xFFFF_FFF0, 1, 0xFFFF_FFFF, 0xFFFF_FFFF]),
        "PMSUBW"
    );
    assert_eq!(
        (r.hi, r.lo, r.hi1, r.lo1),
        (1, 0xFFFF_FFFF_FFFF_FFF0, !0, !0)
    );
    let r = run(mmi3(0), &m).unwrap();
    assert_eq!(r.gpr[3], w4([0x0E, 2, 1, 0xFFFF_FFFE]), "PMADDUW");
    assert_eq!((r.hi1, r.lo1), (0xFFFF_FFFF_FFFF_FFFE, 1));
}

#[test]
fn pdivw_pdivuw_pdivbw() {
    let a = w4([100, 0, 0x8000_0000, 0]);
    let b = w4([0xFFFF_FFF9, 0, 0xFFFF_FFFF, 0]);
    let r = run(mmi2(13), &M::with(&[(1, a), (2, b)])).unwrap();
    assert_eq!((r.lo, r.hi), (0xFFFF_FFFF_FFFF_FFF2, 2), "100 / -7");
    assert_eq!((r.lo1, r.hi1), (0xFFFF_FFFF_8000_0000, 0), "MIN / -1");
    let r = run(mmi3(13), &M::with(&[(1, a), (2, w4([7, 0, 0, 0]))])).unwrap();
    assert_eq!((r.lo, r.hi), (14, 2), "PDIVUW");
    assert_eq!(
        (r.lo1, r.hi1),
        (0xFFFF_FFFF_FFFF_FFFF, 0xFFFF_FFFF_8000_0000),
        "PDIVUW by 0"
    );
    let a = w4([100, 0xFFFF_FF9C, 0x8000_0000, 7]);
    let r = run(mmi2(29), &M::with(&[(1, a), (2, 0xABCD_FFF9)])).unwrap();
    assert_eq!(
        r.lo128(),
        w4([0xFFFF_FFF2, 14, 0x1249_2492, 0xFFFF_FFFF]),
        "PDIVBW quotients by -7"
    );
    assert_eq!(
        r.hi128(),
        w4([2, 0xFFFF_FFFE, 0xFFFF_FFFE, 0]),
        "PDIVBW remainders"
    );
}

#[test]
fn halfword_multiplies() {
    let ha = h8([1, 2, 3, 4, 5, 6, 7, 0x8000]);
    let hb = h8([10, 20, 30, 40, 50, 60, 70, 0x8000]);
    // products: 10 40 90 160 250 360 490 0x40000000
    let r = run(mmi2(28), &M::with(&[(1, ha), (2, hb)])).unwrap();
    assert_eq!(r.lo128(), w4([10, 40, 250, 360]), "PMULTH LO");
    assert_eq!(r.hi128(), w4([90, 160, 490, 0x4000_0000]), "PMULTH HI");
    assert_eq!(r.gpr[3], w4([10, 90, 250, 490]), "PMULTH rd");
    let m = M::with(&[(1, ha), (2, hb)]).hilo(w4([1, 1, 1, 1]), w4([2, 2, 2, 2]));
    let r = run(mmi2(16), &m).unwrap();
    assert_eq!(r.lo128(), w4([12, 42, 252, 362]), "PMADDH LO");
    assert_eq!(r.hi128(), w4([91, 161, 491, 0x4000_0001]), "PMADDH HI");
    assert_eq!(r.gpr[3], w4([12, 91, 252, 491]), "PMADDH rd");
    let r = run(mmi2(20), &m).unwrap();
    assert_eq!(
        r.lo128(),
        w4([0xFFFF_FFF8, 0xFFFF_FFDA, 0xFFFF_FF08, 0xFFFF_FE9A]),
        "PMSUBH LO"
    );
    assert_eq!(
        r.hi128(),
        w4([0xFFFF_FFA7, 0xFFFF_FF61, 0xFFFF_FE17, 0xC000_0001]),
        "PMSUBH HI"
    );
    // PHMADH: pairs (10,40) (90,160) (250,360) (490,0x40000000)
    let r = run(mmi2(17), &M::with(&[(1, ha), (2, hb)])).unwrap();
    assert_eq!(r.gpr[3], w4([50, 250, 610, 0x4000_01EA]), "PHMADH rd");
    assert_eq!(r.lo128(), w4([50, 40, 610, 360]), "PHMADH LO");
    assert_eq!(
        r.hi128(),
        w4([250, 160, 0x4000_01EA, 0x4000_0000]),
        "PHMADH HI"
    );
    // PHMSBH: upper minus lower, the odd words the upper product's complement
    let r = run(mmi2(21), &M::with(&[(1, ha), (2, hb)])).unwrap();
    assert_eq!(r.gpr[3], w4([30, 70, 110, 0x3FFF_FE16]), "PHMSBH rd");
    assert_eq!(r.lo128(), w4([30, !40, 110, !360]), "PHMSBH LO");
    assert_eq!(
        r.hi128(),
        w4([70, !160, 0x3FFF_FE16, !0x4000_0000]),
        "PHMSBH HI"
    );
}

#[test]
fn writes_to_r0_are_dropped() {
    for w in [
        mmi(1, 2, 0, 0, 0x08),
        mmi(1, 2, 0, 18, 0x09),
        mmi(1, 2, 0, 0, 0x18),
    ] {
        let r = run(w, &M::with(&[(1, !0), (2, !0)])).unwrap();
        assert_eq!(r.gpr[0], 0);
    }
}
