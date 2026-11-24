//! Instructions the Sail model's templates do not cover and that no flag or
//! undefined value is involved in: RET with an immediate, PUSHA and POPA,
//! XLAT, and LES and LDS. Each is a template of the same shape as the
//! generated ones, so [`super::lift_bytes`] finishes it the same way.

use relift_ir::{BinOp, Builder, Width};

use super::LiftError;
use super::rt::{St, Target};
use crate::decode::word;
use crate::regs;

type Hand = fn(u32, &mut Builder, &mut St<'_>) -> Result<(), LiftError>;

/// The hand template of the one-byte opcode `op`, when there is one.
pub fn template(op: u8) -> Option<Hand> {
    Some(match op {
        0xC2 => ret_imm,
        0x60 => pusha,
        0x61 => popa,
        0xD7 => xlat,
        0xC4 | 0xC5 => far_pointer,
        _ => return None,
    })
}

fn plain(w: u32) -> Result<(), LiftError> {
    if w & (word::OPSIZE | word::ADSIZE | word::SEG | word::LOCK) != 0 {
        return Err(LiftError::Inexpressible(
            "a prefix on RET imm16, PUSHA, POPA, XLAT, LES or LDS",
        ));
    }
    Ok(())
}

fn add(b: &mut Builder, v: relift_ir::Value, n: u32) -> relift_ir::Value {
    let k = b.konst(Width::W32, u128::from(n));
    b.bin(BinOp::Add, v, k)
}

fn ret_imm(w: u32, b: &mut Builder, st: &mut St<'_>) -> Result<(), LiftError> {
    plain(w)?;
    let imm = st.byte(1) | st.byte(2) << 8;
    let esp = st.gpr(b, 4, 32, false);
    let target = st.load(b, esp, 32, None);
    let new = add(b, esp, 4 + imm as u32);
    st.set_gpr(b, 4, new, false, None);
    st.branch(b, Target::Dynamic(target), None);
    Ok(())
}

fn pusha(w: u32, b: &mut Builder, st: &mut St<'_>) -> Result<(), LiftError> {
    plain(w)?;
    let esp = st.gpr(b, 4, 32, false);
    for (i, reg) in [0u32, 1, 2, 3, 4, 5, 6, 7].into_iter().enumerate() {
        let v = st.gpr(b, reg, 32, false);
        let at = add(b, esp, (0u32).wrapping_sub(4 * (i as u32 + 1)));
        st.store(b, at, v, None);
    }
    let new = add(b, esp, (0u32).wrapping_sub(32));
    st.set_gpr(b, 4, new, false, None);
    Ok(())
}

fn popa(w: u32, b: &mut Builder, st: &mut St<'_>) -> Result<(), LiftError> {
    plain(w)?;
    let esp = st.gpr(b, 4, 32, false);
    for (i, reg) in [7u32, 6, 5, 4, 3, 2, 1, 0].into_iter().enumerate() {
        if reg == 4 {
            continue;
        }
        let at = add(b, esp, 4 * i as u32);
        let v = st.load(b, at, 32, None);
        st.set_gpr(b, reg, v, false, None);
    }
    let new = add(b, esp, 32);
    st.set_gpr(b, 4, new, false, None);
    Ok(())
}

fn xlat(w: u32, b: &mut Builder, st: &mut St<'_>) -> Result<(), LiftError> {
    plain(w)?;
    let ebx = st.gpr(b, 3, 32, false);
    let al = st.gpr(b, 0, 8, false);
    let off = b.zext(al, Width::W32);
    let at = b.bin(BinOp::Add, ebx, off);
    let v = st.load(b, at, 8, None);
    st.set_gpr(b, 0, v, false, None);
    Ok(())
}

/// LES (C4) and LDS (C5): a 32-bit offset into the register and a 16-bit
/// selector into ES or DS, loaded through the guest layer. The register form
/// is a VEX prefix in 64-bit mode and #UD here.
fn far_pointer(w: u32, b: &mut Builder, st: &mut St<'_>) -> Result<(), LiftError> {
    plain(w)?;
    let modrm = (w >> 8) & 0xff;
    if modrm >> 6 == 3 {
        st.fault(b, 6, None);
        return Ok(());
    }
    let seg: u32 = if w & 0xff == 0xC4 { 0 } else { 3 };
    let reg = (modrm >> 3) & 7;
    let ea = st.ea(b);
    let base = st.seg_base(b, st.ea_seg() as u32);
    let lin = b.bin(BinOp::Add, ea, base);
    let off = st.load(b, lin, 32, None);
    let four = b.konst(Width::W64, 4);
    let lin4 = b.bin(BinOp::Add, lin, four);
    let sel = st.load(b, lin4, 16, None);
    st.set_gpr(b, reg, off, false, None);
    st.load_seg(b, seg, sel, None);
    Ok(())
}
