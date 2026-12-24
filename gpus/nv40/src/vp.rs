//! NV40 vertex program microcode (the RSX's vertex unit).
//!
//! One instruction is four big-endian 32-bit words and drives two units
//! at once: the vector unit and the scalar unit (which also branches).
//! They share the three source operands, the one input register index and
//! the one constant register index of the instruction. Field positions are
//! those PSL1GHT's `rsx_vp_ucode.c` (MIT) encodes and decodes and that
//! Mesa's `nv40_vertprog.h` (MIT) names; the tables here are our own.
//!
//! - w0: 30 vector result to the output register, 29 and 14 update the
//!   condition register, 27 input indexed, 26 saturate, 25 condition
//!   register 1, 24 address register 1, 21..23 |src0| |src1| |src2|, 15..20
//!   vector destination temp (63 none), 13 conditional write, 10..12
//!   condition, 2..9 condition swizzle, 0..1 address register component.
//! - w1: 27..31 scalar opcode, 22..26 vector opcode, 12..21 constant
//!   register, 8..11 input register, 0..7 src0 bits 9..16.
//! - w2: 23..31 src0 bits 0..8, 6..22 src1, 0..5 src2 bits 11..16.
//! - w3: 21..31 src2 bits 0..10, 17..20 scalar write mask (x is bit 20),
//!   13..16 vector write mask (x is bit 16), 7..12 scalar destination temp
//!   (63 none), 2..6 output register (31 none), 1 constant indexed by an
//!   address register, 0 last instruction.
//! - source (17 bits): 16 negate, 8..15 swizzle (x in 14..15), 2..7 temp,
//!   0..1 file (1 temp, 2 input, 3 constant).
//! - BRI, BRB and CAL keep their target in src2 bits 8..16; BRB keeps the
//!   boolean register in src2 bits 2..6 and "branch if true" in bit 7.

use crate::{COND, Error, mask_text, swz_text};

/// Constant registers c[0..467].
pub const CONSTANTS: u32 = 468;
/// Input registers v[0..15].
pub const INPUTS: u32 = 16;
/// Temporaries R0..R47.
pub const TEMPS: u32 = 48;
/// The most instructions a program has.
pub const MAX_INSTRUCTIONS: usize = 512;

/// Vector unit mnemonics by opcode (w1 bits 22..26).
pub const VEC_OPS: [&str; 26] = [
    "NOP", "MOV", "MUL", "ADD", "MAD", "DP3", "DPH", "DP4", "DST", "MIN", "MAX", "SLT", "SGE",
    "ARL", "FRC", "FLR", "SEQ", "SFL", "SGT", "SLE", "SNE", "STR", "SSG", "ARR", "ARA", "TXL",
];

/// Scalar unit mnemonics by opcode (w1 bits 27..31); empty: undefined.
pub const SCA_OPS: [&str; 21] = [
    "NOP", "MOV", "RCP", "RCC", "RSQ", "EXP", "LOG", "LIT", "", "BRI", "", "CAL", "RET", "LG2",
    "EX2", "SIN", "COS", "BRB", "", "PUSHA", "POPA",
];

pub const VEC_NOP: u8 = 0;
pub const VEC_MOV: u8 = 1;
pub const VEC_MUL: u8 = 2;
pub const VEC_ADD: u8 = 3;
pub const VEC_MAD: u8 = 4;
pub const VEC_DP3: u8 = 5;
pub const VEC_DPH: u8 = 6;
pub const VEC_DP4: u8 = 7;
pub const VEC_DST: u8 = 8;
pub const VEC_MIN: u8 = 9;
pub const VEC_MAX: u8 = 10;
pub const VEC_SLT: u8 = 11;
pub const VEC_SGE: u8 = 12;
pub const VEC_ARL: u8 = 13;
pub const VEC_FRC: u8 = 14;
pub const VEC_FLR: u8 = 15;
pub const VEC_SEQ: u8 = 16;
pub const VEC_SFL: u8 = 17;
pub const VEC_SGT: u8 = 18;
pub const VEC_SLE: u8 = 19;
pub const VEC_SNE: u8 = 20;
pub const VEC_STR: u8 = 21;
pub const VEC_SSG: u8 = 22;
pub const VEC_ARR: u8 = 23;
pub const VEC_ARA: u8 = 24;
pub const VEC_TXL: u8 = 25;

