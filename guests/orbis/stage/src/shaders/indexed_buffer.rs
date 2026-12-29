use super::Inst;
use relift_gpu_amdgpu::table::Kind;

#[derive(Default)]
pub(super) struct Binding {
    pub pair: u32,
    pub extent: u32,
    pub write: bool,
}

pub(super) fn prove(program: &[Inst], users: u32) -> Result<Vec<Binding>, &'static str> {
    if !program
        .iter()
        .any(|i| i.field("SRSRC").is_some() && i.field("IDXEN") == Some(1))
    {
        return Ok(Vec::new());
    }
    let mut slots: [Binding; 4] = Default::default();
    let mut writes = 0u32;
    for i in program {
        let name = i.name();
        if i.encoding().name == "ENC_MUBUF" {
            let (width, store) = match name {
                "BUFFER_LOAD_DWORD" => (4, false),
                "BUFFER_LOAD_DWORDX4" => (16, false),
                "BUFFER_STORE_DWORD" => (4, true),
                "BUFFER_STORE_DWORDX4" => (16, true),
                _ => return Err("indexed_vsharp_instruction"),
            };
            let q = i.field("SRSRC").ok_or("indexed_vsharp_tuple")?;
            if q >= 4 || 4 * q + 4 > users || users > 16 {
                return Err("indexed_vsharp_tuple");
            }
            if i.field("IDXEN") != Some(1)
                || i.field("SOFFSET") != Some(128)
                || ["OFFEN", "LDS", "TFE"]
                    .into_iter()
                    .any(|f| i.field(f) != Some(0))
            {
                return Err("indexed_vsharp_address_mode");
            }
            let off = i.field("OFFSET").ok_or("indexed_vsharp_address_mode")?;
            if off % 4 != 0 {
                return Err("indexed_vsharp_address_mode");
            }
            let slot = &mut slots[q as usize];
            slot.pair = 4 * q;
            slot.extent = slot.extent.max(off + width);
            slot.write |= store;
            continue;
        }
        if !matches!(
            i.encoding().name,
            "ENC_SOP1"
                | "ENC_SOP2"
                | "ENC_SOPC"
                | "ENC_SOPK"
                | "ENC_SOPP"
                | "ENC_VOP1"
                | "ENC_VOP2"
                | "ENC_VOPC"
                | "ENC_VOP3"
                | "ENC_VOP3P"
        ) || name.contains("MOVREL")
            || name.contains("SETREG")
            || name.contains("SENDMSG")
            || name.contains("BARRIER")
        {
            return Err("indexed_vsharp_instruction");
        }
        for op in i.op().operands.iter().filter(|op| op.output) {
            match op.kind {
                Kind::Vgpr
                | Kind::VgprOrLds
                | Kind::Exec
                | Kind::Pc
                | Kind::SdstExec
                | Kind::SdstM0 => continue,
                Kind::Vcc if op.field.is_none() => continue,
                Kind::Sdst | Kind::Sreg | Kind::Vcc | Kind::SregNonull | Kind::SregM0Inl => {}
                _ => return Err("indexed_vsharp_unknown_effect"),
            }
            let at = op
                .field
                .and_then(|f| i.field(f))
                .ok_or("indexed_vsharp_unknown_effect")?;
            for n in at..(at + u32::from(op.bits).div_ceil(32)).min(16) {
                writes |= 1 << n;
            }
        }
    }
    let bindings: Vec<_> = slots.into_iter().filter(|b| b.extent != 0).collect();
    if bindings.len() > 3 {
        return Err("indexed_vsharp_tuple_limit");
    }
    if bindings.iter().any(|b| writes & (15 << b.pair) != 0) {
        return Err("indexed_vsharp_modified_tuple");
    }
    Ok(bindings)
}
