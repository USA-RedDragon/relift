use crate::{
    Inst,
    cfg::{Layout, is_branch},
    lower::{Options, Stage},
};

const EXEC: usize = 126;
const VCC: usize = 106;
const SCC: usize = 128;
const UNIFORM: u8 = 1;
const MASK: u8 = 2;
const UNKNOWN: u8 = 4;
type State = [u8; 129];

fn is_vector(i: &Inst) -> bool {
    i.encoding().name.contains("VOP")
}

pub(super) fn cross_lane(i: &Inst) -> bool {
    i.encoding().name.contains("DPP")
        || ["LANE", "MBCNT", "PERM", "WAVE", "MOVREL", "SWAPREL"]
            .iter()
            .any(|p| i.name().contains(p))
}

fn is_mask_op(name: &str) -> bool {
    matches!(
        name,
        "S_MOV_B64"
            | "S_AND_B64"
            | "S_ANDN2_B64"
            | "S_OR_B64"
            | "S_ORN2_B64"
            | "S_XOR_B64"
            | "S_XNOR_B64"
            | "S_NOT_B64"
            | "S_NAND_B64"
            | "S_NOR_B64"
    ) || name.ends_with("SAVEEXEC_B64")
        || name.ends_with("WREXEC_B64")
}

fn mask_destination(i: &Inst) -> Option<usize> {
    let name = i.name();
    let enc = i.encoding().name;
    if name.starts_with("V_CMPX_") {
        return Some(EXEC);
    }
    if !(name.starts_with("V_CMP_") || name.contains("_CO_")) {
        return None;
    }
    if enc.contains("VOP3") {
        i.field(if name.starts_with("V_CMP_") {
            "VDST"
        } else {
            "SDST"
        })
        .map(|v| v as usize)
    } else if enc.contains("SDWA") && i.field("SD") == Some(1) {
        i.field("SDST").map(|v| v as usize)
    } else {
        Some(VCC)
    }
}

#[derive(Clone, Copy)]
struct Use {
    reg: usize,
    words: usize,
    mask_arg: bool,
}

fn read(s: &State, u: Use) -> u8 {
    match u.reg {
        125 | 128..=208 | 240..=248 | 255 => UNIFORM,
        251 => s[VCC] | s[VCC + 1],
        252 => s[EXEC] | s[EXEC + 1],
        253 => s[SCC],
        r if r < SCC && r + u.words <= SCC => s[r..r + u.words].iter().fold(0, |a, b| a | b),
        _ => UNKNOWN,
    }
}

/// The pair may be data, never a mask or an address, until a disjoint
/// compare replaces both words. No branch can skip a wait or the overwrite.
pub(super) fn loaded_vcc_data(p: &[Inst], layout: &Layout<'_>, load: usize, words: u32) -> bool {
    let mut ready = false;
    let mut remaining = words as usize;
    for (site, i) in p.iter().enumerate().skip(load + 1) {
        if is_branch(i.name()) {
            return false;
        }
        match i.name() {
            "S_WAITCNT" => {
                ready |= i.raw[0] & 0x3f00 == 0;
                continue;
            }
            "S_NOP" | "S_INST_PREFETCH" => continue,
            _ => (),
        }
        if i.encoding().name == "ENC_SMEM" {
            let width = if i.name().starts_with("S_BUFFER_") {
                4
            } else {
                2
            };
            if (i.raw[0] & 63) * 2 + width > super::VCC_LO
                || matches!(i.raw[1] >> 25, 106 | 107)
                || !super::Tx::pixel_snapshot_span(i).is_ok_and(|(d, n)| d + n <= super::VCC_LO)
            {
                return false;
            }
            continue;
        }
        let kill = mask_destination(i) == Some(VCC);
        let inputs = uses(i);
        if inputs.iter().any(|u| u.reg == 251) {
            return false;
        }
        if !kill && independent_of_loads(i, 3 << VCC) {
            continue;
        }
        if !(kill || ready && matches!((words, i.name()), (1, "V_RNDNE_F32") | (2, "V_MAD_F32"))) {
            return false;
        }
        for u in inputs {
            if u.reg < VCC + 2 && u.reg + u.words > VCC {
                if kill
                    || u.mask_arg
                    || u.words != 1
                    || remaining == 0
                    || u.reg != VCC + remaining - 1
                {
                    return false;
                }
                remaining -= 1;
            }
        }
        if kill {
            return remaining == 0
                && i.name().starts_with("V_CMP_")
                && p.iter().enumerate().all(|(j, op)| {
                    !is_branch(op.name())
                        || layout.target(j).is_some_and(|target| {
                            target > j && !(load + 1..=site).contains(&target)
                        })
                });
        }
    }
    false
}

