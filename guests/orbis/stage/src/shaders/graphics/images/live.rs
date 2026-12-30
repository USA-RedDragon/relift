mod exits;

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
    let layout = Layout::new(p).ok_or("coverage exit layout")?;
    let Some(end) = exits::boundary(p, &layout) else {
        return Ok(None);
    };
    let exit = end + 1;
    let mut join = 0;
    let mut out = p[..exit].to_vec();
    let mut retired = false;
    for (k, i) in p[..exit].iter().enumerate() {
        if !i.name().contains("BRANCH") {
            if retired && exits::access(i) {
                return Err("read after conditional coverage exit");
            }
            continue;
        }
        let target = layout
            .target(k)
            .ok_or("coverage mixed exit targets: unresolved edge")?;
        if target < end {
            if retired {
                return Err("coverage mixed exit targets: control after retirement");
            }
            join = join.max(target);
            continue;
        }
        if !exits::quiet(p, target, mov, i.name() == "S_CBRANCH_EXECZ") {
            return Err("coverage mixed exit targets: visible or unproved exit block");
        }
        if join >= k {
            return Err("coverage mixed exit targets: coverage exit bypass");
        }
        let decode = |w| Isa::Ps5.decode(&[w]).map_err(|_| "coverage exit encoding");
        let commit = if wide { 0xbefe0400 } else { 0xbefe0300 };
        let pack_only = || {
            p[k + 1..exit].iter().all(|i| {
                matches!(i.name(), "S_NOP" | "S_WAITCNT" | "EXP" | "S_ENDPGM")
                    || i.name() == "V_CVT_PKRTZ_F16_F32"
                        && i.encoding().name == "ENC_VOP2"
                        && i.raw[0] & 256 != 0
            })
        };
        let mut defs = out[join..k].iter().rev().filter(|i| !exits::independent(i));
        let last = defs.next();
        let exact = last.is_some_and(restore);
        match (&p[join..k], i.name()) {
            (_, "S_CBRANCH_SCC0")
                if last.is_some_and(reduces) || exact && defs.next().is_some_and(reduces) =>
            {
                out[k] = decode(0xbf800000)?;
            }
            (_, "S_CBRANCH_EXECZ") if exact => out[k] = decode(0xbf800000)?,
            ([.., last], "S_CBRANCH_EXECZ" | "S_CBRANCH_SCC0")
                if last.name() == andn
                    && last.field("SDST") == Some(126)
                    && last.field("SSRC0") == Some(saved)
                    && pack_only() =>
            {
                out[k - 1] = decode((last.raw[0] & !0x7f0000) | saved << 16)?;
                out[k] = decode(commit | saved)?;
            }
            ([.., exact, cmp], "S_CBRANCH_EXECZ")
                if restore(exact)
                    && saved != 106
                    && cmp.encoding().name == "ENC_VOPC"
                    && cmp.name().starts_with("V_CMPX_")
                    && cmp.name().ends_with("_F32")
                    && (16..32).contains(&cmp.op().opcode)
                    && cmp.raw[0] & 256 != 0
                    && pack_only() =>
            {
                let andn2 = if wide { 0x8a806a00 } else { 0x8a006a00 };
                out[k - 2] = decode(cmp.raw[0] ^ (31 << 17))?;
                out[k - 1] = decode(andn2 | saved << 16 | saved)?;
                out[k] = *exact;
            }
            _ => return Err("coverage exit needs a saved live reduction"),
        }
        retired = true;
    }
    Ok(retired.then_some(out))
}
