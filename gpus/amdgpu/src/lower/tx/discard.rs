use super::super::projection::compare_destination;
use super::{
    DECO_BINDING, DECO_DESCRIPTOR_SET, EXEC_LO, Inst, LowerError, Options, Res, Tx, inst, op,
    unsupported,
};
use crate::cfg::{Layout, is_branch};
use crate::table::Kind;

pub const MAX_SNAPSHOT_IMAGES: usize = 128;
pub const MAX_SNAPSHOT_WORDS: u32 = 1024;

fn stop<T>(reason: &str) -> Res<T> {
    Err(LowerError::Unsupported(format!("pixel discard: {reason}")))
}

fn before_primitive(i: &Inst, users: u32) -> bool {
    let (first, words) = match i.name() {
        "S_INST_PREFETCH" | "S_NOP" | "S_WAITCNT" => return true,
        _ if i.encoding().name == "ENC_SMEM" => {
            let Ok(span) = Tx::pixel_snapshot_span(i) else {
                return false;
            };
            span
        }
        "S_MOV_B64" | "S_WQM_B64" => (i.raw[0] >> 16 & 127, 2),
        "S_MOV_B32" | "S_ADD_I32" | "S_LSHL_B32" | "S_AND_B32" | "S_OR_B32" => {
            (i.raw[0] >> 16 & 127, 1)
        }
        _ => return false,
    };
    !(first..first + words).contains(&users) && !(first..first + words).contains(&124)
}

fn clobbers_live(coverage: u128, first: u32, saved_width: u32, written_width: u32) -> bool {
    let start = first.saturating_sub(saved_width - 1);
    (start..(first + written_width).min(128)).any(|r| coverage & (1 << r) != 0)
}

fn writes_descriptor(i: &Inst, words: u32, wave_words: u32) -> bool {
    let overlaps = |first: u32, width: u32| (first..first + width).any(|r| r < words);
    if let Some(first) = compare_destination(i) {
        return overlaps(first, wave_words);
    }
    i.op().operands.iter().any(|o| {
        if !o.output || !matches!(o.kind, Kind::Sdst | Kind::Sreg | Kind::SregNonull) {
            return false;
        }
        let width = if o.format == "NUM_M64" {
            wave_words
        } else {
            u32::from(o.bits).div_ceil(32).max(1)
        };
        o.field
            .and_then(|field| i.field(field))
            .is_some_and(|first| overlaps(first, width))
    })
}

pub(super) fn null_tail(p: &[Inst]) -> Option<usize> {
    let [body @ .., null, end] = p else {
        return None;
    };
    if null.name() != "EXP"
        || null.field("EN") != Some(0)
        || null.field("DONE") != Some(1)
        || null.field("VM") != Some(1)
        || end.name() != "S_ENDPGM"
    {
        return None;
    }
    let clear = body.last().is_some_and(|i| {
        matches!(i.name(), "S_MOV_B32" | "S_MOV_B64")
            && i.field("SDST") == Some(EXEC_LO)
            && i.field("SSRC0") == Some(128)
    });
    match null.field("TGT")? {
        0 if clear => Some(body.len() - 1),
        9 => Some(body.len() - usize::from(clear)),
        _ => None,
    }
}

pub fn mrt_exports(exports: &[Inst], colour: u32) -> Result<u32, String> {
    color_exports(exports, colour, false)
}

pub fn material_exports(exports: &[Inst], colour: u32) -> Result<u32, String> {
    if colour == 5
        && let [export] = exports
        && export.isa == crate::Isa::Ps5
        && export.name() == "EXP"
        && export.raw[0] == 0xf800_1c0f
    {
        return Ok(15);
    }
    sampled_exports(exports, colour)
}

pub fn sampled_exports(exports: &[Inst], colour: u32) -> Result<u32, String> {
    color_exports(exports, colour, true)
}

fn color_exports(exports: &[Inst], colour: u32, sampled: bool) -> Result<u32, String> {
    let count = (u32::BITS - colour.leading_zeros()).div_ceil(4) as usize;
    let mut depth = false;
    if sampled {
        for export in exports.iter().filter(|e| e.field("TGT") == Some(8)) {
            if depth {
                return Err("MRTZ repeated".into());
            }
            depth = true;
            let mask = export.raw[0] & 15;
            if mask & 4 != 0 {
                return Err("MRTZ sample mask requires a sample coverage contract".into());
            }
            if mask & 2 != 0 {
                return Err("MRTZ stencil export requires VK_EXT_shader_stencil_export".into());
            }
            if mask != 1 || export.field("COMPR") != Some(0) {
                return Err("MRTZ requires uncompressed 32_R".into());
            }
        }
    }
    if exports.is_empty() || exports.len() != count + usize::from(depth) {
        return Err("MRT export count".into());
    }
    let mut channels = 0;
    for (index, export) in exports.iter().enumerate() {
        let target = export.field("TGT").ok_or("missing MRT target")? as usize;
        if export.name() != "EXP"
            || !sampled && target != index
            || export.field("VM") != Some(u32::from(channels == 0 && (target != 8 || count == 0)))
            || export.field("DONE") != Some(u32::from(index + 1 == exports.len()))
        {
            if depth {
                return Err("MRTZ order requires VM on first color or lone Z and DONE last".into());
            }
            return Err("expected consecutive MRT exports with VM first and DONE last".into());
        }
        if depth && target == 8 {
            continue;
        }
        if target >= count || channels >> (4 * target) & 15 != 0 {
            return Err("MRT target outside format or repeated".into());
        }
        let format = colour >> (4 * target) & 15;
        let mask = export.raw[0] & 15;
        if !match format {
            4 | 7 if !sampled && colour == 0x74 => mask == 3,
            4 => matches!(mask, 3 | 15),
            9 if sampled || count == 1 => mask == 15,
            1 => mask == 1,
            _ => return Err("SPI_SHADER_COL_FORMAT".into()),
        } {
            return Err("EXP channel mask".into());
        }
        if export.field("COMPR") != Some(u32::from(matches!(format, 4 | 7))) {
            return Err(
                "EXP COMPR and SPI_SHADER_COL_FORMAT mismatch or unsupported format".into(),
            );
        }
        channels |= mask << (4 * target);
    }
    Ok(channels)
}

mod ballot;
pub use ballot::{BallotCompare, BallotInput};

pub struct DiscardSnapshotGuard {
    pub ballots: std::collections::BTreeMap<usize, Vec<BallotCompare>>,
    pub loop_array: Option<(usize, u32)>,
    pub exit: usize,
    pub alternatives: std::collections::BTreeMap<usize, usize>,
    pub bypasses: std::collections::BTreeMap<usize, (bool, u128)>,
}

pub(in crate::lower) fn vcc_data_load(i: &Inst, dst: u32) -> bool {
    i.isa == crate::Isa::Ps5
        && dst == super::VCC_LO
        && matches!(i.name(), "S_LOAD_DWORD" | "S_BUFFER_LOAD_DWORDX2")
        && (i.raw[0] & 63) <= if i.name() == "S_LOAD_DWORD" { 52 } else { 51 }
        && i.raw[1] >> 25 == 125
}

pub(in crate::lower) fn vcc_word_load(
    i: &Inst,
    dst: u32,
    guard: Option<&DiscardSnapshotGuard>,
) -> bool {
    dst == super::VCC_LO
        && (i.name() == "S_BUFFER_LOAD_DWORD"
            || i.name() == "S_LOAD_DWORD" && guard.is_some_and(|g| !g.ballots.is_empty()))
}

fn lod_schedule(i: &Inst) -> bool {
    match i.name() {
        "S_WAITCNT" | "S_NOP" => true,
        "S_LSHL_B32" | "S_LSHR_B32" | "S_MOV_B32" => {
            i.field("SDST").is_some_and(|d| d < super::VCC_LO)
        }
        _ => {
            i.encoding().name == "ENC_SMEM"
                && Tx::pixel_snapshot_span(i).is_ok_and(|(d, n)| d + n <= super::VCC_LO)
        }
    }
}

pub(in crate::lower) fn clamped_vcc_sub(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.name() == "V_SUB_F32"
        && i.encoding().name == "VOP2_VOP_SDWA"
        && i.raw[1] & 0xffff_ff00 == 0x0686_2600
        && i.field("VSRC0") == Some(super::VCC_LO)
}

pub(in crate::lower) fn clamped_scalar_sub(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.name() == "V_SUB_F32"
        && i.encoding().name == "VOP2_VOP_SDWA"
        && i.raw[1] & 0xffff_ff00 == 0x0686_2600
        && i.field("VSRC0").is_some_and(|s| s < super::VCC_LO)
}

pub(in crate::lower) fn lod_sub(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.name() == "V_SUB_F32"
        && i.encoding().name == "VOP2_VOP_SDWA"
        && i.raw[1] & 0xffff_ff00 == 0x0686_2600
        && matches!(i.field("VSRC0"), Some(128..=208 | 240..=248))
}