pub(super) fn independent_of_loads(i: &Inst, pending: u128) -> bool {
    let overlaps = |reg: usize, words: usize| {
        (reg..(reg + words).min(VCC + 2)).any(|r| pending & (1 << r) != 0)
    };
    let enc = i.encoding().name;
    if matches!(i.name(), "S_CSELECT_B64" | "S_ANDN2_B64") {
        return ["SSRC0", "SSRC1", "SDST"]
            .into_iter()
            .all(|f| i.field(f).is_some_and(|r| !overlaps(r as usize, 2)));
    }
    if enc.contains("VINTRP") {
        return true;
    }
    if matches!(i.name(), "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16") {
        let [w, z, ..] = i.raw;
        let second = i.name() == "V_INTERP_P2_F16";
        return enc == "ENC_VOP3"
            && w & 0xbf00 == 0
            && z >> 27 == 0
            && z & 63 < 8
            && z >> 9 & 511 == 256 + u32::from(second)
            && if second {
                z >> 18 >= 256
            } else {
                z >> 18 == 0 && w & 0x4000 == 0
            };
    }
    if i.name() == "IMAGE_SAMPLE" {
        let z = i.raw[1] as usize;
        let image = (z >> 16 & 31) * 4;
        let sampler = (z >> 21 & 31) * 4;
        return image + 8 <= VCC + 2
            && sampler + 4 <= VCC + 2
            && !overlaps(image, 8)
            && !overlaps(sampler, 4);
    }
    if i.name() == "S_OR_B32" {
        let w = i.raw[0];
        let src = (w & 255) as usize;
        let dst = (w >> 16 & 127) as usize;
        return w >> 8 & 255 == 128
            && dst < VCC
            && dst % 4 == 3
            && (src < VCC + 2 || src == 255 && i.words() == 2)
            && !overlaps(src, 1)
            && !overlaps(dst, 1);
    }
    if i.name() == "S_AND_B64" {
        return ["SSRC0", "SSRC1", "SDST"]
            .into_iter()
            .all(|f| i.field(f).is_some_and(|r| !overlaps(r as usize, 2)));
    }
    if !(is_vector(i) && !cross_lane(i)
        || matches!(
            i.name(),
            "S_MOV_B32"
                | "S_MOV_B64"
                | "S_WQM_B64"
                | "S_WQM_B32"
                | "S_LSHL_B32"
                | "S_AND_B32"
                | "S_ADD_I32"
                | "S_CMP_EQ_U32"
                | "S_CMP_LG_U32"
        ))
    {
        return false;
    }
    !uses(i).iter().any(|u| overlaps(u.reg, u.words))
        && !mask_destination(i).is_some_and(|d| overlaps(d, 2))
        && !i.field("SDST").is_some_and(|d| overlaps(d as usize, 2))
}

fn uses(i: &Inst) -> Vec<Use> {
    let enc = i.encoding().name;
    let mut us = Vec::new();
    for o in i.op().operands.iter().filter(|o| o.input) {
        let Some(f) = o.field else {
            continue;
        };
        let Some(raw) = i.field(f) else {
            continue;
        };
        let r = raw as usize;
        let n = usize::from(o.bits).div_ceil(32).max(1);
        let mask_arg = o.format == "NUM_M64";
        let (reg, words) = if mask_arg {
            (r, 2)
        } else {
            match f {
                "SSRC0" | "SSRC1" | "SSRC2" | "SOFFSET" => (r, n),
                "SRC0" | "SRC1" | "SRC2" if r < 256 && !enc.contains("SDWA") => (r, n),
                "VSRC0" if enc.contains("SDWA") && i.field("S0") == Some(1) => (r, n),
                "VSRC1" if enc.contains("SDWA") && i.field("S1") == Some(1) => (r, n),
                "SBASE" => (
                    2 * r,
                    if i.name().starts_with("S_BUFFER_") {
                        4
                    } else {
                        2
                    },
                ),
                "SADDR" => (r, 2),
                "SRSRC" => (4 * r, n.max(4)),
                "SDST" if enc.contains("SOP") => (r, n),
                _ => continue,
            }
        };
        us.push(Use {
            reg,
            words,
            mask_arg,
        });
    }
    let name = i.name();
    if (name == "V_CNDMASK_B32" || name.contains("_CO_CI_")) && !us.iter().any(|u| u.mask_arg) {
        us.push(Use {
            reg: VCC,
            words: 2,
            mask_arg: true,
        });
    }
    if name.starts_with("S_CMOV_")
        || name == "S_CMOVK_I32"
        || name.starts_with("S_CSELECT_")
        || name.starts_with("S_ADDC_")
        || name.starts_with("S_SUBB_")
    {
        us.push(Use {
            reg: 253,
            words: 1,
            mask_arg: false,
        });
    }
    us
}