pub const SCA_NOP: u8 = 0;
pub const SCA_MOV: u8 = 1;
pub const SCA_RCP: u8 = 2;
pub const SCA_RCC: u8 = 3;
pub const SCA_RSQ: u8 = 4;
pub const SCA_EXP: u8 = 5;
pub const SCA_LOG: u8 = 6;
pub const SCA_LIT: u8 = 7;
pub const SCA_BRI: u8 = 9;
pub const SCA_CAL: u8 = 11;
pub const SCA_RET: u8 = 12;
pub const SCA_LG2: u8 = 13;
pub const SCA_EX2: u8 = 14;
pub const SCA_SIN: u8 = 15;
pub const SCA_COS: u8 = 16;
pub const SCA_BRB: u8 = 17;
pub const SCA_PUSHA: u8 = 19;
pub const SCA_POPA: u8 = 20;

/// Register files of a source.
pub const FILE_NONE: u8 = 0;
pub const FILE_TEMP: u8 = 1;
pub const FILE_INPUT: u8 = 2;
pub const FILE_CONST: u8 = 3;

/// The output register that is no register.
pub const NO_OUT: u8 = 31;
const NO_TEMP: u8 = 63;

/// One source operand.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Src {
    pub file: u8,
    pub index: u16,
    pub swz: [u8; 4],
    pub neg: bool,
    pub abs: bool,
    /// A constant indexed by address register `areg`, component `acomp`.
    pub rel: bool,
    pub areg: u8,
    pub acomp: u8,
}

/// What one unit writes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Dst {
    /// A temp (an address register for ARL, ARR, ARA).
    pub temp: Option<u8>,
    /// An output register.
    pub out: Option<u8>,
    /// Bit 0 = x.
    pub mask: u8,
}

/// One decoded instruction.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Inst {
    pub words: [u32; 4],
    pub vec_op: u8,
    pub sca_op: u8,
    pub vec: Dst,
    pub sca: Dst,
    pub src: [Src; 3],
    pub sat: bool,
    pub cc_update: bool,
    pub cc_reg: u8,
    pub cc_test: bool,
    pub cond: u8,
    pub cc_swz: [u8; 4],
    /// BRI, BRB, CAL: instruction index.
    pub target: u16,
    pub bool_reg: u8,
    pub bool_true: bool,
    pub tex_unit: u8,
    pub last: bool,
}

/// A decoded program.
#[derive(Clone, Debug, Default)]
pub struct Program {
    pub insts: Vec<Inst>,
}

/// The source slots a vector opcode reads (bit 0 = src0).
pub fn vec_slots(op: u8) -> u8 {
    match op {
        VEC_NOP => 0,
        VEC_MOV | VEC_ARL | VEC_FRC | VEC_FLR | VEC_SSG | VEC_ARR | VEC_ARA | VEC_TXL => 1,
        VEC_ADD => 5,
        VEC_MAD => 7,
        _ => 3,
    }
}

/// Whether a scalar opcode branches.
pub fn is_branch(op: u8) -> bool {
    matches!(op, SCA_BRI | SCA_BRB | SCA_CAL)
}

/// The source slots a scalar opcode reads.
pub fn sca_slots(op: u8) -> u8 {
    match op {
        SCA_NOP | SCA_BRI | SCA_BRB | SCA_CAL | SCA_RET | SCA_PUSHA | SCA_POPA => 0,
        _ => 4,
    }
}

fn swz_of(bits: u32) -> [u8; 4] {
    [
        (bits >> 6) as u8 & 3,
        (bits >> 4) as u8 & 3,
        (bits >> 2) as u8 & 3,
        bits as u8 & 3,
    ]
}

fn mask_of(hw: u32) -> u8 {
    (((hw >> 3) & 1) | ((hw >> 1) & 2) | ((hw << 1) & 4) | ((hw << 3) & 8)) as u8
}

