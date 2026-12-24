//! NV40 fragment program microcode (the RSX's fragment unit).
//!
//! One instruction is four 32-bit words, each stored with its two 16-bit
//! halves swapped. An instruction with a constant source is followed by a
//! four-word slot holding the constant (float32, halves swapped likewise).
//! Field positions are those PSL1GHT's `rsx_fp_ucode.h` (MIT) gives and
//! Mesa's `nvfx_shader.h` (MIT) names; the tables here are our own.
//!
//! - w0: 0 end, 1..6 destination register, 7 destination is an H register,
//!   8 update the condition register, 9..12 write mask, 13..16 input
//!   register, 17..20 texture unit, 21 expand the texture result (2x-1),
//!   22..23 precision (R, H, X), 24..29 opcode, 30 no destination, 31
//!   saturate.
//! - w1: 0..17 src0, 18..20 condition, 21..28 condition swizzle, 29 |src0|.
//! - w2: 0..17 src1, 18 |src1|, 28..30 scale, 31 flow control.
//! - w3: 0..17 src2, 18 |src2|, 19..29 index displacement, 30 input
//!   indexed by the loop counter, 31 perspective correction off.
//! - source: 0..1 file (temp, input, constant), 2..7 register, 8 H
//!   register, 9..16 swizzle (x in 9..10), 17 negate.
//! - flow control (w2 bit 31): opcode BRK 0, CAL 1, IFE 2, LOOP 3, REP 4,
//!   RET 5. IFE: else target in w2 bits 0..30, end target in w3; LOOP and
//!   REP: count, start, step in w2 bits 2..9, 10..17, 19..26, end target in
//!   w3; CAL: target in w2. Targets are word offsets from the start.

use crate::{COND, Error, mask_text, swz_text};

/// Mnemonics by opcode (w0 bits 24..29); empty: undefined.
pub const OPS: [&str; 64] = [
    "NOP",
    "MOV",
    "MUL",
    "ADD",
    "MAD",
    "DP3",
    "DP4",
    "DST",
    "MIN",
    "MAX",
    "SLT",
    "SGE",
    "SLE",
    "SGT",
    "SNE",
    "SEQ",
    "FRC",
    "FLR",
    "KIL",
    "PK4",
    "UP4",
    "DDX",
    "DDY",
    "TEX",
    "TXP",
    "TXD",
    "RCP",
    "RSQ",
    "EX2",
    "LG2",
    "LIT",
    "LRP",
    "STR",
    "SFL",
    "COS",
    "SIN",
    "PK2",
    "UP2",
    "POW",
    "PKB",
    "UPB",
    "PK16",
    "UP16",
    "BEM",
    "PKG",
    "UPG",
    "DP2A",
    "TXL",
    "",
    "TXB",
    "",
    "TEXBEM",
    "TXPBEM",
    "BEMLUM",
    "REFL",
    "TIMESWTEX",
    "DP2",
    "NRM",
    "DIV",
    "DIVSQ",
    "LIF",
    "FENCT",
    "FENCB",
    "",
];

/// Flow control mnemonics by opcode.
pub const FLOW_OPS: [&str; 6] = ["BRK", "CAL", "IFE", "LOOP", "REP", "RET"];

