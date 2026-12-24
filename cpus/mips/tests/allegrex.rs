//! Known answers of the Allegrex integer profile (`gen/allegrex.sail`),
//! worked from the instruction definitions of the pspdev binutils table and
//! the PSP developer wiki, run through the lifted templates on the IR
//! interpreter.

use relift_cpu_mips::allegrex::decode::{self, Encoding};
use relift_cpu_mips::allegrex::lift::{self, EXC_GUARD, Exc, LiftError};
use relift_cpu_mips::allegrex::regs;
use relift_ir::Flow;
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, Outcome, State};

const PC: u32 = 0x0880_0000;

#[derive(Default)]
struct Rt {
    calls: Vec<(&'static str, Vec<u128>)>,
}

impl Intrinsics for Rt {
    fn call(&mut self, name: &'static str, a: &[u128]) -> Result<u128, Error> {
        self.calls.push((name, a.to_vec()));
        Ok(if name == "allegrex_sys_read" {
            0x55AA
        } else {
            0
        })
    }
}

struct Psp {
    st: State,
    mem: FlatMemory,
    rt: Rt,
}

impl Psp {
    fn new() -> Psp {
        Psp {
            st: State::new(regs::regs().len()),
            mem: FlatMemory {
                base: 0,
                bytes: vec![0; 0x10_0000],
            },
            rt: Rt::default(),
        }
    }
    fn run(&mut self, word: u32, slot: u32) -> Outcome {
        let l = lift::lift(PC, word, slot).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
        l.block.verify().expect("verifies");
        interp::run(&l.block, &mut self.st, &mut self.mem, &mut self.rt).expect("runs")
    }
    fn gpr(&self, n: u8) -> u32 {
        self.st.regs[regs::gpr(n).index()] as u32
    }
    fn set(&mut self, n: u8, v: u32) {
        self.st.regs[regs::gpr(n).index()] = u128::from(v);
    }
    fn hi_lo(&self) -> (u32, u32) {
        (
            self.st.regs[regs::HI.index()] as u32,
            self.st.regs[regs::LO.index()] as u32,
        )
    }
    fn set_hi_lo(&mut self, hi: u32, lo: u32) {
        self.st.regs[regs::HI.index()] = u128::from(hi);
        self.st.regs[regs::LO.index()] = u128::from(lo);
    }
}

const NOP: u32 = 0;

fn r(rs: u32, rt: u32, rd: u32, sa: u32, funct: u32) -> u32 {
    (rs << 21) | (rt << 16) | (rd << 11) | (sa << 6) | funct
}

fn special3(rs: u32, rt: u32, rd: u32, sa: u32, funct: u32) -> u32 {
    (0x1F << 26) | r(rs, rt, rd, sa, funct)
}

fn i(op: u32, rs: u32, rt: u32, imm: u32) -> u32 {
    (op << 26) | (rs << 21) | (rt << 16) | (imm & 0xFFFF)
}

fn two(word: u32, a: u32, b: u32) -> Psp {
    let mut e = Psp::new();
    e.set(1, a);
    e.set(2, b);
    e.run(word, NOP);
    e
}

#[test]
fn register_file_is_32_bit() {
    let f = regs::regs();
    for n in 0..32 {
        assert_eq!(f.width(regs::gpr(n)), relift_ir::Width::W32);
    }
    assert_eq!(f.width(regs::HI), relift_ir::Width::W32);
    assert_eq!(f.width(regs::LO), relift_ir::Width::W32);
}

#[test]
fn decodes_the_allegrex_additions() {
    for (w, e) in [
        (r(1, 0, 3, 0, 0x16), Encoding::Clz),
        (r(1, 0, 3, 0, 0x17), Encoding::Clo),
        (r(1, 2, 0, 0, 0x1C), Encoding::Madd),
        (r(1, 2, 0, 0, 0x1D), Encoding::Maddu),
        (r(1, 2, 3, 0, 0x2C), Encoding::Max),
        (r(1, 2, 3, 0, 0x2D), Encoding::Min),
        (r(1, 2, 0, 0, 0x2E), Encoding::Msub),
        (r(1, 2, 0, 0, 0x2F), Encoding::Msubu),
        (r(1, 2, 3, 5, 0x02), Encoding::Rotr),
        (r(5, 2, 3, 1, 0x06), Encoding::Rotrv),
        (r(0, 2, 3, 5, 0x02), Encoding::Srl),
        (special3(0, 2, 3, 0x10, 0x20), Encoding::Seb),
        (special3(0, 2, 3, 0x18, 0x20), Encoding::Seh),
        (special3(0, 2, 3, 0x02, 0x20), Encoding::Wsbh),
        (special3(0, 2, 3, 0x03, 0x20), Encoding::Wsbw),
        (special3(0, 2, 3, 0x14, 0x20), Encoding::Bitrev),
        (special3(1, 2, 7, 4, 0x00), Encoding::Ext),
        (special3(1, 2, 7, 4, 0x04), Encoding::Ins),
        (0x7000_0000, Encoding::Halt),
        (0x7000_0000 | (2 << 16) | (3 << 11) | 0x24, Encoding::Mfic),
        (0x7000_0000 | (2 << 16) | (3 << 11) | 0x26, Encoding::Mtic),
        (0x0000_000C | (0x12345 << 6), Encoding::Syscall),
        (0x0000_000D, Encoding::Break),
        (0x0000_000F, Encoding::Sync),
        (i(0x2F, 1, 2, 0), Encoding::Cache),
        (0x4002_6000, Encoding::Mfc0),
        (0x4082_6000, Encoding::Mtc0),
        (i(0x30, 1, 2, 0), Encoding::Ll),
        (i(0x38, 1, 2, 0), Encoding::Sc),
        (i(0x14, 1, 2, 1), Encoding::Beql),
    ] {
        assert_eq!(decode::decode(w), Some(e), "{w:#010x}");
    }
}

#[test]
fn dropped_encodings_are_reserved() {
    for (w, what) in [
        (r(1, 2, 3, 0, 0x30), "TGE"),
        (r(1, 2, 3, 0, 0x34), "TEQ"),
        (i(0x01, 1, 0x0C, 1), "TEQI"),
        (
            0x7000_0002 | (3 << 11) | (1 << 21) | (2 << 16),
            "3-operand MUL",
        ),
        (0x4200_0038, "EI"),
        (0x4200_0039, "DI"),
        (0x4200_0020, "WAIT"),
        (0x4200_0018, "ERET"),
        (0x4200_0002, "TLBWI"),
        (
            r(1, 2, 3, 0, 0x2C) | (1 << 6),
            "MAX with a nonzero sa field",
        ),
        (i(0x19, 1, 2, 1), "DADDIU"),
        (i(0x37, 1, 2, 0), "LD"),
        (i(0x3F, 1, 2, 0), "SD"),
        (r(1, 2, 3, 0, 0x2D) | (1 << 6), "MIN with sa"),
    ] {
        assert_eq!(decode::decode(w), None, "{what} {w:#010x}");
        assert_eq!(lift::lift(PC, w, 0).err(), Some(LiftError::Reserved(w)));
    }
}

#[test]
fn every_encoding_has_a_template() {
    for (e, _, _, _) in decode::forms() {
        assert!(lift::has_template(*e), "{}", e.name());
    }
}

#[test]
fn coprocessor_two_and_double_words_are_rejected_cleanly() {
    for w in [
        0x4620_0000,
        0x4620_0842,
        0x4420_0000 | (1 << 16),
        0x44A0_0000 | (1 << 16),
        0xD422_0000,
        0xF422_0000,
        0x4900_0000,
        0xD820_0000,
        0xF820_0000,
        0x4800_0000,
    ] {
        match lift::lift(PC, w, 0) {
            Err(LiftError::Reserved(x)) => assert_eq!(x, w),
            Err(LiftError::Unsupported(_)) => {}
            other => panic!("{w:#010x}: {:?}", other.map(|l| l.encs)),
        }
    }
}

#[test]
fn clz_and_clo_corners() {
    let clz = r(1, 0, 3, 0, 0x16);
    let clo = r(1, 0, 3, 0, 0x17);
    assert_eq!(two(clz, 0, 0).gpr(3), 32);
    assert_eq!(two(clz, 0xFFFF_FFFF, 0).gpr(3), 0);
    assert_eq!(two(clz, 1, 0).gpr(3), 31);
    assert_eq!(two(clz, 0x8000_0000, 0).gpr(3), 0);
    assert_eq!(two(clz, 0x0001_0000, 0).gpr(3), 15);
    assert_eq!(two(clo, 0, 0).gpr(3), 0);
    assert_eq!(two(clo, 0xFFFF_FFFF, 0).gpr(3), 32);
    assert_eq!(two(clo, 0xFFFF_FFFE, 0).gpr(3), 31);
    assert_eq!(two(clo, 0x7FFF_FFFF, 0).gpr(3), 0);
    assert_eq!(two(clo, 0xFF00_0000, 0).gpr(3), 8);
}

#[test]
fn min_and_max_are_signed() {
    let max = r(1, 2, 3, 0, 0x2C);
    let min = r(1, 2, 3, 0, 0x2D);
    assert_eq!(two(max, 0xFFFF_FFFF, 1).gpr(3), 1);
    assert_eq!(two(max, 0x8000_0000, 0x7FFF_FFFF).gpr(3), 0x7FFF_FFFF);
    assert_eq!(two(max, 5, 5).gpr(3), 5);
    assert_eq!(two(max, 0xFFFF_FFFE, 0xFFFF_FFFF).gpr(3), 0xFFFF_FFFF);
    assert_eq!(two(min, 0xFFFF_FFFF, 1).gpr(3), 0xFFFF_FFFF);
    assert_eq!(two(min, 0x8000_0000, 0x7FFF_FFFF).gpr(3), 0x8000_0000);
    assert_eq!(two(min, 0x7FFF_FFFF, 0x8000_0000).gpr(3), 0x8000_0000);
}

#[test]
fn rotr_and_rotrv() {
    let rotr = |sa| r(1, 2, 3, sa, 0x02);
    assert_eq!(two(rotr(0), 0, 0x1234_5678).gpr(3), 0x1234_5678);
    assert_eq!(two(rotr(31), 0, 0x8000_0001).gpr(3), 0x0000_0003);
    assert_eq!(two(rotr(4), 0, 0x1234_5678).gpr(3), 0x8123_4567);
    assert_eq!(two(rotr(16), 0, 0x1234_5678).gpr(3), 0x5678_1234);
    let rotrv = r(1, 2, 3, 1, 0x06);
    assert_eq!(two(rotrv, 0, 0x1234_5678).gpr(3), 0x1234_5678);
    assert_eq!(two(rotrv, 31, 0x8000_0001).gpr(3), 3);
    assert_eq!(two(rotrv, 36, 0x1234_5678).gpr(3), 0x8123_4567);
    let srl = r(0, 2, 3, 4, 0x02);
    assert_eq!(two(srl, 0, 0x1234_5678).gpr(3), 0x0123_4567);
}

#[test]
fn sign_extension_byte_swaps_and_bit_reverse() {
    let seb = special3(0, 2, 3, 0x10, 0x20);
    let seh = special3(0, 2, 3, 0x18, 0x20);
    let wsbh = special3(0, 2, 3, 0x02, 0x20);
    let wsbw = special3(0, 2, 3, 0x03, 0x20);
    let bitrev = special3(0, 2, 3, 0x14, 0x20);
    assert_eq!(two(seb, 0, 0x1234_5680).gpr(3), 0xFFFF_FF80);
    assert_eq!(two(seb, 0, 0xABCD_EF7F).gpr(3), 0x7F);
    assert_eq!(two(seh, 0, 0x1234_8000).gpr(3), 0xFFFF_8000);
    assert_eq!(two(seh, 0, 0x8765_7FFF).gpr(3), 0x7FFF);
    assert_eq!(two(wsbh, 0, 0x1122_3344).gpr(3), 0x2211_4433);
    assert_eq!(two(wsbw, 0, 0x1122_3344).gpr(3), 0x4433_2211);
    assert_eq!(two(bitrev, 0, 0x0000_0001).gpr(3), 0x8000_0000);
    assert_eq!(two(bitrev, 0, 0x1234_5678).gpr(3), 0x1E6A_2C48);
    assert_eq!(two(bitrev, 0, 0xFFFF_FFFF).gpr(3), 0xFFFF_FFFF);
}

#[test]
fn ext_and_ins_corners() {
    let ext = |msbd, lsb| special3(1, 3, msbd, lsb, 0x00);
    let ins = |msb, lsb| special3(1, 3, msb, lsb, 0x04);
    let go = |w: u32, src: u32, dst: u32| {
        let mut e = Psp::new();
        e.set(1, src);
        e.set(3, dst);
        e.run(w, NOP);
        e.gpr(3)
    };
    assert_eq!(go(ext(7, 4), 0x1234_5678, 0xFFFF_FFFF), 0x67);
    assert_eq!(go(ext(31, 0), 0x8765_4321, 0), 0x8765_4321);
    assert_eq!(go(ext(0, 31), 0x8000_0000, 0), 1);
    assert_eq!(go(ext(0, 0), 0xFFFF_FFFE, 0xFFFF_FFFF), 0);
    assert_eq!(go(ext(3, 28), 0xF234_5678, 0), 0xF);
    assert_eq!(go(ext(15, 16), 0xABCD_1234, 0), 0xABCD);
    assert_eq!(go(ins(15, 8), 0x0000_00AB, 0xFFFF_FFFF), 0xFFFF_ABFF);
    assert_eq!(go(ins(31, 0), 0x1234_5678, 0xFFFF_FFFF), 0x1234_5678);
    assert_eq!(go(ins(31, 31), 0x0000_0001, 0), 0x8000_0000);
    assert_eq!(go(ins(0, 0), 0xFFFF_FFFE, 0x1), 0x0);
    assert_eq!(go(ins(3, 28), 0xFFFF_FFFF, 0x0123_4567), 0x0123_4567);
    assert_eq!(go(ins(31, 28), 0x0000_000A, 0x0123_4567), 0xA123_4567);
    assert_eq!(go(ins(7, 4), 0xFFFF_FFFF, 0x0000_0000), 0x0000_00F0);
    assert_eq!(
        go(ins(2, 4), 0xFFFF_FFFF, 0x1234_5678),
        0x1234_5678,
        "msb below lsb leaves rt unchanged"
    );
}

#[test]
fn movn_and_movz() {
    let movz = r(1, 2, 3, 0, 0x0A);
    let movn = r(1, 2, 3, 0, 0x0B);
    let go = |w: u32, a: u32, cond: u32| {
        let mut e = Psp::new();
        e.set(1, a);
        e.set(2, cond);
        e.set(3, 0x99);
        e.run(w, NOP);
        e.gpr(3)
    };
    assert_eq!(go(movz, 7, 0), 7);
    assert_eq!(go(movz, 7, 1), 0x99);
    assert_eq!(go(movn, 7, 1), 7);
    assert_eq!(go(movn, 7, 0), 0x99);
    assert_eq!(go(movn, 7, 0x8000_0000), 7);
}

#[test]
fn madd_carries_into_hi() {
    let madd = r(1, 2, 0, 0, 0x1C);
    let maddu = r(1, 2, 0, 0, 0x1D);
    let go = |w: u32, hi: u32, lo: u32, a: u32, b: u32| {
        let mut e = Psp::new();
        e.set(1, a);
        e.set(2, b);
        e.set_hi_lo(hi, lo);
        e.run(w, NOP);
        e.hi_lo()
    };
    assert_eq!(go(madd, 0, 0xFFFF_FFFF, 1, 1), (1, 0));
    assert_eq!(go(madd, 0, 0, 0xFFFF_FFFF, 3), (0xFFFF_FFFF, 0xFFFF_FFFD));
    assert_eq!(go(madd, 5, 10, 0xFFFF_FFFF, 0xFFFF_FFFF), (5, 11));
    assert_eq!(go(madd, 0, 0, 0x8000_0000, 0x8000_0000), (0x4000_0000, 0));
    assert_eq!(go(maddu, 0, 0, 0xFFFF_FFFF, 3), (2, 0xFFFF_FFFD));
    assert_eq!(go(maddu, 0, 0xFFFF_FFFF, 1, 1), (1, 0));
    assert_eq!(
        go(maddu, 0xFFFF_FFFF, 0xFFFF_FFFF, 1, 1),
        (0, 0),
        "wraps at 64 bits"
    );
    assert_eq!(go(maddu, 0, 0, 0xFFFF_FFFF, 0xFFFF_FFFF), (0xFFFF_FFFE, 1));
}

#[test]
fn msub_borrows_from_hi() {
    let msub = r(1, 2, 0, 0, 0x2E);
    let msubu = r(1, 2, 0, 0, 0x2F);
    let go = |w: u32, hi: u32, lo: u32, a: u32, b: u32| {
        let mut e = Psp::new();
        e.set(1, a);
        e.set(2, b);
        e.set_hi_lo(hi, lo);
        e.run(w, NOP);
        e.hi_lo()
    };
    assert_eq!(go(msubu, 1, 0, 1, 1), (0, 0xFFFF_FFFF));
    assert_eq!(go(msubu, 0, 0, 1, 1), (0xFFFF_FFFF, 0xFFFF_FFFF));
    assert_eq!(go(msubu, 2, 1, 0xFFFF_FFFF, 0xFFFF_FFFF), (4, 0));
    assert_eq!(go(msub, 0, 0, 0xFFFF_FFFF, 3), (0, 3));
    assert_eq!(go(msub, 0, 0, 1, 1), (0xFFFF_FFFF, 0xFFFF_FFFF));
    assert_eq!(go(msub, 1, 0, 1, 1), (0, 0xFFFF_FFFF));
    assert_eq!(go(msub, 0, 0, 0x8000_0000, 0x8000_0000), (0xC000_0000, 0));
}

#[test]
fn int_wraps_at_32_bits_and_add_traps() {
    let addu = r(1, 2, 3, 0, 0x21);
    assert_eq!(two(addu, 0x7FFF_FFFF, 1).gpr(3), 0x8000_0000);
    let mut e = Psp::new();
    e.set(1, 0x7FFF_FFFF);
    e.set(2, 1);
    let out = e.run(r(1, 2, 3, 0, 0x20), NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::Ov.code()));
    assert_eq!(
        two(r(0, 1, 3, 4, 0x03), 0x8000_0000, 0x8000_0000).gpr(3),
        0xF800_0000
    );
    let mult = r(1, 2, 0, 0, 0x18);
    assert_eq!(
        two(mult, 0xFFFF_FFFF, 3).hi_lo(),
        (0xFFFF_FFFF, 0xFFFF_FFFD)
    );
    let multu = r(1, 2, 0, 0, 0x19);
    assert_eq!(two(multu, 0xFFFF_FFFF, 3).hi_lo(), (2, 0xFFFF_FFFD));
}

