//! The PICA200 shader instruction set: opcodes, their formats, register
//! spaces and the operand descriptor layout, as 3dbrew's
//! "GPU/Shader Instruction Set" page gives them.
//!
//! Format names are the page's: 0 (no operands), 1, 1i, 1u, 1c, 2, 3, 4
//! (SETEMIT), 5 (MAD) and 5i (MADI).

/// An instruction format (3dbrew "Instruction formats").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Format {
    /// No operands: BREAK, NOP, END, EMIT.
    F0,
    /// DESC, SRC2 (5 bits), SRC1 (7 bits), IDX_1, DST.
    F1,
    /// DESC, SRC2 (7 bits), SRC1 (5 bits), IDX_2, DST.
    F1i,
    /// DESC, SRC1 (7 bits), IDX_1, DST.
    F1u,
    /// DESC, SRC2, SRC1, IDX_1, CMPY, CMPX.
    F1c,
    /// NUM, DST, CONDOP, REFY, REFX.
    F2,
    /// NUM, DST, BOOL or INT constant id.
    F3,
    /// FLAG_WINDING, FLAG_PRIMEMIT, VTXID.
    F4,
    /// DESC (5 bits), SRC3 (5), SRC2 (7), SRC1 (5), IDX_2, DST.
    F5,
    /// DESC (5 bits), SRC3 (7), SRC2 (5), SRC1 (5), IDX_3, DST.
    F5i,
}

/// An operation, independent of the operand order its encoding uses.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub enum Op {
    Add,
    Dp3,
    Dp4,
    Dph,
    Dst,
    Ex2,
    Lg2,
    Litp,
    Mul,
    Sge,
    Slt,
    Flr,
    Max,
    Min,
    Rcp,
    Rsq,
    Mova,
    Mov,
    Dphi,
    Dsti,
    Sgei,
    Slti,
    Break,
    Nop,
    End,
    Breakc,
    Call,
    Callc,
    Callu,
    Ifu,
    Ifc,
    Loop,
    Emit,
    Setemit,
    Jmpc,
    Jmpu,
    Cmp,
    Madi,
    Mad,
}

/// One row of the opcode table.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Opcode {
    pub op: Op,
    pub format: Format,
    /// The 3dbrew name.
    pub name: &'static str,
    /// The mnemonic picasso accepts (LOOP is `for`; the inverted forms
    /// assemble from the plain mnemonic).
    pub mnemonic: &'static str,
}

const fn o(op: Op, format: Format, name: &'static str, mnemonic: &'static str) -> Option<Opcode> {
    Some(Opcode {
        op,
        format,
        name,
        mnemonic,
    })
}