pub const NOP: u8 = 0x00;
pub const MOV: u8 = 0x01;
pub const MUL: u8 = 0x02;
pub const ADD: u8 = 0x03;
pub const MAD: u8 = 0x04;
pub const DP3: u8 = 0x05;
pub const DP4: u8 = 0x06;
pub const DST: u8 = 0x07;
pub const MIN: u8 = 0x08;
pub const MAX: u8 = 0x09;
pub const SLT: u8 = 0x0a;
pub const SGE: u8 = 0x0b;
pub const SLE: u8 = 0x0c;
pub const SGT: u8 = 0x0d;
pub const SNE: u8 = 0x0e;
pub const SEQ: u8 = 0x0f;
pub const FRC: u8 = 0x10;
pub const FLR: u8 = 0x11;
pub const KIL: u8 = 0x12;
pub const PK4: u8 = 0x13;
pub const UP4: u8 = 0x14;
pub const DDX: u8 = 0x15;
pub const DDY: u8 = 0x16;
pub const TEX: u8 = 0x17;
pub const TXP: u8 = 0x18;
pub const TXD: u8 = 0x19;
pub const RCP: u8 = 0x1a;
pub const RSQ: u8 = 0x1b;
pub const EX2: u8 = 0x1c;
pub const LG2: u8 = 0x1d;
pub const LIT: u8 = 0x1e;
pub const LRP: u8 = 0x1f;
pub const STR: u8 = 0x20;
pub const SFL: u8 = 0x21;
pub const COS: u8 = 0x22;
pub const SIN: u8 = 0x23;
pub const PK2: u8 = 0x24;
pub const UP2: u8 = 0x25;
pub const POW: u8 = 0x26;
pub const PKB: u8 = 0x27;
pub const UPB: u8 = 0x28;
pub const PK16: u8 = 0x29;
pub const UP16: u8 = 0x2a;
pub const DP2A: u8 = 0x2e;
pub const TXL: u8 = 0x2f;
pub const TXB: u8 = 0x31;
pub const REFL: u8 = 0x36;
pub const DP2: u8 = 0x38;
pub const NRM: u8 = 0x39;
pub const DIV: u8 = 0x3a;
pub const DIVSQ: u8 = 0x3b;
pub const LIF: u8 = 0x3c;
pub const FENCT: u8 = 0x3d;
pub const FENCB: u8 = 0x3e;

pub const BRK: u8 = 0;
pub const CAL: u8 = 1;
pub const IFE: u8 = 2;
pub const LOOP: u8 = 3;
pub const REP: u8 = 4;
pub const RET: u8 = 5;

pub const FILE_TEMP: u8 = 0;
pub const FILE_INPUT: u8 = 1;
pub const FILE_CONST: u8 = 2;

/// Input registers.
pub const IN_WPOS: u8 = 0;
pub const IN_COL0: u8 = 1;
pub const IN_COL1: u8 = 2;
pub const IN_FOGC: u8 = 3;
pub const IN_TEX0: u8 = 4;
pub const IN_FACE: u8 = 14;

/// One source operand.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Src {
    pub file: u8,
    pub index: u8,
    pub half: bool,
    pub swz: [u8; 4],
    pub neg: bool,
    pub abs: bool,
}

/// One decoded instruction.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Inst {
    /// The words with their halves put back in order.
    pub words: [u32; 4],
    pub op: u8,
    pub flow: bool,
    /// 0 R (fp32), 1 H (fp16), 2 X (fixed point s1.10).
    pub prec: u8,
    pub sat: bool,
    pub cc_update: bool,
    /// 0 x1, 1 x2, 2 x4, 3 x8, 5 /2, 6 /4, 7 /8.
    pub scale: u8,
    pub bx2: bool,
    /// The destination register; none: only the condition register.
    pub dst: Option<u8>,
    pub dst_half: bool,
    pub mask: u8,
    pub cond: u8,
    pub cc_swz: [u8; 4],
    pub input: u8,
    pub index_input: bool,
    pub no_persp: bool,
    pub tex_unit: u8,
    pub src: [Src; 3],
    pub end: bool,
    /// The constant slot after the instruction, float bits.
    pub constant: Option<[u32; 4]>,
    /// The constant slot's word offset from the start of the program.
    pub constant_at: u32,
    /// IFE else, CAL target: instruction index.
    pub else_target: u32,
    /// IFE, LOOP, REP end: instruction index.
    pub end_target: u32,
    pub loop_count: u8,
    pub loop_start: u8,
    pub loop_step: u8,
}

/// A decoded program.
#[derive(Clone, Debug, Default)]
pub struct Program {
    pub insts: Vec<Inst>,
}