#[test]
fn ll_and_sc() {
    let mut e = Psp::new();
    e.set(1, 0x8000_1000);
    e.mem.bytes[0x1000..0x1004].copy_from_slice(&0xCAFE_F00Du32.to_le_bytes());
    e.run(i(0x30, 1, 2, 0), NOP);
    assert_eq!(e.gpr(2), 0xCAFE_F00D);
    e.set(3, 0x1111_2222);
    e.run(i(0x38, 1, 3, 0), NOP);
    assert_eq!(e.gpr(3), 1, "sc succeeds after ll");
    assert_eq!(&e.mem.bytes[0x1000..0x1004], &0x1111_2222u32.to_le_bytes());
    e.set(4, 0x3333_4444);
    e.st.regs[regs::LL_BIT.index()] = 0;
    e.run(i(0x38, 1, 4, 0), NOP);
    assert_eq!(e.gpr(4), 0, "sc fails without a link");
    assert_eq!(&e.mem.bytes[0x1000..0x1004], &0x1111_2222u32.to_le_bytes());
}

#[test]
fn sc_ignores_the_address_and_keeps_the_link() {
    let mut e = Psp::new();
    e.set(1, 0x8000_1000);
    e.set(5, 0x8000_100C);
    e.run(i(0x30, 1, 2, 0), NOP);
    e.set(3, 0xAAAA_AAAA);
    e.run(i(0x38, 5, 3, 0), NOP);
    assert_eq!(e.gpr(3), 1, "sc to another word after ll succeeds");
    assert_eq!(&e.mem.bytes[0x100C..0x1010], &0xAAAA_AAAAu32.to_le_bytes());
    e.set(4, 0xBBBB_BBBB);
    e.run(i(0x38, 1, 4, 4), NOP);
    assert_eq!(e.gpr(4), 1, "a second sc after one ll also succeeds");
    assert_eq!(&e.mem.bytes[0x1004..0x1008], &0xBBBB_BBBBu32.to_le_bytes());
}