fn uniform_lod_bypass(prefix: &[Inst], body: &[Inst]) -> Res<()> {
    let mut producers = prefix.iter().rev().filter(|i| !lod_schedule(i));
    let plain_move = |i: &Inst| {
        i.name() == "V_MOV_B32" && matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL")
    };
    let interp = |i: &Inst| i.encoding().name == "ENC_VINTRP";
    let Some(cmp) = producers.find(|i| !plain_move(i) && !interp(i)) else {
        return stop("snapshot LOD needs uniform VCC producer");
    };
    let splat = |reg: u32| {
        producers.clone().find_map(|i| {
            if interp(i) {
                return ((i.raw[0] >> 18 & 255) == reg).then_some(false);
            }
            if !plain_move(i) {
                return Some(false);
            }
            (i.field("VDST") == Some(reg)).then_some(i.raw[0] & 511 < 256)
        }) == Some(true)
    };
    let uniform = |src: u32| src < 256 || splat(src - 256);
    if cmp.name() != "V_CMP_GT_F32"
        || compare_destination(cmp) != Some(super::VCC_LO)
        || !match cmp.encoding().name {
            "ENC_VOPC" | "VOPC_INST_LITERAL" => {
                uniform(cmp.raw[0] & 511) && cmp.field("VSRC1").is_some_and(splat)
            }
            "ENC_VOP3" | "VOP3_INST_LITERAL" => {
                cmp.field("SRC0").is_some_and(uniform) && cmp.field("SRC1").is_some_and(uniform)
            }
            "VOPC_VOP_SDWA_SDST_ENC" => {
                let operand = |mode: &str, field: &str| match (cmp.field(mode), cmp.field(field)) {
                    (Some(1), Some(r)) => r < super::VCC_LO || matches!(r, 128..=208 | 240..=248),
                    (Some(0), Some(r)) => splat(r),
                    _ => false,
                };
                crate::lower::ps5_pixel_sdwa_vcc(cmp)
                    && operand("S0", "VSRC0")
                    && operand("S1", "VSRC1")
            }
            _ => false,
        }
    {
        return stop("snapshot LOD needs uniform VCC compare");
    }
    if let [before @ .., query, wait, sub] = body
        && lod_sub(sub)
        && query.name() == "IMAGE_GET_LOD"
        && query.field("DMASK") == Some(1)
        && query.field("VDATA") == sub.field("VSRC1")
        && wait.raw[0] == 0xbf8c3f70
        && before
            .iter()
            .all(|i| matches!(i.name(), "S_NOP" | "S_WAITCNT"))
    {
        return Ok(());
    }
    let mut query = false;
    let mut pending = false;
    for i in body {
        match i.name() {
            "S_WAITCNT" if i.raw[0] == 0xbf8c3f70 => pending = false,
            "S_WAITCNT" | "S_NOP" => (),
            "IMAGE_GET_LOD" if !query => {
                query = true;
                pending = true;
            }
            "V_SUB_F32" if !pending && i.encoding().name == "ENC_VOP2" => (),
            _ => return unsupported(i, "snapshot VCCZ bypass body"),
        }
    }
    if !query || pending {
        return stop("snapshot VCCZ LOD wait");
    }
    Ok(())
}

pub fn pixel_discard_snapshot_guard(p: &[Inst], wide: bool) -> Res<Option<DiscardSnapshotGuard>> {
    let Some(branch) = p.iter().position(|i| is_branch(i.name())) else {
        return Ok(None);
    };
    let scalar = |i: &Inst| i.encoding().name == "ENC_SMEM";
    let image = |i: &Inst| i.encoding().name.contains("MIMG");
    let layout = Layout::new(p)
        .ok_or_else(|| LowerError::Unsupported("pixel discard: snapshot layout".into()))?;
    let loop_array = retirement::snapshot_addresses(p, &layout, wide)?;
    if loop_array.is_none() && !p[branch + 1..].iter().any(|i| scalar(i) || image(i)) {
        return Ok(None);
    }
    let null = null_tail(p)
        .ok_or_else(|| LowerError::Unsupported("pixel discard: snapshot coverage tail".into()))?;
    let exit = p[..null]
        .iter()
        .position(|i| i.name() == "EXP")
        .ok_or_else(|| LowerError::Unsupported("pixel discard: missing survivor export".into()))?;
    if p[exit..]
        .iter()
        .any(|i| scalar(i) || image(i) || is_branch(i.name()))
    {
        return stop("snapshot read or branch after survivor export");
    }
    let mut bypasses = std::collections::BTreeMap::new();
    let mut alternatives = std::collections::BTreeMap::new();
    let mut joins = Vec::new();
    let mut ballots = std::collections::BTreeMap::new();
    let mut block = 0;
    let mut coverage = false;
    let mut scalar_region = false;
    let mut unchecked_exit = false;
    let mut empty_exit = false;
    let mut distinct_exit = false;
    let mut restore = 0;
    let pair = if wide { 2 } else { 1 };
    for (k, i) in p[..exit].iter().enumerate().skip(branch) {
        if k < restore {
            continue;
        }
        while joins.last() == Some(&k) {
            joins.pop();
            block = k;
        }
        if !is_branch(i.name()) {
            if distinct_exit && scalar(i) {
                return stop("scalar load after distinct mask exit");
            }
            if empty_exit && scalar(i) {
                return stop("scalar load after EXECZ null exit");
            }
            if unchecked_exit && scalar_region && (scalar(i) || image(i)) {
                return stop("snapshot read after conditional coverage exit");
            }
            if !joins.is_empty() && (i.name().starts_with("V_CMPX_") || i.name() == "S_ENDPGM") {
                return unsupported(i, "pixel discard conditional coverage reduction");
            }
            continue;
        }
        let Some(join) = layout.target(k).filter(|&j| j > k) else {
            return stop("snapshot guard needs forward join");
        };
        if i.name() == "S_CBRANCH_EXECZ"
            && joins.is_empty()
            && join < exit
            && p[join - 1].name() == "S_BRANCH"
            && layout.target(join - 1).is_some_and(|head| head < k)
            && !p[k + 1..].iter().any(|op| scalar(op) || image(op))
        {
            return Ok(Some(DiscardSnapshotGuard {
                exit: k,
                ballots,
                alternatives,
                bypasses,
                loop_array,
            }));
        }
        if join == null && matches!(i.name(), "S_CBRANCH_EXECZ" | "S_CBRANCH_SCC0") {
            let saved = wide
                && i.name() == "S_CBRANCH_SCC0"
                && k != 0
                && p[k - 1].name() == "S_ANDN2_B64"
                && p[k - 1].field("SDST") == p[k - 1].field("SSRC0");
            if !joins.is_empty() && !saved {
                return stop("snapshot conditional coverage exit");
            }
            distinct_exit |= wide
                && i.name() == "S_CBRANCH_SCC0"
                && k != 0
                && p[k - 1].name() == "S_ANDN2_B64"
                && !saved;
            empty_exit |= i.name() == "S_CBRANCH_EXECZ";
            unchecked_exit |= !saved;
            coverage = true;
            continue;
        }
        if alternatives.contains_key(&k) {
            continue;
        }
        if joins.len() >= 63 || join > joins.last().copied().unwrap_or(exit) {
            return stop("snapshot crossing or deep forward regions");
        }
        let join = if joins.is_empty()
            && matches!(i.name(), "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1")
            && p[join - 1].name() == "S_BRANCH"
            && let Some(end) = layout
                .target(join - 1)
                .filter(|&end| join < end && end <= exit)
            && p[k + 1..end].iter().any(scalar)
        {
            if p[k + 1..join - 1]
                .iter()
                .chain(&p[join..end])
                .any(|op| is_branch(op.name()))
            {
                return stop("snapshot nested alternative");
            }
            alternatives.insert(join - 1, end);
            end
        } else {
            join
        };
        let body = &p[k + 1..join];
        let loads = body.iter().any(scalar);
        match i.name() {
            "S_CBRANCH_VCCZ" if k == branch && !loads => uniform_lod_bypass(&p[..k], body)?,
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => {
                if matches!(i.name(), "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ") {
                    let Some(test) = ballot::prove(p, block, k).filter(|_| wide && !coverage)
                    else {
                        return unsupported(i, "pixel discard snapshot unproved wave branch");
                    };
                    ballots.insert(k, test);
                }
                scalar_region = true;
                if body.iter().any(image)
                    && (!loads || !joins.is_empty() && !ballots.contains_key(&k))
                {
                    return stop("snapshot conditional image slot");
                }
                if loads && (joins.len() >= 2 || unchecked_exit) {
                    return stop("snapshot read needs representable guards");
                }
            }
            "S_CBRANCH_EXECZ"
                if wide && joins.is_empty() && k > 0 && !(unchecked_exit && scalar_region) =>
            {
                execz::prove(p, &layout, k, join, restore)?;
                block = join;
                restore = join;
                continue;
            }
            _ => return unsupported(i, "pixel discard snapshot unproved wave branch"),
        }
        let mut writes = 0u128;
        for op in body {
            let span = if scalar(op) {
                Some(Tx::pixel_snapshot_span(op)?)
            } else if let Some(d) = compare_destination(op) {
                Some((d, pair))
            } else {
                op.field("SDST").map(|d| {
                    let n = if op.name().ends_with("64") {
                        2
                    } else if op.encoding().name.contains("VOP3") {
                        pair
                    } else {
                        1
                    };
                    (d, n)
                })
            };
            if let Some((d, n)) = span {
                for r in d..(d + n).min(EXEC_LO) {
                    writes |= 1 << r;
                }
            }
        }
        block = k + 1;
        bypasses.insert(k, (loads, writes));
        joins.push(join);
    }
    if !coverage {
        return stop("snapshot guard needs coverage exit");
    }
    Ok(Some(DiscardSnapshotGuard {
        exit,
        ballots,
        alternatives,
        bypasses,
        loop_array,
    }))
}

pub(in crate::lower) fn candidate(p: &[Inst]) -> bool {
    null_tail(p).is_some()
        && (p.iter().any(|i| i.name().starts_with("V_CMPX_"))
            && p.iter().any(|i| i.name() == "S_CBRANCH_EXECZ")
            || p.iter()
                .any(|i| matches!(i.name(), "S_WQM_B32" | "S_WQM_B64"))
                && p.iter()
                    .any(|i| matches!(i.name(), "S_ANDN2_B32" | "S_ANDN2_B64")))
}

pub(in crate::lower) fn sample_lz_format(i: &Inst) -> bool {
    i.isa == crate::Isa::Ps5
        && i.name() == "IMAGE_SAMPLE_LZ"
        && matches!(
            i.raw[0] & !0xf00,
            0xf09c0008 | 0xf09c000a | 0xf09c0010 | 0xf09c0028 | 0xf09c002a
        )
        && i.raw[0] & 0xf00 != 0
        && i.raw[1] >> 30 == 0
}