fn swz_of(b: u32) -> [u8; 4] {
    core::array::from_fn(|k| ((b >> (2 * k)) & 3) as u8)
}

fn src_of(r: u32) -> Src {
    Src {
        file: (r & 3) as u8,
        index: ((r >> 2) & 0x3f) as u8,
        half: (r >> 8) & 1 != 0,
        swz: swz_of(r >> 9),
        neg: (r >> 17) & 1 != 0,
        abs: false,
    }
}

/// The number of sources an opcode reads.
pub fn nsrc(op: u8) -> usize {
    match op {
        NOP | FENCT | FENCB | KIL => 0,
        MAD | LRP | DP2A | TXD => 3,
        MUL | ADD | DP3 | DP4 | DST | MIN | MAX | SLT | SGE | SLE | SGT | SNE | SEQ | STR | SFL
        | POW | DIV | DIVSQ | DP2 | REFL => 2,
        _ => 1,
    }
}

/// Whether the opcode samples a texture.
pub fn is_tex(op: u8) -> bool {
    matches!(op, TEX | TXP | TXD | TXL | TXB)
}

/// Decodes a program: words with swapped halves, constants inline. The
/// program ends at the instruction with the end bit, or at the last
/// whole instruction.
pub fn decode(bytes: &[u8]) -> Result<Program, Error> {
    if !bytes.len().is_multiple_of(16) {
        return Err(Error::invalid("fragment program is not whole slots"));
    }
    let words: Vec<u32> = bytes
        .as_chunks::<4>()
        .0
        .iter()
        .map(|c| {
            let w = u32::from_be_bytes([c[0], c[1], c[2], c[3]]);
            w.rotate_left(16)
        })
        .collect();
    let mut insts = Vec::new();
    let mut at = Vec::new();
    let mut pos = 0;
    while pos + 4 <= words.len() {
        let w = [words[pos], words[pos + 1], words[pos + 2], words[pos + 3]];
        let mut i = decode_inst(w);
        at.push(pos as u32);
        pos += 4;
        if !i.flow && (0..3).any(|k| i.src[k].file == FILE_CONST) {
            if pos + 4 > words.len() {
                return Err(Error::invalid("constant slot missing at the end"));
            }
            i.constant = Some([words[pos], words[pos + 1], words[pos + 2], words[pos + 3]]);
            i.constant_at = pos as u32;
            pos += 4;
        }
        let end = i.end;
        insts.push(i);
        if end {
            break;
        }
    }
    let count = insts.len() as u32;
    let index_of = |w: u32| -> Result<u32, Error> {
        if w as usize == pos {
            return Ok(count);
        }
        at.iter()
            .position(|&a| a == w)
            .map(|p| p as u32)
            .ok_or_else(|| Error::invalid(format!("flow target {w} is not an instruction")))
    };
    for slot in insts.iter_mut() {
        let i = *slot;
        if !i.flow {
            continue;
        }
        let (e, d) = match i.op {
            IFE => (index_of(i.words[2] & 0x7fff_ffff)?, index_of(i.words[3])?),
            LOOP | REP => (0, index_of(i.words[3])?),
            CAL => (index_of(i.words[2] & 0x7fff_ffff)?, 0),
            _ => (0, 0),
        };
        slot.else_target = e;
        slot.end_target = d;
    }
    Ok(Program { insts })
}

