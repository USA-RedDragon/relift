//! The PowerPC register file: the 32 general registers `r0` to `r31` (64
//! bits; a 32-bit profile keeps the high words zero), the 32 condition
//! register bits `cr0` to `cr31` (ISA bit `32 + i` of CR is `cr<i>`, so
//! field n is `cr<4n>` to `cr<4n+3>`: LT, GT, EQ, SO), LR, CTR, and the XER
//! fields SO, OV, CA and the byte count, the 32 floating-point registers
//! `f0` to `f31` and FPSCR, and the 750's paired-single second halves `p0`
//! to `p31` (ps1 of `f0` to `f31`), its graphics quantization registers
//! GQR0 to GQR7 and HID2, and Xenon's vector registers `v0` to `v127`
//! (VMX's 32 and VMX128's 96 more), VSCR and VRSAVE. The PC is not a slot: a
//! block's exit gives it.

use relift_ir::{Reg, RegDecl, RegFile, Width};

const fn decl(name: &'static str, width: Width) -> RegDecl {
    RegDecl { name, width }
}

/// The slot declarations, in slot order.
pub static DECLS: [RegDecl; 360] = [
    decl("r0", Width::W64),
    decl("r1", Width::W64),
    decl("r2", Width::W64),
    decl("r3", Width::W64),
    decl("r4", Width::W64),
    decl("r5", Width::W64),
    decl("r6", Width::W64),
    decl("r7", Width::W64),
    decl("r8", Width::W64),
    decl("r9", Width::W64),
    decl("r10", Width::W64),
    decl("r11", Width::W64),
    decl("r12", Width::W64),
    decl("r13", Width::W64),
    decl("r14", Width::W64),
    decl("r15", Width::W64),
    decl("r16", Width::W64),
    decl("r17", Width::W64),
    decl("r18", Width::W64),
    decl("r19", Width::W64),
    decl("r20", Width::W64),
    decl("r21", Width::W64),
    decl("r22", Width::W64),
    decl("r23", Width::W64),
    decl("r24", Width::W64),
    decl("r25", Width::W64),
    decl("r26", Width::W64),
    decl("r27", Width::W64),
    decl("r28", Width::W64),
    decl("r29", Width::W64),
    decl("r30", Width::W64),
    decl("r31", Width::W64),
    decl("cr0", Width::W1),
    decl("cr1", Width::W1),
    decl("cr2", Width::W1),
    decl("cr3", Width::W1),
    decl("cr4", Width::W1),
    decl("cr5", Width::W1),
    decl("cr6", Width::W1),
    decl("cr7", Width::W1),
    decl("cr8", Width::W1),
    decl("cr9", Width::W1),
    decl("cr10", Width::W1),
    decl("cr11", Width::W1),
    decl("cr12", Width::W1),
    decl("cr13", Width::W1),
    decl("cr14", Width::W1),
    decl("cr15", Width::W1),
    decl("cr16", Width::W1),
    decl("cr17", Width::W1),
    decl("cr18", Width::W1),
    decl("cr19", Width::W1),
    decl("cr20", Width::W1),
    decl("cr21", Width::W1),
    decl("cr22", Width::W1),
    decl("cr23", Width::W1),
    decl("cr24", Width::W1),
    decl("cr25", Width::W1),
    decl("cr26", Width::W1),
    decl("cr27", Width::W1),
    decl("cr28", Width::W1),
    decl("cr29", Width::W1),
    decl("cr30", Width::W1),
    decl("cr31", Width::W1),
    decl("lr", Width::W64),
    decl("ctr", Width::W64),
    decl("so", Width::W1),
    decl("ov", Width::W1),
    decl("ca", Width::W1),
    decl("xerbc", Width::new(7)),
    decl("f0", Width::W64),
    decl("f1", Width::W64),
    decl("f2", Width::W64),
    decl("f3", Width::W64),
    decl("f4", Width::W64),
    decl("f5", Width::W64),
    decl("f6", Width::W64),
    decl("f7", Width::W64),
    decl("f8", Width::W64),
    decl("f9", Width::W64),
    decl("f10", Width::W64),
    decl("f11", Width::W64),
    decl("f12", Width::W64),
    decl("f13", Width::W64),
    decl("f14", Width::W64),
    decl("f15", Width::W64),
    decl("f16", Width::W64),
    decl("f17", Width::W64),
    decl("f18", Width::W64),
    decl("f19", Width::W64),
    decl("f20", Width::W64),
    decl("f21", Width::W64),
    decl("f22", Width::W64),
    decl("f23", Width::W64),
    decl("f24", Width::W64),
    decl("f25", Width::W64),
    decl("f26", Width::W64),
    decl("f27", Width::W64),
    decl("f28", Width::W64),
    decl("f29", Width::W64),
    decl("f30", Width::W64),
    decl("f31", Width::W64),
    decl("fpscr", Width::W32),
    decl("p0", Width::W64),
    decl("p1", Width::W64),
    decl("p2", Width::W64),
    decl("p3", Width::W64),
    decl("p4", Width::W64),
    decl("p5", Width::W64),
    decl("p6", Width::W64),
    decl("p7", Width::W64),
    decl("p8", Width::W64),
    decl("p9", Width::W64),
    decl("p10", Width::W64),
    decl("p11", Width::W64),
    decl("p12", Width::W64),
    decl("p13", Width::W64),
    decl("p14", Width::W64),
    decl("p15", Width::W64),
    decl("p16", Width::W64),
    decl("p17", Width::W64),
    decl("p18", Width::W64),
    decl("p19", Width::W64),
    decl("p20", Width::W64),
    decl("p21", Width::W64),
    decl("p22", Width::W64),
    decl("p23", Width::W64),
    decl("p24", Width::W64),
    decl("p25", Width::W64),
    decl("p26", Width::W64),
    decl("p27", Width::W64),
    decl("p28", Width::W64),
    decl("p29", Width::W64),
    decl("p30", Width::W64),
    decl("p31", Width::W64),
    decl("gqr0", Width::W32),
    decl("gqr1", Width::W32),
    decl("gqr2", Width::W32),
    decl("gqr3", Width::W32),
    decl("gqr4", Width::W32),
    decl("gqr5", Width::W32),
    decl("gqr6", Width::W32),
    decl("gqr7", Width::W32),
    decl("hid2", Width::W32),
    decl("v0", Width::W128),
    decl("v1", Width::W128),
    decl("v2", Width::W128),
    decl("v3", Width::W128),
    decl("v4", Width::W128),
    decl("v5", Width::W128),
    decl("v6", Width::W128),
    decl("v7", Width::W128),
    decl("v8", Width::W128),
    decl("v9", Width::W128),
    decl("v10", Width::W128),
    decl("v11", Width::W128),
    decl("v12", Width::W128),
    decl("v13", Width::W128),
    decl("v14", Width::W128),
    decl("v15", Width::W128),
    decl("v16", Width::W128),
    decl("v17", Width::W128),
    decl("v18", Width::W128),
    decl("v19", Width::W128),
    decl("v20", Width::W128),
    decl("v21", Width::W128),
    decl("v22", Width::W128),
    decl("v23", Width::W128),
    decl("v24", Width::W128),
    decl("v25", Width::W128),
    decl("v26", Width::W128),
    decl("v27", Width::W128),
    decl("v28", Width::W128),
    decl("v29", Width::W128),
    decl("v30", Width::W128),
    decl("v31", Width::W128),
    decl("v32", Width::W128),
    decl("v33", Width::W128),
    decl("v34", Width::W128),
    decl("v35", Width::W128),
    decl("v36", Width::W128),
    decl("v37", Width::W128),
    decl("v38", Width::W128),
    decl("v39", Width::W128),
    decl("v40", Width::W128),
    decl("v41", Width::W128),
    decl("v42", Width::W128),
    decl("v43", Width::W128),
    decl("v44", Width::W128),
    decl("v45", Width::W128),
    decl("v46", Width::W128),
    decl("v47", Width::W128),
    decl("v48", Width::W128),
    decl("v49", Width::W128),
    decl("v50", Width::W128),
    decl("v51", Width::W128),
    decl("v52", Width::W128),
    decl("v53", Width::W128),
    decl("v54", Width::W128),
    decl("v55", Width::W128),
    decl("v56", Width::W128),
    decl("v57", Width::W128),
    decl("v58", Width::W128),
    decl("v59", Width::W128),
    decl("v60", Width::W128),
    decl("v61", Width::W128),
    decl("v62", Width::W128),
    decl("v63", Width::W128),
    decl("v64", Width::W128),
    decl("v65", Width::W128),
    decl("v66", Width::W128),
    decl("v67", Width::W128),
    decl("v68", Width::W128),
    decl("v69", Width::W128),
    decl("v70", Width::W128),
    decl("v71", Width::W128),
    decl("v72", Width::W128),
    decl("v73", Width::W128),
    decl("v74", Width::W128),
    decl("v75", Width::W128),
    decl("v76", Width::W128),
    decl("v77", Width::W128),
    decl("v78", Width::W128),
    decl("v79", Width::W128),
    decl("v80", Width::W128),
    decl("v81", Width::W128),
    decl("v82", Width::W128),
    decl("v83", Width::W128),
    decl("v84", Width::W128),
    decl("v85", Width::W128),
    decl("v86", Width::W128),
    decl("v87", Width::W128),
    decl("v88", Width::W128),
    decl("v89", Width::W128),
    decl("v90", Width::W128),
    decl("v91", Width::W128),
    decl("v92", Width::W128),
    decl("v93", Width::W128),
    decl("v94", Width::W128),
    decl("v95", Width::W128),
    decl("v96", Width::W128),
    decl("v97", Width::W128),
    decl("v98", Width::W128),
    decl("v99", Width::W128),
    decl("v100", Width::W128),
    decl("v101", Width::W128),
    decl("v102", Width::W128),
    decl("v103", Width::W128),
    decl("v104", Width::W128),
    decl("v105", Width::W128),
    decl("v106", Width::W128),
    decl("v107", Width::W128),
    decl("v108", Width::W128),
    decl("v109", Width::W128),
    decl("v110", Width::W128),
    decl("v111", Width::W128),
    decl("v112", Width::W128),
    decl("v113", Width::W128),
    decl("v114", Width::W128),
    decl("v115", Width::W128),
    decl("v116", Width::W128),
    decl("v117", Width::W128),
    decl("v118", Width::W128),
    decl("v119", Width::W128),
    decl("v120", Width::W128),
    decl("v121", Width::W128),
    decl("v122", Width::W128),
    decl("v123", Width::W128),
    decl("v124", Width::W128),
    decl("v125", Width::W128),
    decl("v126", Width::W128),
    decl("v127", Width::W128),
    decl("vscr", Width::W32),
    decl("pc", Width::W64),
    decl("msr", Width::W32),
    decl("sr0", Width::W32),
    decl("sr1", Width::W32),
    decl("sr2", Width::W32),
    decl("sr3", Width::W32),
    decl("sr4", Width::W32),
    decl("sr5", Width::W32),
    decl("sr6", Width::W32),
    decl("sr7", Width::W32),
    decl("sr8", Width::W32),
    decl("sr9", Width::W32),
    decl("sr10", Width::W32),
    decl("sr11", Width::W32),
    decl("sr12", Width::W32),
    decl("sr13", Width::W32),
    decl("sr14", Width::W32),
    decl("sr15", Width::W32),
    decl("srr0", Width::W32),
    decl("srr1", Width::W32),
    decl("sprg0", Width::W32),
    decl("sprg1", Width::W32),
    decl("sprg2", Width::W32),
    decl("sprg3", Width::W32),
    decl("dar", Width::W32),
    decl("dsisr", Width::W32),
    decl("sdr1", Width::W32),
    decl("ear", Width::W32),
    decl("ibat0u", Width::W32),
    decl("ibat0l", Width::W32),
    decl("ibat1u", Width::W32),
    decl("ibat1l", Width::W32),
    decl("ibat2u", Width::W32),
    decl("ibat2l", Width::W32),
    decl("ibat3u", Width::W32),
    decl("ibat3l", Width::W32),
    decl("dbat0u", Width::W32),
    decl("dbat0l", Width::W32),
    decl("dbat1u", Width::W32),
    decl("dbat1l", Width::W32),
    decl("dbat2u", Width::W32),
    decl("dbat2l", Width::W32),
    decl("dbat3u", Width::W32),
    decl("dbat3l", Width::W32),
    decl("ibat4u", Width::W32),
    decl("ibat4l", Width::W32),
    decl("ibat5u", Width::W32),
    decl("ibat5l", Width::W32),
    decl("ibat6u", Width::W32),
    decl("ibat6l", Width::W32),
    decl("ibat7u", Width::W32),
    decl("ibat7l", Width::W32),
    decl("dbat4u", Width::W32),
    decl("dbat4l", Width::W32),
    decl("dbat5u", Width::W32),
    decl("dbat5l", Width::W32),
    decl("dbat6u", Width::W32),
    decl("dbat6l", Width::W32),
    decl("dbat7u", Width::W32),
    decl("dbat7l", Width::W32),
    decl("wpar", Width::W32),
    decl("dmau", Width::W32),
    decl("dmal", Width::W32),
    decl("mmcr0", Width::W32),
    decl("pmc1", Width::W32),
    decl("pmc2", Width::W32),
    decl("sia", Width::W32),
    decl("mmcr1", Width::W32),
    decl("pmc3", Width::W32),
    decl("pmc4", Width::W32),
    decl("ummcr0", Width::W32),
    decl("usia", Width::W32),
    decl("ummcr1", Width::W32),
    decl("hid0", Width::W32),
    decl("hid1", Width::W32),
    decl("iabr", Width::W32),
    decl("hid4", Width::W32),
    decl("dabr", Width::W32),
    decl("l2cr", Width::W32),
    decl("ictc", Width::W32),
    decl("thrm1", Width::W32),
    decl("thrm2", Width::W32),
    decl("thrm3", Width::W32),
    decl("asr", Width::W32),
    decl("usda", Width::W32),
    decl("sda", Width::W32),
    decl("vrsave", Width::W32),
];