#[test]
fn syscall_clears_the_link() {
    let mut e = Psp::new();
    e.set(1, 0x8000_1000);
    e.run(i(0x30, 1, 2, 0), NOP);
    e.run(0x0000_000C, NOP);
    e.set(3, 0xAAAA_AAAA);
    e.run(i(0x38, 1, 3, 0), NOP);
    assert_eq!(e.gpr(3), 0, "sc after a syscall fails");
    assert_eq!(&e.mem.bytes[0x1000..0x1004], &[0, 0, 0, 0]);
}

#[test]
fn divide_by_zero_results() {
    let div = r(1, 2, 0, 0, 0x1A);
    let divu = r(1, 2, 0, 0, 0x1B);
    for (n, lo) in [
        (0, 0xFFFF_FFFF),
        (1, 0xFFFF_FFFF),
        (0x7FFF_FFFF, 0xFFFF_FFFF),
        (0xFFFF_FFFF, 1),
        (0x8000_0000, 1),
    ] {
        assert_eq!(two(div, n, 0).hi_lo(), (n, lo), "div {n:#x} / 0");
    }
    for (n, lo) in [
        (0, 0xFFFF),
        (1, 0xFFFF),
        (0xFFFF, 0xFFFF),
        (0x1_0000, 0xFFFF_FFFF),
        (0x7FFF_FFFF, 0xFFFF_FFFF),
        (0xFFFF_FFFF, 0xFFFF_FFFF),
    ] {
        assert_eq!(two(divu, n, 0).hi_lo(), (n, lo), "divu {n:#x} / 0");
    }
    assert_eq!(two(div, 0x8000_0000, 0xFFFF_FFFF).hi_lo(), (0, 0x8000_0000));
    assert_eq!(
        two(divu, 0x8000_0000, 0xFFFF_FFFF).hi_lo(),
        (0x8000_0000, 0)
    );
}

