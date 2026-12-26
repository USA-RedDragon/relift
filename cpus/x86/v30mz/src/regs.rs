//! The V30MZ register file the lifter declares to `relift-ir`: one slot per
//! register of `cpus/x86/v30mz/sail/v30mz.sail`, in the order of the model.
//!
//! The eight word registers, the four segment registers, one one-bit slot
//! per PSW flag and REP, 1 while a repeated string instruction goes on.
//! `ret` is read only by the interrupt entries: the IP the interrupt returns
//! to (at CS), which the runtime stores before it runs an entry. `bcdi`,
//! `bcdnz` and `bcdcy` carry the V30's ADD4S, SUB4S and CMP4S from one
//! round to the next.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slots: name and width.
pub static DECLS: [RegDecl; 24] = [
    d("ax", Width::W16),
    d("cx", Width::W16),
    d("dx", Width::W16),
    d("bx", Width::W16),
    d("sp", Width::W16),
    d("bp", Width::W16),
    d("si", Width::W16),
    d("di", Width::W16),
    d("es", Width::W16),
    d("cs", Width::W16),
    d("ss", Width::W16),
    d("ds", Width::W16),
    d("cy", Width::W1),
    d("p", Width::W1),
    d("ac", Width::W1),
    d("z", Width::W1),
    d("s", Width::W1),
    d("brk", Width::W1),
    d("ie", Width::W1),
    d("dir", Width::W1),
    d("v", Width::W1),
    d("md", Width::W1),
    d("rep", Width::W1),
    d("ret", Width::W16),
];

static V30_DECLS: [RegDecl; 28] = {
    let mut all = [d("", Width::W1); 28];
    let mut i = 0;
    while i < DECLS.len() {
        all[i] = d(DECLS[i].name, DECLS[i].width);
        i += 1;
    }
    all[24] = d("bcdi", Width::W8);
    all[25] = d("bcdnz", Width::W1);
    all[26] = d("bcdcy", Width::W1);
    all[27] = d("bitfield", Width::W64);
    all
};

/// Accumulator AX (AW).
pub const AX: Reg = Reg(0);
/// Count register CX (CW).
pub const CX: Reg = Reg(1);
/// Data register DX (DW).
pub const DX: Reg = Reg(2);
/// Base register BX (BW).
pub const BX: Reg = Reg(3);
/// Stack pointer SP.
pub const SP: Reg = Reg(4);
/// Base pointer BP.
pub const BP: Reg = Reg(5);
/// Source index SI (IX).
pub const SI: Reg = Reg(6);
/// Destination index DI (IY).
pub const DI: Reg = Reg(7);
/// Extra segment ES (DS1).
pub const ES: Reg = Reg(8);
/// Code segment CS (PS).
pub const CS: Reg = Reg(9);
/// Stack segment SS.
pub const SS: Reg = Reg(10);
/// Data segment DS (DS0).
pub const DS: Reg = Reg(11);
/// Carry flag.
pub const CY: Reg = Reg(12);
/// Parity flag.
pub const P: Reg = Reg(13);
/// Auxiliary carry flag.
pub const AC: Reg = Reg(14);
/// Zero flag.
pub const Z: Reg = Reg(15);
/// Sign flag.
pub const S: Reg = Reg(16);
/// Break (trap) flag.
pub const BRK: Reg = Reg(17);
/// Interrupt enable flag.
pub const IE: Reg = Reg(18);
/// Direction flag.
pub const DIR: Reg = Reg(19);
/// Overflow flag.
pub const V: Reg = Reg(20);
/// Mode flag (bit 15 of the PSW).
pub const MD: Reg = Reg(21);
/// 1 while a repeated string instruction goes on (slot `rep`): its next
/// round charges no prefix clocks.
pub const REP: Reg = Reg(22);
/// The IP an interrupt entry returns to (slot `ret`).
pub const RET: Reg = Reg(23);
/// The V30 packed BCD instructions' byte pair index between rounds.
pub const BCDI: Reg = Reg(24);
/// Whether a V30 packed BCD instruction has written a nonzero byte so far.
pub const BCDNZ: Reg = Reg(25);
/// The running carry of a V30 packed BCD instruction.
pub const BCDCY: Reg = Reg(26);
/// INS/EXT operands and the first word retained across a lifted continuation.
pub const BITFIELD: Reg = Reg(27);

/// The word registers by their 3-bit number.
pub const R16: [Reg; 8] = [AX, CX, DX, BX, SP, BP, SI, DI];

/// The segment registers by their 2-bit number.
pub const SEGS: [Reg; 4] = [ES, CS, SS, DS];

/// The slots of the PSW's bits, bit 15 first (the others read as fixed
/// values: bits 12 to 14 and 1 as 1, bits 3 and 5 as 0).
pub const PSW_BITS: [Option<Reg>; 16] = [
    Some(MD),
    None,
    None,
    None,
    Some(V),
    Some(DIR),
    Some(IE),
    Some(BRK),
    Some(S),
    Some(Z),
    None,
    Some(AC),
    None,
    Some(P),
    None,
    Some(CY),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("v30mz", &DECLS)
}

impl crate::Profile {
    /// The register file used by this profile's lifted blocks.
    pub fn regs(self) -> RegFile {
        match self {
            Self::V30mz => regs(),
            Self::V30 => RegFile::new("v30", &V30_DECLS),
        }
    }
}
