//! The V810 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/v810/sail/v810.sail`.
//!
//! r0 has a slot that nothing writes (reads of r0 lift to 0). The PSW is
//! split into its fields: Z, S, OV, CY, ID, AE, EP and NP are one-bit
//! slots, `fpf` the six floating-point flags (PSW bits 4 to 9: FPR, FUD,
//! FOV, FZD, FIV, FRO from bit 0) and `il` the interrupt level (PSW bits
//! 16 to 19), so the PSW is built only where an instruction reads it whole.
//! `ret` is read only by the entry blocks (the address they save, which the
//! runtime stores first); `fatal` is 0, or `0x10000` plus the exception
//! code of a fatal exception an instruction took, for the runtime to run
//! the fatal entry block at the block's sync point. `lastop` is the kind of
//! the instruction that ran before (the model's `LastOp`), for the load,
//! store and OUT interlocks.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 54] = [
    d("r0", Width::W32),
    d("r1", Width::W32),
    d("r2", Width::W32),
    d("r3", Width::W32),
    d("r4", Width::W32),
    d("r5", Width::W32),
    d("r6", Width::W32),
    d("r7", Width::W32),
    d("r8", Width::W32),
    d("r9", Width::W32),
    d("r10", Width::W32),
    d("r11", Width::W32),
    d("r12", Width::W32),
    d("r13", Width::W32),
    d("r14", Width::W32),
    d("r15", Width::W32),
    d("r16", Width::W32),
    d("r17", Width::W32),
    d("r18", Width::W32),
    d("r19", Width::W32),
    d("r20", Width::W32),
    d("r21", Width::W32),
    d("r22", Width::W32),
    d("r23", Width::W32),
    d("r24", Width::W32),
    d("r25", Width::W32),
    d("r26", Width::W32),
    d("r27", Width::W32),
    d("r28", Width::W32),
    d("r29", Width::W32),
    d("r30", Width::W32),
    d("r31", Width::W32),
    d("z", Width::W1),
    d("s", Width::W1),
    d("ov", Width::W1),
    d("cy", Width::W1),
    d("fpf", Width::new(6)),
    d("id", Width::W1),
    d("ae", Width::W1),
    d("ep", Width::W1),
    d("np", Width::W1),
    d("il", Width::new(4)),
    d("eipc", Width::W32),
    d("eipsw", Width::W32),
    d("fepc", Width::W32),
    d("fepsw", Width::W32),
    d("ecr", Width::W32),
    d("pir", Width::W32),
    d("tkcw", Width::W32),
    d("chcw", Width::W32),
    d("adtre", Width::W32),
    d("ret", Width::W32),
    d("fatal", Width::W32),
    d("lastop", Width::new(3)),
];

/// General register `n`, 0 to 31.
pub const fn r(n: u16) -> Reg {
    Reg(n & 31)
}

/// r3, the stack pointer.
pub const SP: Reg = Reg(3);
/// r31, the link register of `JAL`.
pub const LP: Reg = Reg(31);
/// PSW.Z, bit 0.
pub const Z: Reg = Reg(32);
/// PSW.S, bit 1.
pub const S: Reg = Reg(33);
/// PSW.OV, bit 2.
pub const OV: Reg = Reg(34);
/// PSW.CY, bit 3.
pub const CY: Reg = Reg(35);
/// PSW bits 4 to 9: FPR, FUD, FOV, FZD, FIV, FRO.
pub const FPF: Reg = Reg(36);
/// PSW.ID, bit 12: interrupts disabled.
pub const ID: Reg = Reg(37);
/// PSW.AE, bit 13: the address trap enabled.
pub const AE: Reg = Reg(38);
/// PSW.EP, bit 14: an exception is being handled.
pub const EP: Reg = Reg(39);
/// PSW.NP, bit 15: an NMI or duplexed exception is being handled.
pub const NP: Reg = Reg(40);
/// PSW bits 16 to 19: the interrupt level.
pub const IL: Reg = Reg(41);
/// The PC saved by an exception or interrupt.
pub const EIPC: Reg = Reg(42);
/// The PSW saved by an exception or interrupt.
pub const EIPSW: Reg = Reg(43);
/// The PC saved by the NMI or a duplexed exception.
pub const FEPC: Reg = Reg(44);
/// The PSW saved by the NMI or a duplexed exception.
pub const FEPSW: Reg = Reg(45);
/// The exception cause register.
pub const ECR: Reg = Reg(46);
/// The processor id register.
pub const PIR: Reg = Reg(47);
/// The task control word.
pub const TKCW: Reg = Reg(48);
/// The cache control word.
pub const CHCW: Reg = Reg(49);
/// The address trap register.
pub const ADTRE: Reg = Reg(50);
/// The address an entry block saves.
pub const RET: Reg = Reg(51);
/// A fatal exception taken: `0x10000` plus its code, or 0.
pub const FATAL: Reg = Reg(52);
/// The kind of the instruction that ran before: 0 any other, 1 a load, 2 one
/// store, 3 an IN, 4 one OUT, 5 an instruction of many clocks that does not
/// use the bus, 6 the second or a later store in a row, 7 the second or a
/// later OUT in a row.
pub const LASTOP: Reg = Reg(53);

/// The V810 register file.
pub fn regs() -> RegFile {
    RegFile::new("v810", &DECLS)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn layout() {
        let f = regs();
        assert_eq!(f.len(), 54);
        assert_eq!(f.decls()[SP.index()].name, "r3");
        assert_eq!(f.decls()[IL.index()].name, "il");
        assert_eq!(f.decls()[FATAL.index()].name, "fatal");
    }
}