/// Decodes the four words of one instruction.
pub fn decode_inst(w: [u32; 4]) -> Result<Inst, Error> {
    let vec_op = ((w[1] >> 22) & 0x1f) as u8;
    let sca_op = (w[1] >> 27) as u8;
    if vec_op as usize >= VEC_OPS.len() {
        return Err(Error::invalid(format!("undefined vector opcode {vec_op}")));
    }
    if SCA_OPS.get(sca_op as usize).is_none_or(|n| n.is_empty()) {
        return Err(Error::invalid(format!("undefined scalar opcode {sca_op}")));
    }
    let mut i = Inst {
        words: w,
        vec_op,
        sca_op,
        sat: (w[0] >> 26) & 1 != 0,
        cc_update: (w[0] >> 29) & 1 != 0,
        cc_reg: ((w[0] >> 25) & 1) as u8,
        cc_test: (w[0] >> 13) & 1 != 0,
        cond: ((w[0] >> 10) & 7) as u8,
        cc_swz: swz_of(w[0] >> 2),
        last: w[3] & 1 != 0,
        ..Inst::default()
    };
    let raw = [
        ((w[1] & 0xff) << 9) | (w[2] >> 23),
        (w[2] >> 6) & 0x1ffff,
        ((w[2] & 0x3f) << 11) | (w[3] >> 21),
    ];
    let slots = vec_slots(vec_op) | sca_slots(sca_op);
    for (k, s) in i.src.iter_mut().enumerate() {
        if slots & (1 << k) == 0 {
            continue;
        }
        let r = raw[k];
        s.file = (r & 3) as u8;
        s.index = match s.file {
            FILE_TEMP => ((r >> 2) & 0x3f) as u16,
            FILE_INPUT => ((w[1] >> 8) & 0xf) as u16,
            FILE_CONST => {
                s.rel = (w[3] >> 1) & 1 != 0;
                s.areg = ((w[0] >> 24) & 1) as u8;
                s.acomp = (w[0] & 3) as u8;
                ((w[1] >> 12) & 0x3ff) as u16
            }
            _ => 0,
        };
        s.swz = swz_of(r >> 8);
        s.neg = (r >> 16) & 1 != 0;
        s.abs = (w[0] >> (21 + k)) & 1 != 0;
    }
    if vec_op == VEC_TXL {
        i.tex_unit = ((raw[1] >> 2) & 0x3f) as u8;
    }
    if is_branch(sca_op) {
        i.target = ((raw[2] >> 8) & 0x1ff) as u16;
        i.bool_reg = ((raw[2] >> 2) & 0x1f) as u8;
        i.bool_true = (raw[2] >> 7) & 1 != 0;
    }
    let out = ((w[3] >> 2) & 0x1f) as u8;
    let vt = ((w[0] >> 15) & 0x3f) as u8;
    let vec_out = (w[0] >> 30) & 1 != 0;
    if vec_op != VEC_NOP {
        i.vec.temp = (vt != NO_TEMP).then_some(vt);
        i.vec.mask = mask_of((w[3] >> 13) & 0xf);
        if vec_out && out != NO_OUT {
            i.vec.out = Some(out);
        }
    }
    let st = ((w[3] >> 7) & 0x3f) as u8;
    if sca_op != SCA_NOP && !is_branch(sca_op) && sca_op != SCA_RET {
        i.sca.temp = (st != NO_TEMP).then_some(st);
        i.sca.mask = mask_of((w[3] >> 17) & 0xf);
        if !vec_out && out != NO_OUT {
            i.sca.out = Some(out);
        }
    }
    Ok(i)
}

/// Decodes a program: 16 bytes per instruction, big-endian words.
pub fn decode(bytes: &[u8]) -> Result<Program, Error> {
    if !bytes.len().is_multiple_of(16) {
        return Err(Error::invalid("vertex program is not whole instructions"));
    }
    let n = bytes.len() / 16;
    if n > MAX_INSTRUCTIONS {
        return Err(Error::invalid(
            "vertex program longer than 512 instructions",
        ));
    }
    let mut insts = Vec::with_capacity(n);
    for c in bytes.as_chunks::<16>().0 {
        let w = core::array::from_fn(|k| {
            u32::from_be_bytes([c[4 * k], c[4 * k + 1], c[4 * k + 2], c[4 * k + 3]])
        });
        insts.push(decode_inst(w)?);
    }
    Ok(Program { insts })
}

