use super::{Condition, Decode, Inst, Isa, Layout, NOP, classify, local};

pub(super) fn witness(prev: &Inst, branch: &str) -> bool {
    match branch {
        "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" => true,
        "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => {
            prev.name() == "S_AND_SAVEEXEC_B64"
                && prev.field("SSRC0") == Some(106)
                && matches!(prev.field("SDST"), Some(0..=104))
        }
        "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
            prev.name() == "S_AND_SAVEEXEC_B64"
                || matches!(
                    prev.name(),
                    "S_XOR_B64" | "S_AND_B64" | "S_ANDN2_B64" | "S_OR_B64"
                ) && prev.field("SDST") == Some(126)
        }
        _ => false,
    }
}

fn effect(i: &Inst) -> &'static str {
    match i.name() {
        "EXP" | "S_ENDPGM" => "vote terminal or export",
        n if n.starts_with("IMAGE_SAMPLE") && !n.contains("_LZ") && !n.ends_with("_L") => {
            "vote derivative cohort or image read"
        }
        n if n.starts_with("IMAGE_") || i.encoding().name == "ENC_SMEM" => "vote-dependent read",
        n if n.contains("BRANCH") => "vote nested control",
        n if n.starts_with("S_") => "vote scalar or wait effect",
        _ => "vote nonlocal effect",
    }
}

pub(super) fn strip(p: &[Inst]) -> Result<Vec<Inst>, &'static str> {
    let layout = Layout::new(p).ok_or("vote layout")?;
    let mut entry = vec![false; p.len()];
    for (k, i) in p.iter().enumerate() {
        if i.name().contains("BRANCH") {
            let end = layout
                .target(k)
                .filter(|&e| e > k && e < p.len())
                .ok_or("vote edge")?;
            entry[end] = true;
        }
    }
    let nop = Isa::Ps5.decode(&[NOP]).map_err(|_| "vote encoding")?;
    let mut out = Vec::with_capacity(p.len());
    let mut omit_until = 0;
    for (k, i) in p.iter().enumerate() {
        if k < omit_until {
            out.extend(std::iter::repeat_n(nop, i.words()));
            continue;
        }
        let n = i.name();
        if !n.starts_with("S_CBRANCH_") || matches!(classify(&p[..k], n), Condition::Ballot(_)) {
            out.push(*i);
            continue;
        }
        if k == 0 || !witness(&p[k - 1], n) {
            if matches!(n, "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1") {
                out.push(*i);
                continue;
            }
            return Err("vote can affect active pixel");
        }
        let end = layout.target(k).ok_or("vote target")?;
        if entry[k..end].contains(&true) {
            return Err("vote bypass entry");
        }
        if let Some(i) = p[k + 1..end]
            .iter()
            .find(|i| !local(i) && !relift_gpu_amdgpu::lower::pixel_empty_exec_alu(i))
        {
            return Err(effect(i));
        }
        if n.ends_with("NZ") || n.ends_with("SCC1") {
            omit_until = end;
        }
        out.push(nop);
    }
    Ok(out)
}
