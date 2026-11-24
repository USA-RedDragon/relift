//! Layout checks: C11 `_Static_assert`s of the size, alignment and member
//! offsets the generator computed for every named record, compiled for the
//! record's target against the real headers. A layout the generator gets
//! wrong fails to compile instead of corrupting guest memory.

use std::fmt::Write;

use crate::abi::{Abi, Layouts};
use crate::model::Api;

/// The checks of one interface under one ABI, and how many records they
/// cover. Records whose layout the generator cannot compute (they use a type
/// it does not model) are listed in the third value.
pub fn asserts(abi: Abi, api: &Api) -> (String, usize, Vec<String>) {
    let mut l = Layouts::new(abi, api);
    let mut o = String::new();
    let mut n = 0;
    let mut skipped = Vec::new();
    for (i, r) in api.records.iter().enumerate() {
        let t = r.spelling();
        if !r.complete || t.is_empty() {
            continue;
        }
        let rl = match l.record(i) {
            Ok(rl) => rl,
            Err(e) => {
                skipped.push(format!("{t}: {e}"));
                continue;
            }
        };
        n += 1;
        writeln!(
            o,
            "_Static_assert(sizeof({t}) == {} && _Alignof({t}) == {}, \"{t}: {} layout\");",
            rl.layout.size, rl.layout.align, abi.name
        )
        .ok();
        for (f, p) in r.fields.iter().zip(&rl.fields) {
            if f.name.is_empty() || f.bits.is_some() {
                continue;
            }
            writeln!(
                o,
                "_Static_assert(__builtin_offsetof({t}, {}) == {}, \"{t}.{}: {} offset\");",
                f.name,
                p.byte(),
                f.name,
                abi.name
            )
            .ok();
        }
    }
    (o, n, skipped)
}
