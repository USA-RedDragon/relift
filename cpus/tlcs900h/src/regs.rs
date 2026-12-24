//! The TLCS-900/H register file the lifter declares to `relift-ir`: one
//! slot per register of `cpus/tlcs900h/sail/tlcs900h.sail`, in the order of
//! the model.
//!
//! `xwa` to `xhl` are the live bank (the one RFP selects); `b0xwa` to
//! `b3xhl` hold each bank while it is not the live one, and the
//! instructions that change RFP store the live bank and load the new one.
//! The flags of F and F' are one-bit slots. `ret` is read only by the
//! interrupt entries: the address the interrupt returns to, which the
//! runtime stores before it runs an entry.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 53] = [
    d("xwa", Width::W32),
    d("xbc", Width::W32),
    d("xde", Width::W32),
    d("xhl", Width::W32),
    d("xix", Width::W32),
    d("xiy", Width::W32),
    d("xiz", Width::W32),
    d("xsp", Width::W32),
    d("b0xwa", Width::W32),
    d("b0xbc", Width::W32),
    d("b0xde", Width::W32),
    d("b0xhl", Width::W32),
    d("b1xwa", Width::W32),
    d("b1xbc", Width::W32),
    d("b1xde", Width::W32),
    d("b1xhl", Width::W32),
    d("b2xwa", Width::W32),
    d("b2xbc", Width::W32),
    d("b2xde", Width::W32),
    d("b2xhl", Width::W32),
    d("b3xwa", Width::W32),
    d("b3xbc", Width::W32),
    d("b3xde", Width::W32),
    d("b3xhl", Width::W32),
    d("rfp", Width::new(2)),
    d("iff", Width::new(3)),
    d("sf", Width::W1),
    d("zf", Width::W1),
    d("hf", Width::W1),
    d("vf", Width::W1),
    d("nf", Width::W1),
    d("cf", Width::W1),
    d("sa", Width::W1),
    d("za", Width::W1),
    d("ha", Width::W1),
    d("va", Width::W1),
    d("na", Width::W1),
    d("ca", Width::W1),
    d("dmas0", Width::W32),
    d("dmas1", Width::W32),
    d("dmas2", Width::W32),
    d("dmas3", Width::W32),
    d("dmad0", Width::W32),
    d("dmad1", Width::W32),
    d("dmad2", Width::W32),
    d("dmad3", Width::W32),
    d("dmam0", Width::W32),
    d("dmam1", Width::W32),
    d("dmam2", Width::W32),
    d("dmam3", Width::W32),
    d("intnest", Width::W16),
    d("ret", Width::W32),
    d("rep", Width::W1),
];