pub(in crate::lower) fn level_or_bias_regs(i: &Inst) -> Option<[u32; 3]> {
    let base = match i.name() {
        "IMAGE_SAMPLE_L" => 0xf0900008,
        "IMAGE_SAMPLE_B" if crate::ps5::sample_165(&i.raw) => 0xf0940009,
        "IMAGE_SAMPLE_B" => 0xf0940008,
        _ => return None,
    };
    if i.isa != crate::Isa::Ps5
        || i.raw[0] & !0xf02 != base
        || i.raw[0] & 0xf00 == 0
        || i.raw[1] >> 26 != 0
    {
        return None;
    }
    let first = i.raw[1] & 255;
    match i.field("NSA")? {
        0 if first <= 253 => Some([first, first + 1, first + 2]),
        1 if i.raw[2] <= 0xffff => Some([first, i.field("VADDRA")?, i.field("VADDRB")?]),
        _ => None,
    }
}

pub(in crate::lower) fn gradient_regs(i: &Inst) -> Option<Vec<u32>> {
    if i.isa != crate::Isa::Ps5
        || i.name() != "IMAGE_SAMPLE_D"
        || !matches!(i.raw[0] & !0xf04, 0xf0880008 | 0xf0880028)
        || i.raw[0] & 0xf00 == 0
        || i.raw[1] >> 26 != 0
    {
        return None;
    }
    let n = if i.field("DIM") == Some(5) { 7 } else { 6 };
    let first = i.raw[1] & 255;
    if i.field("NSA") == Some(0) {
        return (first + n <= 256).then(|| (first..first + n).collect());
    }
    [
        "VADDR", "VADDRA", "VADDRB", "VADDRC", "VADDRD", "VADDRE", "VADDRF",
    ]
    .into_iter()
    .take(n as usize)
    .map(|name| i.field(name))
    .collect()
}

fn sample_lz_array(i: &Inst) -> bool {
    sample_lz_format(i) && i.field("DIM") == Some(5)
}

fn sample_lz_volume(i: &Inst) -> bool {
    sample_lz_format(i) && i.field("DIM") == Some(2)
}

fn sample_clz_addresses(i: &Inst) -> Option<[u32; 3]> {
    if i.isa != crate::Isa::Ps5
        || i.name() != "IMAGE_SAMPLE_C_LZ"
        || i.raw[0] & !2 != 0xf0bc0108
        || i.raw[1] >> 30 != 0
    {
        return None;
    }
    let reference = i.field("VADDR")?;
    match i.field("NSA")? {
        0 if reference <= 253 => Some([reference, reference + 1, reference + 2]),
        1 => Some([reference, i.field("VADDRA")?, i.field("VADDRB")?]),
        _ => None,
    }
}

pub(in crate::lower) fn sample_clz_format(i: &Inst) -> bool {
    sample_clz_addresses(i).is_some()
}

fn vector_source(i: &Inst, field: &str) -> Option<usize> {
    let code = i.field(field)?;
    if field == "LITERAL" {
        return None;
    }
    if i.encoding().name.contains("SDWA") {
        let mode = if field == "VSRC0" { "S0" } else { "S1" };
        return (i.field(mode) == Some(0)).then_some(code as usize);
    }
    if field == "VSRC1" {
        return Some(code as usize);
    }
    code.checked_sub(256).map(|reg| reg as usize)
}

fn check_vector(i: &Inst, defined: &mut [bool; 256], ancillary: Option<usize>) -> Res<()> {
    for operand in i
        .op()
        .operands
        .iter()
        .filter(|o| o.input && o.format != "NUM_M64")
    {
        if let Some(n) = operand.field.and_then(|f| vector_source(i, f)) {
            let words = usize::from(operand.bits).div_ceil(32).max(1);
            if defined
                .get(n..n + words)
                .is_none_or(|v| !v.iter().all(|&v| v))
            {
                if ancillary.is_some_and(|r| (n..n + words).contains(&r) && !defined[r]) {
                    if i.name() == "V_BFE_U32"
                        && i.raw[0] & 0xff00 == 0
                        && i.raw[1] == 0x02051100 | n as u32
                    {
                        continue;
                    }
                    return unsupported(i, "pixel discard ANCILLARY needs SampleID bit 8");
                }
                return unsupported(i, "pixel discard uninitialized VGPR source");
            }
        }
    }
    if !i.name().starts_with("V_CMP")
        && let Some(dst) = i.field("VDST")
    {
        let words = i
            .op()
            .operands
            .iter()
            .filter(|o| o.output && o.field == Some("VDST"))
            .map(|o| usize::from(o.bits).div_ceil(32).max(1))
            .max()
            .unwrap_or(1);
        let dst = dst as usize;
        let Some(range) = defined.get_mut(dst..dst + words) else {
            return unsupported(i, "pixel discard VGPR destination range");
        };
        if (matches!(i.name(), "V_MAC_F32" | "V_FMAC_F32")
            || i.encoding().name.contains("SDWA") && (i.raw[1] >> 11 & 3) == 2)
            && !range.iter().all(|&d| d)
        {
            return unsupported(i, "pixel discard uninitialized VGPR destination");
        }
        range.fill(true);
    }
    Ok(())
}

fn sample_wait(tail: &[Inst], dst: usize, count: usize) -> Res<()> {
    let mut ready = [true; 256];
    let result = dst..dst + count;
    ready[result.clone()].fill(false);
    for i in tail {
        match i.name() {
            "S_WAITCNT" if i.raw[0] & 0xc00f == 0 => return Ok(()),
            "S_WAITCNT" | "S_NOP" | "S_BUFFER_LOAD_DWORD" => continue,
            name if i.encoding().name.contains("VOP")
                && !super::projected_proof::cross_lane(i)
                && !name.starts_with("V_CMPX_")
                && name != "V_SWAP_B32" =>
            {
                if check_vector(i, &mut ready, None).is_err()
                    || ready[result.clone()].iter().any(|&written| written)
                {
                    return unsupported(i, "pixel discard pending sample result");
                }
            }
            _ => return unsupported(i, "pixel discard sample needs vmcnt(0)"),
        }
    }
    stop("missing sample vmcnt(0)")
}

fn load_2d_coordinates(i: &Inst) -> Option<[u32; 2]> {
    if i.name() != "IMAGE_LOAD"
        || i.raw[0] & !0xf02 != 0xf000_0008
        || i.raw[1] & 0xffe0_0000 != 0
        || i.raw[0] & 0xf00 == 0
        || (i.raw[1] >> 8 & 255) + (i.raw[0] & 0xf00).count_ones() > 256
    {
        return None;
    }
    let x = i.field("VADDR")?;
    let y = if i.field("NSA") == Some(1) {
        i.field("VADDRA")?
    } else if x != 255 {
        x + 1
    } else {
        return None;
    };
    Some([x, y])
}

pub(in crate::lower) fn load_2d_form(i: &Inst) -> bool {
    load_2d_coordinates(i).is_some()
}

fn lod_coordinates(i: &Inst) -> Option<[u32; 2]> {
    if i.isa != crate::Isa::Ps5
        || i.name() != "IMAGE_GET_LOD"
        || i.raw[0] & !0xf02 != 0xf180_0008
        || i.raw[1] >> 30 != 0
        || !matches!(i.field("DMASK"), Some(1..=3))
    {
        return None;
    }
    let x = i.field("VADDR")?;
    let y = if i.field("NSA") == Some(1) && i.raw[2] <= 255 {
        i.field("VADDRA")?
    } else if i.field("NSA") == Some(0) && x != 255 {
        x + 1
    } else {
        return None;
    };
    let dst = i.field("VDATA")?;
    (dst + i.field("DMASK")?.count_ones() <= 256).then_some([x, y])
}

pub(in crate::lower) fn lod_2d_form(i: &Inst) -> bool {
    lod_coordinates(i).is_some()
}

fn query_lod(t: &mut Tx, i: &Inst, binding: u32) {
    let [x, y] = lod_coordinates(i).expect("proved IMAGE_GET_LOD coordinates");
    let lane = t.cu(0);
    let float = t.m.t_f32();
    let image = t.m.t_image([float, 1, 0, 0, 0, 1, 0]);
    let sampled = t.m.t_sampled_image(image);
    let resource = t.m.emit(op::LOAD, sampled, &[binding]);
    let uv = [x, y].map(|reg| {
        let bits = t.vreg(reg, lane);
        t.f(bits)
    });
    let pair = t.m.t_vec(float, 2);
    let coord = t.m.emit(op::COMPOSITE_CONSTRUCT, pair, &uv);
    let lod = t.m.emit(op::IMAGE_QUERY_LOD, pair, &[resource, coord]);
    let live = t.sreg(EXEC_LO);
    let live = t.nz(live);
    let first = i.field("VDATA").expect("proved LOD destination");
    let mask = i.field("DMASK").expect("proved LOD result mask");
    let mut dst = first;
    for channel in 0..2 {
        if mask & (1 << channel) != 0 {
            let value = t.m.emit(op::COMPOSITE_EXTRACT, float, &[lod, channel]);
            let value = t.u(value);
            let old = t.vreg(dst, lane);
            let value = t.sel(live, value, old);
            t.set_vreg(dst, lane, value);
            dst += 1;
        }
    }
}