fn store(s: &mut State, r: usize, n: usize, c: u8) {
    if r != 125 && r < SCC && r + n <= SCC {
        s[r..r + n].fill(c);
    }
}

fn saves_exec(name: &str) -> bool {
    name.contains("SAVEEXEC") || name.contains("WREXEC")
}

fn writes_scc(name: &str, enc: &str) -> bool {
    enc.contains("SOPC")
        || name.starts_with("S_CMPK_")
        || matches!(
            name,
            "S_ADD_U32"
                | "S_ADDC_U32"
                | "S_SUB_U32"
                | "S_SUBB_U32"
                | "S_ADD_I32"
                | "S_SUB_I32"
                | "S_MIN_I32"
                | "S_MIN_U32"
                | "S_MAX_I32"
                | "S_MAX_U32"
                | "S_AND_B32"
                | "S_OR_B32"
                | "S_XOR_B32"
                | "S_ANDN2_B32"
                | "S_ORN2_B32"
                | "S_NAND_B32"
                | "S_NOR_B32"
                | "S_XNOR_B32"
                | "S_LSHL_B32"
                | "S_LSHR_B32"
                | "S_ASHR_I32"
                | "S_BFE_U32"
                | "S_BFE_I32"
                | "S_ABSDIFF_I32"
                | "S_LSHL1_ADD_U32"
                | "S_LSHL2_ADD_U32"
                | "S_LSHL3_ADD_U32"
                | "S_LSHL4_ADD_U32"
                | "S_AND_B64"
                | "S_OR_B64"
                | "S_XOR_B64"
                | "S_ANDN2_B64"
                | "S_ORN2_B64"
                | "S_NAND_B64"
                | "S_NOR_B64"
                | "S_XNOR_B64"
                | "S_LSHL_B64"
                | "S_LSHR_B64"
                | "S_ASHR_I64"
                | "S_BFE_U64"
                | "S_BFE_I64"
                | "S_NOT_B32"
                | "S_NOT_B64"
                | "S_WQM_B32"
                | "S_WQM_B64"
                | "S_BCNT0_I32_B32"
                | "S_BCNT1_I32_B32"
                | "S_BCNT0_I32_B64"
                | "S_BCNT1_I32_B64"
                | "S_QUADMASK_B32"
                | "S_QUADMASK_B64"
                | "S_ABS_I32"
                | "S_ADDK_I32"
        )
}