/// The opcode table by the 6-bit field at bit 26. 0x2E..0x2F are CMP
/// (a 5-bit opcode), 0x30..0x37 MADI and 0x38..0x3F MAD (3-bit opcodes).
/// 0x10, 0x11, 0x14..0x17 and 0x1C..0x1F are unknown on the page.
pub const OPCODES: [Option<Opcode>; 64] = {
    use Format::*;
    use Op::*;
    let mut t: [Option<Opcode>; 64] = [None; 64];
    t[0x00] = o(Add, F1, "ADD", "add");
    t[0x01] = o(Dp3, F1, "DP3", "dp3");
    t[0x02] = o(Dp4, F1, "DP4", "dp4");
    t[0x03] = o(Dph, F1, "DPH", "dph");
    t[0x04] = o(Dst, F1, "DST", "dst");
    t[0x05] = o(Ex2, F1u, "EX2", "ex2");
    t[0x06] = o(Lg2, F1u, "LG2", "lg2");
    t[0x07] = o(Litp, F1u, "LITP", "litp");
    t[0x08] = o(Mul, F1, "MUL", "mul");
    t[0x09] = o(Sge, F1, "SGE", "sge");
    t[0x0A] = o(Slt, F1, "SLT", "slt");
    t[0x0B] = o(Flr, F1u, "FLR", "flr");
    t[0x0C] = o(Max, F1, "MAX", "max");
    t[0x0D] = o(Min, F1, "MIN", "min");
    t[0x0E] = o(Rcp, F1u, "RCP", "rcp");
    t[0x0F] = o(Rsq, F1u, "RSQ", "rsq");
    t[0x12] = o(Mova, F1u, "MOVA", "mova");
    t[0x13] = o(Mov, F1u, "MOV", "mov");
    t[0x18] = o(Dphi, F1i, "DPHI", "dph");
    t[0x19] = o(Dsti, F1i, "DSTI", "dst");
    t[0x1A] = o(Sgei, F1i, "SGEI", "sge");
    t[0x1B] = o(Slti, F1i, "SLTI", "slt");
    t[0x20] = o(Break, F0, "BREAK", "break");
    t[0x21] = o(Nop, F0, "NOP", "nop");
    t[0x22] = o(End, F0, "END", "end");
    t[0x23] = o(Breakc, F2, "BREAKC", "breakc");
    t[0x24] = o(Call, F2, "CALL", "call");
    t[0x25] = o(Callc, F2, "CALLC", "callc");
    t[0x26] = o(Callu, F3, "CALLU", "callu");
    t[0x27] = o(Ifu, F3, "IFU", "ifu");
    t[0x28] = o(Ifc, F2, "IFC", "ifc");
    t[0x29] = o(Loop, F3, "LOOP", "for");
    t[0x2A] = o(Emit, F0, "EMIT", "emit");
    t[0x2B] = o(Setemit, F4, "SETEMIT", "setemit");
    t[0x2C] = o(Jmpc, F2, "JMPC", "jmpc");
    t[0x2D] = o(Jmpu, F3, "JMPU", "jmpu");
    t[0x2E] = o(Cmp, F1c, "CMP", "cmp");
    t[0x2F] = o(Cmp, F1c, "CMP", "cmp");
    let mut i = 0x30;
    while i < 0x38 {
        t[i] = o(Madi, F5i, "MADI", "mad");
        t[i + 8] = o(Mad, F5, "MAD", "mad");
        i += 1;
    }
    t
};

/// The opcode of instruction word `w`.
pub fn opcode(w: u32) -> Option<Opcode> {
    OPCODES[(w >> 26) as usize]
}

/// The distinct operations of [`OPCODES`] with their first opcode value.
pub fn ops() -> Vec<(u32, Opcode)> {
    let mut out: Vec<(u32, Opcode)> = Vec::new();
    for (i, e) in OPCODES.iter().enumerate() {
        if let Some(e) = e
            && !out.iter().any(|(_, x)| x.op == e.op)
        {
            out.push((i as u32, *e));
        }
    }
    out
}

/// A source register in the 7-bit SRC space (3dbrew "SRC mapping").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Src {
    /// v0..v15.
    Input(u8),
    /// r0..r15.
    Temp(u8),
    /// c0..c95.
    Const(u8),
}

impl Src {
    pub fn from_raw(raw: u32) -> Src {
        match raw & 0x7f {
            r @ 0x00..=0x0f => Src::Input(r as u8),
            r @ 0x10..=0x1f => Src::Temp((r - 0x10) as u8),
            r => Src::Const((r - 0x20) as u8),
        }
    }

    pub fn raw(self) -> u32 {
        match self {
            Src::Input(n) => u32::from(n),
            Src::Temp(n) => 0x10 + u32::from(n),
            Src::Const(n) => 0x20 + u32::from(n),
        }
    }
}

/// A destination register (3dbrew "DST mapping").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Dst {
    /// o0..o15.
    Output(u8),
    /// r0..r15.
    Temp(u8),
}

impl Dst {
    pub fn from_raw(raw: u32) -> Dst {
        match raw & 0x1f {
            r @ 0x00..=0x0f => Dst::Output(r as u8),
            r => Dst::Temp((r - 0x10) as u8),
        }
    }
}

/// The address register a relative source adds (3dbrew "Relative
/// addressing").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Index {
    None,
    A0x,
    A0y,
    Al,
}

impl Index {
    pub fn from_raw(raw: u32) -> Index {
        match raw & 3 {
            0 => Index::None,
            1 => Index::A0x,
            2 => Index::A0y,
            _ => Index::Al,
        }
    }
}

