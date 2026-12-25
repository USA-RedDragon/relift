//! Which template an instruction's bytes select: every opcode byte has
//! one in every template set, as the model's decode function has a clause
//! for each; the set is the [`Mode`] the instruction runs in.

use core::fmt;

/// A template group. The discriminant is the group number of the
/// generated table (`cpus/w65c816/gen`).
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum Group {
    /// An opcode.
    Base = 0,
    /// The interrupt entries; no bytes select them.
    Accept = 1,
}

/// The processor mode a template set is generated for: E, M and X, the
/// model's lift-time `ModeE`, `ModeM` and `ModeX`. In emulation mode M and
/// X are 1, so there are five sets.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct Mode {
    /// Emulation mode.
    pub e: bool,
    /// 8-bit accumulator and memory.
    pub m: bool,
    /// 8-bit index registers.
    pub x: bool,
}

impl Mode {
    /// Emulation mode.
    pub const EMULATION: Mode = Mode {
        e: true,
        m: true,
        x: true,
    };

    /// The five sets, in the order of the generated table.
    pub const ALL: [Mode; 5] = [
        Mode::native(false, false),
        Mode::native(false, true),
        Mode::native(true, false),
        Mode::native(true, true),
        Mode::EMULATION,
    ];

    /// Native mode with the widths `m` and `x` (true: 8 bits).
    pub const fn native(m: bool, x: bool) -> Mode {
        Mode { e: false, m, x }
    }

    /// E, M and X as bits 2, 1 and 0: the mode field of a block address.
    pub fn bits(self) -> u8 {
        u8::from(self.e) << 2 | u8::from(self.m) << 1 | u8::from(self.x)
    }

    /// The mode of the field `bits`; `None` for emulation mode with M or X
    /// clear, which the CPU never is in.
    pub fn from_bits(bits: u8) -> Option<Mode> {
        let m = Mode {
            e: bits & 4 != 0,
            m: bits & 2 != 0,
            x: bits & 1 != 0,
        };
        (bits < 8 && (!m.e || (m.m && m.x))).then_some(m)
    }

    /// The position of the set in [`Mode::ALL`].
    pub fn index(self) -> u8 {
        if self.e { 4 } else { self.bits() }
    }

    /// The set's name in the generated templates: `E`, or `N` and the M and
    /// X bits.
    pub fn name(self) -> String {
        if self.e {
            "E".into()
        } else {
            format!("N{}{}", u8::from(self.m), u8::from(self.x))
        }
    }
}

/// Why bytes are not an instruction.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DecodeError {
    /// There are no bytes.
    Short,
}

impl fmt::Display for DecodeError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            DecodeError::Short => f.write_str("the bytes end inside an instruction"),
        }
    }
}

impl core::error::Error for DecodeError {}

/// The group and opcode byte of the instruction at the start of `bytes`.
/// The length comes from the template, which fetches the operand bytes it
/// needs in its mode.
///
/// # Errors
///
/// There are no bytes.
pub fn decode(bytes: &[u8]) -> Result<(Group, u8), DecodeError> {
    bytes
        .first()
        .map(|b| (Group::Base, *b))
        .ok_or(DecodeError::Short)
}
