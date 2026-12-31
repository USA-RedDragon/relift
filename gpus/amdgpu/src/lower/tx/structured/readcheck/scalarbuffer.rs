use super::{CheckedSite, Res, Tx, fault, load, op, stop};
use crate::Inst;

pub(super) fn decode(i: &Inst) -> Res<(u32, CheckedSite)> {
    let (dst, words) = super::span(i)?;
    if i.raw[0] & 1 != 0 {
        return Err(stop("checked buffer descriptor alignment"));
    }
    load(i, dst, words, 0xf420_0000)
}

/// RDNA 2 §§7.2.1 and 7.5: stride does not scale the address. Tables 33
/// and 37 agree on a byte count for linear stride zero or one. Reject any
/// out-of-range word before issue; scalar loads do not promise zero fill.
pub(super) fn address(
    t: &mut Tx,
    packed: u32,
    root: u32,
    end: u32,
    checks: &mut Vec<(u32, u32)>,
) -> u32 {
    let linear = t.testk64(op::U_LESS_THAN, packed, 2 << 48);
    checks.push((linear, fault::RESOURCE));
    let bytes = t.sreg(root + 2);
    let within = t.test(op::U_GREATER_THAN_EQUAL, bytes, end);
    checks.push((within, fault::OUTSIDE));
    t.opk64(op::BITWISE_AND, packed, (1 << 48) - 1)
}