fn load_2d(t: &mut Tx, i: &Inst, binding: u32) -> Res<()> {
    const IMAGE: u16 = 100;
    const IMAGE_FETCH: u16 = 95;
    const LOD: u32 = 2;
    let lane = t.cu(0);
    let [x, y] = load_2d_coordinates(i).expect("proved discard IMAGE_LOAD coordinates");
    let dst = i.raw[1] >> 8 & 255;
    let mask = i.raw[0] >> 8 & 15;
    let float = t.m.t_f32();
    let image = t.m.t_image([float, 1, 0, 0, 0, 1, 0]);
    let sampled = t.m.t_sampled_image(image);
    let live = t.sreg(EXEC_LO);
    let live = t.nz(live);
    t.when(live, |t| {
        let x = t.vreg(x, lane);
        let y = t.vreg(y, lane);
        let resource = t.m.emit(op::LOAD, sampled, &[binding]);
        let view = t.m.emit(IMAGE, image, &[resource]);
        let pair = t.m.t_vec(t.u32t, 2);
        let size = t.m.emit(op::IMAGE_QUERY_SIZE_LOD, pair, &[view, lane]);
        let width = t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[size, 0]);
        let height = t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[size, 1]);
        let valid_x = t.test(op::U_LESS_THAN, x, width);
        let valid_y = t.test(op::U_LESS_THAN, y, height);
        let in_bounds = t.and_b(valid_x, valid_y);
        for k in 0..mask.count_ones() {
            t.set_vreg(dst + k, lane, lane);
        }
        t.when(in_bounds, |t| {
            let pos = t.m.emit(op::COMPOSITE_CONSTRUCT, pair, &[x, y]);
            let rgba = t.m.t_vec(float, 4);
            let texel = t.m.emit(IMAGE_FETCH, rgba, &[view, pos, LOD, lane]);
            let mut reg = dst;
            for c in 0..4 {
                if mask & (1 << c) != 0 {
                    let channel = t.m.emit(op::COMPOSITE_EXTRACT, float, &[texel, c]);
                    let bits = t.u(channel);
                    t.set_vreg(reg, lane, bits);
                    reg += 1;
                }
            }
            Ok(())
        })
    })
}

fn sample_clz(t: &mut Tx, i: &Inst) -> Res<()> {
    const LOD: u32 = 2;
    let lane = t.cu(0);
    let [reference, x, y] = sample_clz_addresses(i).expect("proved discard IMAGE_SAMPLE_C_LZ");
    let dst = i.raw[1] >> 8 & 255;
    let float = t.m.t_f32();
    let image = t.m.t_image([float, 1, 1, 0, 0, 1, 0]);
    let sampled = t.m.t_sampled_image(image);
    let binding = if t.planes {
        let binding = bind_fetch(t, t.image_binding(), true);
        t.plane_image += 1;
        binding
    } else {
        t.sampler_var.expect("proved discard comparison sampler")
    };
    let live = t.sreg(EXEC_LO);
    let live = t.nz(live);
    t.when(live, |t| {
        let [reference, x, y] = [reference, x, y].map(|reg| {
            let bits = t.vreg(reg, lane);
            t.f(bits)
        });
        let pair = t.m.t_vec(float, 2);
        let xy = t.m.emit(op::COMPOSITE_CONSTRUCT, pair, &[x, y]);
        let resource = t.m.emit(op::LOAD, sampled, &[binding]);
        let zero = t.m.c_f32(0);
        let result = t.m.emit(
            op::IMAGE_SAMPLE_DREF_EXPLICIT_LOD,
            float,
            &[resource, xy, reference, LOD, zero],
        );
        let bits = t.u(result);
        t.set_vreg(dst, lane, bits);
        Ok(())
    })
}

mod execz;
pub(super) mod retirement;

#[derive(Clone, Copy)]
enum Packed {
    First(u32),
    Partial(u32),
}

struct Plan<'a> {
    body: &'a [Inst],
    exports: &'a [Inst],
    layout: Layout<'a>,
    null: usize,
    guard: Option<DiscardSnapshotGuard>,
    retirement: Option<retirement::Retirement>,
    shadow_words: u32,
    dead_partials: std::collections::BTreeSet<usize>,
}

impl<'a> Plan<'a> {
    fn new(p: &'a [Inst], options: &Options, snapshot: bool) -> Res<Self> {
        let null = null_tail(p)
            .ok_or_else(|| LowerError::Unsupported("pixel discard: null tail".into()))?;
        if p[null].name() != "EXP"
            && p[null].name()
                != if options.wave64 {
                    "S_MOV_B64"
                } else {
                    "S_MOV_B32"
                }
        {
            return stop("empty-path EXEC clear width");
        }
        let Some((end, done)) = p
            .get(..null)
            .and_then(|p| p.len().checked_sub(1).map(|n| (n, &p[n])))
        else {
            return stop("missing color/depth tail");
        };
        if done.name() != "S_ENDPGM" {
            return stop("missing color/depth end");
        }
        let first_export = p[..end]
            .iter()
            .rposition(|i| i.name() != "EXP")
            .map_or(0, |n| n + 1);
        let exports = &p[first_export..end];
        if snapshot {
            mrt_exports(exports, options.color_format).map_err(LowerError::Unsupported)?;
        }
        if exports.last().is_none_or(|i| i.field("DONE") != Some(1))
            || exports.iter().filter(|i| i.field("VM") == Some(1)).count() != 1
        {
            return stop("missing DONE or shared valid-mask export");
        }
        let mut targets = 0u16;
        for (n, i) in exports.iter().enumerate() {
            let Some(target @ 0..=8) = i.field("TGT") else {
                return unsupported(i, "pixel discard export target");
            };
            let channels = i.field("EN").unwrap_or(0);
            if !snapshot
                && matches!(options.color_format, 4 | 9)
                && target == 0
                && (1..15).contains(&channels)
            {
                return unsupported(i, "partial single-target discard export");
            }
            if channels == 0
                || target == 8 && channels != 1
                || targets & (1 << target) != 0
                || n + 1 != exports.len() && i.field("DONE") != Some(0)
            {
                return unsupported(i, "pixel discard export controls");
            }
            targets |= 1 << target;
        }
        let body = &p[..first_export];
        let layout = Layout::new(p)
            .ok_or_else(|| LowerError::Unsupported("pixel discard: layout".into()))?;
        let mut plan = Self {
            shadow_words: 0,
            dead_partials: Default::default(),
            retirement: retirement::Retirement::prove(p, body, &layout, options, snapshot)?,
            body,
            exports,
            layout,
            null,
            guard: if snapshot {
                pixel_discard_snapshot_guard(p, options.wave64)?
            } else {
                None
            },
        };
        plan.shadow_words = plan.check(options, snapshot)?;
        super::super::projection::prove_discard(
            p,
            options.wave64,
            null,
            options.user_sgprs,
            snapshot,
            plan.guard.as_ref(),
            plan.retirement.map(|r| r.exit),
        )
        .ok_or_else(|| {
            let reason = if plan.guard.is_some() {
                "pixel discard: conditional scalar or coverage dependencies"
            } else {
                "pixel discard: observable wave mask or nonuniform branch"
            };
            LowerError::Unsupported(reason.into())
        })?;
        Ok(plan)
    }

    fn check_descriptors(&self, wave_words: u32) -> Res<()> {
        let mut words = 0;
        for i in self.body.iter().rev() {
            if words != 0 && writes_descriptor(i, words, wave_words) {
                return unsupported(i, "pixel discard image descriptor overwritten before use");
            }
            words = words.max(match i.name() {
                "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ" | "IMAGE_SAMPLE_L" | "IMAGE_SAMPLE_B"
                | "IMAGE_SAMPLE_D" | "IMAGE_SAMPLE_C_LZ" | "IMAGE_GET_LOD" => 12,
                "IMAGE_LOAD" => 8,
                _ => 0,
            });
        }
        Ok(())
    }

    fn position_mask(&self, options: &Options) -> Res<usize> {
        if !options.wave64
            || options.color_format <= 15
            || options.dx10_clamp.is_none()
            || options.combined_sampler
        {
            return stop("position MRT requires wave64 and keyed clamp");
        }
        let Some(exit) = self.body.iter().position(|i| is_branch(i.name())) else {
            return stop("position MRT coverage exit");
        };
        let Some((mask, prefix)) = self.body[..exit].split_last() else {
            return stop("position MRT missing coverage reduction");
        };
        if mask.name() != "S_ANDN2_B64"
            || mask.field("SDST") != Some(super::VCC_LO)
            || mask.field("SSRC0") != Some(EXEC_LO)
            || mask.field("SSRC1") != Some(super::VCC_LO)
            || self.body[exit].name() != "S_CBRANCH_SCC0"
            || self.layout.target(exit) != Some(self.null)
        {
            return stop("position MRT needs EXEC minus VCC and SCC0 null exit");
        }
        let mut restored = false;
        for i in &self.body[exit + 1..] {
            match i.name() {
                "S_MOV_B64"
                    if !restored
                        && i.field("SDST") == Some(EXEC_LO)
                        && i.field("SSRC0") == Some(super::VCC_LO) =>
                {
                    restored = true;
                }
                "V_MOV_B32" | "V_CVT_PKRTZ_F16_F32" | "S_NOP" => (),
                _ => return unsupported(i, "position MRT survivor body"),
            }
        }
        if !restored {
            return stop("position MRT missing EXEC restore");
        }
        for i in prefix {
            match i.name() {
                "S_LOAD_DWORDX4"
                | "S_LOAD_DWORDX8"
                | "S_BUFFER_LOAD_DWORDX4"
                | "S_WAITCNT"
                | "S_INST_PREFETCH"
                | "S_NOP"
                | "V_MOV_B32"
                | "V_CVT_U32_F32"
                | "V_AND_B32"
                | "V_ASHRREV_I32"
                | "V_LSHL_ADD_U32"
                | "V_CMP_EQ_U32"
                | "V_CMP_GT_F32"
                | "V_CNDMASK_B32" => (),
                _ => return unsupported(i, "position MRT mask prefix"),
            }
        }
        Ok(exit - 1)
    }

