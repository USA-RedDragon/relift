//! Build-time proof for the first scalar read in an already translated live-v2 kernel.
use super::Inst;
use relift_gpu_amdgpu::table::Kind;

type Proof<T> = Result<T, &'static str>;

fn ordinary(reg: u32, words: u32) -> bool {
    reg + words <= 106 && reg.is_multiple_of(words)
}

fn prefix(i: &Inst, users: u32, pair: u32) -> Proof<()> {
    match (i.encoding().name, i.name()) {
        (
            "ENC_SOPP",
            "S_INST_PREFETCH" | "S_CLAUSE" | "S_NOP" | "S_WAITCNT" | "S_WAITCNT_DEPCTR",
        ) => Ok(()),
        ("ENC_SOPK", "S_WAITCNT_VSCNT") if i.field("SDST") == Some(125) => Ok(()),
        ("ENC_SOP1" | "SOP1_INST_LITERAL", "S_MOV_B32" | "S_MOV_B64") => {
            let width = if i.name() == "S_MOV_B64" { 2 } else { 1 };
            let d = i.field("SDST").ok_or("unsupported_prefix")?;
            let src = i.field("SSRC0").ok_or("unsupported_prefix")?;
            if d < pair + 2 && pair < d + width {
                return Err("modified_pair");
            }
            if !ordinary(d, width)
                || !(ordinary(src, width) || matches!(src, 128..=208 | 240..=248 | 255))
            {
                return Err("special_register");
            }
            if d < users && d + width > users {
                return Err("split_user_pair");
            }
            Ok(())
        }
        (enc, _) if enc.contains("VOP") => {
            let mut outputs = i.op().operands.iter().filter(|o| o.output);
            if outputs
                .next()
                .is_none_or(|o| o.kind != Kind::Vgpr || o.field != Some("VDST"))
                || outputs.next().is_some()
                || i.name().starts_with("V_CMP")
                || i.name().contains("_CO_")
                || i.field("SDST").is_some()
            {
                return Err("scalar_vector_output");
            }
            Ok(())
        }
        _ => Err("unsupported_prefix"),
    }
}

/// SDST is not the only scalar destination. Lane reads and VOP3 comparisons
/// use VDST, SDWA comparisons can select SDST, and SMEM writes all of SDATA.
/// Count both halves of masks even when a narrow wave would need just one.
fn preserves(i: &Inst, pair: u32) -> Proof<()> {
    for o in i.op().operands.iter().filter(|o| o.output) {
        match o.kind {
            Kind::Vgpr | Kind::Exec => continue,
            Kind::Vcc if o.field.is_none() => continue,
            Kind::Sdst | Kind::Sreg | Kind::Vcc => {}
            _ => return Err("unknown_output"),
        }
        let d = o.field.and_then(|f| i.field(f)).ok_or("unknown_output")?;
        if d < pair + 2 && pair < d + u32::from(o.bits).div_ceil(32) {
            return Err("modified_pair");
        }
    }
    Ok(())
}

/// Only a straight-line, vector-only prefix and one formatted store can
/// publish through a user V#. Unknown control or implicit outputs fail closed.
pub(super) fn typed_store_root(program: &[Inst], users: u32) -> Proof<u32> {
    let [prefix @ .., store, end] = program else {
        return Err("typed_store_missing");
    };
    if end.name() != "S_ENDPGM" || store.name() != "BUFFER_STORE_FORMAT_XYZW" {
        return Err("typed_store_not_single_terminal_access");
    }
    let root = 4 * store.field("SRSRC").ok_or("typed_store_missing_vsharp")?;
    if root + 3 >= users {
        return Err("typed_store_nonuser_vsharp");
    }
    for i in prefix {
        if !i.encoding().name.contains("VOP") {
            return Err("typed_store_nonvector_prefix");
        }
        let mut outputs = i.op().operands.iter().filter(|o| o.output);
        if outputs
            .next()
            .is_none_or(|o| o.kind != Kind::Vgpr || o.field != Some("VDST"))
            || outputs.next().is_some()
            || i.name().contains("_CO_")
            || i.field("SDST").is_some()
        {
            return Err("typed_store_scalar_output");
        }
    }
    Ok(root)
}

/// This proves only the anchor, not dispatch or the addresses of later
/// accesses. Each is still guarded by live-v2. Admission changes no coverage row.
pub(super) fn live_view_root(program: &[Inst], users: u32) -> Proof<(u32, i32, u32)> {
    let n = program
        .iter()
        .position(|i| {
            let enc = i.encoding().name;
            i.name().contains("BRANCH")
                || i.name() == "S_ENDPGM"
                || !(enc.contains("SOP") || enc.contains("VOP"))
        })
        .ok_or("unsupported_first_access")?;
    let first = &program[n];
    if first.name().contains("BRANCH") {
        return Err("control_flow");
    }
    let anchor_bytes = match first.name() {
        "S_LOAD_DWORD" | "S_LOAD_DWORDX2" | "S_LOAD_DWORDX4" => 0,
        "S_LOAD_DWORDX8" => 32,
        "S_LOAD_DWORDX16" => 64,
        _ => return Err("unsupported_first_access"),
    };
    if first.field("SOFFSET") != Some(125) {
        return Err("dynamic_offset");
    }
    let pair = 2 * first.field("SBASE").ok_or("nonuser_pair")?;
    if pair + 1 >= users {
        return Err("nonuser_pair");
    }
    let offset = ((first.field("OFFSET").ok_or("invalid_displacement")? << 11) as i32) >> 11;
    if offset < 0 || offset % 4 != 0 {
        return Err("invalid_displacement");
    }
    if n != 0 || anchor_bytes != 0 {
        for i in &program[..n] {
            prefix(i, users, pair)?;
        }
        for i in &program[n..] {
            if i.field("SRSRC").is_some_and(|q| 4 * q < users)
                || i.field("SADDR").is_some_and(|s| s < users)
                || i.field("SBASE").is_some_and(|s| {
                    2 * s < users && (2 * s != pair || !i.name().starts_with("S_LOAD_DWORD"))
                })
            {
                return Err("multiple_roots");
            }
            preserves(i, pair)?;
        }
    }
    Ok((pair, offset, anchor_bytes))
}
