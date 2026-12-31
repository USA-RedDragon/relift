//! Observe actual register operands at emission, not initialized ABI slots.

use super::{LowerError, Options, Res, Stage, Tx, Variant, translate_observed};
use crate::{Decode, Inst, Isa};
use std::collections::BTreeSet;

/// Scalar operand codes include VCC 106:107, M0 124 and EXEC 126:127.
#[derive(Clone, Copy, Debug, Eq, Ord, PartialEq, PartialOrd)]
pub enum Register {
    Scalar(u32),
    Vector(u32),
    Scc,
}

/// Static may-accesses, not lane coverage or unconditional definitions.
#[derive(Clone, Debug, Default, Eq, PartialEq)]
pub struct RegisterAccess {
    pub read: BTreeSet<Register>,
    pub write: BTreeSet<Register>,
    /// Accessor order and multiplicity, true for a write. A single guest
    /// operand can cause more than one access during lowering.
    pub events: Vec<(Register, bool)>,
}

impl RegisterAccess {
    pub(crate) fn record(&mut self, reg: Register, write: bool) {
        self.events.push((reg, write));
        if write {
            self.write.insert(reg);
        } else {
            self.read.insert(reg);
        }
    }
}

impl Tx {
    /// The conditional observer discards the module. Never substitute its
    /// private variable for the executable wave's sticky failure channel.
    pub(super) fn observe_half_stop(&mut self, i: &Inst) {
        use crate::lower::valu::wave_half::{MixStop, nan_select};
        if let Some(select) = nan_select(i) {
            self.mix_stop = Some(MixStop {
                fault: self.var(0),
                select,
            });
        }
    }

    /// Only the discarded WaveMath observer can collect operands before
    /// the graph has discharged the upper-half obligations.
    pub(in crate::lower) fn observing_wave(&self) -> bool {
        self.access.is_some() && self.wave_math.is_some()
    }

    pub(super) fn observe(&mut self, reg: Register, write: bool) {
        if let Some(row) = &mut self.access {
            row.record(reg, write);
        }
    }
}

/// Observe the ordinary PS5 wave compute emitter. Each row corresponds
/// to one instruction, not a word. None means unknown (including dead
/// code and indexed register storage); an error invalidates every row.
/// Neither ABI initialization nor storage outside the guest register
/// file is an instruction access. No module is returned or executed.
pub fn wave_access(program: &[Inst], options: &Options) -> Res<Vec<Option<RegisterAccess>>> {
    observe(program, options, Variant::Default)
}

/// Inspect a conditional math variant. No table is bound and no resulting
/// code escapes. The contract reports the table as an outstanding input.
pub(in crate::lower) fn conditional(
    program: &[Inst],
    options: &Options,
) -> Res<Vec<Option<RegisterAccess>>> {
    observe(program, options, Variant::WaveMath(true))
}

fn observe(
    program: &[Inst],
    options: &Options,
    variant: Variant,
) -> Res<Vec<Option<RegisterAccess>>> {
    if options.stage != Stage::Compute || options.known_answer || options.workgroup.is_none() {
        return Err(LowerError::Unsupported("expected wave compute".into()));
    }
    if program.is_empty()
        || program
            .iter()
            .any(|i| Isa::Ps5.decode(&i.raw).ok().as_ref() != Some(i))
    {
        return Err(LowerError::Unsupported(
            "expected decoded PS5 program".into(),
        ));
    }
    crate::lower::validate_target(Isa::Ps5, program, options.stage)?;
    let mut rows = vec![None; program.len()];
    translate_observed(program, options, variant, None, Some(&mut rows))?;
    Ok(rows)
}