fn step(i: &Inst, mut s: State) -> State {
    let name = i.name();
    let enc = i.encoding().name;
    let us = uses(i);
    let value = us
        .iter()
        .map(|&u| read(&s, u))
        .reduce(|a, b| a | b)
        .unwrap_or(UNIFORM);
    if enc == "ENC_SMEM" {
        if let Some(d) = i.field("SDATA") {
            let n = name
                .rsplit_once("DWORDX")
                .and_then(|(_, x)| x.parse().ok())
                .unwrap_or(1);
            store(
                &mut s,
                d as usize,
                n,
                if value == UNIFORM { UNIFORM } else { UNKNOWN },
            );
        }
    } else if is_vector(i) {
        if let Some(d) = mask_destination(i) {
            store(&mut s, d, 2, MASK);
        } else if let Some(d) = i.field("SDST") {
            store(&mut s, d as usize, 1, UNKNOWN);
        } else if cross_lane(i)
            && let Some(d) = i.field("VDST")
        {
            store(&mut s, d as usize, 1, UNKNOWN);
        }
    } else if enc.contains("SOP") && !enc.contains("SOPP") {
        if name.starts_with("S_WAITCNT") || name == "S_VERSION" {
            return s;
        }
        if saves_exec(name) {
            let old = s[EXEC] | s[EXEC + 1];
            let new = old | value;
            let saved = if name.contains("WREXEC") { new } else { old };
            if let Some(d) = i.field("SDST") {
                store(&mut s, d as usize, 2, saved);
            }
            store(&mut s, EXEC, 2, new);
            s[SCC] = new;
            return s;
        }
        if let Some(d) = i.field("SDST") {
            let n = usize::from(
                i.op()
                    .operands
                    .iter()
                    .find(|o| o.output && o.field == Some("SDST"))
                    .map_or(if name.ends_with("64") { 64 } else { 32 }, |o| o.bits),
            )
            .div_ceil(32)
            .max(1);
            let mut result = if is_mask_op(name) {
                value
            } else if value == UNIFORM {
                UNIFORM
            } else {
                UNKNOWN
            };
            if name.starts_with("S_CMOV_") || name == "S_CMOVK_I32" {
                result |= read(
                    &s,
                    Use {
                        reg: d as usize,
                        words: n,
                        mask_arg: false,
                    },
                );
            }
            store(&mut s, d as usize, n, result);
        }
        if writes_scc(name, enc) {
            s[SCC] = value;
        }
    }
    s
}

fn branch_use(name: &str) -> Option<Use> {
    let (reg, words) = match name {
        "S_CBRANCH_EXECZ" | "S_CBRANCH_EXECNZ" => (EXEC, 2),
        "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => (VCC, 2),
        "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => (253, 1),
        _ => return None,
    };
    Some(Use {
        reg,
        words,
        mask_arg: false,
    })
}

fn global_store(program: &[Inst], layout: &Layout<'_>, options: &Options) -> bool {
    let Some(g) = options.workgroup else {
        return false;
    };
    if g.threads != [64, 1, 1] || g.group_ids != 0 {
        return false;
    }
    let Some(at) = program
        .iter()
        .position(|i| i.name() == "GLOBAL_STORE_DWORD")
    else {
        return false;
    };
    let store = &program[at];
    let Some(addr) = store.field("ADDR") else {
        return false;
    };
    if addr == 0
        || store
            .field("SADDR")
            .is_none_or(|r| r % 2 != 0 || r + 1 >= options.user_sgprs)
        || store.field("OFFSET") != Some(0)
        || program[at + 1..]
            .iter()
            .any(|i| !matches!(i.name(), "S_WAITCNT" | "S_WAITCNT_VSCNT" | "S_ENDPGM"))
    {
        return false;
    }
    let mut shift = None;
    for (n, i) in program[..at].iter().enumerate() {
        if i.encoding().name.contains("SMEM") || i.name().contains("LOAD") {
            return false;
        }
        let writes = i.op().operands.iter().filter(|o| o.output).filter_map(|o| {
            matches!(
                o.kind,
                crate::table::Kind::Vgpr | crate::table::Kind::VgprOrLds
            )
            .then(|| i.field(o.field?))
            .flatten()
            .map(|r| (r, r + u32::from(o.bits).div_ceil(32)))
        });
        for (r, end) in writes {
            if r == 0 || (r..end).contains(&addr) {
                if r == addr
                    && end == addr + 1
                    && shift.is_none()
                    && i.name() == "V_LSHLREV_B32"
                    && i.encoding().name == "ENC_VOP2"
                    && i.field("SRC0") == Some(130)
                    && i.field("VSRC1") == Some(0)
                {
                    shift = Some(n);
                } else {
                    return false;
                }
            }
        }
    }
    let Some(shift) = shift else {
        return false;
    };
    program[..shift].iter().enumerate().all(|(n, i)| {
        if is_branch(i.name()) && layout.target(n).is_none_or(|target| target > shift) {
            return false;
        }
        !saves_exec(i.name())
            && mask_destination(i).is_none_or(|r| r < EXEC - 1)
            && i.field("SDST").is_none_or(|r| r < (EXEC - 1) as u32)
    })
}