#[test]
fn loads_and_stores_are_little_endian_and_aligned() {
    let mut e = Psp::new();
    e.set(1, 0x8000_2000);
    e.set(2, 0x8899_AABB);
    e.run(i(0x2B, 1, 2, 4), NOP);
    assert_eq!(&e.mem.bytes[0x2004..0x2008], &[0xBB, 0xAA, 0x99, 0x88]);
    e.run(i(0x20, 1, 5, 4), NOP);
    assert_eq!(e.gpr(5), 0xFFFF_FFBB);
    e.run(i(0x24, 1, 5, 7), NOP);
    assert_eq!(e.gpr(5), 0x88);
    e.run(i(0x21, 1, 5, 6), NOP);
    assert_eq!(e.gpr(5), 0xFFFF_8899);
    e.run(i(0x25, 1, 5, 4), NOP);
    assert_eq!(e.gpr(5), 0xAABB);
    let out = e.run(i(0x23, 1, 5, 2), NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::AdEL.code()));
}

#[test]
fn lwl_and_lwr_little_endian() {
    let mut e = Psp::new();
    e.set(1, 0x8000_3000);
    e.mem.bytes[0x3000..0x3008].copy_from_slice(&[1, 2, 3, 4, 5, 6, 7, 8]);
    e.set(2, 0xAAAA_AAAA);
    e.run(i(0x26, 1, 2, 1), NOP);
    e.run(i(0x22, 1, 2, 4), NOP);
    assert_eq!(e.gpr(2), 0x0504_0302);
}

