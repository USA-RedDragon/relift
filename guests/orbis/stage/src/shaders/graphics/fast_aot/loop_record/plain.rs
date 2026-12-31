//! Detached position-only cyclic programs. A matching pixel shader is an
//! outstanding requirement, never inferred from an absent link key.

use super::{Conditional, Contract, LoopPin, LoopRecord, Options, Profile};

#[cfg(test)]
mod tests;

/// The reader publishes only Position. Require a same-draw pixel program
/// with no inputs, including matching launch controls and reflected interface.
/// Keep every original geometry obligation, including LinkedOutputs.
#[derive(Clone, PartialEq, Eq)]
pub struct PlainRecord {
    pub body: LoopRecord,
    pub requires_same_draw_no_input_ps: bool,
}

/// Trusted side of the position-only profile. No live draw selection.
pub struct PlainPin(LoopPin);

pub(super) fn check_exports(c: &Contract<'_>) -> Result<(), &'static str> {
    if let [prim, pos] = c.open().exports.as_slice()
        && (prim.target, prim.mask) == (20, 1)
        && (pos.target, pos.mask) == (12, 15)
    {
        return Ok(());
    }
    Err("FAST plain requires PRIM.X and POS0 only")
}

pub(super) fn check_reader(variants: &[Conditional<'_>; 2]) -> Result<u32, String> {
    let reader = Options::fast_commit_reader(1, false, 0).map_err(|e| e.to_string())?;
    for m in variants {
        if m.link_key.is_some() || m.link_extension.is_some() {
            return Err("FAST plain PARAM key".into());
        }
        if reader.is_empty() || m.reader_for_device(4, 0)? != reader.as_slice() {
            return Err("FAST plain reader".into());
        }
        if m.publication_words != 128 * 4 + 128 * 3 + 5 || m.scratch_words != 16 + 12 * 128 * 5 {
            return Err("FAST plain publication".into());
        }
    }
    Ok(1)
}

impl PlainPin {
    /// Compile the exact original and both conditional workers, with no PARAM
    /// or clip exports. No pixel shader, placement or memory grant is supplied.
    pub fn compile(
        header: &[u8],
        code: &[u8],
        users: &[u8],
        math_bank: bool,
        ranges: Option<u32>,
    ) -> Result<Self, String> {
        LoopPin::compile_profile(
            header,
            code,
            users,
            math_bank,
            (Profile::Plain, None),
            ranges,
        )
        .map(Self)
    }

    pub fn record(&self) -> PlainRecord {
        PlainRecord {
            body: self.0.record().clone(),
            requires_same_draw_no_input_ps: true,
        }
    }

    /// Only one candidate may match. Even an all-zero PARAM key is present.
    pub fn verify(&self, rows: &[PlainRecord]) -> Result<(), &'static str> {
        let row = match rows {
            [] => return Err("FAST missing plain record"),
            [one] => one,
            _ => return Err("FAST ambiguous plain records"),
        };
        let g = &row.body.geometry;
        if g.link_key.is_some() || g.link_extension.is_some() {
            return Err("FAST plain PARAM key");
        }
        if !row.requires_same_draw_no_input_ps {
            return Err("FAST plain requires same-draw no-input PS");
        }
        self.0.verify(std::slice::from_ref(&row.body))
    }
}
