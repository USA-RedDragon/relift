use crate::{
    Inst,
    cfg::{Layout, is_branch},
    lower::Options,
    table::Kind,
};

/// Prove one terminal write with coordinates unique across lanes and groups.
/// The launch must separately bound the products of local and group sizes.
pub fn prove(program: &[Inst], options: &Options) -> Result<(), &'static str> {
    let g = options.workgroup.ok_or("image store launch")?;
    let [prefix @ .., store, end] = program else {
        return Err("image store terminal instruction");
    };
    if store.name() != "IMAGE_STORE" || end.name() != "S_ENDPGM" {
        return Err("image store must be the sole terminal memory write");
    }
    let linear = store.field("DIM") == Some(0);
    let launch = if linear {
        options.user_sgprs == 4
            && g.group_ids == 1
            && g.thread_components == 0
            && g.lds_blocks == 0
            && g.threads == [128, 1, 1]
    } else {
        g.group_ids == 7
            && g.thread_components == 1
            && g.threads[2] == 1
            && g.threads[0].checked_mul(g.threads[1]) == Some(64)
            && g.threads[..2].iter().all(|n| n.is_power_of_two())
    };
    if !options.wave64 || !launch || options.float_mode != 0xc0 || options.ieee {
        return Err("image store launch");
    }
    if linear {
        let [.., load, wait] = prefix else {
            return Err("1D image store descriptor load and wait");
        };
        if load.name() != "S_LOAD_DWORDX8"
            || load.field("SDATA") != store.field("SRSRC").map(|s| s * 4)
            || load.field("SBASE") != Some(1)
            || load.field("SOFFSET") != Some(125)
            || load.field("OFFSET") != Some(0x10)
            || !super::complete_smem(wait)
        {
            return Err("1D image store descriptor load and wait");
        }
    }
    let first = store.field("VADDR").ok_or("image store coordinates")?;
    let axes = if linear { 1 } else { 3 };
    if linear && first != 0 {
        return Err("1D image store entry coordinate must be v0");
    }
    let mut defined = [false; 3];
    let mut entry = true;
    let mut local = [true; 2];
    let mut group = [true; 3];
    let mut last_definition = 0;
    for (at, i) in prefix.iter().enumerate() {
        let enc = i.encoding().name;
        if matches!(i.name(), "V_MOVRELD_B32" | "V_MOVRELSD_B32") {
            return Err("image store coordinates may be overwritten by a relative VGPR write");
        }
        if (matches!(enc, "ENC_MIMG" | "ENC_MUBUF" | "ENC_MTBUF" | "ENC_DS")
            || enc.starts_with("ENC_FLAT")
            || enc.starts_with("MIMG_NSA"))
            && i.name() != "IMAGE_LOAD"
            && !i.name().contains("_LOAD_")
            && !i.name().starts_with("DS_READ")
            && i.name() != "DS_BPERMUTE_B32"
        {
            return Err("image store must be the sole terminal memory write");
        }
        if is_branch(i.name())
            || i.name() == "S_ENDPGM"
            || i.name().contains("SAVEEXEC")
            || i.name().starts_with("V_CMPX")
            || i.field("SDST").is_some_and(|s| s >= 126)
        {
            entry = false;
        }
        let mut defined_here = None;
        if let Some(d) = i.field("VDST") {
            for axis in 0..axes {
                if d != first + axis as u32 || !entry || !group[axis] || defined[axis] {
                    continue;
                }
                let source = options.user_sgprs + axis as u32;
                defined[axis] = if axis < 2 {
                    i.name() == "V_LSHL_ADD_U32"
                        && enc == "ENC_VOP3"
                        && local[axis]
                        && i.field("SRC0") == Some(source)
                        && i.field("SRC1") == Some(128 + g.threads[axis].trailing_zeros())
                        && i.field("SRC2") == Some(256 + axis as u32)
                        && ["CLAMP", "OMOD", "OP_SEL", "NEG", "ABS"]
                            .iter()
                            .all(|f| i.field(f).unwrap_or(0) == 0)
                } else {
                    i.name() == "V_MOV_B32" && enc == "ENC_VOP1" && i.field("SRC0") == Some(source)
                };
                if defined[axis] {
                    defined_here = Some(axis);
                    last_definition = at;
                    break;
                }
            }
        }
        for out in i.op().operands.iter().filter(|o| o.output) {
            let n = u32::from(out.bits).div_ceil(32).max(1);
            let Some(field) = out.field else {
                if out.kind == Kind::Exec {
                    entry = false;
                }
                continue;
            };
            let r = i.field(field).ok_or("image store unknown output")?;
            match out.kind {
                Kind::Vgpr | Kind::VgprOrLds => {
                    let n = if i.name() == "IMAGE_LOAD" {
                        i.field("DMASK").unwrap_or(15).count_ones()
                    } else {
                        n
                    };
                    for (axis, &ready) in defined[..axes].iter().enumerate() {
                        let coord = first + axis as u32;
                        if r <= coord
                            && coord < r + n
                            && ready
                            && !(r == coord && n == 1 && defined_here == Some(axis))
                        {
                            return Err("image store coordinate overwritten");
                        }
                    }
                    for (lane, live) in local.iter_mut().enumerate() {
                        let lane = lane as u32;
                        *live &= !(r <= lane && lane < r + n);
                    }
                }
                Kind::Sreg | Kind::Sdst | Kind::SregNonull | Kind::Vcc => {
                    for (axis, live) in group.iter_mut().enumerate() {
                        let reg = options.user_sgprs + axis as u32;
                        *live &= !(r <= reg && reg < r + n);
                    }
                    entry &= !(r <= 127 && r + n > 126);
                }
                Kind::Exec => entry = false,
                _ => return Err("image store unknown output"),
            }
        }
    }
    if !defined[..axes].iter().all(|&rule| rule) {
        return Err("image store coordinates are not affine launch IDs");
    }
    let layout = Layout::new(program).ok_or("image store branch layout")?;
    for (at, _) in prefix
        .iter()
        .enumerate()
        .filter(|(_, i)| is_branch(i.name()))
    {
        if layout.target(at).ok_or("image store branch target")? <= last_definition {
            return Err("image store branch reenters entry coordinates");
        }
    }
    Ok(())
}
