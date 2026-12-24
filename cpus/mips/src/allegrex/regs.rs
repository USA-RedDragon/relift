//! The Allegrex register file, with the model's register names: slots 0 to
//! 31 are the general registers `r0` to `r31` (`r0` reads 0 and is never
//! written), then `HI` and `LO`, the COP0 registers the overlay keeps, the LL/SC link
//! (`CP0LLBit`, `CP0LLAddr`), the FPU registers `f0` to `f31` and `FCR31`, the VFPU registers `v0` to `v127`
//! (slot matrix * 16 + column * 4 + row) and the VFPU control registers
//! `VFPU_PFXS`, `VFPU_PFXT`, `VFPU_PFXD` and `VFPU_CC`, then the random
//! generator's state `VFPU_RCX0` to `VFPU_RCX7`. The model's registers are 64
//! bits; `St` sign-extends a read of a general register, HI or LO and keeps
//! the low word of a write. The PC is not a slot: a block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

static DECLS: [RegDecl; 213] = [
    decl("r0", Width::W32),
    decl("r1", Width::W32),
    decl("r2", Width::W32),
    decl("r3", Width::W32),
    decl("r4", Width::W32),
    decl("r5", Width::W32),
    decl("r6", Width::W32),
    decl("r7", Width::W32),
    decl("r8", Width::W32),
    decl("r9", Width::W32),
    decl("r10", Width::W32),
    decl("r11", Width::W32),
    decl("r12", Width::W32),
    decl("r13", Width::W32),
    decl("r14", Width::W32),
    decl("r15", Width::W32),
    decl("r16", Width::W32),
    decl("r17", Width::W32),
    decl("r18", Width::W32),
    decl("r19", Width::W32),
    decl("r20", Width::W32),
    decl("r21", Width::W32),
    decl("r22", Width::W32),
    decl("r23", Width::W32),
    decl("r24", Width::W32),
    decl("r25", Width::W32),
    decl("r26", Width::W32),
    decl("r27", Width::W32),
    decl("r28", Width::W32),
    decl("r29", Width::W32),
    decl("r30", Width::W32),
    decl("r31", Width::W32),
    decl("HI", Width::W32),
    decl("LO", Width::W32),
    decl("CP0BadVAddr", Width::W32),
    decl("CP0Status", Width::W32),
    decl("CP0Cause", Width::W32),
    decl("CP0EPC", Width::W32),
    decl("CP0LLBit", Width::W1),
    decl("CP0LLAddr", Width::W64),
    decl("f0", Width::W32),
    decl("f1", Width::W32),
    decl("f2", Width::W32),
    decl("f3", Width::W32),
    decl("f4", Width::W32),
    decl("f5", Width::W32),
    decl("f6", Width::W32),
    decl("f7", Width::W32),
    decl("f8", Width::W32),
    decl("f9", Width::W32),
    decl("f10", Width::W32),
    decl("f11", Width::W32),
    decl("f12", Width::W32),
    decl("f13", Width::W32),
    decl("f14", Width::W32),
    decl("f15", Width::W32),
    decl("f16", Width::W32),
    decl("f17", Width::W32),
    decl("f18", Width::W32),
    decl("f19", Width::W32),
    decl("f20", Width::W32),
    decl("f21", Width::W32),
    decl("f22", Width::W32),
    decl("f23", Width::W32),
    decl("f24", Width::W32),
    decl("f25", Width::W32),
    decl("f26", Width::W32),
    decl("f27", Width::W32),
    decl("f28", Width::W32),
    decl("f29", Width::W32),
    decl("f30", Width::W32),
    decl("f31", Width::W32),
    decl("FCR31", Width::W32),
    decl("v0", Width::W32),
    decl("v1", Width::W32),
    decl("v2", Width::W32),
    decl("v3", Width::W32),
    decl("v4", Width::W32),
    decl("v5", Width::W32),
    decl("v6", Width::W32),
    decl("v7", Width::W32),
    decl("v8", Width::W32),
    decl("v9", Width::W32),
    decl("v10", Width::W32),
    decl("v11", Width::W32),
    decl("v12", Width::W32),
    decl("v13", Width::W32),
    decl("v14", Width::W32),
    decl("v15", Width::W32),
    decl("v16", Width::W32),
    decl("v17", Width::W32),
    decl("v18", Width::W32),
    decl("v19", Width::W32),
    decl("v20", Width::W32),
    decl("v21", Width::W32),
    decl("v22", Width::W32),
    decl("v23", Width::W32),
    decl("v24", Width::W32),
    decl("v25", Width::W32),
    decl("v26", Width::W32),
    decl("v27", Width::W32),
    decl("v28", Width::W32),
    decl("v29", Width::W32),
    decl("v30", Width::W32),
    decl("v31", Width::W32),
    decl("v32", Width::W32),
    decl("v33", Width::W32),
    decl("v34", Width::W32),
    decl("v35", Width::W32),
    decl("v36", Width::W32),
    decl("v37", Width::W32),
    decl("v38", Width::W32),
    decl("v39", Width::W32),
    decl("v40", Width::W32),
    decl("v41", Width::W32),
    decl("v42", Width::W32),
    decl("v43", Width::W32),
    decl("v44", Width::W32),
    decl("v45", Width::W32),
    decl("v46", Width::W32),
    decl("v47", Width::W32),
    decl("v48", Width::W32),
    decl("v49", Width::W32),
    decl("v50", Width::W32),
    decl("v51", Width::W32),
    decl("v52", Width::W32),
    decl("v53", Width::W32),
    decl("v54", Width::W32),
    decl("v55", Width::W32),
    decl("v56", Width::W32),
    decl("v57", Width::W32),
    decl("v58", Width::W32),
    decl("v59", Width::W32),
    decl("v60", Width::W32),
    decl("v61", Width::W32),
    decl("v62", Width::W32),
    decl("v63", Width::W32),
    decl("v64", Width::W32),
    decl("v65", Width::W32),
    decl("v66", Width::W32),
    decl("v67", Width::W32),
    decl("v68", Width::W32),
    decl("v69", Width::W32),
    decl("v70", Width::W32),
    decl("v71", Width::W32),
    decl("v72", Width::W32),
    decl("v73", Width::W32),
    decl("v74", Width::W32),
    decl("v75", Width::W32),
    decl("v76", Width::W32),
    decl("v77", Width::W32),
    decl("v78", Width::W32),
    decl("v79", Width::W32),
    decl("v80", Width::W32),
    decl("v81", Width::W32),
    decl("v82", Width::W32),
    decl("v83", Width::W32),
    decl("v84", Width::W32),
    decl("v85", Width::W32),
    decl("v86", Width::W32),
    decl("v87", Width::W32),
    decl("v88", Width::W32),
    decl("v89", Width::W32),
    decl("v90", Width::W32),
    decl("v91", Width::W32),
    decl("v92", Width::W32),
    decl("v93", Width::W32),
    decl("v94", Width::W32),
    decl("v95", Width::W32),
    decl("v96", Width::W32),
    decl("v97", Width::W32),
    decl("v98", Width::W32),
    decl("v99", Width::W32),
    decl("v100", Width::W32),
    decl("v101", Width::W32),
    decl("v102", Width::W32),
    decl("v103", Width::W32),
    decl("v104", Width::W32),
    decl("v105", Width::W32),
    decl("v106", Width::W32),
    decl("v107", Width::W32),
    decl("v108", Width::W32),
    decl("v109", Width::W32),
    decl("v110", Width::W32),
    decl("v111", Width::W32),
    decl("v112", Width::W32),
    decl("v113", Width::W32),
    decl("v114", Width::W32),
    decl("v115", Width::W32),
    decl("v116", Width::W32),
    decl("v117", Width::W32),
    decl("v118", Width::W32),
    decl("v119", Width::W32),
    decl("v120", Width::W32),
    decl("v121", Width::W32),
    decl("v122", Width::W32),
    decl("v123", Width::W32),
    decl("v124", Width::W32),
    decl("v125", Width::W32),
    decl("v126", Width::W32),
    decl("v127", Width::W32),
    decl("VFPU_PFXS", Width::W32),
    decl("VFPU_PFXT", Width::W32),
    decl("VFPU_PFXD", Width::W32),
    decl("VFPU_CC", Width::W32),
    decl("VFPU_RCX0", Width::W32),
    decl("VFPU_RCX1", Width::W32),
    decl("VFPU_RCX2", Width::W32),
    decl("VFPU_RCX3", Width::W32),
    decl("VFPU_RCX4", Width::W32),
    decl("VFPU_RCX5", Width::W32),
    decl("VFPU_RCX6", Width::W32),
    decl("VFPU_RCX7", Width::W32),
];

