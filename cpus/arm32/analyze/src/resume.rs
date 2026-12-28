use crate::Loc;

/// The resume address saved by an ARM banked register context transfer.
#[must_use]
pub fn banked_saved_pc(at: Loc, word: &dyn Fn(u32) -> Option<u32>) -> Option<Loc> {
    if at.thumb {
        return None;
    }
    let add = word(at.addr)?;
    if add & 0xFFFF_0000 != 0xE28F_0000 {
        return None;
    }
    let pc_reg = (add >> 12) & 15;
    if pc_reg >= 13 {
        return None;
    }
    let mut mode_write = false;
    let mut banked_base = None;
    for step in 1..=8 {
        let w = word(at.addr.checked_add(step * 4)?)?;
        if w >> 28 != 0xE {
            return None;
        }
        if is_cpsr_control_write(w) {
            mode_write = true;
        } else if w & 0x0E70_0000 == 0x0840_0000
            && w & 0xE000 == 0x6000
            && (w & 0x1FFF).count_ones() >= 4
        {
            banked_base = Some((w >> 16) & 15);
        } else if w & 0x0FF0_8000 == 0x0880_0000 {
            let rn = (w >> 16) & 15;
            let regs = w & 0x7FFF;
            let imm = (add & 0xFF).rotate_right(((add >> 8) & 0xF) * 2);
            let target = at.addr.checked_add(8)?.checked_add(imm)?;
            return (mode_write
                && banked_base == Some(rn)
                && rn != pc_reg
                && regs & (1 << pc_reg) != 0
                && regs & (1 << 13) != 0
                && regs.count_ones() >= 3
                && target & 3 == 0)
                .then_some(Loc { addr: target, ..at });
        } else if !matches!(w & 0x0DF0_0000, 0x0180_0000 | 0x01A0_0000 | 0x01C0_0000)
            || (w >> 12) & 15 == pc_reg
            || (w >> 12) & 15 == 15
            || banked_base == Some((w >> 12) & 15)
        {
            return None;
        }
    }
    None
}

/// Whether an ARM instruction writes the CPSR control field.
#[must_use]
pub fn is_cpsr_control_write(w: u32) -> bool {
    let imm = w & 0x0FB0_F000 == 0x0320_F000;
    let reg = w & 0x0FB0_FFF0 == 0x0120_F000;
    (imm || reg) && w & (1 << 22) == 0 && w & (1 << 16) != 0 && w >> 28 != 0xF
}
