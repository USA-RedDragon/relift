//! The F8 register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/f8/sail/f8.sail`, in the order of the model.
//!
//! W is split into WS, WC, WZ, WO and ICB (bits 0 to 4). The 64-byte
//! scratchpad lives on the bus at [`SCRATCH`] plus the register number.
//! `pc` is read only by the interrupt entry: the address the interrupt
//! returns to, which the runtime stores before it runs the entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 11] = [
    d("a", Width::W8),
    d("ws", Width::W1),
    d("wc", Width::W1),
    d("wz", Width::W1),
    d("wo", Width::W1),
    d("icb", Width::W1),
    d("is", Width::new(6)),
    d("pc1", Width::W16),
    d("dc0", Width::W16),
    d("dc1", Width::W16),
    d("pc", Width::W16),
];

/// Accumulator.
pub const A: Reg = Reg(0);
/// Sign, W bit 0: set when bit 7 of the result is 0.
pub const WS: Reg = Reg(1);
/// Carry, W bit 1.
pub const WC: Reg = Reg(2);
/// Zero, W bit 2.
pub const WZ: Reg = Reg(3);
/// Overflow, W bit 3.
pub const WO: Reg = Reg(4);
/// Interrupt control bit, W bit 4.
pub const ICB: Reg = Reg(5);
/// The scratchpad pointer ISAR.
pub const IS: Reg = Reg(6);
/// The stack register PC1.
pub const PC1: Reg = Reg(7);
/// Data counter 0.
pub const DC0: Reg = Reg(8);
/// Data counter 1.
pub const DC1: Reg = Reg(9);
/// The address an interrupt entry returns to.
pub const PC: Reg = Reg(10);

/// The bus address of scratchpad register 0.
pub const SCRATCH: u64 = 0x1_0000;
/// The bus address of I/O port 0.
pub const PORT: u64 = 0x1_0100;
/// The low byte of the interrupting device's vector; the high byte is at
/// the next address.
pub const VECTOR: u64 = 0x1_0200;

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("f8", &DECLS)
}

/// The W flag slots with their bit.
pub const W_BITS: [(Reg, u32); 5] = [(WS, 0), (WC, 1), (WZ, 2), (WO, 3), (ICB, 4)];