    fn check(&mut self, options: &Options, snapshot: bool) -> Res<u32> {
        let mut narrowed = false;
        let mut whole = false;
        let mut coverage = 1u128 << EXEC_LO;
        let pair = if options.wave64 { 2 } else { 1 };
        if !snapshot {
            self.check_descriptors(pair)?;
        }
        let mov = if options.wave64 {
            "S_MOV_B64"
        } else {
            "S_MOV_B32"
        };
        let wqm = if options.wave64 {
            "S_WQM_B64"
        } else {
            "S_WQM_B32"
        };
        let andn = if options.wave64 {
            "S_ANDN2_B64"
        } else {
            "S_ANDN2_B32"
        };
        let mut helper_stale = [false; 256];
        let mut defined = [false; 256];
        let center = snapshot && options.ps_input_addr & 0x2000 != 0;
        let position_mask = (snapshot && options.ps_input_addr == 0x302)
            .then(|| self.position_mask(options))
            .transpose()?;
        let ancillary =
            super::super::PixelLaunch::new(options.ps_input_addr, options.ps_input_addr)
                .ok()
                .and_then(|layout| layout.vgpr(13))
                .map(|r| r as usize);
        let mut first = [None::<(usize, bool)>; 256];
        let mut packed = [None; 256];
        let mut expanded = false;
        let mut packed_params = 0u32;
        let mut smooth = 0u32;
        let mut flat = 0u32;

        let primitive = self
            .body
            .iter()
            .position(|i| !before_primitive(i, options.user_sgprs));
        let mut bary = [true; 2];
        let incoming = if position_mask.is_some() {
            defined[2..4].fill(true);
            0
        } else if center {
            4
        } else if options.ps_input_addr == 1 << 8 {
            1
        } else {
            2 * options.ps_input_addr.count_ones()
        };
        defined[..incoming as usize].fill(true);
        if center {
            defined[..2].fill(false);
        }
        let mut regions = vec![(self.body.len(), [true; 256])];
        if self
            .body
            .iter()
            .any(|i| matches!(i.name(), "IMAGE_SAMPLE_L" | "IMAGE_SAMPLE_B"))
            && self.body.iter().any(|i| {
                sample_lz_volume(i) || sample_lz_array(i) || !snapshot && i.name() == "IMAGE_LOAD"
            })
        {
            return stop("needs separate level or bias descriptor linkage");
        }
        if !snapshot && self.body.iter().any(sample_lz_format) && self.body.iter().any(load_2d_form)
        {
            return stop("needs mixed IMAGE_LOAD and IMAGE_SAMPLE_LZ linkage");
        }
        if snapshot && self.body.iter().any(sample_lz_array) {
            return stop("needs 2D-array snapshot image linkage");
        }
        if self.body.iter().any(sample_lz_array)
            && self.body.iter().any(|i| {
                matches!(i.name(), "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ") && !sample_lz_array(i)
            })
        {
            return stop("needs mixed 2D and 2D-array sample linkage");
        }
        if self.body.iter().any(sample_lz_volume) {
            if snapshot {
                return stop("needs 3D snapshot sample linkage");
            }
            if self.body.iter().any(|i| {
                matches!(i.name(), "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ") && !sample_lz_volume(i)
            }) {
                return stop("needs mixed 2D and 3D sample linkage");
            }
        }
        if !snapshot
            && let Some(grad) = self.body.iter().find(|i| i.name() == "IMAGE_SAMPLE_D")
            && self.body.iter().any(|i| {
                i.name() == "IMAGE_LOAD"
                    || i.name().starts_with("IMAGE_SAMPLE") && i.field("DIM") != grad.field("DIM")
            })
        {
            return stop("needs separate IMAGE_SAMPLE_D descriptor linkage");
        }
        if self.body.iter().any(|i| i.name() == "IMAGE_GET_LOD") {
            if self.body.iter().any(|i| {
                sample_lz_array(i)
                    || sample_lz_volume(i)
                    || i.name() == "IMAGE_SAMPLE_D" && i.field("DIM") != Some(1)
            }) {
                return stop("needs separate IMAGE_GET_LOD descriptor linkage");
            }
            if !snapshot && !matches!(options.ps_input_addr, 0 | 0x100) {
                return stop("IMAGE_GET_LOD needs proven quad input launch");
            }
            if self.body.iter().any(|i| i.name() == "IMAGE_LOAD") {
                return stop("needs mixed IMAGE_LOAD and IMAGE_GET_LOD linkage");
            }
        }
        if !snapshot
            && self.body.iter().any(|i| i.name() == "IMAGE_SAMPLE_C_LZ")
            && self
                .body
                .iter()
                .any(|i| i.name().starts_with("IMAGE_") && i.name() != "IMAGE_SAMPLE_C_LZ")
        {
            return stop("needs mixed IMAGE_SAMPLE_C_LZ linkage");
        }
        let mut temporary = None;
        let mut exits = 0;
        let mut snapshot_words = 0;
        let mut images = 0;
        let mut branched = false;
        let mut pending_scalar = 0u128;
        let mut lod_pending = std::collections::BTreeMap::<usize, u128>::new();
        for (k, i) in self.body.iter().enumerate() {
            if snapshot {
                if let Some(pending) = lod_pending.remove(&k) {
                    pending_scalar |= pending;
                }
                let encoding = i.encoding().name;
                if is_branch(i.name()) {
                    branched = true;
                }
                if pending_scalar != 0 && matches!(i.name(), "S_WAITCNT") && i.raw[0] & 0x3f00 == 0
                {
                    pending_scalar = 0;
                }
                if pending_scalar != 0
                    && encoding != "ENC_SMEM"
                    && !matches!(i.name(), "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ")
                    && !matches!(i.name(), "S_WAITCNT" | "S_NOP" | "S_INST_PREFETCH")
                    && !(i.name() == "S_CBRANCH_SCC0"
                        && self.layout.target(k) == Some(self.null)
                        && regions.len() == 1
                        && lod_pending.is_empty()
                        && k > 0
                        && self.body[k - 1].name() == "S_ANDN2_B64"
                        && super::projected_proof::independent_of_loads(
                            &self.body[k - 1],
                            pending_scalar,
                        ))
                    && !super::projected_proof::independent_of_loads(i, pending_scalar)
                {
                    return unsupported(i, "pixel discard snapshot scalar wait");
                }
                if encoding.contains("MIMG") {
                    images += 1;
                    if images > MAX_SNAPSHOT_IMAGES {
                        return stop("snapshot image limit");
                    }
                }
                if branched
                    && self.guard.is_none()
                    && (encoding == "ENC_SMEM" || encoding.contains("MIMG"))
                {
                    return unsupported(i, "pixel discard branch-dependent snapshot read");
                }
            }
            while regions.last().is_some_and(|&(end, _)| end == k) {
                if center && first.iter().any(Option::is_some) {
                    return stop("snapshot join splits interpolation");
                }
                let (_, prior) = regions.pop().expect("bounded region");
                for (reg, prior) in defined.iter_mut().zip(prior) {
                    *reg &= prior;
                }
            }
            let mut record_load = || {
                let (d, n) = Tx::pixel_snapshot_span(i)?;
                let array = self.guard.as_ref().and_then(|g| g.loop_array);
                let count = array
                    .filter(|&(site, _)| site == k)
                    .map_or(n, |(_, count)| count);
                let limit = if array.is_some() {
                    128
                } else {
                    MAX_SNAPSHOT_WORDS
                };
                let vcc_root = d == super::VCC_LO
                    && i.name() == "S_LOAD_DWORDX2"
                    && !branched
                    && self.body.get(k + 1).is_some_and(|wait| {
                        wait.name() == "S_WAITCNT" && wait.raw[0] & 0x3f00 == 0
                    });
                let vcc_word = vcc_word_load(i, d, self.guard.as_ref());
                let data = options.wave64
                    && vcc_data_load(i, d)
                    && (i.name() != "S_LOAD_DWORD" || !branched)
                    && super::projected_proof::loaded_vcc_data(self.body, &self.layout, k, n);
                if d + n > super::VCC_LO && !(vcc_root || vcc_word || data)
                    || clobbers_live(coverage, d, pair, n)
                    || snapshot_words + count > limit
                {
                    return unsupported(i, "pixel discard snapshot scalar destination");
                }
                snapshot_words += count;
                pending_scalar |= ((1u128 << n) - 1) << d;
                Ok(())
            };
            if let Some(r) = self.retirement.filter(|r| (r.head..=r.latch).contains(&k)) {
                if whole || coverage & (1 << r.saved) == 0 || regions.len() != 1 {
                    return stop("discard loop coverage");
                }
                if i.encoding().name == "ENC_SMEM" {
                    record_load()?;
                }
                if i.name().starts_with("V_") {
                    if i.field("VDST").is_some_and(|v| !defined[v as usize]) {
                        return stop("discard loop undefined inactive destination");
                    }
                    check_vector(i, &mut defined, ancillary)?;
                }
                if i.name() == andn {
                    narrowed = true;
                    coverage = 1 << r.saved;
                }
                continue;
            }
            if let Some((join, before, exact, quad, prior)) = temporary
                && k == join
            {
                coverage = before;
                narrowed = exact;
                whole = quad;
                defined = prior;
                temporary = None;
                continue;
            }
            let scatter = i.encoding().name;
            let source = i.field("SSRC0").unwrap_or(255);
            let dest = i.field("SDST").unwrap_or(255);
            let live_source = source < 128 && coverage & (1 << source) != 0;
            let saved_exit = i.name() == andn
                && options.wave64
                && whole
                && dest == source
                && k + 1 < regions.last().expect("body region").0
                && self.body[k + 1].name() == "S_CBRANCH_SCC0"
                && self.layout.target(k + 1) == Some(self.null);
            let save_dest = position_mask == Some(k)
                || dest < super::VCC_LO
                    && dest.is_multiple_of(pair)
                    && (dest >= options.user_sgprs
                        || snapshot && i.name() == mov && source == EXEC_LO
                        || snapshot && saved_exit && i.field("SSRC1") == Some(super::VCC_LO));
            if matches!(i.name(), "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16") {
                if !center || !whole || !expanded || regions.len() != 1 || temporary.is_some() {
                    return stop("snapshot FP16 needs whole-quad expansion after saved exit");
                }
                let [w, z, ..] = i.raw;
                let dst = (w & 255) as usize;
                let key = z & 511;
                let attr = z & 63;
                if !(2..8).contains(&attr) || (flat | smooth) & (1 << attr) != 0 {
                    return stop("snapshot FP16 needs separate packed parameter");
                }
                packed_params |= 1 << attr;
                let second = i.name() == "V_INTERP_P2_F16";
                if !bary[usize::from(second)] {
                    return unsupported(
                        i,
                        if second {
                            "snapshot overwritten J"
                        } else {
                            "snapshot overwritten I"
                        },
                    );
                }
                if first[dst].is_some() {
                    return stop("snapshot FP16 pending destination");
                }
                if dst < 2 {
                    bary[dst] = false;
                }
                if ancillary == Some(dst) && second && !defined[dst] {
                    return stop("snapshot FP16 partial ANCILLARY destination");
                }
                if i.name() == "V_INTERP_P1LL_F16" {
                    defined[dst] = true;
                    packed[dst] = Some(Packed::First(key));
                } else {
                    let src = (z >> 18 & 255) as usize;
                    if !matches!(packed[src], Some(Packed::First(x)) if x == key) {
                        return stop(
                            "snapshot FP16 needs matching P1LL attribute, channel and half",
                        );
                    }
                    let half = w >> 14 & 1;
                    defined[dst] |= matches!(packed[dst], Some(Packed::Partial(h)) if h != half);
                    packed[dst] = (!defined[dst]).then_some(Packed::Partial(half));
                }
                continue;
            }
            if center {
                if primitive == Some(k) || dest == 124 {
                    if primitive != Some(k) || i.raw[0] != 0xbefc0300 | options.user_sgprs {
                        return stop("snapshot primitive mask");
                    }
                    continue;
                }
                if i.name().starts_with("V_INTERP_") && scatter != "ENC_VINTRP" {
                    return unsupported(i, "snapshot interpolation encoding");
                }
                if scatter == "ENC_VINTRP" {
                    let second = i.name() == "V_INTERP_P2_F32";
                    let dst = (i.raw[0] >> 18 & 255) as usize;
                    let channel = i.raw[0] >> 8 & 255;
                    if channel >= 31 * 4 {
                        return stop("snapshot interpolation attribute");
                    }
                    let attr = 1u32 << (channel / 4);
                    if i.name() == "V_INTERP_MOV_F32" {
                        if narrowed && (!whole || !expanded || temporary.is_some())
                            || regions.len() != 1
                            || i.raw[0] & 255 != 2
                            || dst < 2 && !narrowed
                            || first[dst].is_some()
                        {
                            return unsupported(i, "snapshot flat P0");
                        }
                        flat |= attr;
                        if flat & (smooth | packed_params) != 0 {
                            return stop("snapshot mixed interpolation on one attribute");
                        }
                        if dst < 2 {
                            bary[dst] = false;
                        }
                        packed[dst] = None;
                        defined[dst] = true;
                        continue;
                    }
                    smooth |= attr;
                    if (flat | packed_params) & smooth != 0 {
                        return stop("snapshot mixed interpolation on one attribute");
                    }
                    if narrowed && !bary[usize::from(second)] {
                        return unsupported(
                            i,
                            if second {
                                "snapshot overwritten J"
                            } else {
                                "snapshot overwritten I"
                            },
                        );
                    }
                    if narrowed && (!expanded || !whole || regions.len() != 1)
                        || !matches!(i.name(), "V_INTERP_P1_F32" | "V_INTERP_P2_F32")
                        || i.raw[0] & 255 != u32::from(second)
                        || !bary[usize::from(second)]
                        || first[dst].map(|(site, _)| self.body[site].raw[0] >> 8 & 255)
                            != second.then_some(channel)
                        || dst < 2
                    {
                        return unsupported(i, "pixel discard perspective center pair");
                    }
                    packed[dst] = None;
                    first[dst] = (!second).then_some((k, whole));
                    defined[dst] = second;

                    continue;
                }
                if expanded
                    && (dest == EXEC_LO || i.name() == andn || i.name().starts_with("V_CMPX_"))
                    && first.iter().any(Option::is_some)
                {
                    return stop("snapshot mask change splits interpolation");
                }
                if is_branch(i.name()) {
                    if first.iter().any(Option::is_some) {
                        return stop("snapshot branch splits interpolation");
                    }
                    expanded = false;
                }
                let writes = if scatter.contains("MIMG") {
                    Some((i.raw[1] >> 8 & 255, (i.raw[0] & 0xf00).count_ones()))
                } else if !i.name().starts_with("V_CMP") {
                    i.field("VDST").map(|dst| {
                        (
                            dst,
                            i.op()
                                .operands
                                .iter()
                                .filter(|o| o.output && o.field == Some("VDST"))
                                .map(|o| u32::from(o.bits).div_ceil(32))
                                .max()
                                .unwrap_or(1),
                        )
                    })
                } else {
                    None
                };
                if let Some((dst, n)) = writes {
                    for r in dst..(dst + n).min(256) {
                        packed[r as usize] = None;
                        if let Some((site, full)) = first[r as usize].take() {
                            if !full
                                || branched
                                || narrowed
                                || !whole
                                || ancillary == Some(r as usize)
                                || self.body[site + 1..k]
                                    .iter()
                                    .any(|op| op.field("SDST") == Some(EXEC_LO))
                                || i.name() != "V_MOV_B32"
                                || scatter != "ENC_VOP1"
                                || i.raw[0] & 511 >= 256
                            {
                                return stop("snapshot overwritten P1");
                            }
                            self.dead_partials.insert(site);
                        }
                        if r < 2 {
                            bary[r as usize] = false;
                        }
                    }
                }
            }
            match i.name() {
                "S_CBRANCH_EXECZ"
                    if narrowed
                        && !whole
                        && coverage & (1 << EXEC_LO) != 0
                        && self.layout.target(k) == Some(self.null) =>
                {
                    exits += 1
                }
                "S_CBRANCH_EXECZ" if temporary.is_some() => {}
                "S_CBRANCH_SCC0" if self.layout.target(k) == Some(self.null) => {
                    if !narrowed
                        || regions.len() != 1 && self.guard.is_none()
                        || k == 0
                        || self.body[k - 1].name() != andn
                        || self.body[k - 1]
                            .field("SDST")
                            .is_none_or(|r| r >= 128 || coverage != 1 << r)
                    {
                        return unsupported(
                            i,
                            "pixel discard SCC does not describe saved coverage",
                        );
                    }
                    exits += 1;
                }
                "S_MOV_B32" if snapshot && dest == 124 => return stop("snapshot unexpected M0"),
                name if name == mov && live_source && (dest == EXEC_LO || save_dest) => {
                    if regions.len() != 1 {
                        return unsupported(
                            i,
                            "pixel discard conditional coverage save or restore",
                        );
                    }
                    coverage |= 1 << dest;
                    if dest == EXEC_LO {
                        whole = false;
                    }
                }
                name if name == wqm && live_source && dest == EXEC_LO => {
                    if regions.len() != 1 || coverage & !(1 << EXEC_LO) == 0 {
                        return unsupported(
                            i,
                            "pixel discard whole-quad execution without saved coverage",
                        );
                    }
                    coverage &= !(1 << EXEC_LO);
                    expanded = narrowed
                        && k > 0
                        && self.body[k - 1].name() == "S_CBRANCH_SCC0"
                        && self.layout.target(k - 1) == Some(self.null);
                    packed.fill(None);
                    whole = true;
                }
                name if name == andn && live_source && (dest == EXEC_LO || save_dest) => {
                    let guarded = saved_exit && self.guard.is_some();
                    if regions.len() != 1 && !guarded || dest == EXEC_LO && whole {
                        return unsupported(i, "pixel discard ambiguous coverage reduction");
                    }
                    expanded = false;
                    coverage = 1 << dest;
                    narrowed = true;
                }
                "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ"
                    if !narrowed
                        && self
                            .guard
                            .as_ref()
                            .is_some_and(|g| g.bypasses.contains_key(&k)) =>
                {
                    let join = self
                        .layout
                        .target(k)
                        .filter(|&j| j <= self.body.len())
                        .ok_or_else(|| LowerError::Unsupported("snapshot LOD join".into()))?;
                    let last = &self.body[join - 1];
                    if lod_sub(last) && !last.field("VDST").is_some_and(|r| defined[r as usize]) {
                        return stop("undefined LOD subtraction bypass");
                    }
                    if pending_scalar != 0 {
                        if join == self.body.len() {
                            return stop("snapshot LOD bypass needs scalar wait");
                        }
                        *lod_pending.entry(join).or_default() |= pending_scalar;
                    }
                    regions.push((join, defined));
                }
                "S_BRANCH"
                    if self
                        .guard
                        .as_ref()
                        .is_some_and(|g| g.alternatives.contains_key(&k)) =>
                {
                    let (end, other) = regions.last_mut().expect("alternative region");
                    if *end != k + 1 || pending_scalar != 0 {
                        return stop("snapshot alternative needs matching wait and join");
                    }
                    *end = self.layout.target(k).expect("proved alternative");
                    std::mem::swap(other, &mut defined);
                }
                "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" => {
                    let Some(join) = self.layout.target(k).filter(|&j| {
                        j > k && j <= regions.last().expect("body region").0 && regions.len() < 64
                    }) else {
                        return unsupported(i, "pixel discard needs a forward uniform region");
                    };
                    regions.push((join, defined));
                }
                _ if snapshot && scatter == "ENC_SMEM" => record_load()?,
                "IMAGE_LOAD" => {
                    let Some([x, y]) = load_2d_coordinates(i) else {
                        return unsupported(i, "pixel discard IMAGE_LOAD controls");
                    };
                    let [x, y] = [x as usize, y as usize];
                    let dst = (i.raw[1] >> 8 & 255) as usize;
                    let count = (i.raw[0] & 0xf00).count_ones() as usize;
                    if !snapshot
                        && (options.combined_sampler
                            || options.user_sgprs < 8
                            || i.field("SRSRC") != Some(0))
                    {
                        return unsupported(i, "pixel discard IMAGE_LOAD descriptor linkage");
                    }
                    if self
                        .body
                        .get(k + 1)
                        .is_none_or(|wait| wait.raw[0] != 0xbf8c3f70)
                    {
                        return unsupported(i, "pixel discard IMAGE_LOAD wait");
                    }
                    if !defined[x] || !defined[y] {
                        return unsupported(i, "pixel discard uninitialized VGPR coordinates");
                    }
                    if whole && (helper_stale[x] || helper_stale[y]) {
                        return unsupported(i, "pixel discard IMAGE_LOAD masked coordinate write");
                    }
                    defined[dst..dst + count].fill(true);
                    helper_stale[dst..dst + count]
                        .iter_mut()
                        .for_each(|x| *x |= narrowed && !whole);
                }
                "IMAGE_SAMPLE_C_LZ" => {
                    let Some(addresses) = sample_clz_addresses(i) else {
                        return unsupported(i, "pixel discard IMAGE_SAMPLE_C_LZ operand support");
                    };
                    if !options.combined_sampler
                        || !snapshot && (options.user_sgprs < 12 || i.raw[1] >> 16 != 0x40)
                        || snapshot && i.raw[1] >> 26 != 0
                    {
                        return unsupported(
                            i,
                            "pixel discard IMAGE_SAMPLE_C_LZ descriptor linkage",
                        );
                    }
                    if self
                        .body
                        .get(k + 1)
                        .is_none_or(|wait| wait.raw[0] != 0xbf8c3f70)
                    {
                        return unsupported(i, "pixel discard IMAGE_SAMPLE_C_LZ wait");
                    }
                    let regs = addresses.map(|r| r as usize);
                    if !regs.iter().all(|&r| defined[r]) {
                        return unsupported(
                            i,
                            "pixel discard IMAGE_SAMPLE_C_LZ uninitialized VGPR source",
                        );
                    }
                    let stale = regs.iter().any(|&r| helper_stale[r]);
                    let dst = (i.raw[1] >> 8 & 255) as usize;
                    defined[dst] = true;
                    helper_stale[dst] |= stale || narrowed && !whole;
                }
                "IMAGE_SAMPLE_L" | "IMAGE_SAMPLE_B" | "IMAGE_SAMPLE_D" => {
                    if i.name() == "IMAGE_SAMPLE_B" && (!whole || regions.len() != 1) {
                        return unsupported(i, "pixel discard bias requires uniform whole quads");
                    }
                    let regs = if i.name() == "IMAGE_SAMPLE_D" {
                        gradient_regs(i)
                    } else {
                        level_or_bias_regs(i).map(Vec::from)
                    };
                    let Some(regs) = regs else {
                        return unsupported(i, "pixel discard gradient, bias or level operands");
                    };
                    let dst = (i.raw[1] >> 8 & 255) as usize;
                    let count = (i.raw[0] & 0xf00).count_ones() as usize;
                    if !options.combined_sampler
                        || !snapshot && (options.user_sgprs < 12 || i.raw[1] >> 16 != 0x40)
                        || dst + count > 256
                        || self.body.get(k + 1).is_none_or(|i| i.raw[0] != 0xbf8c3f70)
                    {
                        return unsupported(
                            i,
                            "pixel discard gradient, bias or level sampler, destination or wait",
                        );
                    }
                    if regs.iter().any(|&r| !defined[r as usize]) {
                        return unsupported(
                            i,
                            "pixel discard uninitialized gradient or coordinate",
                        );
                    }
                    if whole && regs.iter().any(|&r| helper_stale[r as usize]) {
                        return unsupported(i, "pixel discard masked gradient or coordinate");
                    }
                    defined[dst..dst + count].fill(true);
                    helper_stale[dst..dst + count]
                        .iter_mut()
                        .for_each(|x| *x |= narrowed && !whole);
                }
                "IMAGE_GET_LOD" => {
                    let Some([x, y]) = lod_coordinates(i) else {
                        return unsupported(i, "pixel discard IMAGE_GET_LOD controls");
                    };
                    if !options.combined_sampler
                        || !snapshot && (options.user_sgprs < 12 || i.raw[1] >> 16 != 0x40)
                        || snapshot && i.raw[1] >> 26 != 0
                    {
                        return unsupported(i, "pixel discard IMAGE_GET_LOD direct descriptor");
                    }
                    if self
                        .body
                        .get(k + 1)
                        .is_none_or(|wait| wait.raw[0] != 0xbf8c3f70)
                    {
                        return unsupported(i, "pixel discard IMAGE_GET_LOD wait");
                    }
                    let [x, y] = [x as usize, y as usize];
                    if !defined[x] || !defined[y] {
                        return unsupported(
                            i,
                            "pixel discard IMAGE_GET_LOD uninitialized coordinates",
                        );
                    }
                    if helper_stale[x] || helper_stale[y] {
                        return unsupported(
                            i,
                            "pixel discard IMAGE_GET_LOD masked coordinate write",
                        );
                    }
                    let dst = (i.raw[1] >> 8 & 255) as usize;
                    let count = (i.raw[0] & 0xf00).count_ones() as usize;
                    defined[dst..dst + count].fill(true);
                    if narrowed && !whole {
                        helper_stale[dst..dst + count].fill(true);
                    }
                }
                "IMAGE_SAMPLE" | "IMAGE_SAMPLE_LZ" => {
                    let explicit_zero = i.name() == "IMAGE_SAMPLE_LZ";
                    if explicit_zero && !sample_lz_format(i) {
                        return unsupported(i, "pixel discard level-zero sample operands");
                    }
                    let addr = (i.raw[1] & 255) as usize;
                    let y = i.field("VADDRA").map_or(addr + 1, |reg| reg as usize);
                    if snapshot && sample_lz_array(i) && i.field("NSA") == Some(1) {
                        return unsupported(
                            i,
                            "pixel discard needs 2D-array snapshot sample linkage",
                        );
                    }
                    let z = i.field("VADDRB").map_or(addr + 2, |reg| reg as usize);
                    let coords = [addr, y, z];
                    let xyz = sample_lz_array(i) || sample_lz_volume(i);
                    let coords = &coords[..if xyz { 3 } else { 2 }];
                    let dst = (i.raw[1] >> 8 & 255) as usize;
                    let count = (i.raw[0] & 0xf00).count_ones() as usize;
                    if !options.combined_sampler
                        || !snapshot && (options.user_sgprs < 12 || i.raw[1] >> 16 != 0x40)
                        || snapshot && i.raw[1] >> 26 != 0
                        || !explicit_zero && i.raw[0] & !0xf01 != 0xf0800008
                        || count == 0
                        || dst + count > 256
                        || coords.iter().any(|&reg| reg >= defined.len())
                        || (!snapshot || explicit_zero)
                            && self.body.get(k + 1).is_none_or(|i| i.raw[0] != 0xbf8c3f70)
                    {
                        return unsupported(i, "pixel discard direct sampler, coordinates or wait");
                    }
                    if snapshot && !explicit_zero {
                        sample_wait(&self.body[k + 1..], dst, count)?;
                    }
                    let stale = coords.iter().any(|&reg| helper_stale[reg]);
                    if !explicit_zero && stale {
                        return unsupported(
                            i,
                            "pixel discard derivative uses a masked coordinate write",
                        );
                    }
                    if coords.iter().any(|&reg| !defined[reg]) {
                        return unsupported(i, "pixel discard uninitialized VGPR coordinates");
                    }
                    defined[dst..dst + count].fill(true);
                    helper_stale[dst..dst + count]
                        .iter_mut()
                        .for_each(|x| *x |= stale || narrowed && !whole);
                }
                _ if scatter.contains("VOP") && !scatter.contains("DPP") => {
                    check_vector(i, &mut defined, ancillary)?;
                    if i.name().starts_with("V_CMPX_") {
                        if temporary.is_none()
                            && let Some(guard) = &self.guard
                            && k + 1 < guard.exit
                            && self.body[k + 1].name() == "S_CBRANCH_EXECZ"
                            && let Some(join) =
                                self.layout.target(k + 1).filter(|&j| j < guard.exit)
                        {
                            temporary = Some((join, coverage, narrowed, whole, defined));
                            whole = false;
                            coverage = 1 << EXEC_LO;
                        }
                        if whole || coverage & (1 << EXEC_LO) == 0 {
                            return unsupported(i, "pixel discard CMPX outside exact coverage");
                        }
                        narrowed = true;
                        coverage = 1 << EXEC_LO;
                    } else if i
                        .field("SDST")
                        .is_some_and(|d| d >= EXEC_LO || clobbers_live(coverage, d, pair, pair))
                        || i.name().starts_with("V_CMP_")
                            && i.field("VDST").is_some_and(|d| {
                                d >= EXEC_LO || clobbers_live(coverage, d, pair, pair)
                            })
                    {
                        return unsupported(
                            i,
                            "pixel discard unexpected EXEC or saved coverage write",
                        );
                    }
                    if narrowed && !whole && !i.name().starts_with("V_CMP") {
                        helper_stale.fill(true);
                    }
                }
                _ if scatter.contains("SOP")
                    && !is_branch(i.name())
                    && !matches!(i.name(), "S_ENDPGM" | "S_TRAP")
                    && !i.name().contains("EXEC")
                    && !i.name().starts_with("S_WQM_")
                    && i.field("SDST").is_none_or(|d| {
                        d < EXEC_LO
                            && !clobbers_live(
                                coverage,
                                d,
                                pair,
                                if i.name().ends_with("64") { 2 } else { 1 },
                            )
                    }) => {}
                _ => return unsupported(i, "pixel discard body"),
            }
        }
        if center && first.iter().any(Option::is_some) {
            return stop("snapshot incomplete interpolation");
        }
        if snapshot
            && (snapshot_words == 0
                || pending_scalar != 0
                || options.combined_sampler != (images != 0))
        {
            return stop("incomplete pixel snapshot");
        }
        if !narrowed || exits == 0 || whole || coverage & (1 << EXEC_LO) == 0 {
            return stop("missing exact coverage or empty-wave tail");
        }
        for (_, prior) in regions {
            for (reg, prior) in defined.iter_mut().zip(prior) {
                *reg &= prior;
            }
        }
        for i in self.exports {
            let channels = i.field("EN").unwrap_or(0);
            for c in 0..4 {
                if channels & (1 << c) == 0 {
                    continue;
                }
                let word = if i.field("COMPR") == Some(1) {
                    c / 2
                } else {
                    c
                };
                let reg = (i.raw[1] >> (8 * word)) as u8;
                if !defined[reg as usize] {
                    if ancillary == Some(reg as usize) {
                        return stop("snapshot raw ANCILLARY export");
                    }
                    return unsupported(i, "pixel discard uninitialized VGPR export");
                }
            }
        }
        Ok(if images > 4 {
            snapshot_words
        } else {
            snapshot_words.max(128)
        })
    }