/// The register file.
pub fn regs() -> RegFile {
    RegFile::new("allegrex", &DECLS)
}

/// General register `n` (0 to 31).
pub fn gpr(n: u8) -> Reg {
    assert!(n < 32, "no general register {n}");
    Reg(u16::from(n))
}

/// The slot of the model register `name`, if the file has one.
pub fn slot(name: &str) -> Option<Reg> {
    DECLS
        .iter()
        .position(|d| d.name == name)
        .map(|i| Reg(i as u16))
}

/// `HI`.
pub const HI: Reg = Reg(32);
/// `LO`.
pub const LO: Reg = Reg(33);
/// `CP0BadVAddr` (8).
pub const BAD_VADDR: Reg = Reg(34);
/// `CP0Status` (12).
pub const STATUS: Reg = Reg(35);
/// `CP0Cause` (13).
pub const CAUSE: Reg = Reg(36);
/// `CP0EPC` (14).
pub const EPC: Reg = Reg(37);
/// The LL/SC link bit.
pub const LL_BIT: Reg = Reg(38);
/// The physical address of the last LL.
pub const LL_ADDR: Reg = Reg(39);

/// FPU register `n` (0 to 31), the single-precision view: one 32-bit slot
/// each.
pub fn fpr(n: u8) -> Reg {
    assert!(n < 32, "no FPU register {n}");
    Reg(40 + u16::from(n))
}

/// `FCR31`, the FPU control and status register.
pub const FCR31: Reg = Reg(72);
/// VFPU register `n` (0 to 127): matrix `n / 16`, column `n / 4 % 4`, row
/// `n % 4`.
pub fn vr(n: u8) -> Reg {
    assert!(n < 128, "no VFPU register {n}");
    Reg(73 + u16::from(n))
}

/// The source prefix VPFXS (control register 128).
pub const VFPU_PFXS: Reg = Reg(201);
/// The source prefix VPFXT (129).
pub const VFPU_PFXT: Reg = Reg(202);
/// The destination prefix VPFXD (130).
pub const VFPU_PFXD: Reg = Reg(203);
/// The condition code (131).
pub const VFPU_CC: Reg = Reg(204);

/// The random generator's state word `n` (0 to 7, control register 136 + n):
/// its low 20 bits.
pub fn vfpu_rcx(n: u8) -> Reg {
    assert!(n < 8, "no RCX register {n}");
    Reg(205 + u16::from(n))
}
