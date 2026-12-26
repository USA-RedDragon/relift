//! The shape of a generated ISA table, shared by every generation.
//!
//! `gen/table2rs.py` writes one [`Table`] per generation from the neutral
//! table under `gen/` (README.md describes its rows). The decoder and the
//! disassembler only read these types, so a generation adds data, not code,
//! except for the spellings its own module supplies.

/// An encoding: a bit layout and the fixed bits that pick it.
#[derive(Clone, Copy, Debug)]
pub struct Encoding {
    /// The source's name (`ENC_VOP3`, `VOP3_INST_LITERAL`).
    pub name: &'static str,
    /// Length in bits, a multiple of 32.
    pub bits: u32,
    /// The bits of the first 64 that select the encoding, besides the opcode.
    pub mask: u64,
    /// Their value.
    pub value: u64,
    /// The fields, lowest first bit first.
    pub fields: &'static [Field],
    /// `(opcode, index into [`Table::ops`])`, sorted by opcode.
    pub ops: &'static [(u16, u16)],
}

/// A named field: one or more bit spans, least significant span first.
#[derive(Debug)]
pub struct Field {
    pub name: &'static str,
    /// `(first bit, width)` pairs.
    pub spans: &'static [(u8, u8)],
}

/// One opcode of one encoding.
#[derive(Clone, Copy, Debug)]
pub struct Op {
    /// The instruction's name in capitals (`V_ADD_F32`).
    pub name: &'static str,
    /// Index into [`Table::encodings`].
    pub encoding: u16,
    pub opcode: u16,
    /// When the encoding applies: any of these alternatives, each a list of
    /// fields that must hold one of the values. Empty when it always does.
    pub when: &'static [&'static [(&'static str, &'static [u16])]],
    /// [`flag`] bits.
    pub flags: u8,
    /// The operands in assembly order.
    pub operands: &'static [Operand],
}

/// [`Op::flags`] bits.
pub mod flag {
    pub const BRANCH: u8 = 1;
    pub const CONDITIONAL: u8 = 2;
    pub const INDIRECT: u8 = 4;
    pub const TERMINATOR: u8 = 8;
    pub const IMMEDIATE: u8 = 16;
}

/// One operand of an [`Op`].
#[derive(Debug, PartialEq, Eq)]
pub struct Operand {
    /// The field that holds it; `None` for one the instruction names without
    /// a field (the `vcc` of `v_cndmask_b32_e32`).
    pub field: Option<&'static str>,
    pub kind: Kind,
    /// Size in bits as the source gives it.
    pub bits: u16,
    pub input: bool,
    pub output: bool,
    /// The data format, AMD's XML name without its `FMT_` prefix (`NUM_F32`,
    /// `NUM_B1` for a lane mask, `ANY`).
    pub format: &'static str,
}

/// The operand kinds. The names are AMD's XML operand types without their
/// `OPR_` prefix; every front end maps its own operand classes onto them.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Kind {
    Attr,
    Clause,
    Dsmem,
    Exec,
    FlatScratch,
    Gpumem,
    Hwreg,
    Label,
    Param,
    Pc,
    Sdst,
    SdstExec,
    SdstM0,
    Sendmsg,
    Simm16,
    Simm32,
    SmemOffset,
    Src,
    SrcNolds,
    SrcSimple,
    SrcVgpr,
    Sreg,
    SregM0Inl,
    SregNonull,
    Ssrc,
    SsrcLanesel,
    SsrcNolds,
    SsrcSpecialScc,
    Tgt,
    Vcc,
    Version,
    Vgpr,
    VgprOrLds,
    Waitcnt,
    WaitcntDepctr,
}

/// Names for a range of operand values: `lo..=hi` is `prefix` followed by
/// `start + step * (value - lo)`, or just `prefix` when `step` is 0.
#[derive(Debug)]
pub struct Run {
    pub lo: u16,
    pub hi: u16,
    pub prefix: &'static str,
    pub start: i32,
    pub step: i32,
}

impl Run {
    /// The name of `value` if this run holds it.
    pub fn name(&self, value: u32) -> Option<String> {
        if value < u32::from(self.lo) || value > u32::from(self.hi) {
            return None;
        }
        if self.step == 0 {
            return Some(self.prefix.to_string());
        }
        let n =
            i64::from(self.start) + i64::from(self.step) * i64::from(value - u32::from(self.lo));
        Some(format!("{}{n}", self.prefix))
    }
}

/// A field inside a partitioned operand (the `VM` count of `s_waitcnt`).
#[derive(Debug)]
pub struct Subfield {
    pub name: &'static str,
    pub spans: &'static [(u8, u8)],
    pub values: &'static [Run],
}

/// What the source says about the values of one operand kind.
#[derive(Debug)]
pub struct KindInfo {
    pub kind: Kind,
    pub values: &'static [Run],
    pub subfields: &'static [Subfield],
}

/// One generation's ISA.
#[derive(Debug)]
pub struct Table {
    /// The architecture's name in the source (`AMD RDNA 2`).
    pub arch: &'static str,
    /// The source file and its SHA-256.
    pub source: &'static str,
    pub sha256: &'static str,
    pub encodings: &'static [Encoding],
    pub ops: &'static [Op],
    pub kinds: &'static [KindInfo],
}

impl Table {
    /// What the source says about one operand kind.
    pub fn kind(&self, kind: Kind) -> Option<&'static KindInfo> {
        self.kinds.iter().find(|k| k.kind == kind)
    }

    /// The opcodes of the encoding named `name`.
    pub fn encoding(&self, name: &str) -> Option<&'static Encoding> {
        self.encodings.iter().find(|e| e.name == name)
    }
}

/// Reads a field out of up to five little-endian words.
pub fn extract(words: &[u32], spans: &[(u8, u8)]) -> u32 {
    let mut out = 0u64;
    let mut shift = 0u32;
    for &(lo, width) in spans {
        let lo = u32::from(lo);
        let width = u32::from(width);
        let mut v = 0u64;
        for bit in 0..width {
            let at = lo + bit;
            let word = words.get((at / 32) as usize).copied().unwrap_or(0);
            v |= u64::from((word >> (at % 32)) & 1) << bit;
        }
        out |= v << shift;
        shift += width;
    }
    out as u32
}

/// Helpers the generated tables call so each row fits on one line.
pub const fn field(name: &'static str, spans: &'static [(u8, u8)]) -> Field {
    Field { name, spans }
}

pub const fn op(
    name: &'static str,
    encoding: u16,
    opcode: u16,
    when: &'static [&'static [(&'static str, &'static [u16])]],
    flags: u8,
    operands: &'static [Operand],
) -> Op {
    Op {
        name,
        encoding,
        opcode,
        when,
        flags,
        operands,
    }
}

pub const fn opnd(
    field: Option<&'static str>,
    kind: Kind,
    bits: u16,
    io: u8,
    format: &'static str,
) -> Operand {
    Operand {
        field,
        kind,
        bits,
        input: io & 1 != 0,
        output: io & 2 != 0,
        format,
    }
}

pub const fn run(lo: u16, hi: u16, prefix: &'static str, start: i32, step: i32) -> Run {
    Run {
        lo,
        hi,
        prefix,
        start,
        step,
    }
}
