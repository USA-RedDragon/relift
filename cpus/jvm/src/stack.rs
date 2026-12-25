//! The stack pass: the operand stack depth at the start of every
//! instruction of a method, from the stack effect of each instruction as the
//! templates count it (with the descriptor slot sizes and constant kinds the
//! [`Pool`] gives), checked against `max_stack`, against itself where paths
//! join, and against the `StackMap` frames when the class has them.

use core::fmt;

use crate::decode::{DecodeError, decode};
use crate::pool::Pool;

/// Why a method's depths cannot be computed.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum StackError {
    /// An instruction does not decode.
    Decode(u32, DecodeError),
    /// The pool does not type a reference the instruction makes.
    Untyped(u32),
    /// An instruction CLDC excludes.
    Refused(u32, &'static str),
    /// A branch goes outside the code or into an instruction.
    BadTarget(u32, i64),
    /// The operand stack runs below empty.
    Underflow(u32),
    /// The operand stack grows past `max_stack`.
    Overflow(u32),
    /// Two paths reach the instruction with different depths.
    Mismatch(u32, u16, u16),
    /// A frame of the `StackMap` gives another depth than the pass.
    Frame(u32, u16, u16),
    /// The code runs off its end.
    FallsOff(u32),
}

impl fmt::Display for StackError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            StackError::Decode(at, e) => write!(f, "at {at}: {e}"),
            StackError::Untyped(at) => write!(f, "at {at}: the pool does not type the reference"),
            StackError::Refused(at, n) => write!(f, "at {at}: {n} is outside CLDC"),
            StackError::BadTarget(at, t) => {
                write!(f, "at {at}: branch offset {t} is no instruction")
            }
            StackError::Underflow(at) => write!(f, "at {at}: the operand stack runs below empty"),
            StackError::Overflow(at) => write!(f, "at {at}: the operand stack passes max_stack"),
            StackError::Mismatch(at, a, b) => {
                write!(f, "at {at}: paths reach it with depths {a} and {b}")
            }
            StackError::Frame(at, a, b) => {
                write!(
                    f,
                    "at {at}: the StackMap frame says depth {a}, the pass {b}"
                )
            }
            StackError::FallsOff(at) => write!(f, "at {at}: the code runs off its end"),
        }
    }
}

impl core::error::Error for StackError {}

/// The depths of one method's code.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Depths {
    /// The depth at the start of the instruction at each byte; `None` for
    /// bytes inside an instruction and for unreachable code.
    pub at: Vec<Option<u16>>,
}

impl Depths {
    /// The depth at the instruction at byte `i`.
    pub fn get(&self, i: usize) -> Option<u16> {
        self.at.get(i).copied().flatten()
    }
}

/// The depth at every instruction of `code` with at most `max_stack`
/// operand slots. `handlers` are the handler offsets of the exception
/// table (each entered with the exception, depth 1); `frames` are the
/// `(offset, depth)` pairs of the `StackMap` frames, when the class has
/// them.
///
/// # Errors
///
/// The code does not decode, uses an instruction CLDC excludes, or its
/// depths do not agree.
pub fn depths(
    code: &[u8],
    max_stack: u16,
    pool: &dyn Pool,
    handlers: &[u32],
    frames: Option<&[(u32, u16)]>,
) -> Result<Depths, StackError> {
    let mut at: Vec<Option<u16>> = vec![None; code.len()];
    let mut starts = vec![false; code.len()];
    let mut work: Vec<(usize, u16)> = vec![(0, 0)];
    work.extend(handlers.iter().map(|h| (*h as usize, 1)));
    let mut seen_from = vec![u32::MAX; code.len()];
    while let Some((i, d)) = work.pop() {
        if i >= code.len() {
            return Err(StackError::FallsOff(i as u32));
        }
        match at[i] {
            Some(old) if old == d => continue,
            Some(old) => return Err(StackError::Mismatch(i as u32, old, d)),
            None => at[i] = Some(d),
        }
        let pos = i as u32;
        let insn = decode(code, i, Some(pool)).map_err(|e| StackError::Decode(pos, e))?;
        starts[i] = true;
        if insn.refused {
            return Err(StackError::Refused(pos, insn.name));
        }
        let (pops, delta) = insn.effect.ok_or(StackError::Untyped(pos))?;
        if pops > d {
            return Err(StackError::Underflow(pos));
        }
        let after = i32::from(d) + delta;
        debug_assert!(
            pops as i32 + delta >= 0,
            "every instruction pops before it pushes"
        );
        if after < 0 {
            return Err(StackError::Underflow(pos));
        }
        if after > i32::from(max_stack) {
            return Err(StackError::Overflow(pos));
        }
        let after = after as u16;
        for t in &insn.targets {
            let j = i as i64 + t;
            if j < 0 || j as usize >= code.len() {
                return Err(StackError::BadTarget(pos, *t));
            }
            work.push((j as usize, after));
            seen_from[j as usize] = pos;
        }
        if insn.falls {
            work.push((i + insn.len as usize, after));
        }
    }
    for (i, d) in at.iter().enumerate() {
        if d.is_some() && !starts[i] {
            return Err(StackError::BadTarget(seen_from[i], i as i64));
        }
    }
    for i in 0..code.len() {
        if !starts[i] {
            continue;
        }
        let len = decode(code, i, None).map(|x| x.len as usize).unwrap_or(1);
        let end = (i + len).min(code.len());
        if let Some(j) = starts[i + 1..end].iter().position(|s| *s) {
            return Err(StackError::BadTarget(i as u32, j as i64 + 1));
        }
    }
    if let Some(frames) = frames {
        for &(off, fd) in frames {
            let got = at.get(off as usize).copied().flatten();
            match got {
                Some(d) if d == fd => {}
                Some(d) => return Err(StackError::Frame(off, fd, d)),
                None => return Err(StackError::BadTarget(off, 0)),
            }
        }
    }
    Ok(Depths { at })
}