    fn emit_body(
        &self,
        t: &mut Tx,
        start: usize,
        end: usize,
        shadow: &mut Option<(u32, u32)>,
    ) -> Res<()> {
        let mut k = start;
        while k < end {
            if let Some(r) = self.retirement.filter(|r| r.head == k) {
                let array = self.guard.as_ref().and_then(|g| g.loop_array);
                r.emit(t, self.body, shadow, array)?;
                k = r.latch + 1;
                continue;
            }
            if self.dead_partials.contains(&k) {
                k += 1;
                continue;
            }
            let i = &self.body[k];
            if i.encoding().name == "ENC_SMEM"
                && let Some((binding, offset)) = shadow.as_mut()
            {
                t.pixel_snapshot_load(i, *binding, offset)?;
                k += 1;
                continue;
            }
            match i.name() {
                "S_MOV_B32" if shadow.is_some() && i.field("SDST") == Some(124) => (),
                "S_CBRANCH_EXECZ" => (),
                "S_CBRANCH_SCC0" if self.layout.target(k) == Some(self.null) => (),
                "S_WQM_B32" | "S_WQM_B64" => {
                    let one = t.cu(1);
                    t.set_sreg(EXEC_LO, one);
                }
                "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CBRANCH_VCCZ" | "S_CBRANCH_VCCNZ" => {
                    let join = self.layout.target(k).expect("proved forward region");
                    let skip = t.branch_cond(i)?;
                    let take = t.not_b(skip);
                    if let Some(&end) = self
                        .guard
                        .as_ref()
                        .and_then(|g| g.alternatives.get(&(join - 1)))
                    {
                        t.when(take, |t| self.emit_body(t, k + 1, join - 1, shadow))?;
                        t.when(skip, |t| self.emit_body(t, join, end, shadow))?;
                        k = end;
                    } else {
                        t.when(take, |t| self.emit_body(t, k + 1, join, shadow))?;
                        k = join;
                    }
                    continue;
                }
                "IMAGE_LOAD" | "IMAGE_GET_LOD" => {
                    let binding = if shadow.is_some() {
                        let binding = bind_fetch(t, t.image_binding(), false);
                        t.plane_image += 1;
                        binding
                    } else {
                        t.sampler_var.expect("proved discard IMAGE_LOAD binding")
                    };
                    if i.name() == "IMAGE_GET_LOD" {
                        query_lod(t, i, binding);
                    } else {
                        load_2d(t, i, binding)?;
                    }
                }
                "V_RCP_F32"
                    if shadow.is_some()
                        && i.encoding().name == "ENC_VOP1"
                        && matches!(i.field("SRC0"), Some(256..=511)) =>
                {
                    t.snapshot_rcp = true;
                    t.inst(i)?;
                    t.snapshot_rcp = false;
                }
                "V_FMA_MIX_F32" if shadow.is_some() => t.pixel_mix(i)?,
                "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16" => t.interpolate_half(i)?,
                "IMAGE_SAMPLE_B" => t.sample_single_level(i)?,
                "IMAGE_SAMPLE_L" => {
                    let exec = t.sreg(EXEC_LO);
                    let live = t.nz(exec);
                    t.when(live, |t| t.sample_single_level(i))?;
                }
                "IMAGE_SAMPLE_D" => {
                    let live = t.sreg(EXEC_LO);
                    let live = t.nz(live);
                    let regs = gradient_regs(i).expect("proved gradient operands");
                    t.when(live, |t| t.sample_with_gradients(i, true, Some(&regs)))?;
                }
                "IMAGE_SAMPLE_LZ" if sample_lz_array(i) => {
                    t.sample_single_level_with_array(i, true)?
                }
                "IMAGE_SAMPLE_C_LZ" => sample_clz(t, i)?,
                _ => t.inst(i)?,
            }
            k += 1;
        }
        Ok(())
    }
}

