//! The x86-64 register file the lifter declares to `relift-ir` for 64-bit
//! mode: the slots of [`crate::regs`] with the model's 64-bit widths and
//! counts. The sixteen general-purpose registers are 64 bits, in encoding
//! order (RAX to RDI, then R8 to R15); the FS and GS bases and the x87
//! instruction and data pointers are 64 bits; there are sixteen XMM
//! registers. Every other slot is the IA-32 file's, under the same names,
//! so the 64-bit templates (`lift::generated64`) name them as the 32-bit
//! ones do.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

const W80: Width = Width::new(80);

/// The slots: name and width.
pub static DECLS: [RegDecl; 88] = [
    d("rax", Width::W64),
    d("rcx", Width::W64),
    d("rdx", Width::W64),
    d("rbx", Width::W64),
    d("rsp", Width::W64),
    d("rbp", Width::W64),
    d("rsi", Width::W64),
    d("rdi", Width::W64),
    d("r8", Width::W64),
    d("r9", Width::W64),
    d("r10", Width::W64),
    d("r11", Width::W64),
    d("r12", Width::W64),
    d("r13", Width::W64),
    d("r14", Width::W64),
    d("r15", Width::W64),
    d("cf", Width::W1),
    d("pf", Width::W1),
    d("af", Width::W1),
    d("zf", Width::W1),
    d("sf", Width::W1),
    d("of", Width::W1),
    d("df", Width::W1),
    d("ac", Width::W1),
    d("id", Width::W1),
    d("es", Width::W16),
    d("cs", Width::W16),
    d("ss", Width::W16),
    d("ds", Width::W16),
    d("fs", Width::W16),
    d("gs", Width::W16),
    d("fs_base", Width::W64),
    d("gs_base", Width::W64),
    d("xmm0", Width::W128),
    d("xmm1", Width::W128),
    d("xmm2", Width::W128),
    d("xmm3", Width::W128),
    d("xmm4", Width::W128),
    d("xmm5", Width::W128),
    d("xmm6", Width::W128),
    d("xmm7", Width::W128),
    d("xmm8", Width::W128),
    d("xmm9", Width::W128),
    d("xmm10", Width::W128),
    d("xmm11", Width::W128),
    d("xmm12", Width::W128),
    d("xmm13", Width::W128),
    d("xmm14", Width::W128),
    d("xmm15", Width::W128),
    d("mxcsr", Width::W32),
    d("st0", W80),
    d("st1", W80),
    d("st2", W80),
    d("st3", W80),
    d("st4", W80),
    d("st5", W80),
    d("st6", W80),
    d("st7", W80),
    d("fcw", Width::W16),
    d("fsw", Width::W16),
    d("ftw", Width::W16),
    d("fip", Width::W64),
    d("fcs", Width::W16),
    d("fop", Width::new(11)),
    d("fdp", Width::W64),
    d("fds", Width::W16),
    d("mmx_last", Width::W1),
    d("tf", Width::W1),
    d("rf", Width::W1),
    d("nt", Width::W1),
    d("iopl", Width::new(2)),
    d("if", Width::W1),
    d("ymmh0", Width::W128),
    d("ymmh1", Width::W128),
    d("ymmh2", Width::W128),
    d("ymmh3", Width::W128),
    d("ymmh4", Width::W128),
    d("ymmh5", Width::W128),
    d("ymmh6", Width::W128),
    d("ymmh7", Width::W128),
    d("ymmh8", Width::W128),
    d("ymmh9", Width::W128),
    d("ymmh10", Width::W128),
    d("ymmh11", Width::W128),
    d("ymmh12", Width::W128),
    d("ymmh13", Width::W128),
    d("ymmh14", Width::W128),
    d("ymmh15", Width::W128),
];

