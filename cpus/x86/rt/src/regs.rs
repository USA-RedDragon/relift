//! The IA-32 register file the lifter declares to `relift-ir`: one slot per
//! piece of user-visible state of the Sail x86 model (`sail-x86`
//! `model/regs.sail` and `model/rflags.sail`) that 32-bit protected-mode
//! user code reaches.
//!
//! The general-purpose registers are 32 bits, in encoding order. The flags
//! of EFLAGS that instructions compute are one-bit slots, as the model keeps
//! them, so a flag nobody reads is dead code to the IR. The segment bases
//! of FS and GS are slots of their own (`fs_base`, `gs_base`); the other
//! segments are flat with base 0. The x87 stack is the model's: eight
//! physical 80-bit registers, the TOP field in the status word and the tag
//! word, two bits per physical register. Bits 255 to 128 of each YMM
//! register are a slot of their own (`ymmh`), after the others.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn d(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

const W80: Width = Width::new(80);

/// The slots: name and width.
pub static DECLS: [RegDecl; 64] = [
    d("eax", Width::W32),
    d("ecx", Width::W32),
    d("edx", Width::W32),
    d("ebx", Width::W32),
    d("esp", Width::W32),
    d("ebp", Width::W32),
    d("esi", Width::W32),
    d("edi", Width::W32),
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
    d("fs_base", Width::W32),
    d("gs_base", Width::W32),
    d("xmm0", Width::W128),
    d("xmm1", Width::W128),
    d("xmm2", Width::W128),
    d("xmm3", Width::W128),
    d("xmm4", Width::W128),
    d("xmm5", Width::W128),
    d("xmm6", Width::W128),
    d("xmm7", Width::W128),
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
    d("fip", Width::W32),
    d("fcs", Width::W16),
    d("fop", Width::new(11)),
    d("fdp", Width::W32),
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
];

/// The first general-purpose register, EAX; register `n` of the encoding
/// is `Reg(n)`.
pub const EAX: Reg = Reg(0);
/// ECX.
pub const ECX: Reg = Reg(1);
/// EDX.
pub const EDX: Reg = Reg(2);
/// EBX.
pub const EBX: Reg = Reg(3);
/// The stack pointer.
pub const ESP: Reg = Reg(4);
/// EBP.
pub const EBP: Reg = Reg(5);
/// ESI.
pub const ESI: Reg = Reg(6);
/// EDI.
pub const EDI: Reg = Reg(7);
/// Carry flag.
pub const CF: Reg = Reg(8);
/// Parity flag.
pub const PF: Reg = Reg(9);
/// Auxiliary carry flag.
pub const AF: Reg = Reg(10);
/// Zero flag.
pub const ZF: Reg = Reg(11);
/// Sign flag.
pub const SF: Reg = Reg(12);
/// Overflow flag.
pub const OF: Reg = Reg(13);
/// Direction flag.
pub const DF: Reg = Reg(14);
/// Alignment-check flag (EFLAGS bit 18; no check at CPL 3 without CR0.AM).
pub const AC: Reg = Reg(15);
/// ID flag (EFLAGS bit 21).
pub const ID: Reg = Reg(16);
/// The first segment selector, ES; segment `n` of the model
/// (ES CS SS DS FS GS) is `Reg(ES.0 + n)`.
pub const ES: Reg = Reg(17);
/// The base of FS.
pub const FS_BASE: Reg = Reg(23);
/// The base of GS.
pub const GS_BASE: Reg = Reg(24);
/// XMM0; XMM `n` is `Reg(XMM0.0 + n)`.
pub const XMM0: Reg = Reg(25);
/// MXCSR.
pub const MXCSR: Reg = Reg(33);
/// Physical x87 register 0; physical register `n` is `Reg(ST0.0 + n)`.
pub const ST0: Reg = Reg(34);
/// The x87 control word.
pub const FCW: Reg = Reg(42);
/// The x87 status word, TOP in bits 13:11.
pub const FSW: Reg = Reg(43);
/// The x87 tag word, two bits per physical register, 11 empty.
pub const FTW: Reg = Reg(44);
/// The last x87 instruction's address.
pub const FIP: Reg = Reg(45);
/// Its code segment selector.
pub const FCS: Reg = Reg(46);
/// Its opcode.
pub const FOP: Reg = Reg(47);
/// Its memory operand's offset.
pub const FDP: Reg = Reg(48);
/// Its memory operand's segment selector.
pub const FDS: Reg = Reg(49);
/// MMX instructions ran after the last x87 instruction.
pub const MMX_LAST: Reg = Reg(50);
/// Trap flag.
pub const TF: Reg = Reg(51);
/// Resume flag.
pub const RF: Reg = Reg(52);
/// Nested-task flag.
pub const NT: Reg = Reg(53);
/// I/O privilege level.
pub const IOPL: Reg = Reg(54);
/// Interrupt-enable flag.
pub const IF: Reg = Reg(55);

/// Bits 255 to 128 of YMM0; those of YMM `n` are `Reg(YMMH0.0 + n)`.
pub const YMMH0: Reg = Reg(56);

/// The register file, built once: `RegFile::new` checks the slot names
/// pairwise, and the lifter asks for the file per instruction.
pub fn regs() -> RegFile {
    static FILE: std::sync::OnceLock<RegFile> = std::sync::OnceLock::new();
    *FILE.get_or_init(|| RegFile::new("x86", &DECLS))
}

/// General-purpose register `n` (0 to 7, encoding order).
pub fn gpr(n: u32) -> Reg {
    Reg(EAX.0 + n as u16)
}

/// The selector of segment `n` (0 to 5: ES CS SS DS FS GS).
pub fn seg(n: u32) -> Reg {
    Reg(ES.0 + n as u16)
}

/// XMM register `n` (0 to 7).
pub fn xmm(n: u32) -> Reg {
    Reg(XMM0.0 + n as u16)
}

/// Bits 255 to 128 of YMM `n` (0 to 7).
pub fn ymmh(n: u32) -> Reg {
    Reg(YMMH0.0 + n as u16)
}

/// Physical x87 register `n` (0 to 7).
pub fn st(n: u32) -> Reg {
    Reg(ST0.0 + n as u16)
}