/// Conservatively establish a uniform host PC and lane-private vector state.
/// Backward edges need a dynamic miss-order key and are not admitted here.
pub(super) fn proves(program: &[Inst], options: &Options) -> bool {
    let Some(g) = options.workgroup else {
        return false;
    };
    if !options.wave64
        || options.known_answer
        || options.stage != Stage::Compute
        || (g.threads != [128, 1, 1]
            && g.threads.into_iter().try_fold(1u32, u32::checked_mul) != Some(64))
        || program.is_empty()
        || program.len() >= (u32::MAX / 64) as usize
    {
        return false;
    }
    let Some(layout) = Layout::new(program) else {
        return false;
    };
    let stores = program
        .iter()
        .filter(|i| i.name().contains("STORE"))
        .count();
    if stores != 1 {
        return false;
    }
    let image = program.iter().any(|i| i.name() == "IMAGE_STORE");
    if image {
        if crate::cfg::compute::image_store::prove(program, options).is_err() {
            return false;
        }
    } else if !global_store(program, &layout, options) {
        return false;
    }
    if program.iter().any(|i| {
        let name = i.name();
        let bad_mask_destination = mask_destination(i).is_some_and(|r| r >= 128 || r % 2 != 0)
            || (is_mask_op(name) && i.field("SDST").is_some_and(|r| r >= 128 || r % 2 != 0));
        cross_lane(i)
            || name == "V_SWAP_B32"
            || (saves_exec(name) && !name.ends_with("_B64"))
            || bad_mask_destination
            || i.name().contains("ATOMIC")
            || i.name().contains("BARRIER")
            || i.name().contains("TRAP")
            || i.name().starts_with("DS_")
            || i.field("LDS").is_some_and(|v| v != 0)
            || matches!(i.encoding().name, "ENC_MUBUF" | "ENC_MTBUF")
            || (i.encoding().name.starts_with("ENC_FLAT") && i.name() != "GLOBAL_STORE_DWORD")
    }) {
        return false;
    }
    let mut entry = [UNIFORM; 129];
    entry[EXEC..EXEC + 2].fill(MASK);
    let mut states = vec![None::<State>; program.len()];
    states[0] = Some(entry);
    for (n, i) in program.iter().enumerate() {
        let Some(s) = states[n] else {
            continue;
        };
        let name = i.name();
        for u in uses(i) {
            let c = read(&s, u);
            let masks =
                (u.mask_arg || is_mask_op(name)) && u.reg < 128 && u.reg % 2 == 0 && u.words == 2;
            if c != UNIFORM && !(masks && c == MASK) {
                return false;
            }
        }
        let out = step(i, s);
        let mut edge = |to: usize| {
            let Some(state) = states.get_mut(to) else {
                return false;
            };
            if let Some(state) = state {
                for (value, rhs) in state.iter_mut().zip(out) {
                    *value |= rhs;
                }
            } else {
                *state = Some(out);
            }
            true
        };
        if name == "S_ENDPGM" {
            continue;
        }
        if is_branch(name) {
            let Some(to) = layout.target(n) else {
                return false;
            };
            if to <= n || !edge(to) {
                return false;
            }
            if name == "S_BRANCH" {
                continue;
            }
            let Some(u) = branch_use(name) else {
                return false;
            };
            let c = read(&s, u);
            if c != UNIFORM && !(matches!(u.reg, EXEC | VCC) && c == MASK) {
                return false;
            }
        }
        if !edge(n + 1) {
            return false;
        }
    }
    true
}
#[test]
fn vcc_scalar_window_requires_straight_line() {
    use crate::{Decode, Isa};

    let check = |words: &[u32]| {
        let p = Isa::Ps5.decode_all(words).unwrap();
        let layout = Layout::new(&p).unwrap();
        loaded_vcc_data(&p, &layout, 1, 2)
    };
    let words = [
        0xbf800000, 0xf4241a82, 0xfa000000, 0xbf8cc07f, 0xd5410008, 0x0422106b, 0xd5410008,
        0x0422106a, 0x7c081002, 0xbf810000,
    ];
    assert!(check(&words));
    for branch in [
        0xbf820001, 0xbf840001, 0xbf850001, 0xbf860001, 0xbf870001, 0xbf880001, 0xbf890001,
    ] {
        for at in [3, 8] {
            let mut bad = words.to_vec();
            bad.insert(at, branch);
            assert!(!check(&bad));
        }
    }
    for edge in [0xbf840002, 0xbf840003, 0xbf840005, 0xbf840007] {
        let mut bad = words;
        bad[0] = edge;
        assert!(!check(&bad));
    }
    let mut back = words;
    back[9] = 0xbf82fffa;
    assert!(!check(&back));
}
