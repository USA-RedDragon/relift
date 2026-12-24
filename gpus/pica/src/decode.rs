//! Instruction words and operand descriptors decoded into [`Inst`]s.

use crate::isa::{self, CmpOp, Cond, Desc, Dst, Format, Index, Op, Opcode, Src};

/// A source operand: register, relative index and its descriptor slot
/// (0, 1, 2 for SRC1, SRC2, SRC3).
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Operand {
    pub reg: Src,
    pub index: Index,
    pub slot: usize,
}

/// What an instruction does, with its fields.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Kind {
    /// Formats 1, 1i, 1u, 5, 5i: `dst = op(src...)`. `src` holds the
    /// sources in the operation's order (SRC1, SRC2, SRC3 of the page's
    /// descriptions), whichever bits the encoding put them in.
    Arith {
        dst: Dst,
        src: [Option<Operand>; 3],
        desc: u32,
    },
    /// MOVA: `a0.xy = int(src)`, by the descriptor's x and y mask bits.
    Mova { src: Operand, desc: u32 },
    /// CMP.
    Cmp {
        src: [Operand; 2],
        x: CmpOp,
        y: CmpOp,
        desc: u32,
    },
    /// Format 2: BREAKC, CALL, CALLC, IFC, JMPC.
    Flow { dst: u32, num: u32, cond: Cond },
    /// Format 3 with a boolean: CALLU, IFU, JMPU. `num` bit 0 of JMPU
    /// inverts its test.
    Bool { dst: u32, num: u32, b: u32 },
    /// LOOP over the integer uniform `i`, up to `dst` inclusive.
    Loop { dst: u32, i: u32 },
    /// SETEMIT.
    Setemit { vtx: u32, prim: bool, winding: bool },
    /// BREAK, NOP, END, EMIT.
    Plain,
}

/// One decoded instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Inst {
    pub word: u32,
    pub opcode: Opcode,
    pub kind: Kind,
}

impl Inst {
    pub fn op(&self) -> Op {
        self.opcode.op
    }

    /// The operand descriptor this instruction uses, if any.
    pub fn desc_index(&self) -> Option<u32> {
        match self.kind {
            Kind::Arith { desc, .. } | Kind::Mova { desc, .. } | Kind::Cmp { desc, .. } => {
                Some(desc)
            }
            _ => None,
        }
    }
}

/// A decode failure.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum Error {
    /// An opcode the page lists as unknown.
    Unknown { pc: usize, word: u32 },
    /// An instruction naming a descriptor past the table.
    Desc { pc: usize, desc: u32 },
    /// A program longer than the 512-word program memory.
    TooLong(usize),
}

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        match self {
            Error::Unknown { pc, word } => {
                write!(f, "unknown opcode {:#04x} at {pc} ({word:08x})", word >> 26)
            }
            Error::Desc { pc, desc } => {
                write!(f, "operand descriptor {desc} at {pc} is past the table")
            }
            Error::TooLong(n) => write!(f, "{n} instruction words (the limit is 512)"),
        }
    }
}

impl std::error::Error for Error {}

fn bits(w: u32, at: u32, n: u32) -> u32 {
    (w >> at) & ((1 << n) - 1)
}

