//! The F8 instruction table: every mnemonic and operand shape of the 3850
//! data sheet, with the opcode it encodes to.

/// What follows an instruction's mnemonic.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Shape {
    /// No operand: the opcode alone.
    None,
    /// A scratchpad register 0 to 11, or `S`, `I` and `D` (12 to 14), added
    /// to the opcode.
    Reg,
    /// A register in the second operand (`LR A,r`).
    RegSecond,
    /// A register in the first operand (`LR r,A`).
    RegFirst,
    /// A 3-bit immediate added to the opcode (`LISU`, `LISL`).
    Imm3,
    /// A 4-bit immediate added to the opcode (`LIS`).
    Imm4,
    /// A port 0, 1 or 4 to 15 added to the opcode (`INS`, `OUTS`).
    ShortPort,
    /// An 8-bit immediate byte after the opcode.
    Imm8,
    /// An 8-bit port number after the opcode (`IN`, `OUT`).
    Port8,
    /// A 16-bit address after the opcode, high byte first.
    Addr16,
    /// A relative branch: the displacement byte after the opcode counts
    /// from the displacement byte's own address.
    Rel,
    /// A test mask (3 bits for `BT`, 4 for `BF`) added to the opcode, then a
    /// relative branch.
    MaskRel(u8),
}

/// One row of the table: the mnemonic, the fixed operand text (upper
/// case, comma separated, empty when none) the row needs to match, the
/// operand shape and the base opcode.
#[derive(Clone, Copy, Debug)]
pub struct Row {
    /// The mnemonic, upper case.
    pub mnemonic: &'static str,
    /// The fixed operands this row requires, in order.
    pub fixed: &'static [&'static str],
    /// The operand that follows the fixed ones, if any.
    pub shape: Shape,
    /// The opcode for operand value 0.
    pub opcode: u8,
}

const fn row(
    mnemonic: &'static str,
    fixed: &'static [&'static str],
    shape: Shape,
    opcode: u8,
) -> Row {
    Row {
        mnemonic,
        fixed,
        shape,
        opcode,
    }
}

use Shape::{
    Addr16, Imm3, Imm4, Imm8, MaskRel, None as N, Port8, Reg, RegFirst, RegSecond, Rel, ShortPort,
};

/// Every row. Rows with fixed operands come before the general shape of
/// the same mnemonic, so `LR A,KU` is found before `LR A,r`.
pub const TABLE: &[Row] = &[
    row("LR", &["A", "KU"], N, 0x00),
    row("LR", &["A", "KL"], N, 0x01),
    row("LR", &["A", "QU"], N, 0x02),
    row("LR", &["A", "QL"], N, 0x03),
    row("LR", &["KU", "A"], N, 0x04),
    row("LR", &["KL", "A"], N, 0x05),
    row("LR", &["QU", "A"], N, 0x06),
    row("LR", &["QL", "A"], N, 0x07),
    row("LR", &["K", "P"], N, 0x08),
    row("LR", &["P", "K"], N, 0x09),
    row("LR", &["A", "IS"], N, 0x0A),
    row("LR", &["IS", "A"], N, 0x0B),
    row("PK", &[], N, 0x0C),
    row("LR", &["P0", "Q"], N, 0x0D),
    row("LR", &["Q", "DC"], N, 0x0E),
    row("LR", &["DC", "Q"], N, 0x0F),
    row("LR", &["DC", "H"], N, 0x10),
    row("LR", &["H", "DC"], N, 0x11),
    row("SR", &["1"], N, 0x12),
    row("SL", &["1"], N, 0x13),
    row("SR", &["4"], N, 0x14),
    row("SL", &["4"], N, 0x15),
    row("LM", &[], N, 0x16),
    row("ST", &[], N, 0x17),
    row("COM", &[], N, 0x18),
    row("LNK", &[], N, 0x19),
    row("DI", &[], N, 0x1A),
    row("EI", &[], N, 0x1B),
    row("POP", &[], N, 0x1C),
    row("LR", &["W", "J"], N, 0x1D),
    row("LR", &["J", "W"], N, 0x1E),
    row("INC", &[], N, 0x1F),
    row("LI", &[], Imm8, 0x20),
    row("NI", &[], Imm8, 0x21),
    row("OI", &[], Imm8, 0x22),
    row("XI", &[], Imm8, 0x23),
    row("AI", &[], Imm8, 0x24),
    row("CI", &[], Imm8, 0x25),
    row("IN", &[], Port8, 0x26),
    row("OUT", &[], Port8, 0x27),
    row("PI", &[], Addr16, 0x28),
    row("JMP", &[], Addr16, 0x29),
    row("DCI", &[], Addr16, 0x2A),
    row("NOP", &[], N, 0x2B),
    row("XDC", &[], N, 0x2C),
    row("DS", &[], Reg, 0x30),
    row("LR", &["A"], RegSecond, 0x40),
    row("LR", &[], RegFirst, 0x50),
    row("LISU", &[], Imm3, 0x60),
    row("LISL", &[], Imm3, 0x68),
    row("CLR", &[], N, 0x70),
    row("LIS", &[], Imm4, 0x70),
    row("BP", &[], Rel, 0x81),
    row("BC", &[], Rel, 0x82),
    row("BZ", &[], Rel, 0x84),
    row("BT", &[], MaskRel(3), 0x80),
    row("AM", &[], N, 0x88),
    row("AMD", &[], N, 0x89),
    row("NM", &[], N, 0x8A),
    row("OM", &[], N, 0x8B),
    row("XM", &[], N, 0x8C),
    row("CM", &[], N, 0x8D),
    row("ADC", &[], N, 0x8E),
    row("BR7", &[], Rel, 0x8F),
    row("BR", &[], Rel, 0x90),
    row("BM", &[], Rel, 0x91),
    row("BNC", &[], Rel, 0x92),
    row("BNZ", &[], Rel, 0x94),
    row("BNO", &[], Rel, 0x98),
    row("BF", &[], MaskRel(4), 0x90),
    row("INS", &[], ShortPort, 0xA0),
    row("OUTS", &[], ShortPort, 0xB0),
    row("AS", &[], Reg, 0xC0),
    row("ASD", &[], Reg, 0xD0),
    row("XS", &[], Reg, 0xE0),
    row("NS", &[], Reg, 0xF0),
];

impl Shape {
    /// The instruction's length in bytes.
    #[must_use]
    pub fn bytes(self) -> u16 {
        match self {
            Shape::None | Shape::Reg | Shape::RegSecond | Shape::RegFirst => 1,
            Shape::Imm3 | Shape::Imm4 | Shape::ShortPort => 1,
            Shape::Imm8 | Shape::Port8 | Shape::Rel => 2,
            Shape::MaskRel(_) => 2,
            Shape::Addr16 => 3,
        }
    }
}

/// The register number a register operand names: 0 to 11, `J` (9), `HU`
/// (10), `HL` (11), and the scratchpad through ISAR: `S` (12), `I` (13,
/// then ISAR's low bits count up) and `D` (14, count down).
#[must_use]
pub fn register(name: &str) -> Option<u8> {
    match name {
        "J" => Some(9),
        "HU" => Some(10),
        "HL" => Some(11),
        "S" => Some(12),
        "I" => Some(13),
        "D" => Some(14),
        _ => name.parse::<u8>().ok().filter(|r| *r <= 11),
    }
}
