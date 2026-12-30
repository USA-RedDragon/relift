use super::{Res, stop};
use crate::Inst;

pub(in super::super) fn writes(i: &Inst) -> Res<u128> {
    let refusal = || stop(&format!("checked scalar operands {}", i.name()));
    let data = super::super::scalar::decode(i).ok_or_else(refusal)?;
    if data.writes >> 106 != 0
        || data
            .reads
            .iter()
            .any(|r| !matches!(*r, 0..=105 | 128..=208 | 240..=248 | 255))
    {
        return Err(refusal());
    }
    Ok(data.writes)
}
