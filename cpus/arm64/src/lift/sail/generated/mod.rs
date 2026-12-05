//! The generated templates, one file per instruction class, and the lookup
//! across them.

mod branch;
mod excl;
mod fp;
mod int;
mod ldst;
mod simd_elem;
mod simd_elem_sat;
mod simd_ldst_multi;
mod simd_ldst_multi_post;
mod simd_ldst_single;
mod simd_misc;
mod simd_other;
mod simd_same;
mod simd_same_ext;
mod simd_shift;
mod simd_shift_narrow;
mod simd_shift_scalar;
mod system;

use super::GenFn;
use crate::decode::{Encoding, Feature};

/// The class files, in lookup order.
const CLASSES: [fn(Encoding) -> Option<GenFn>; 18] = [
    int::template,
    ldst::template,
    excl::template,
    branch::template,
    system::template,
    simd_ldst_multi::template,
    simd_ldst_multi_post::template,
    simd_ldst_single::template,
    simd_same::template,
    simd_same_ext::template,
    simd_shift::template,
    simd_shift_narrow::template,
    simd_shift_scalar::template,
    simd_misc::template,
    simd_elem::template,
    simd_elem_sat::template,
    simd_other::template,
    fp::template,
];

/// The generated template of `enc`, if there is one.
pub(super) fn template(enc: Encoding) -> Option<GenFn> {
    CLASSES.iter().find_map(|t| t(enc))
}

/// A form part's template and the feature it needs.
type Part = (GenFn, Option<Feature>);

/// The class files' form parts, in lookup order.
const PARTS: [fn(Encoding, u32) -> Option<Part>; 18] = [
    int::part,
    ldst::part,
    excl::part,
    branch::part,
    system::part,
    simd_ldst_multi::part,
    simd_ldst_multi_post::part,
    simd_ldst_single::part,
    simd_same::part,
    simd_same_ext::part,
    simd_shift::part,
    simd_shift_narrow::part,
    simd_shift_scalar::part,
    simd_misc::part,
    simd_elem::part,
    simd_elem_sat::part,
    simd_other::part,
    fp::part,
];

/// The generated template of the form part `word` of `enc` is in, and the
/// feature the part needs, if there is one.
pub(super) fn part(enc: Encoding, word: u32) -> Option<Part> {
    PARTS.iter().find_map(|t| t(enc, word))
}