/// Validate slot names once, not on every lifted instruction.
pub fn regs() -> RegFile {
    static FILE: std::sync::OnceLock<RegFile> = std::sync::OnceLock::new();
    *FILE.get_or_init(|| RegFile::new("ppc", &DECLS))
}

/// General register `n` (0 to 31).
pub fn gpr(n: u8) -> Reg {
    assert!(n < 32, "r{n} is not a general register");
    Reg(u16::from(n))
}

/// Condition register bit `i` (0 to 31): ISA bit `32 + i`.
pub fn cr(i: u8) -> Reg {
    assert!(i < 32, "cr{i} is not a condition register bit");
    Reg(32 + u16::from(i))
}

/// The link register.
pub const LR: Reg = Reg(64);
/// The count register.
pub const CTR: Reg = Reg(65);
/// XER summary overflow.
pub const SO: Reg = Reg(66);
/// XER overflow.
pub const OV: Reg = Reg(67);
/// XER carry.
pub const CA: Reg = Reg(68);
/// XER byte count (bits 57 to 63 in IBM order).
pub const XERBC: Reg = Reg(69);

/// Floating-point register `n` (0 to 31).
pub fn fpr(n: u8) -> Reg {
    assert!(n < 32, "f{n} is not a floating-point register");
    Reg(70 + u16::from(n))
}

