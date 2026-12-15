//! The bit reversal a Maxwell-style compiler writes out by hand.
//!
//! The console's compiler has no bit reverse for a 32 bit word in some
//! programs (the radical inverse of a Hammersley sequence); it rotates the
//! word by 16 bits and then swaps neighbouring bit groups of 1, 2, 4 and 8
//! bits, each swap four instructions:
//!
//! ```text
//! SHF.L.U32.HI A, X, 0x10, X          A = rotl16(X)
//! LOP3.LUT     B, A, hi, RZ, 0xc0     B = A & hi
//! LOP3.LUT     A, A, lo, RZ, 0xc0     A = A & lo
//! SHF.R.U32.HI B, RZ, n, B            B = B >> n
//! LEA          A, A, B, n             A = (A << n) + B     (n = 1, 2, 4, 8)
//! ```
//!
//! with `hi`/`lo` the masks `aaaaaaaa/55555555`, `cccccccc/33333333`,
//! `f0f0f0f0/0f0f0f0f` and `ff00ff00/00ff00ff`. The whole run computes
//! `reverse_bits(X)` for every `X`, so the last `LEA` is translated as one
//! `OpBitReverse` of the value `X` had at the first `SHF`. Every other
//! instruction of the run is still translated, so each temporary keeps
//! the value it has on the console, and a driver that finds them unused
//! drops them.
//!
//! A run is taken only when it is exactly this shape: unguarded, in
//! straight line code (no instruction of it is a branch target), with the
//! two temporaries written by nothing else in between. Anything else is
//! translated instruction by instruction as before.

use super::{Code, Ctx, Res};
use crate::spirv::op;
use crate::{Inst, Operand, RegMods, Swz};
use std::collections::{HashMap, HashSet};

/// The four swaps: the mask of the bits that move down, of the bits that
/// move up, and the distance.
const STAGES: [(u32, u32, u32); 4] = [
    (0xaaaa_aaaa, 0x5555_5555, 1),
    (0xcccc_cccc, 0x3333_3333, 2),
    (0xf0f0_f0f0, 0x0f0f_0f0f, 4),
    (0xff00_ff00, 0x00ff_00ff, 8),
];

/// How far past the first `SHF` the last `LEA` may lie.
const WINDOW: usize = 96;

/// The runs of a program and what the translation has saved of them.
#[derive(Default)]
pub(crate) struct State {
    /// Instruction index of the first `SHF` of a run.
    heads: HashSet<usize>,
    /// Instruction index of the last `LEA` of a run to the first `SHF`'s.
    tails: HashMap<usize, usize>,
    /// The value of `X` at a head, as the translation loaded it.
    saved: HashMap<usize, u32>,
}

fn imm(o: &Operand) -> Option<u32> {
    match o {
        Operand::Hex(v) => u32::try_from(*v).ok(),
        Operand::Int(v) => Some(*v as u32),
        _ => None,
    }
}

fn plain(m: &RegMods) -> bool {
    !m.neg && !m.abs && !m.not && m.swz == Swz::None
}

/// The register of a plain, unmodified register operand (`RZ` is 255).
fn reg(o: &Operand) -> Option<u8> {
    match o {
        Operand::Reg(n, m) if plain(m) => Some(*n),
        _ => None,
    }
}

fn mods_are(i: &Inst, want: &[&str]) -> bool {
    i.mods.len() == want.len() && want.iter().all(|w| i.has(w))
}

/// `SHF.L.U32.HI Rd, Rx, 0x10, Rx`: returns (d, x).
fn rotate16(i: &Inst) -> Option<(u8, u8)> {
    if i.guard.is_some() || i.mnemonic != "SHF" || !mods_are(i, &["L", "U32", "HI"]) {
        return None;
    }
    let [d, x, s, y] = i.ops.as_slice() else {
        return None;
    };
    let (d, x, y) = (reg(d)?, reg(x)?, reg(y)?);
    (imm(s)? == 16 && x == y && x != 255 && d != 255).then_some((d, x))
}

/// `LOP3.LUT Rd, Ra, mask, RZ, 0xc0, PT` (`Ra & mask`): returns (d, a, mask).
fn and_mask(i: &Inst) -> Option<(u8, u8, u32)> {
    if i.guard.is_some() || i.mnemonic != "LOP3" || !mods_are(i, &["LUT"]) {
        return None;
    }
    let [d, a, m, z, lut, Operand::Pred(7, _)] = i.ops.as_slice() else {
        return None;
    };
    (reg(z)? == 255 && imm(lut)? == 0xc0).then_some((reg(d)?, reg(a)?, imm(m)?))
}

/// `SHF.R.U32.HI Rd, RZ, n, Rc` (`Rc >> n`): returns (d, c, n).
fn shift_right(i: &Inst) -> Option<(u8, u8, u32)> {
    if i.guard.is_some() || i.mnemonic != "SHF" || !mods_are(i, &["R", "U32", "HI"]) {
        return None;
    }
    let [d, z, n, c] = i.ops.as_slice() else {
        return None;
    };
    (reg(z)? == 255).then_some((reg(d)?, reg(c)?, imm(n)?))
}

