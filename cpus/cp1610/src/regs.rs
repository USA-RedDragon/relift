//! The CP1610 register file the lifter declares to `relift-ir`: one slot
//! per register of `cpus/cp1610/sail/cp1610.sail`, in the order of the
//! model.
//!
//! R7, the program counter, has no slot: a block knows its own address and
//! leaves through its exit. The flags S Z O C are one-bit slots (bits 7, 6,
//! 5 and 4 of the status word GSWD writes), `fi` is the interrupt enable
//! flip-flop. `pc` is read only by the interrupt entry: the address the
//! interrupt returns to, which the runtime stores before it runs the entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 13] = [
    d("r0", Width::W16),
    d("r1", Width::W16),
    d("r2", Width::W16),
    d("r3", Width::W16),
    d("r4", Width::W16),
    d("r5", Width::W16),
    d("r6", Width::W16),
    d("fs", Width::W1),
    d("fz", Width::W1),
    d("fo", Width::W1),
    d("fc", Width::W1),
    d("fi", Width::W1),
    d("pc", Width::W16),
];

/// R0.
pub const R0: Reg = Reg(0);
/// R1.
pub const R1: Reg = Reg(1);
/// R2.
pub const R2: Reg = Reg(2);
/// R3.
pub const R3: Reg = Reg(3);
/// R4, auto-incrementing.
pub const R4: Reg = Reg(4);
/// R5, auto-incrementing.
pub const R5: Reg = Reg(5);
/// R6, the stack pointer.
pub const R6: Reg = Reg(6);
/// Sign flag.
pub const FS: Reg = Reg(7);
/// Zero flag.
pub const FZ: Reg = Reg(8);
/// Overflow flag.
pub const FO: Reg = Reg(9);
/// Carry flag.
pub const FC: Reg = Reg(10);
/// Interrupt enable.
pub const FI: Reg = Reg(11);
/// The address the interrupt entry returns to.
pub const PC: Reg = Reg(12);

/// R0 to R6 in order.
pub const GPR: [Reg; 7] = [R0, R1, R2, R3, R4, R5, R6];

/// The flag slots with their bit in the status word.
pub const SW_BITS: [(Reg, u32); 4] = [(FS, 7), (FZ, 6), (FO, 5), (FC, 4)];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("cp1610", &DECLS)
}