/// The floating-point status and control register.
pub const FPSCR: Reg = Reg(102);

/// The second half (ps1) of floating-point register `n` on the 750.
pub fn ps1(n: u8) -> Reg {
    assert!(n < 32, "p{n} is not a paired-single register");
    Reg(103 + u16::from(n))
}

/// Graphics quantization register `n` (0 to 7) of the 750.
pub fn gqr(n: u8) -> Reg {
    assert!(n < 8, "gqr{n} is not a quantization register");
    Reg(135 + u16::from(n))
}

/// The 750's hardware implementation register 2.
pub const HID2: Reg = Reg(143);

/// Vector register `n` (0 to 127) of Xenon.
pub fn vr(n: u8) -> Reg {
    assert!(n < 128, "v{n} is not a vector register");
    Reg(144 + u16::from(n))
}

/// Xenon's vector status and control register.
pub const VSCR: Reg = Reg(272);

/// The address the runtime resumes at after a trap: `sc` writes the address
/// of the next instruction here (the context's `pc`), so the system call
/// layer knows where the call came from. Nothing else reads or writes it.
pub const PC: Reg = Reg(273);
/// The 750's machine state register (supervisor state, `system.sail`).
pub const MSR: Reg = Reg(274);

/// Segment register `i` (0 to 15) of the 750.
pub fn sr(i: u8) -> Reg {
    assert!(i < 16, "sr{i} is not a segment register");
    Reg(275 + u16::from(i))
}

/// The number of plain supervisor SPR slots ([`spr`]).
pub const SPRS: usize = 68;

/// Plain supervisor SPR slot `k` (`SprIndex` in `system.sail`; their names
/// are the slots' names, in the order of `rl_ctx.spr` in `relift/ppc/abi.h`).
pub fn spr(k: usize) -> Reg {
    assert!(k < SPRS, "spr slot {k} does not exist");
    Reg(291 + k as u16)
}

/// VMX's register save mask (SPR 256), on profiles with VMX: software
/// reads and writes it, and nothing else uses it.
pub const VRSAVE: Reg = Reg(359);