pub(super) fn bind_fetch(t: &mut Tx, slot: u32, depth: bool) -> u32 {
    let float = t.m.t_f32();
    let image = t.m.t_image([float, 1, u32::from(depth), 0, 0, 1, 0]);
    let sampled = t.m.t_sampled_image(image);
    let binding = t.io_var(0, sampled, None, None);
    t.m.deco(binding, DECO_DESCRIPTOR_SET, &[1]);
    t.m.deco(binding, DECO_BINDING, &[slot]);
    binding
}

pub(in crate::lower) fn lower(p: &[Inst], options: &Options) -> Res<Vec<u32>> {
    emit(p, options, false)
}

pub(in crate::lower) fn lower_snapshot(p: &[Inst], options: &Options) -> Res<Vec<u32>> {
    emit(p, options, true)
}

pub(super) fn kill_inactive(t: &mut Tx) {
    let live = t.sreg(EXEC_LO);
    let reject = t.testk(op::I_EQUAL, live, 0);
    let [kill, commit] = [(); 2].map(|_| t.m.id());
    t.m.emit_void(op::SELECTION_MERGE, &[commit, 0]);
    t.m.emit_void(op::BRANCH_CONDITIONAL, &[reject, kill, commit]);
    t.m.emit_void(op::LABEL, &[kill]);
    t.m.emit_void(op::KILL, &[]);
    t.m.emit_void(op::LABEL, &[commit]);
}