/// The first general-purpose register, RAX; register `n` of the encoding
/// is `Reg(n)`.
pub const RAX: Reg = Reg(0);
/// RCX.
pub const RCX: Reg = Reg(1);
/// RDX.
pub const RDX: Reg = Reg(2);
/// RBX.
pub const RBX: Reg = Reg(3);
/// The stack pointer.
pub const RSP: Reg = Reg(4);
/// RBP.
pub const RBP: Reg = Reg(5);
/// RSI.
pub const RSI: Reg = Reg(6);
/// RDI.
pub const RDI: Reg = Reg(7);
/// R8.
pub const R8: Reg = Reg(8);
/// R9.
pub const R9: Reg = Reg(9);
/// R10.
pub const R10: Reg = Reg(10);
/// R11.
pub const R11: Reg = Reg(11);
/// R12.
pub const R12: Reg = Reg(12);
/// R13.
pub const R13: Reg = Reg(13);
/// R14.
pub const R14: Reg = Reg(14);
/// R15.
pub const R15: Reg = Reg(15);
/// Carry flag.
pub const CF: Reg = Reg(16);
/// Parity flag.
pub const PF: Reg = Reg(17);
/// Auxiliary carry flag.
pub const AF: Reg = Reg(18);
/// Zero flag.
pub const ZF: Reg = Reg(19);
/// Sign flag.
pub const SF: Reg = Reg(20);
/// Overflow flag.
pub const OF: Reg = Reg(21);
/// Direction flag.
pub const DF: Reg = Reg(22);
/// Alignment-check flag.
pub const AC: Reg = Reg(23);
/// ID flag.
pub const ID: Reg = Reg(24);
/// The first segment selector, ES; segment `n` of the model
/// (ES CS SS DS FS GS) is `Reg(ES.0 + n)`.
pub const ES: Reg = Reg(25);
/// The base of FS.
pub const FS_BASE: Reg = Reg(31);
/// The base of GS.
pub const GS_BASE: Reg = Reg(32);
/// XMM0; XMM `n` is `Reg(XMM0.0 + n)`.
pub const XMM0: Reg = Reg(33);
/// MXCSR.
pub const MXCSR: Reg = Reg(49);
/// Physical x87 register 0; physical register `n` is `Reg(ST0.0 + n)`.
pub const ST0: Reg = Reg(50);
/// The x87 control word.
pub const FCW: Reg = Reg(58);
/// The x87 status word, TOP in bits 13:11.
pub const FSW: Reg = Reg(59);
/// The x87 tag word, two bits per physical register, 11 empty.
pub const FTW: Reg = Reg(60);
/// The last x87 instruction's address.
pub const FIP: Reg = Reg(61);
/// Its code segment selector.
pub const FCS: Reg = Reg(62);
/// Its opcode.
pub const FOP: Reg = Reg(63);
/// Its memory operand's offset.
pub const FDP: Reg = Reg(64);
/// Its memory operand's segment selector.
pub const FDS: Reg = Reg(65);
/// MMX instructions ran after the last x87 instruction.
pub const MMX_LAST: Reg = Reg(66);
/// Trap flag.
pub const TF: Reg = Reg(67);
/// Resume flag.
pub const RF: Reg = Reg(68);
/// Nested-task flag.
pub const NT: Reg = Reg(69);
/// I/O privilege level.
pub const IOPL: Reg = Reg(70);
/// Interrupt-enable flag.
pub const IF: Reg = Reg(71);

/// The number of general-purpose registers.
pub const GPRS: u32 = 16;
/// The number of XMM registers.
pub const XMMS: u32 = 16;

/// The register file, built once: `RegFile::new` checks the slot names
/// pairwise, and the lifter asks for the file per instruction.
pub fn regs() -> RegFile {
    static FILE: std::sync::OnceLock<RegFile> = std::sync::OnceLock::new();
    *FILE.get_or_init(|| RegFile::new("x86_64", &DECLS))
}

/// General-purpose register `n` (0 to 15, encoding order).
pub fn gpr(n: u32) -> Reg {
    Reg(RAX.0 + n as u16)
}

/// The selector of segment `n` (0 to 5: ES CS SS DS FS GS).
pub fn seg(n: u32) -> Reg {
    Reg(ES.0 + n as u16)
}

/// XMM register `n` (0 to 15).
pub fn xmm(n: u32) -> Reg {
    Reg(XMM0.0 + n as u16)
}

/// Bits 255 to 128 of YMM0; those of YMM `n` are `Reg(YMMH0.0 + n)`.
pub const YMMH0: Reg = Reg(72);

/// Bits 255 to 128 of YMM `n` (0 to 15).
pub fn ymmh(n: u32) -> Reg {
    Reg(YMMH0.0 + n as u16)
}

/// Physical x87 register `n` (0 to 7).
pub fn st(n: u32) -> Reg {
    Reg(ST0.0 + n as u16)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn named_slots_match_the_declarations() {
        let names = [
            (RAX, "rax"),
            (R15, "r15"),
            (CF, "cf"),
            (ID, "id"),
            (ES, "es"),
            (FS_BASE, "fs_base"),
            (GS_BASE, "gs_base"),
            (XMM0, "xmm0"),
            (xmm(15), "xmm15"),
            (MXCSR, "mxcsr"),
            (ST0, "st0"),
            (FCW, "fcw"),
            (FIP, "fip"),
            (FDS, "fds"),
            (MMX_LAST, "mmx_last"),
            (IF, "if"),
            (YMMH0, "ymmh0"),
            (ymmh(15), "ymmh15"),
        ];
        for (r, n) in names {
            assert_eq!(DECLS[r.index()].name, n);
        }
        assert_eq!(seg(5), Reg(30));
    }
}