fn swz_bits(s: [u8; 4]) -> u32 {
    (u32::from(s[0] & 3) << 6)
        | (u32::from(s[1] & 3) << 4)
        | (u32::from(s[2] & 3) << 2)
        | u32::from(s[3] & 3)
}

fn mask_bits(m: u8) -> u32 {
    let m = u32::from(m);
    ((m & 1) << 3) | ((m & 2) << 1) | ((m & 4) >> 1) | ((m & 8) >> 3)
}

/// Encodes one instruction from its fields (the inverse of
/// [`decode_inst`]); slots the opcodes do not read hold an input read with
/// the identity swizzle, as rsx-cgc writes them.
pub fn encode_inst(i: &Inst) -> [u32; 4] {
    let slots = vec_slots(i.vec_op) | sca_slots(i.sca_op);
    let mut raw = [0x01b02u32; 3];
    let (mut input, mut cnst, mut rel, mut areg, mut acomp) = (0u32, 0u32, false, 0u32, 0u32);
    for k in 0..3 {
        let s = &i.src[k];
        if slots & (1 << k) == 0 || s.file == FILE_NONE {
            continue;
        }
        match s.file {
            FILE_INPUT => input = u32::from(s.index),
            FILE_CONST => {
                cnst = u32::from(s.index);
                rel = s.rel;
                areg = u32::from(s.areg);
                acomp = u32::from(s.acomp);
            }
            _ => {}
        }
        let temp = if s.file == FILE_TEMP {
            u32::from(s.index)
        } else {
            0
        };
        raw[k] =
            u32::from(s.file) | (temp << 2) | (swz_bits(s.swz) << 8) | (u32::from(s.neg) << 16);
    }
    if i.vec_op == VEC_TXL {
        raw[1] = 2 | (u32::from(i.tex_unit & 0x3f) << 2) | (0x1b << 8);
    }
    if is_branch(i.sca_op) {
        raw[2] = 2 | (u32::from(i.target) << 8);
        if i.sca_op == SCA_BRB {
            raw[2] |= (u32::from(i.bool_reg & 0x1f) << 2) | (u32::from(i.bool_true) << 7);
        }
    }
    let out = i.vec.out.or(i.sca.out).unwrap_or(NO_OUT);
    let abs = |k: usize| u32::from(i.src[k].abs && slots & (1 << k) != 0);
    let w0 = (u32::from(i.vec.out.is_some()) << 30)
        | (u32::from(i.cc_update) << 29)
        | (u32::from(i.cc_update) << 14)
        | (u32::from(i.sat) << 26)
        | (u32::from(i.cc_reg & 1) << 25)
        | ((areg & 1) << 24)
        | (abs(2) << 23)
        | (abs(1) << 22)
        | (abs(0) << 21)
        | (u32::from(i.vec.temp.unwrap_or(NO_TEMP)) << 15)
        | (u32::from(i.cc_test) << 13)
        | (u32::from(i.cond & 7) << 10)
        | (swz_bits(i.cc_swz) << 2)
        | (acomp & 3);
    let w1 = (u32::from(i.sca_op) << 27)
        | (u32::from(i.vec_op) << 22)
        | (cnst << 12)
        | (input << 8)
        | (raw[0] >> 9);
    let w2 = ((raw[0] & 0x1ff) << 23) | (raw[1] << 6) | (raw[2] >> 11);
    let w3 = ((raw[2] & 0x7ff) << 21)
        | (mask_bits(i.sca.mask) << 17)
        | (mask_bits(i.vec.mask) << 13)
        | (u32::from(i.sca.temp.unwrap_or(NO_TEMP)) << 7)
        | (u32::from(out) << 2)
        | (u32::from(rel) << 1)
        | u32::from(i.last);
    [w0, w1, w2, w3]
}

