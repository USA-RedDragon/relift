//! The 68000 register file the lifter declares to `relift-ir`: D0-D7,
//! A0-A6, the two stack pointers (A7 is USP or ISP by SR.S, as in the
//! model), the SR bits the 68000 has, the block's clocks and the
//! processor state of STOP and a double bus fault, and the two inputs of
//! an entry block.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 29] = [
    d("d0", Width::W32),
    d("d1", Width::W32),
    d("d2", Width::W32),
    d("d3", Width::W32),
    d("d4", Width::W32),
    d("d5", Width::W32),
    d("d6", Width::W32),
    d("d7", Width::W32),
    d("a0", Width::W32),
    d("a1", Width::W32),
    d("a2", Width::W32),
    d("a3", Width::W32),
    d("a4", Width::W32),
    d("a5", Width::W32),
    d("a6", Width::W32),
    d("usp", Width::W32),
    d("isp", Width::W32),
    d("t1", Width::W1),
    d("s", Width::W1),
    d("ipl", Width::new(3)),
    d("x", Width::W1),
    d("n", Width::W1),
    d("z", Width::W1),
    d("v", Width::W1),
    d("c", Width::W1),
    d("cyc", Width::W32),
    d("pstate", Width::new(2)),
    d("ret", Width::W32),
    d("level", Width::new(3)),
];

/// Data register `n` (0-7).
#[must_use]
pub const fn dreg(n: u32) -> Reg {
    Reg(n as u16)
}

/// Address register `n` (0-6); A7 is [`USP`] or [`ISP`].
#[must_use]
pub const fn areg(n: u32) -> Reg {
    Reg(8 + n as u16)
}

/// The user stack pointer.
pub const USP: Reg = Reg(15);
/// The supervisor (interrupt) stack pointer.
pub const ISP: Reg = Reg(16);
/// SR bit 15, trace.
pub const T1: Reg = Reg(17);
/// SR bit 13, supervisor state.
pub const S: Reg = Reg(18);
/// SR bits 10-8, the interrupt mask.
pub const IPL: Reg = Reg(19);
/// CCR extend.
pub const X: Reg = Reg(20);
/// CCR negative.
pub const N: Reg = Reg(21);
/// CCR zero.
pub const Z: Reg = Reg(22);
/// CCR overflow.
pub const V: Reg = Reg(23);
/// CCR carry.
pub const C: Reg = Reg(24);
/// The clocks of the block, written at its end.
pub const CYC: Reg = Reg(25);
/// The model's PROC_STATE: 0 normal, 1 stopped, 2 halted.
pub const PSTATE: Reg = Reg(26);
/// The return address of an entry block, which the runtime stores before
/// it runs one.
pub const RET: Reg = Reg(27);
/// The interrupt mask an entry block sets: the level of the interrupt, or
/// the current mask for an exception the runtime raises.
pub const LEVEL: Reg = Reg(28);

/// The register file.
#[must_use]
pub fn file() -> RegFile {
    RegFile::new("m68000", &DECLS)
}

/// SR from the slots' values, indexed by slot.
#[must_use]
pub fn sr(slots: &[u128]) -> u16 {
    let b = |r: Reg, k: u32| ((slots[usize::from(r.0)] as u16) & 1) << k;
    b(T1, 15)
        | b(S, 13)
        | ((slots[usize::from(IPL.0)] as u16) & 7) << 8
        | b(X, 4)
        | b(N, 3)
        | b(Z, 2)
        | b(V, 1)
        | b(C, 0)
}

/// Writes SR's bits into the slots, indexed by slot.
pub fn set_sr(slots: &mut [u128], sr: u16) {
    let mut put = |r: Reg, v: u16| slots[usize::from(r.0)] = u128::from(v);
    put(T1, sr >> 15 & 1);
    put(S, sr >> 13 & 1);
    put(IPL, sr >> 8 & 7);
    put(X, sr >> 4 & 1);
    put(N, sr >> 3 & 1);
    put(Z, sr >> 2 & 1);
    put(V, sr >> 1 & 1);
    put(C, sr & 1);
}
