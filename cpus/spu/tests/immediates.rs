//! The immediate loads read only their immediate field: `ila`'s 18 bits
//! and `iohl`'s 16, never the opcode bits above them, for zero, all-ones
//! and random immediates and target registers.

use relift_cpu_spu::{lift_word, regs};
use relift_ir::interp::{self, Error, FlatMemory, Intrinsics, State};

struct NoIntrinsics;

impl Intrinsics for NoIntrinsics {
    fn call(&mut self, name: &'static str, _a: &[u128]) -> Result<u128, Error> {
        Err(Error::UnknownIntrinsic(name))
    }
}

const ILA: u32 = 0b010_0001;
const IOHL: u32 = 0b0_1100_0001;

/// Runs `word` with `rt` holding `t`; gives `rt` after.
fn run(word: u32, rt: u8, t: u128) -> u128 {
    let mut st = State::new(regs::regs().len());
    let mut mem = FlatMemory {
        base: 0,
        bytes: vec![0; 0x4_0000],
    };
    st.regs[regs::gpr(rt).index()] = t;
    let l = lift_word(word, 0).unwrap_or_else(|e| panic!("{word:#010x}: {e}"));
    l.block.verify().expect("verifies");
    interp::run(&l.block, &mut st, &mut mem, &mut NoIntrinsics).expect("runs");
    st.regs[regs::gpr(rt).index()]
}

fn splat(x: u32) -> u128 {
    (0..4).fold(0, |a, _| (a << 32) | u128::from(x))
}

struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u32 {
        self.0 ^= self.0 << 13;
        self.0 ^= self.0 >> 7;
        self.0 ^= self.0 << 17;
        (self.0 >> 16) as u32
    }
}

fn cases() -> Vec<(u32, u8)> {
    let mut out = Vec::new();
    for rt in [0u8, 1, 63, 127] {
        out.push((0, rt));
        out.push((u32::MAX, rt));
    }
    let mut r = Rng(0x9E37_79B9_7F4A_7C15);
    for _ in 0..256 {
        out.push((r.next(), (r.next() & 0x7F) as u8));
    }
    out
}

#[test]
fn ila_loads_its_18_bit_immediate_only() {
    for (imm, rt) in cases() {
        let imm = imm & 0x3_FFFF;
        let word = (ILA << 25) | (imm << 7) | u32::from(rt);
        let got = run(word, rt, splat(0xDEAD_BEEF));
        assert_eq!(got, splat(imm), "ila {word:#010x}: {got:#034x}");
    }
}

#[test]
fn iohl_ors_in_its_16_bit_immediate_only() {
    for (imm, rt) in cases() {
        let imm = imm & 0xFFFF;
        let word = (IOHL << 23) | (imm << 7) | u32::from(rt);
        for t in [0, splat(0xFFFF_0000)] {
            let got = run(word, rt, t);
            assert_eq!(got, t | splat(imm), "iohl {word:#010x}: {got:#034x}");
        }
    }
}

#[test]
fn the_reported_words() {
    assert_eq!(run(0x4200_0000, 0, splat(7)), 0);
    assert_eq!(run(0x6080_0000, 0, 0), 0);
}