/// Decodes one instruction's words (halves already in order); flow
/// targets stay word offsets until [`decode`] maps them.
pub fn decode_inst(w: [u32; 4]) -> Inst {
    let flow = (w[2] >> 31) & 1 != 0;
    let mut i = Inst {
        words: w,
        op: ((w[0] >> 24) & 0x3f) as u8,
        flow,
        prec: ((w[0] >> 22) & 3) as u8,
        sat: (w[0] >> 31) & 1 != 0,
        cc_update: (w[0] >> 8) & 1 != 0,
        bx2: (w[0] >> 21) & 1 != 0,
        dst: ((w[0] >> 30) & 1 == 0).then_some(((w[0] >> 1) & 0x3f) as u8),
        dst_half: (w[0] >> 7) & 1 != 0,
        mask: ((w[0] >> 9) & 0xf) as u8,
        input: ((w[0] >> 13) & 0xf) as u8,
        tex_unit: ((w[0] >> 17) & 0xf) as u8,
        cond: ((w[1] >> 18) & 7) as u8,
        cc_swz: swz_of(w[1] >> 21),
        end: w[0] & 1 != 0,
        ..Inst::default()
    };
    if flow {
        i.dst = None;
        i.loop_count = ((w[2] >> 2) & 0xff) as u8;
        i.loop_start = ((w[2] >> 10) & 0xff) as u8;
        i.loop_step = ((w[2] >> 19) & 0xff) as u8;
        return i;
    }
    i.scale = ((w[2] >> 28) & 7) as u8;
    i.index_input = (w[3] >> 30) & 1 != 0;
    i.no_persp = (w[3] >> 31) & 1 != 0;
    i.src = [src_of(w[1]), src_of(w[2]), src_of(w[3])];
    i.src[0].abs = (w[1] >> 29) & 1 != 0;
    i.src[1].abs = (w[2] >> 18) & 1 != 0;
    i.src[2].abs = (w[3] >> 18) & 1 != 0;
    i
}

fn src_bits(s: &Src) -> u32 {
    let reg = if s.file == FILE_TEMP {
        (u32::from(s.index & 0x3f) << 2) | (u32::from(s.half) << 8)
    } else {
        0
    };
    let swz = (0..4).fold(0, |a, k| a | (u32::from(s.swz[k] & 3) << (2 * k)));
    u32::from(s.file & 3) | reg | (swz << 9) | (u32::from(s.neg) << 17)
}

/// Encodes one non-flow instruction (halves in order) from its fields.
pub fn encode_inst(i: &Inst) -> [u32; 4] {
    let reads_input = (0..nsrc(i.op)).any(|k| i.src[k].file == FILE_INPUT);
    let w0 = u32::from(i.end)
        | (u32::from(i.dst.unwrap_or(0x3f) & 0x3f) << 1)
        | (u32::from(i.dst_half) << 7)
        | (u32::from(i.cc_update) << 8)
        | (u32::from(i.mask & 15) << 9)
        | (u32::from(i.input & 15) << 13)
        | (u32::from(i.tex_unit & 15) << 17)
        | (u32::from(i.bx2) << 21)
        | (u32::from(i.prec & 3) << 22)
        | (u32::from(i.op & 0x3f) << 24)
        | (u32::from(i.dst.is_none()) << 30)
        | (u32::from(i.sat) << 31);
    let cc = (0..4).fold(0, |a, k| a | (u32::from(i.cc_swz[k] & 3) << (2 * k)));
    let w1 = src_bits(&i.src[0])
        | (u32::from(i.cond & 7) << 18)
        | (cc << 21)
        | (u32::from(i.src[0].abs) << 29);
    let w2 = src_bits(&i.src[1]) | (u32::from(i.src[1].abs) << 18) | (u32::from(i.scale & 7) << 28);
    let w3 = src_bits(&i.src[2])
        | (u32::from(i.src[2].abs) << 18)
        | if reads_input { 0x7fc << 19 } else { 0 }
        | (u32::from(reads_input && i.no_persp) << 31);
    [w0, w1, w2, w3]
}

/// The bytes of a program: each instruction then its constant slot, every
/// word with its halves swapped; the last instruction gets the end bit.
pub fn assemble(insts: &[Inst]) -> Vec<u8> {
    let mut out = Vec::new();
    for (n, i) in insts.iter().enumerate() {
        let mut i = *i;
        i.end = n + 1 == insts.len();
        let mut w = encode_inst(&i).to_vec();
        if (0..nsrc(i.op)).any(|k| i.src[k].file == FILE_CONST) {
            w.extend(i.constant.unwrap_or_default());
        }
        for x in w {
            out.extend(x.rotate_left(16).to_be_bytes());
        }
    }
    out
}