fn emit(p: &[Inst], options: &Options, snapshot: bool) -> Res<Vec<u32>> {
    let plan = Plan::new(p, options, snapshot)?;
    let mut t = Tx::new(options);
    t.projected_masks = true;
    t.discard_ballots = plan.guard.as_ref().is_some_and(|g| !g.ballots.is_empty());
    t.position_discard = options.ps_input_addr == 1 << 8;
    t.point = snapshot && options.ps_input_addr == 0x302;
    t.flush = options.float_mode == 0xc0;
    t.native_flush = t.flush && options.native_f32_flush;
    t.combined_sampler = options.combined_sampler;
    if plan
        .body
        .iter()
        .any(|i| matches!(i.name(), "IMAGE_LOAD" | "IMAGE_GET_LOD"))
    {
        const CAP_IMAGE_QUERY: u32 = 50;
        inst(&mut t.m.caps, op::CAPABILITY, &[CAP_IMAGE_QUERY]);
        if !snapshot {
            t.sampler_var = Some(bind_fetch(&mut t, 3, false));
        }
    } else if !snapshot && plan.body.iter().any(|i| i.name() == "IMAGE_SAMPLE_C_LZ") {
        t.sampler_var = Some(bind_fetch(&mut t, 3, true));
    }
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    if snapshot && options.ps_input_addr & 0x2000 != 0 {
        let mut launch = options.clone();
        launch.ps_input_addr = 0x302;
        for i in plan.body.iter().filter(|i| i.name() == "V_INTERP_MOV_F32") {
            t.flat_params |= 1 << (i.raw[0] >> 10 & 63);
        }
        t.point = !plan
            .body
            .iter()
            .any(|i| matches!(i.name(), "V_INTERP_P2_F32" | "V_INTERP_P1LL_F16"));
        t.graphics_inputs(&launch)?;
        t.point = false;
        let zero = t.cu(0);
        let ancillary =
            super::super::PixelLaunch::new(options.ps_input_addr, options.ps_input_addr)
                .ok()
                .and_then(|layout| layout.vgpr(13))
                .expect("proved ANCILLARY slot");
        t.set_vreg(ancillary, zero, zero);
    } else {
        t.graphics_inputs(options)?;
    }
    t.planes = snapshot;
    t.gfx_trig = snapshot
        && p.iter()
            .any(|i| matches!(i.name(), "V_SIN_F32" | "V_COS_F32"));
    t.pixel_rsq = snapshot && options.wave64 && p.iter().any(|i| i.name() == "V_RSQ_F32");
    t.shadow_words = plan.shadow_words;
    let mut shadow = snapshot.then(|| (t.pixel_snapshot_data(), 0));
    plan.emit_body(&mut t, 0, plan.body.len(), &mut shadow)?;
    kill_inactive(&mut t);
    for i in plan.exports {
        t.export(i)?;
    }
    t.m.emit_void(op::RETURN, &[]);
    t.m.emit_void(op::FUNCTION_END, &[]);
    Ok(t.finish(main, splice, false))
}