/// A CMP comparison operator (3dbrew "Comparison operator").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CmpOp {
    Eq,
    Ne,
    Lt,
    Le,
    Gt,
    Ge,
    /// Ordered and not equal; picasso has no spelling for it.
    Lg,
    /// Ordered; picasso has no spelling for it.
    Or,
}

impl CmpOp {
    pub fn from_raw(raw: u32) -> CmpOp {
        [
            CmpOp::Eq,
            CmpOp::Ne,
            CmpOp::Lt,
            CmpOp::Le,
            CmpOp::Gt,
            CmpOp::Ge,
            CmpOp::Lg,
            CmpOp::Or,
        ][(raw & 7) as usize]
    }

    pub fn name(self) -> &'static str {
        match self {
            CmpOp::Eq => "eq",
            CmpOp::Ne => "ne",
            CmpOp::Lt => "lt",
            CmpOp::Le => "le",
            CmpOp::Gt => "gt",
            CmpOp::Ge => "ge",
            CmpOp::Lg => "lg",
            CmpOp::Or => "or",
        }
    }
}

/// How a format 2 condition combines its two tests (3dbrew
/// "Conditions").
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum CondOp {
    Or,
    And,
    X,
    Y,
}

/// A format 2 condition: `cmp.x == refx`, `cmp.y == refy`, combined.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Cond {
    pub op: CondOp,
    pub refx: bool,
    pub refy: bool,
}

impl Cond {
    pub fn from_word(w: u32) -> Cond {
        Cond {
            op: [CondOp::Or, CondOp::And, CondOp::X, CondOp::Y][((w >> 22) & 3) as usize],
            refy: (w >> 24) & 1 != 0,
            refx: (w >> 25) & 1 != 0,
        }
    }

    /// Whether the condition holds for flags `x` and `y`.
    pub fn eval(self, x: bool, y: bool) -> bool {
        let (a, b) = (x == self.refx, y == self.refy);
        match self.op {
            CondOp::Or => a || b,
            CondOp::And => a && b,
            CondOp::X => a,
            CondOp::Y => b,
        }
    }
}

/// An operand descriptor (3dbrew "Operand descriptors"): the low 32 bits
/// of a DVLP table entry.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash, Default)]
pub struct Desc(pub u32);

impl Desc {
    /// Whether destination component `c` (0 = x) is written.
    pub fn writes(self, c: usize) -> bool {
        self.0 >> (3 - c) & 1 != 0
    }

    /// The destination mask with bit `c` for component `c` (0 = x).
    pub fn mask(self) -> u32 {
        (0..4).filter(|&c| self.writes(c)).map(|c| 1 << c).sum()
    }

    /// Whether source `s` (0, 1, 2 for SRC1, SRC2, SRC3) is negated.
    pub fn neg(self, s: usize) -> bool {
        self.0 >> (4 + 9 * s) & 1 != 0
    }

    /// The component source `s` reads for component `c`.
    pub fn swizzle(self, s: usize, c: usize) -> usize {
        ((self.0 >> (5 + 9 * s)) >> (6 - 2 * c) & 3) as usize
    }

    /// The four selectors of source `s`.
    pub fn selectors(self, s: usize) -> [usize; 4] {
        [0, 1, 2, 3].map(|c| self.swizzle(s, c))
    }
}

/// Register counts of the PICA200's shader units.
pub const INPUTS: usize = 16;
pub const OUTPUTS: usize = 16;
pub const TEMPS: usize = 16;
pub const FLOAT_UNIFORMS: usize = 96;
pub const INT_UNIFORMS: usize = 4;
pub const BOOL_UNIFORMS: usize = 16;
/// The program memory: 512 instruction words.
pub const MAX_CODE: usize = 512;
/// The operand descriptor table: 128 entries.
pub const MAX_DESCS: usize = 128;
/// Control flow stack depths (3dbrew "Control Flow").
pub const CALL_DEPTH: usize = 4;
pub const IF_DEPTH: usize = 8;
pub const LOOP_DEPTH: usize = 4;