/// `LEA Rd, Ra, Rb, n` (`(Ra << n) + Rb`): returns (d, a, b, n).
fn lea(i: &Inst) -> Option<(u8, u8, u8, u32)> {
    if i.guard.is_some() || i.mnemonic != "LEA" || !i.mods.is_empty() {
        return None;
    }
    let [d, a, b, n] = i.ops.as_slice() else {
        return None;
    };
    Some((reg(d)?, reg(a)?, reg(b)?, imm(n)?))
}

/// Instructions that end a straight run or change what the next one sees
/// beside registers.
fn control(i: &Inst) -> bool {
    matches!(
        i.mnemonic,
        "BRA"
            | "BRX"
            | "BRXU"
            | "JMP"
            | "JMX"
            | "CALL"
            | "RET"
            | "EXIT"
            | "KILL"
            | "BSYNC"
            | "BREAK"
            | "BPT"
            | "WARPSYNC"
            | "BAR"
            | "RTT"
            | "SYNC"
            | "BMOV"
    ) || (i.mnemonic != "BSSY" && i.ops.iter().any(|o| matches!(o, Operand::Target(_))))
}

/// Whether `i` may write register `t`: the first operand of the
/// instructions whose result is one register, any register operand of the
/// first three (a destination pair or quad, or a predicate before it) of
/// the others.
fn may_write(i: &Inst, t: u8) -> bool {
    let one = matches!(
        i.mnemonic,
        "FMUL"
            | "FFMA"
            | "FADD"
            | "I2FP"
            | "MUFU"
            | "MOV"
            | "LOP3"
            | "SHF"
            | "LEA"
            | "IADD3"
            | "IMAD"
            | "FSEL"
            | "FMNMX"
            | "SEL"
            | "FSETP"
            | "ISETP"
            | "NOP"
            | "BSSY"
    ) && !i.has("WIDE")
        && !i.has("64");
    if one {
        return matches!(i.ops.first(), Some(Operand::Reg(n, _)) if *n == t);
    }
    i.ops.iter().take(3).any(|o| match o {
        Operand::Reg(n, _) => *n != 255 && *n <= t && t <= n.saturating_add(3),
        _ => false,
    })
}

/// The run that starts at `h`, as the index of its last `LEA`.
fn run_from(insts: &[Inst], leaders: &HashSet<usize>, h: usize) -> Option<usize> {
    let (a, _) = rotate16(&insts[h])?;
    let mut b: Option<u8> = None;
    // Steps of the run in order: stage, then 0 mask-high, 1 mask-low, 2 shift, 3 add.
    let (mut stage, mut step) = (0usize, 0usize);
    for j in h + 1..insts.len().min(h + 1 + WINDOW) {
        if leaders.contains(&j) {
            return None;
        }
        let i = &insts[j];
        let (hi, lo, n) = STAGES[stage];
        let hit = match step {
            0 => and_mask(i)
                .filter(|&(d, s, m)| s == a && m == hi && d != a && d != 255)
                .map(|(d, _, _)| b = Some(d)),
            1 => and_mask(i)
                .filter(|&(d, s, m)| s == a && m == lo && d == a)
                .map(|_| ()),
            2 => shift_right(i)
                .filter(|&(d, c, k)| Some(d) == b && Some(c) == b && k == n)
                .map(|_| ()),
            _ => lea(i)
                .filter(|&(d, s, t, k)| {
                    s == a && Some(t) == b && k == n && d != 255 && (stage == 3 || d == a)
                })
                .map(|_| ()),
        };
        if hit.is_some() {
            if step == 3 {
                if stage == 3 {
                    return Some(j);
                }
                stage += 1;
                step = 0;
            } else {
                step += 1;
            }
            continue;
        }
        // Not the next step: another instruction the run may pass over.
        if control(i) || may_write(i, a) || b.is_some_and(|b| may_write(i, b)) {
            return None;
        }
    }
    None
}

/// Finds the runs of `code`.
pub(crate) fn plan(code: &Code) -> State {
    let mut s = State::default();
    let insts = &code.insts;
    let mut leaders = HashSet::new();
    for i in insts {
        for o in &i.ops {
            if let Operand::Target(t) = o {
                if *t >= 0 {
                    leaders.insert((*t / 16) as usize);
                }
            }
        }
    }
    for cases in code.brx.values() {
        leaders.extend(cases.iter().copied());
    }
    for h in 0..insts.len() {
        if let Some(t) = run_from(insts, &leaders, h) {
            s.heads.insert(h);
            s.tails.insert(t, h);
        }
    }
    s
}

impl Ctx {
    /// Translates `i` as part of a bit reversal run when it is the first or
    /// last instruction of one: the first only notes `X`, the last stores
    /// its reversal. `None` for every other instruction.
    pub(crate) fn bit_reverse(&mut self, i: &Inst) -> Option<Res<()>> {
        if self.bitrev.heads.is_empty() || self.simt_pass().is_some() {
            return None;
        }
        let at = (self.pc / 16) as usize;
        if self.bitrev.heads.contains(&at) {
            match self.usrc(&i.ops[1]) {
                Ok(x) => {
                    self.bitrev.saved.insert(at, x);
                }
                Err(_) => {
                    self.bitrev.saved.remove(&at);
                }
            }
            return None;
        }
        let head = *self.bitrev.tails.get(&at)?;
        let x = self.bitrev.saved.remove(&head)?;
        let u = self.u32t();
        let r = self.m.emit(op::BIT_REVERSE, u, &[x]);
        Some(self.store_dst(&i.ops[0], r))
    }
}
