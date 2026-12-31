//! RDNA 2 §12.12, VOP3A 864/865 and gfx10_3 OPR_SSRC_LANESEL.
//! Inline selectors 128..191 name physical lanes 0..63, independently
//! of EXEC. Reject modifiers, unused fields and dynamic selectors.

use crate::{Inst, Isa};

#[derive(Clone, Copy)]
enum Transfer {
    Read,
    Write,
}

const FORMS: [(&str, Transfer); 2] = [
    ("V_READLANE_B32", Transfer::Read),
    ("V_WRITELANE_B32", Transfer::Write),
];

pub(super) fn check(i: &Inst) -> Result<(), &'static str> {
    if !FORMS.iter().any(|&(name, _)| name == i.name()) {
        return Ok(());
    }
    match i.field("SRC1") {
        Some(0..=127) => Err("FAST dynamic lane selector"),
        Some(128..=191) if physical(i).is_some() => Ok(()),
        Some(128..=191) => Err("FAST physical lane controls"),
        _ => Err("FAST physical lane range"),
    }
}

pub(in crate::lower) fn physical(i: &Inst) -> Option<u64> {
    let &(_, transfer) = FORMS.iter().find(|(name, _)| *name == i.name())?;
    if i.isa != Isa::Ps5
        || i.encoding().name != "ENC_VOP3"
        || i.raw[0] & 0xff00 != 0
        || i.raw[1] >> 18 != 0
    {
        return None;
    }
    let selector = i.field("SRC1")?;
    if !(128..=191).contains(&selector) {
        return None;
    }
    let source = i.field("SRC0")?;
    let valid = match transfer {
        Transfer::Read => i.field("VDST")? <= 105 && source >= 256,
        Transfer::Write => matches!(source, 0..=107 | 126..=208 | 240..=248),
    };
    valid.then_some(1_u64 << (selector - 128))
}
