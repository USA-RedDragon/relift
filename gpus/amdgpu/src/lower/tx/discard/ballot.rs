use super::{Inst, Tx, compare_destination};
use crate::lower::salu::F32_INLINE;
use crate::lower::tx::VCC_LO;

#[derive(Clone, Copy)]
pub enum BallotInput {
    Register(u32),
    Bits(u32),
}

#[derive(Clone, Copy)]
pub struct BallotCompare {
    pub site: usize,
    pub op: u32,
    pub inputs: [BallotInput; 2],
}

fn input(code: u32) -> Option<BallotInput> {
    Some(match code {
        0..=VCC_LO => BallotInput::Register(code),
        128..=192 => BallotInput::Bits(code - 128),
        193..=208 => BallotInput::Bits(192u32.wrapping_sub(code)),
        240..=248 => BallotInput::Bits(F32_INLINE[(code - 240) as usize]),
        _ => return None,
    })
}

fn comparison(i: &Inst, site: usize) -> Option<BallotCompare> {
    if i.isa != crate::Isa::Ps5
        || i.encoding().name != "VOPC_VOP_SDWA_SDST_ENC"
        || i.raw[1] >> 16 != 0x8686
        || !i.name().ends_with("_F32")
        || !i.name().starts_with("V_CMP_")
    {
        return None;
    }
    let op = i.field("OP")?;
    (1..=14).contains(&op).then_some(BallotCompare {
        site,
        op,
        inputs: [input(i.field("VSRC0")?)?, input(i.field("VSRC1")?)?],
    })
}

fn writer(p: &[Inst], start: usize, end: usize, reg: u32) -> Option<usize> {
    if reg > VCC_LO || !reg.is_multiple_of(2) {
        return None;
    }
    for k in (start..end).rev() {
        let i = &p[k];
        let (d, words) = if let Some(d) = compare_destination(i) {
            (d, 2)
        } else if i.encoding().name == "ENC_SMEM" {
            Tx::pixel_snapshot_span(i).ok()?
        } else if i.encoding().name.contains("SOP") {
            let Some(d) = i.field("SDST") else { continue };
            (d, if i.name().ends_with("64") { 2 } else { 1 })
        } else if i
            .op()
            .operands
            .iter()
            .filter(|o| o.output)
            .all(|o| matches!(o.kind, crate::table::Kind::Vgpr))
            && !i.name().contains("_CO_")
        {
            continue;
        } else {
            return None;
        };
        if d + words > super::EXEC_LO {
            return None;
        }
        if d < reg + 2 && reg < d + words {
            return (d == reg && words == 2).then_some(k);
        }
    }
    None
}

pub(super) fn prove(p: &[Inst], start: usize, end: usize) -> Option<Vec<BallotCompare>> {
    let mut k = writer(p, start, end, VCC_LO)?;
    if p[k].name() == "S_MOV_B64" {
        k = writer(p, start, k, p[k].field("SSRC0")?)?;
    }
    let i = &p[k];
    if i.name() != "S_AND_B64" {
        return Some(vec![comparison(i, k)?]);
    }
    let term = |field| {
        let site = writer(p, start, k, i.field(field)?)?;
        comparison(&p[site], site)
    };
    Some(vec![term("SSRC0")?, term("SSRC1")?])
}
