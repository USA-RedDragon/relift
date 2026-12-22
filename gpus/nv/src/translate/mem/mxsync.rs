//! Maxwell state moves. Encoding evidence establishes the operands but not
//! packing or visibility. Keep opaque words per lane, not workgroup stores
//! that would race on unequal inputs. Never rendezvous at a state transfer.

use crate::spirv::op;
use crate::translate::{Ctx, Res, bad};
use crate::{Inst, Operand};

#[derive(Clone, Copy, PartialEq, Eq, PartialOrd, Ord)]
pub(crate) enum Word {
    Named(u8),
    Result,
    Warp,
    Saved,
    Restored,
}

/// Allocate zeroed locals, including a distinct word per software lane.
pub(super) fn slot(c: &mut Ctx, key: Word) -> u32 {
    let v = *c.sync_words.entry(key).or_insert_with(|| {
        let id = c.m.id();
        match &mut c.simt {
            Some(st) => st.words.push(id),
            None => c.locals.push(id),
        }
        id
    });
    if c.simt.is_some() {
        let u = c.u32t();
        c.lane_ptr(v, u)
    } else {
        v
    }
}

fn read(c: &mut Ctx, key: Word) -> u32 {
    let ptr = slot(c, key);
    let u = c.u32t();
    c.m.emit(op::LOAD, u, &[ptr])
}

fn write(c: &mut Ctx, key: Word, value: u32) {
    let ptr = slot(c, key);
    c.m.emit_void(op::STORE, &[ptr, value]);
}

fn notice(c: &mut Ctx, why: &str) {
    if !c.iface.host.inexact.iter().any(|x| x == why) {
        c.iface.host.inexact.push(why.into());
    }
}

/// A zero saved mask means no save ran on this lane. An executing lane
/// belongs to its own saved mask, so a genuine save is never zero.
fn mask(c: &mut Ctx, word: Word) -> u32 {
    let raw = read(c, word);
    let zero = c.m.c_u32(0);
    let b = c.boolt();
    let empty = c.m.emit(op::I_EQUAL, b, &[raw, zero]);
    let active = c.active();
    let u = c.u32t();
    let selected = c.m.emit(op::BITWISE_AND, u, &[active, raw]);
    c.select(u, empty, active, selected)
}

pub(super) fn transfer(c: &mut Ctx, i: &Inst) -> Res<()> {
    if matches!(i.mnemonic, "MXSAM" | "MXRAM") {
        notice(
            c,
            "Maxwell active mask: one save slot; restore limits votes, cannot reactivate host lanes",
        );
        let (src, dst) = if i.mnemonic == "MXSAM" {
            (Word::Restored, Word::Saved)
        } else {
            (Word::Saved, Word::Restored)
        };
        let m = mask(c, src);
        write(c, dst, m);
        return Ok(());
    }
    notice(
        c,
        "Maxwell named barrier words are lane-local; RESULT and WARP expose the latest write, not packed arrival state",
    );
    match (i.mnemonic, i.ops.as_slice()) {
        ("MXR2B", [Operand::Hex(id), src]) if *id < 16 => {
            let key = if i.has("RESULT") {
                Word::Result
            } else if i.has("WARP") {
                Word::Warp
            } else {
                Word::Named(*id as u8)
            };
            let v = c.usrc(src)?;
            write(c, key, v);
            Ok(())
        }
        ("MXB2R", [dst, Operand::Hex(id)]) if *id < 256 => {
            let v = read(c, Word::Named(*id as u8));
            c.store_dst(dst, v)
        }
        ("MXB2R", [dst]) if i.has("WARP") => {
            let v = read(c, Word::Warp);
            c.store_dst(dst, v)
        }
        _ => bad("Maxwell barrier transfer operands"),
    }
}

/// Use the same restored participants for the ballot and predicate.
pub(super) fn vote(c: &mut Ctx, i: &Inst, p: u32, dst: Option<&Operand>, pd: &Operand) -> Res<()> {
    let active = mask(c, Word::Restored);
    let votes = c.ballot(p);
    let u = c.u32t();
    let m = c.m.emit(op::BITWISE_AND, u, &[votes, active]);
    if let Some(d) = dst {
        c.store_dst(d, m)?;
    }
    let b = c.boolt();
    let z = c.m.c_u32(0);
    let value = if i.has("ANY") {
        c.m.emit(op::I_NOT_EQUAL, b, &[m, z])
    } else if i.has("ALL") {
        c.m.emit(op::I_EQUAL, b, &[m, active])
    } else if i.has("EQ") {
        let all = c.m.emit(op::I_EQUAL, b, &[m, active]);
        let none = c.m.emit(op::I_EQUAL, b, &[m, z]);
        c.m.emit(op::LOGICAL_OR, b, &[all, none])
    } else {
        return bad("VOTE mode");
    };
    c.store_pdst(pd, value)
}
