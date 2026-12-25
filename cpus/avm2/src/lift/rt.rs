//! What the generated templates call: the instruction's bytes and the
//! decoded name, operands and length. The hand-written side of the cut line
//! (`cpus/avm2/gen/src/cut.rs`); it holds no instruction semantics.

use crate::decode::Operand;

/// The state of one instruction while its templates run.
pub struct St<'a> {
    code: &'a [u8],
    at: usize,
    case_base: i128,
    /// The instruction's name.
    pub name: Option<&'static str>,
    /// The instruction's operands, in the order of the encoding.
    pub ops: Vec<Operand>,
    /// The length in bytes the decode reported.
    pub len: Option<i128>,
    /// A lookupswitch's case count and the position of its case table.
    pub cases: Option<(u128, i128)>,
}

impl<'a> St<'a> {
    /// The state of the instruction at byte `at` of `code`.
    pub fn new(code: &'a [u8], at: usize) -> St<'a> {
        St {
            code,
            at,
            case_base: 0,
            name: None,
            ops: Vec::new(),
            len: None,
            cases: None,
        }
    }

    /// Byte `i` of the instruction; zero past the end of the code.
    pub fn byte(&self, i: i128) -> u128 {
        usize::try_from(i)
            .ok()
            .and_then(|i| self.at.checked_add(i))
            .and_then(|p| self.code.get(p))
            .map_or(0, |b| u128::from(*b))
    }

    /// Where the case table of the lookupswitch whose case runs starts.
    pub fn case_base(&self) -> i128 {
        self.case_base
    }

    /// Runs the case templates from here on.
    pub fn enter_cases(&mut self, base: i128) {
        self.case_base = base;
    }

    /// Records the name.
    pub fn name(&mut self, s: &'static str) {
        self.name = Some(s);
    }

    /// Records an operand of kind `kind`.
    pub fn arg(&mut self, kind: &'static str, x: u128) {
        self.ops.push(Operand::Arg(kind, x as u32));
    }

    /// Records a branch offset.
    pub fn offset(&mut self, x: u128) {
        self.ops.push(Operand::Offset(x as u32 as i32));
    }

    /// Records the length.
    pub fn length(&mut self, n: i128) {
        self.len = Some(n);
    }

    /// Records a lookupswitch's case count and case table position.
    pub fn cases(&mut self, count: u128, base: i128) {
        self.cases = Some((count, base));
    }
}

/// Why a template refused its instruction. The model defines every
/// encoding a template exists for, so no template refuses; an undefined
/// opcode has no template at all.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LiftError {}

/// The two's complement value of the low `w` bits of `x`.
pub fn sint(x: u128, w: u32) -> i128 {
    if w == 0 || w >= 128 {
        return x as i128;
    }
    let s = 128 - w;
    ((x << s) as i128) >> s
}

/// The low `w` bits of `x` sign-extended to `n` bits.
pub fn sext(x: u128, w: u32, n: u32) -> u128 {
    (sint(x, w) as u128) & mask(n)
}

/// `x << n` within `w` bits; a negative count shifts by zero.
pub fn shl(x: u128, n: i128, w: u32) -> u128 {
    x.checked_shl(n.clamp(0, 255) as u32).unwrap_or(0) & mask(w)
}

/// The all-ones value of `w` bits.
pub fn mask(w: u32) -> u128 {
    if w >= 128 {
        u128::MAX
    } else {
        (1u128 << w) - 1
    }
}
