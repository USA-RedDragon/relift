//! The templates generated from the Sail model
//! (`cpus/avm2/sail/avm2.sail`, `cpus/avm2/gen`). For now they decode: each
//! reports its instruction's name, operands and length.

mod generated;
mod rt;

use relift_ir::{Builder, RegFile, Width};

pub(crate) use rt::St;

/// A generated template.
pub(crate) type GenFn = fn(u32, &mut Builder, &mut St) -> Result<(), rt::LiftError>;

/// A template group.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Group {
    /// An instruction, by its opcode byte.
    Base = 0,
    /// One entry of a lookupswitch's case table.
    Case = 1,
}

/// The template of opcode `op`, or the case template.
pub(crate) fn template(g: Group, op: u8) -> Option<GenFn> {
    let key = match g {
        Group::Base => op,
        Group::Case => 0,
    };
    generated::template(g as u8, key)
}

/// Whether the opcode `op` has a generated template.
pub fn has_template(op: u8) -> bool {
    template(Group::Base, op).is_some()
}

/// A builder over no state, for the templates that only decode.
pub(crate) fn builder() -> Builder {
    static NONE: &[relift_ir::RegDecl] = &[];
    Builder::new(RegFile::new("avm2", NONE), Width::W64, 0)
}

/// Runs template `t` on `word`.
pub(crate) fn run(t: GenFn, word: u32, b: &mut Builder, st: &mut St) {
    match t(word, b, st) {
        Ok(()) => {}
        Err(e) => match e {},
    }
}