/// Decodes one word.
pub fn decode_word(w: u32) -> Option<Inst> {
    let opcode = isa::opcode(w)?;
    let operand = |raw: u32, index: u32, slot: usize| Operand {
        reg: Src::from_raw(raw),
        index: Index::from_raw(index),
        slot,
    };
    let kind = match opcode.format {
        Format::F0 => Kind::Plain,
        Format::F1 => Kind::Arith {
            dst: Dst::from_raw(bits(w, 21, 5)),
            src: [
                Some(operand(bits(w, 12, 7), bits(w, 19, 2), 0)),
                Some(operand(bits(w, 7, 5), 0, 1)),
                None,
            ],
            desc: bits(w, 0, 7),
        },
        Format::F1i => Kind::Arith {
            dst: Dst::from_raw(bits(w, 21, 5)),
            src: [
                Some(operand(bits(w, 14, 5), 0, 0)),
                Some(operand(bits(w, 7, 7), bits(w, 19, 2), 1)),
                None,
            ],
            desc: bits(w, 0, 7),
        },
        Format::F1u if opcode.op == Op::Mova => Kind::Mova {
            src: operand(bits(w, 12, 7), bits(w, 19, 2), 0),
            desc: bits(w, 0, 7),
        },
        Format::F1u => Kind::Arith {
            dst: Dst::from_raw(bits(w, 21, 5)),
            src: [Some(operand(bits(w, 12, 7), bits(w, 19, 2), 0)), None, None],
            desc: bits(w, 0, 7),
        },
        Format::F1c => Kind::Cmp {
            src: [
                operand(bits(w, 12, 7), bits(w, 19, 2), 0),
                operand(bits(w, 7, 5), 0, 1),
            ],
            x: CmpOp::from_raw(bits(w, 24, 3)),
            y: CmpOp::from_raw(bits(w, 21, 3)),
            desc: bits(w, 0, 7),
        },
        Format::F2 => Kind::Flow {
            dst: bits(w, 10, 12),
            num: bits(w, 0, 8),
            cond: Cond::from_word(w),
        },
        Format::F3 if opcode.op == Op::Loop => Kind::Loop {
            dst: bits(w, 10, 12),
            i: bits(w, 22, 2),
        },
        Format::F3 => Kind::Bool {
            dst: bits(w, 10, 12),
            num: bits(w, 0, 8),
            b: bits(w, 22, 4),
        },
        Format::F4 => Kind::Setemit {
            vtx: bits(w, 24, 2),
            prim: bits(w, 23, 1) != 0,
            winding: bits(w, 22, 1) != 0,
        },
        Format::F5 => Kind::Arith {
            dst: Dst::from_raw(bits(w, 24, 5)),
            src: [
                Some(operand(bits(w, 17, 5), 0, 0)),
                Some(operand(bits(w, 10, 7), bits(w, 22, 2), 1)),
                Some(operand(bits(w, 5, 5), 0, 2)),
            ],
            desc: bits(w, 0, 5),
        },
        Format::F5i => Kind::Arith {
            dst: Dst::from_raw(bits(w, 24, 5)),
            src: [
                Some(operand(bits(w, 17, 5), 0, 0)),
                Some(operand(bits(w, 12, 5), 0, 1)),
                Some(operand(bits(w, 5, 7), bits(w, 22, 2), 2)),
            ],
            desc: bits(w, 0, 5),
        },
    };
    Some(Inst {
        word: w,
        opcode,
        kind,
    })
}

/// A shader program: the program words and the operand descriptor table
/// it shares with every entry point (a DVLP).
#[derive(Clone, Debug, PartialEq, Eq, Default)]
pub struct Program {
    pub code: Vec<u32>,
    pub descs: Vec<u32>,
}

impl Program {
    pub fn new(code: Vec<u32>, descs: Vec<u32>) -> Program {
        Program { code, descs }
    }

    /// The instruction at `pc`, or none for an unknown opcode or a pc
    /// past the code.
    pub fn inst(&self, pc: usize) -> Option<Inst> {
        decode_word(*self.code.get(pc)?)
    }

    /// The descriptor of `inst` (zero when the table is shorter).
    pub fn desc(&self, inst: &Inst) -> Desc {
        Desc(
            inst.desc_index()
                .and_then(|d| self.descs.get(d as usize))
                .copied()
                .unwrap_or(0),
        )
    }

    /// Decodes every word, failing at the first unknown opcode or
    /// out-of-table descriptor.
    pub fn decode_all(&self) -> Result<Vec<Inst>, Error> {
        if self.code.len() > isa::MAX_CODE {
            return Err(Error::TooLong(self.code.len()));
        }
        let mut out = Vec::with_capacity(self.code.len());
        for (pc, &w) in self.code.iter().enumerate() {
            let i = decode_word(w).ok_or(Error::Unknown { pc, word: w })?;
            if let Some(d) = i.desc_index()
                && d as usize >= self.descs.len()
            {
                return Err(Error::Desc { pc, desc: d });
            }
            out.push(i);
        }
        Ok(out)
    }
}

/// Which components of source `slot` an instruction reads, for the
/// destination mask `mask` (bit `c` = component `c`). Components another
/// instruction might share in the same descriptor are don't-care.
pub fn reads(op: Op, slot: usize, mask: u32) -> [bool; 4] {
    let m = |c: usize| mask >> c & 1 != 0;
    match op {
        Op::Add
        | Op::Mul
        | Op::Sge
        | Op::Slt
        | Op::Sgei
        | Op::Slti
        | Op::Flr
        | Op::Max
        | Op::Min
        | Op::Mov
        | Op::Mad
        | Op::Madi => [m(0), m(1), m(2), m(3)],
        Op::Dp3 => [true, true, true, false],
        Op::Dp4 => [true; 4],
        Op::Dph | Op::Dphi if slot == 0 => [true, true, true, false],
        Op::Dph | Op::Dphi => [true; 4],
        Op::Dst | Op::Dsti if slot == 0 => [false, m(1), m(2), false],
        Op::Dst | Op::Dsti => [false, m(1), false, m(3)],
        Op::Ex2 | Op::Lg2 | Op::Rcp | Op::Rsq => [true, false, false, false],
        Op::Litp => [true, true, false, true],
        Op::Mova => [m(0), m(1), false, false],
        Op::Cmp => [true, true, false, false],
        _ => [false; 4],
    }
}
