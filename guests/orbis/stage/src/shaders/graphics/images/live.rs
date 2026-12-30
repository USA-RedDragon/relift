use relift_gpu_amdgpu::cfg::Layout;
use relift_gpu_amdgpu::{Decode, Inst, Isa};

/// Only the unique saved entry mask may bypass the survivor tail. Its reductions
/// are checked again on the normalized graph; no pending read is moved or added.
pub(super) fn project(p: &[Inst], wide: bool) -> Result<Option<Vec<Inst>>, &'static str> {
    let (mov, save, andn) = if wide {
        ("S_MOV_B64", "S_AND_SAVEEXEC_B64", "S_ANDN2_B64")
    } else {
        ("S_MOV_B32", "S_AND_SAVEEXEC_B32", "S_ANDN2_B32")
    };
    let Some(saved) = p
        .iter()
        .find(|i| (i.name() == mov || i.name() == save) && i.field("SSRC0") == Some(126))
        .and_then(|i| i.field("SDST"))
        .filter(|&r| r <= 106 && (!wide || r.is_multiple_of(2)))
    else {
        return Ok(None);
    };
    let restore = |i: &Inst| {
        i.name() == mov && i.field("SDST") == Some(126) && i.field("SSRC0") == Some(saved)
    };
    let reduces = |i: &Inst| {
        i.name() == andn && i.field("SDST") == Some(saved) && i.field("SSRC0") == Some(saved)
    };
    let [body @ .., null, end] = p else {
        return Ok(None);
    };
    if null.name() != "EXP" || null.field("EN") != Some(0) || null.field("DONE") != Some(1)
        || null.field("VM") != Some(1) || end.name() != "S_ENDPGM"
    {
        return Ok(None);
    }
    let clear = body.last().is_some_and(|i| {
        i.name() == mov && i.field("SDST") == Some(126) && i.field("SSRC0") == Some(128)
    });
    if null.field("TGT") != Some(9) && !(clear && null.field("TGT") == Some(0)) {
        return Ok(None);
    }
    let exit = body.len() - usize::from(clear);
    let layout = Layout::new(p).ok_or("coverage exit layout")?;
    let mut out = p[..exit].to_vec();
    let mut retired = false;
    for (k, i) in out.iter_mut().enumerate() {
        if !i.name().contains("BRANCH") {
            if retired && (i.encoding().name == "ENC_SMEM" || i.name().starts_with("IMAGE_")) {
                return Err("read after conditional coverage exit");
            }
            continue;
        }
        if layout.target(k) != Some(exit) {
            return Err("coverage mixed exit targets");
        }
        let valid = match (&p[..k], i.name()) {
            ([.., last], "S_CBRANCH_SCC0") => reduces(last),
            ([.., reduce, last], "S_CBRANCH_EXECZ") => reduces(reduce) && restore(last),
            _ => false,
        };
        if !valid {
            return Err("coverage exit needs a saved live reduction");
        }
        *i = Isa::Ps5.decode(&[0xbf800000]).map_err(|_| "coverage exit NOP")?;
        retired = true;
    }
    Ok(retired.then_some(out))
}