/// The bytes of a program of encoded instructions.
pub fn assemble(insts: &[Inst]) -> Vec<u8> {
    insts
        .iter()
        .flat_map(|i| encode_inst(i).into_iter().flat_map(u32::to_be_bytes))
        .collect()
}

/// Text of a source operand.
pub fn src_text(s: &Src) -> String {
    let reg = match s.file {
        FILE_TEMP => format!("R{}", s.index),
        FILE_INPUT => format!("v[{}]", s.index),
        FILE_CONST if s.rel => format!(
            "c[A{}.{}+{}]",
            s.areg,
            crate::XYZW[s.acomp as usize],
            s.index
        ),
        FILE_CONST => format!("c[{}]", s.index),
        _ => "?".into(),
    };
    let mut t = format!("{reg}{}", swz_text(s.swz));
    if s.abs {
        t = format!("|{t}|");
    }
    if s.neg {
        t = format!("-{t}");
    }
    t
}

fn dst_text(i: &Inst, d: &Dst, addr: bool) -> String {
    let m = mask_text(d.mask);
    let mut parts = Vec::new();
    if let Some(t) = d.temp {
        parts.push(format!("{}{t}{m}", if addr { "A" } else { "R" }));
    }
    if let Some(o) = d.out {
        parts.push(format!("o[{o}]{m}"));
    }
    if parts.is_empty() {
        parts.push(format!("RC{}{m}", i.cc_reg));
    }
    parts.join("+")
}

fn cc_text(i: &Inst) -> String {
    let mut t = String::new();
    if i.cc_test {
        t = format!(
            " ({}{}{})",
            COND[i.cond as usize],
            i.cc_reg,
            swz_text(i.cc_swz)
        );
    }
    t
}

/// One line per active unit of one instruction.
pub fn inst_text(i: &Inst) -> Vec<String> {
    let mut lines = Vec::new();
    let suffix = |name: &str| {
        format!(
            "{name}{}{}",
            if i.cc_update { "C" } else { "" },
            if i.sat { "_SAT" } else { "" }
        )
    };
    if i.vec_op != VEC_NOP {
        let slots = vec_slots(i.vec_op);
        let mut ops = vec![dst_text(
            i,
            &i.vec,
            matches!(i.vec_op, VEC_ARL | VEC_ARR | VEC_ARA),
        )];
        if i.vec_op == VEC_TXL {
            ops.push(src_text(&i.src[0]));
            ops.push(format!("TEX{}", i.tex_unit));
        } else {
            for (k, s) in i.src.iter().enumerate() {
                if slots & (1 << k) != 0 {
                    ops.push(src_text(s));
                }
            }
        }
        lines.push(format!(
            "{}{} {}",
            suffix(VEC_OPS[i.vec_op as usize]),
            cc_text(i),
            ops.join(", ")
        ));
    }
    if i.sca_op != SCA_NOP {
        let name = SCA_OPS[i.sca_op as usize];
        let line = match i.sca_op {
            SCA_BRI | SCA_CAL => format!("{name}{} L{}", cc_text(i), i.target),
            SCA_BRB => format!(
                "{name} {}b{}, L{}",
                if i.bool_true { "" } else { "!" },
                i.bool_reg,
                i.target
            ),
            SCA_RET | SCA_PUSHA | SCA_POPA => format!("{name}{}", cc_text(i)),
            _ => format!(
                "{}{} {}, {}",
                suffix(name),
                cc_text(i),
                dst_text(i, &i.sca, false),
                src_text(&i.src[2])
            ),
        };
        lines.push(line);
    }
    if lines.is_empty() {
        lines.push("NOP".into());
    }
    lines
}

/// A listing: one line per unit, each instruction numbered, `END` after
/// the last.
pub fn disasm(p: &Program) -> String {
    let mut s = String::new();
    for (n, i) in p.insts.iter().enumerate() {
        for l in inst_text(i) {
            s.push_str(&format!("{n:3}: {l}\n"));
        }
        if i.last {
            s.push_str("     END\n");
        }
    }
    s
}
