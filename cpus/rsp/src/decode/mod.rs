//! Decoding: the decode clauses of sail-cheri-mips kept on the RSP and of
//! the RSP overlay, generated into `decode/generated.rs`. The clauses share
//! no word (the generator checks it), so a word's encoding is the one whose
//! fixed bits match; a word that matches none is no RSP instruction.

mod generated;

pub use generated::Encoding;

/// The word fed to the Sail templates. The unused SPECIAL functions,
/// including MULT and DIV, drive both SRLV inputs from rs (ares
/// `ares/n64/rsp/interpreter.cpp` and `interpreter-ipu.cpp`, SPECIAL_INVALID).
/// Keep the original encoding for image matching and opcode inventories.
#[must_use]
pub fn execution_word(w: u32) -> u32 {
    if w >> 26 == 0 && matches!(w & 63, 1 | 5 | 10..=12 | 14..=31 | 40 | 41 | 44..=63) {
        let rs = (w >> 21) & 31;
        return (w & 0x03e0_f800) | (rs << 16) | 6;
    }
    w
}

/// The RSP encoding of `w`, or `None` when it is no RSP instruction.
// coverage: n64/modes rsp.scalar rsp.invalid-instr
pub fn decode(w: u32) -> Option<Encoding> {
    generated::FORMS
        .iter()
        .find(|(_, m, v, _)| w & m == *v)
        .map(|f| f.0)
}

/// Every encoding with its fixed bits and the class of its template.
pub fn forms() -> &'static [(Encoding, u32, u32, &'static str)] {
    generated::FORMS
}

impl Encoding {
    /// The RSP mnemonic.
    pub fn name(self) -> &'static str {
        generated::NAMES[self as usize]
    }

    /// The template class: `int`, `ldst`, `branch`, `system`, `vector` or
    /// `vmem`.
    pub fn class(self) -> &'static str {
        generated::FORMS
            .iter()
            .find(|f| f.0 == self)
            .map_or("", |f| f.3)
    }

    /// Whether the instruction has a delay slot: every branch and jump.
    pub fn has_delay_slot(self) -> bool {
        self.class() == "branch"
    }
}