/// The input register names.
pub fn input_name(n: u8) -> String {
    match n {
        IN_WPOS => "WPOS".into(),
        IN_COL0 => "COL0".into(),
        IN_COL1 => "COL1".into(),
        IN_FOGC => "FOGC".into(),
        4..=13 => format!("TEX{}", n - 4),
        IN_FACE => "FACE".into(),
        _ => format!("IN{n}"),
    }
}

fn hex_f(b: u32) -> String {
    let f = f32::from_bits(b);
    if f.is_finite() && f == (f as i32) as f32 {
        format!("{f:.1}")
    } else {
        format!("{f:e}")
    }
}

/// Text of a source operand of instruction `i`.
pub fn src_text(i: &Inst, s: &Src) -> String {
    let reg = match s.file {
        FILE_TEMP => format!("{}{}", if s.half { "H" } else { "R" }, s.index),
        FILE_INPUT => format!(
            "{}[{}]",
            if i.no_persp { "g" } else { "f" },
            input_name(i.input)
        ),
        FILE_CONST => {
            let c = i.constant.unwrap_or_default();
            format!(
                "{{{}, {}, {}, {}}}",
                hex_f(c[0]),
                hex_f(c[1]),
                hex_f(c[2]),
                hex_f(c[3])
            )
        }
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

/// The text of one instruction.
pub fn inst_text(i: &Inst) -> String {
    let cc = if i.cond != 7 || i.cc_swz != [0, 1, 2, 3] {
        format!(" ({}{})", COND[i.cond as usize], swz_text(i.cc_swz))
    } else {
        String::new()
    };
    if i.flow {
        let name = FLOW_OPS.get(i.op as usize).copied().unwrap_or("FLOW?");
        return match i.op {
            IFE => format!("IF{cc} else L{} end L{}", i.else_target, i.end_target),
            LOOP | REP => format!(
                "{name}{cc} {{{}, {}, {}}} end L{}",
                i.loop_count, i.loop_start, i.loop_step, i.end_target
            ),
            CAL => format!("CAL{cc} L{}", i.else_target),
            _ => format!("{name}{cc}"),
        };
    }
    let mut name = OPS[i.op as usize].to_string();
    if name.is_empty() {
        name = format!("OP{:#x}", i.op);
    }
    name.push(['R', 'H', 'X', 'X'][i.prec as usize]);
    if i.cc_update {
        name.push('C');
    }
    if i.sat {
        name.push_str("_SAT");
    }
    if i.bx2 {
        name.push_str("_BX2");
    }
    if let Some(s) = ["", "_x2", "_x4", "_x8", "_?", "_d2", "_d4", "_d8"].get(i.scale as usize) {
        name.push_str(s);
    }
    let mut ops = Vec::new();
    if i.op != KIL && i.op != NOP {
        ops.push(match i.dst {
            Some(d) => format!(
                "{}{d}{}",
                if i.dst_half { "H" } else { "R" },
                mask_text(i.mask)
            ),
            None => format!("RC{}", mask_text(i.mask)),
        });
    }
    for k in 0..nsrc(i.op) {
        ops.push(src_text(i, &i.src[k]));
    }
    if is_tex(i.op) {
        ops.push(format!("TEX{}", i.tex_unit));
    }
    let mut t = format!("{name}{cc}");
    if !ops.is_empty() {
        t.push(' ');
        t.push_str(&ops.join(", "));
    }
    t
}

/// A listing, one numbered line per instruction, `END` after the last.
pub fn disasm(p: &Program) -> String {
    let mut s = String::new();
    for (n, i) in p.insts.iter().enumerate() {
        s.push_str(&format!("{n:3}: {}\n", inst_text(i)));
        if i.end {
            s.push_str("     END\n");
        }
    }
    s
}