#[test]
fn branches_run_the_slot_and_likely_branches_annul_it() {
    let mut e = Psp::new();
    e.set(8, 5);
    e.set(9, 5);
    let out = e.run(i(0x04, 8, 9, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 7);
    assert_eq!(out.next, u64::from(PC) + 4 + 16);
    e.set(9, 6);
    e.set(10, 0);
    let out = e.run(i(0x14, 8, 9, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 0, "beql not taken annuls the slot");
    assert_eq!(out.next, u64::from(PC) + 8);
    let out = e.run(i(0x15, 8, 9, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 7, "bnel taken runs the slot");
    assert_eq!(out.next, u64::from(PC) + 4 + 16);
    e.set(10, 0);
    e.set(8, 0);
    let out = e.run(i(0x01, 8, 2, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 0, "bltzl not taken annuls the slot");
    assert_eq!(out.next, u64::from(PC) + 8);
    let out = e.run(i(0x01, 8, 3, 4), i(0x09, 0, 10, 7));
    assert_eq!(e.gpr(10), 7, "bgezl taken runs the slot");
    assert_eq!(out.next, u64::from(PC) + 4 + 16);
}

#[test]
fn jal_links_past_the_slot() {
    let mut e = Psp::new();
    let out = e.run((3 << 26) | 0x0010, NOP);
    assert_eq!(e.gpr(31), PC + 8);
    assert_eq!(out.next, 0x40);
    e.set(4, 0x0890_0000);
    let out = e.run(r(4, 0, 31, 0, 0x09), NOP);
    assert_eq!(out.next, 0x0890_0000);
}

#[test]
fn a_branch_in_a_delay_slot_is_refused() {
    let beq = i(0x04, 0, 0, 1);
    assert!(matches!(
        lift::lift(PC, beq, beq),
        Err(LiftError::BranchInDelaySlot(_))
    ));
}

#[test]
fn syscall_exposes_its_20_bit_code() {
    let mut e = Psp::new();
    let out = e.run(0x0000_000C | (0xABCDE << 6), NOP);
    assert_eq!(out.next, u64::from(PC) + 4);
    let c =
        e.rt.calls
            .iter()
            .find(|(n, _)| *n == "allegrex_syscall")
            .expect("syscall call");
    assert_eq!(c.1[0], 0xABCDE);
}

#[test]
fn break_and_sync() {
    let mut e = Psp::new();
    let out = e.run(0x0000_000D, NOP);
    assert_eq!(out.flow, Flow::Trap(EXC_GUARD + Exc::Bp.code()));
    let out = e.run(0x0000_000F, NOP);
    assert_eq!(out.next, u64::from(PC) + 4);
}

#[test]
fn cache_goes_to_the_runtime() {
    let mut e = Psp::new();
    e.set(1, 0x8000_0100);
    e.run(i(0x2F, 1, 0x14, 0x20), NOP);
    let c =
        e.rt.calls
            .iter()
            .find(|(n, _)| *n == "allegrex_cache")
            .expect("cache call");
    assert_eq!((c.1[0], c.1[1]), (0x14, 0x8000_0120));
}

#[test]
fn cop0_slots_and_runtime_registers() {
    let mut e = Psp::new();
    e.st.regs[regs::STATUS.index()] = 0x1000_0001;
    e.run(0x4002_6000, NOP);
    assert_eq!(e.gpr(2), 0x1000_0001);
    e.set(3, 0x2000_0000);
    e.run(0x4083_6000, NOP);
    assert!(e.rt.calls.iter().any(|(n, _)| *n == "allegrex_cp0_sync"));
    e.set(3, 0x0880_1234);
    e.run(0x4083_7000, NOP);
    assert_eq!(e.st.regs[regs::EPC.index()] as u32, 0x0880_1234);
    e.run(0x4004_7000, NOP);
    assert_eq!(e.gpr(4), 0x0880_1234);
    e.run(0x4005_7800, NOP);
    assert_eq!(e.gpr(5), 0x55AA);
    assert!(
        e.rt.calls
            .iter()
            .any(|(n, a)| *n == "allegrex_sys_read" && a[0] == 0 && a[1] == 15)
    );
    e.set(3, 0x77);
    e.run(0x4083_7800, NOP);
    assert!(
        e.rt.calls
            .iter()
            .any(|(n, a)| *n == "allegrex_sys_write" && a[0] == 0 && a[1] == 15 && a[2] == 0x77)
    );
}

#[test]
fn halt_mfic_and_mtic() {
    let mut e = Psp::new();
    e.run(0x7000_0000, NOP);
    assert!(
        e.rt.calls
            .iter()
            .any(|(n, a)| *n == "allegrex_sys_write" && a[0] == 2)
    );
    e.run(0x7000_0000 | (2 << 16) | (3 << 11) | 0x24, NOP);
    assert_eq!(e.gpr(2), 0x55AA);
    e.set(2, 0x1234);
    e.run(0x7000_0000 | (2 << 16) | (3 << 11) | 0x26, NOP);
    assert!(
        e.rt.calls
            .iter()
            .any(|(n, a)| *n == "allegrex_sys_write" && a[0] == 1 && a[1] == 3 && a[2] == 0x1234)
    );
}