/// Live bank register XWA (bank RFP).
pub const XWA: Reg = Reg(0);
/// Live bank register XBC.
pub const XBC: Reg = Reg(1);
/// Live bank register XDE.
pub const XDE: Reg = Reg(2);
/// Live bank register XHL.
pub const XHL: Reg = Reg(3);
/// Index register XIX.
pub const XIX: Reg = Reg(4);
/// Index register XIY.
pub const XIY: Reg = Reg(5);
/// Index register XIZ.
pub const XIZ: Reg = Reg(6);
/// Stack pointer XSP.
pub const XSP: Reg = Reg(7);
/// XWA of bank 0 while bank 0 is not the live one.
pub const B0XWA: Reg = Reg(8);
/// XBC of bank 0 while bank 0 is not the live one.
pub const B0XBC: Reg = Reg(9);
/// XDE of bank 0 while bank 0 is not the live one.
pub const B0XDE: Reg = Reg(10);
/// XHL of bank 0 while bank 0 is not the live one.
pub const B0XHL: Reg = Reg(11);
/// XWA of bank 1 while bank 1 is not the live one.
pub const B1XWA: Reg = Reg(12);
/// XBC of bank 1 while bank 1 is not the live one.
pub const B1XBC: Reg = Reg(13);
/// XDE of bank 1 while bank 1 is not the live one.
pub const B1XDE: Reg = Reg(14);
/// XHL of bank 1 while bank 1 is not the live one.
pub const B1XHL: Reg = Reg(15);
/// XWA of bank 2 while bank 2 is not the live one.
pub const B2XWA: Reg = Reg(16);
/// XBC of bank 2 while bank 2 is not the live one.
pub const B2XBC: Reg = Reg(17);
/// XDE of bank 2 while bank 2 is not the live one.
pub const B2XDE: Reg = Reg(18);
/// XHL of bank 2 while bank 2 is not the live one.
pub const B2XHL: Reg = Reg(19);
/// XWA of bank 3 while bank 3 is not the live one.
pub const B3XWA: Reg = Reg(20);
/// XBC of bank 3 while bank 3 is not the live one.
pub const B3XBC: Reg = Reg(21);
/// XDE of bank 3 while bank 3 is not the live one.
pub const B3XDE: Reg = Reg(22);
/// XHL of bank 3 while bank 3 is not the live one.
pub const B3XHL: Reg = Reg(23);
/// Register file pointer: the live bank.
pub const RFP: Reg = Reg(24);
/// Interrupt mask level.
pub const IFF: Reg = Reg(25);
/// Sign flag.
pub const SF: Reg = Reg(26);
/// Zero flag.
pub const ZF: Reg = Reg(27);
/// Half-carry flag.
pub const HF: Reg = Reg(28);
/// Overflow/parity flag.
pub const VF: Reg = Reg(29);
/// Subtract flag.
pub const NF: Reg = Reg(30);
/// Carry flag.
pub const CF: Reg = Reg(31);
/// Sign flag of F'.
pub const SA: Reg = Reg(32);
/// Zero flag of F'.
pub const ZA: Reg = Reg(33);
/// Half-carry flag of F'.
pub const HA: Reg = Reg(34);
/// Overflow/parity flag of F'.
pub const VA: Reg = Reg(35);
/// Subtract flag of F'.
pub const NA: Reg = Reg(36);
/// Carry flag of F'.
pub const CA: Reg = Reg(37);
/// Micro-DMA source address of channel 0.
pub const DMAS0: Reg = Reg(38);
/// Micro-DMA source address of channel 1.
pub const DMAS1: Reg = Reg(39);
/// Micro-DMA source address of channel 2.
pub const DMAS2: Reg = Reg(40);
/// Micro-DMA source address of channel 3.
pub const DMAS3: Reg = Reg(41);
/// Micro-DMA destination address of channel 0.
pub const DMAD0: Reg = Reg(42);
/// Micro-DMA destination address of channel 1.
pub const DMAD1: Reg = Reg(43);
/// Micro-DMA destination address of channel 2.
pub const DMAD2: Reg = Reg(44);
/// Micro-DMA destination address of channel 3.
pub const DMAD3: Reg = Reg(45);
/// Micro-DMA count (low half) and mode (high half) of channel 0.
pub const DMAM0: Reg = Reg(46);
/// Micro-DMA count (low half) and mode (high half) of channel 1.
pub const DMAM1: Reg = Reg(47);
/// Micro-DMA count (low half) and mode (high half) of channel 2.
pub const DMAM2: Reg = Reg(48);
/// Micro-DMA count (low half) and mode (high half) of channel 3.
pub const DMAM3: Reg = Reg(49);
/// Interrupt nesting counter.
pub const INTNEST: Reg = Reg(50);
/// The address an interrupt entry returns to (slot `ret`).
pub const PC: Reg = Reg(51);
/// 1 while a repeat goes on (slot `rep`): its next round makes no fetch.
pub const REP: Reg = Reg(52);

/// The live registers by their 3-bit number.
pub const R32: [Reg; 8] = [XWA, XBC, XDE, XHL, XIX, XIY, XIZ, XSP];

/// The stored banks, bank `n` register `i` at `4n + i`.
pub const BANKS: [Reg; 16] = [
    B0XWA, B0XBC, B0XDE, B0XHL, B1XWA, B1XBC, B1XDE, B1XHL, B2XWA, B2XBC, B2XDE, B2XHL, B3XWA,
    B3XBC, B3XDE, B3XHL,
];

/// The slots of F's bits, bit 7 first (bits 5 and 3 read as 0).
pub const F_BITS: [Option<Reg>; 8] = [
    Some(SF),
    Some(ZF),
    None,
    Some(HF),
    None,
    Some(VF),
    Some(NF),
    Some(CF),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("tlcs900h", &DECLS)
}
