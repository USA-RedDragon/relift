//! Direct x64 arguments and length-prefixed AGC v24 graphics records.

use super::{BoxError, Inst, Isa, Lower, Options, at, word};
use relift_gpu_amdgpu::lower::Stage;
use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;

mod checked;
#[cfg(feature = "fast-aot-catalog")]
pub mod fast_aot;
#[cfg(test)]
mod fast_graph;
mod images;
mod indirect;
mod loop_work;
mod packed;
mod partition;
#[cfg(feature = "pix1-catalog")]
pub mod pix1;
mod pixel;
#[cfg(test)]
mod pixel_tests;
mod quad_sampler;
mod snapshot;
#[cfg(any(test, feature = "checked-pixel-rows"))]
pub use snapshot::{CheckedSampler, emit_checked_sampler};
mod tables;
mod vertex;
#[cfg(test)]
mod vertex_tests;

type Loads<'a> = &'a [(u64, &'a [u8])];

#[derive(Clone, Ord, PartialOrd, Eq, PartialEq)]
struct Variant {
    stage: u8,
    code: Vec<u32>,
    users: u32,
    mode: u32,
    inputs: u32,
    colour: u32,
    depth_format: u32,
    wave: u32,
    requirements: u32,
    raw_quads: u32,
    raw: Option<relift_gpu_amdgpu::lower::RawWindow>,
    indirect: Option<indirect::Record>,
    multiplier: Option<pixel::multiplier::Path>,
    tables: Option<tables::Tables>,
}

type NggParameters = Result<Vec<u32>, String>;

#[derive(Default)]
pub(super) struct Catalog {
    entries: BTreeMap<Variant, (u64, Vec<u32>)>,
    omitted: BTreeMap<String, usize>,
    conflict: Option<&'static str>,
    pixel_snapshots: BTreeMap<Variant, snapshot::Plan>,
    checked_sites: BTreeMap<Variant, Vec<relift_gpu_amdgpu::lower::CheckedSite>>,
    ngg_parameters: BTreeMap<(Vec<u32>, u32, u32), NggParameters>,
    ngg_rectangle_parameters: BTreeMap<(Vec<u32>, u32, u32), NggParameters>,
    ngg_channels: BTreeMap<Vec<u32>, [u32; 4]>,
    arithmetic_channels: BTreeMap<Vec<u32>, [u32; 4]>,
    sampled_masks: BTreeMap<Variant, u32>,
    packed_inputs: BTreeMap<Vec<u32>, u32>,
    shader_masks: BTreeMap<Vec<u32>, u32>,
    independent_rg: BTreeSet<Variant>,
    flat_params: BTreeMap<Vec<u32>, u32>,
    depth_compare_samples: BTreeSet<Vec<u32>>,
    pixel_stores: BTreeMap<Variant, (u32, u32)>,
}

fn discard_mrt_exports(program: &[Inst], color: u32) -> Result<u32, String> {
    let end = program
        .iter()
        .position(|i| i.name() == "S_ENDPGM")
        .ok_or("missing MRT export end")?;
    let first = program[..end]
        .iter()
        .rposition(|i| i.name() != "EXP")
        .map_or(0, |n| n + 1);
    pixel::mrt_exports(&program[first..end], color)
}

fn discard_stop(program: &[Inst], inputs: u32, color: u32, snapshot_stop: &str) -> String {
    if let Some(i) = program.iter().find(|i| {
        i.name().starts_with("IMAGE_")
            && i.name() != "IMAGE_SAMPLE"
            && !relift_gpu_amdgpu::lower::discard_load_2d_form(i)
            && !relift_gpu_amdgpu::lower::ps5_discard_sample_lz_format(i)
            && !relift_gpu_amdgpu::lower::ps5_discard_sample_d_format(i)
            && !relift_gpu_amdgpu::lower::ps5_discard_level_or_bias_format(i)
            && !relift_gpu_amdgpu::lower::discard_lod_2d_form(i)
            && !relift_gpu_amdgpu::lower::discard_sample_clz_form(i)
    }) {
        if i.name() == "IMAGE_SAMPLE_LZ" {
            return "pixel discard needs IMAGE_SAMPLE_LZ operand support".into();
        }
        if i.name() == "IMAGE_GET_LOD" {
            return "pixel discard IMAGE_GET_LOD needs normalized FP32 2D controls".into();
        }
        if i.name() == "IMAGE_SAMPLE_C_LZ" {
            return "pixel discard needs IMAGE_SAMPLE_C_LZ operand support".into();
        }
        return format!("pixel discard needs {} lowering", i.name());
    }
    if color >> 4 != 0
        && let Err(reason) = discard_mrt_exports(program, color)
    {
        return format!("pixel discard MRT: {reason}");
    }
    if program.iter().any(|i| i.encoding().name == "ENC_SMEM") {
        return format!("pixel discard snapshot: {snapshot_stop}");
    }
    if inputs & (1 << 13) != 0 {
        return "pixel discard needs an ANCILLARY consumer proof".into();
    }
    if program
        .iter()
        .any(relift_gpu_amdgpu::lower::discard_load_2d_form)
        && program
            .iter()
            .any(relift_gpu_amdgpu::lower::ps5_discard_sample_lz_format)
    {
        return "pixel discard needs mixed IMAGE_LOAD and IMAGE_SAMPLE_LZ linkage".into();
    }
    if program.iter().any(|i| i.name() == "IMAGE_GET_LOD") {
        return "pixel discard IMAGE_GET_LOD needs guarded quad and descriptor linkage".into();
    }
    if program
        .iter()
        .any(relift_gpu_amdgpu::lower::discard_sample_clz_form)
    {
        return "pixel discard needs IMAGE_SAMPLE_C_LZ descriptor linkage".into();
    }
    "pixel discard needs generalized texture linkage".into()
}

/// Mesa c2d46a57 gfx103.json:4383–4390,14148–14156,14226–14240.
fn quad_bary(bary: u32) -> Result<(), String> {
    for (mask, name) in [
        (1, "PERSP_CENTER_CNTL"),
        (1 << 4, "PERSP_CENTROID_CNTL"),
        (1 << 8, "LINEAR_CENTER_CNTL"),
        (1 << 12, "LINEAR_CENTROID_CNTL"),
        (3 << 16, "POS_FLOAT_LOCATION"),
        (1 << 20, "POS_FLOAT_ULC"),
        (!0x01131111, "reserved"),
    ] {
        if bary & mask != 0 {
            return Err(format!("SPI_BARYC_CNTL {name}"));
        }
    }
    Ok(())
}

fn record_channels(channels: &mut [u32; 4], attr: u32, mask: u32) {
    channels[(attr / 8) as usize] |= mask << (4 * (attr % 8));
}

fn dense_parameters(channels: &[u32; 4], count: u32) -> Option<u32> {
    if (0..count).any(|n| (channels[(n / 8) as usize] >> (4 * (n % 8))) & 15 == 0) {
        return None;
    }
    let mut flags = if channels[0] & 12 != 0 { 128 } else { 0 };
    if count >= 2 {
        flags |= 1 << 17;
    }
    if count >= 3 {
        flags |= (count - 1) << 24;
    }
    Some(flags)
}

fn pixel_key(mode: u32, requirements: u32) -> (u32, Option<bool>) {
    let clamp = (requirements & 8192 != 0).then_some(mode & (1 << 21) != 0);
    (
        mode & 0x8ff000 | (u32::from(clamp == Some(true)) << 21),
        clamp,
    )
}

fn frozen_scalar(
    code: &[u32],
    program: &[Inst],
    users: u32,
    mode: u32,
) -> Result<(snapshot::Plan, Vec<u32>), String> {
    let mut options = Options::graphics(Stage::Pixel, users, 0);
    options.float_mode = 0xc0;
    options.ieee = false;
    options.wave64 = true;
    options.dx10_clamp = pixel_key(mode, 4 | 8192).1;
    options.color_format = 4;
    let plan = snapshot::prove_frozen(program, users)?;
    let loads: Vec<_> = plan.loads.iter().map(|l| l.frozen).collect();
    let module = relift_gpu_amdgpu::lower::lower_pixel_frozen(code, &options, &loads)
        .map_err(|e| e.to_string())?;
    Ok((plan, module))
}

fn arguments(loads: Loads<'_>, ret: u64) -> Option<(u64, u64)> {
    let d = at(loads, ret.checked_sub(19)?)?.get(..19)?;
    if d[..3] != [0x48, 0x8d, 0x35] || d[7..10] != [0x48, 0x8d, 0x15] || d[14] != 0xe8 {
        return None;
    }
    let relative =
        |next: u64, disp: usize| next.checked_add_signed(i64::from(word(&d[disp..]) as i32));
    Some((relative(ret - 12, 3)?, relative(ret - 5, 10)?))
}

fn table(
    loads: Loads<'_>,
    addr: u64,
    h: &[u8],
    field: usize,
    count: usize,
) -> Option<BTreeMap<u32, u32>> {
    let delta = i64::from_le_bytes(h[field..field + 8].try_into().ok()?);
    let data = at(
        loads,
        addr.checked_add(field as u64)?.checked_add_signed(delta)?,
    )?
    .get(..count * 8)?;
    let mut regs = BTreeMap::new();
    for pair in data.as_chunks::<8>().0 {
        let reg = word(pair);
        let checksum = matches!((field, h[90], reg), (32, 1, 6) | (32, 2, 0x80));
        if !checksum && regs.insert(reg, word(&pair[4..])).is_some() {
            return None;
        }
    }
    Some(regs)
}

/// Only register moves and paired conversions; no initial VGPRs
/// or lane masks. Retain the float mode in the key.
fn independent(program: &[Inst], users: u32, colour: u32, wide: bool) -> Result<u32, String> {
    let [body @ .., end] = program else {
        return Err("missing export".into());
    };
    if end.name() != "S_ENDPGM" {
        return Err("missing S_ENDPGM".into());
    }
    let count = (u32::BITS - colour.leading_zeros()).div_ceil(4).max(1) as usize;

    let split = body.len().checked_sub(count).ok_or("missing export")?;
    let (moves, exports) = body.split_at(split);
    export_tail(exports, colour, || {
        defined_moves(moves, users, colour, wide)
    })
}

fn independent_rg(program: &[Inst], users: u32, wide: bool) -> bool {
    let [moves @ .., export, end] = program else {
        return false;
    };
    export.name() == "EXP"
        && export.raw[0] == 0xf8001c03
        && end.name() == "S_ENDPGM"
        && defined_moves(moves, users, 4, wide)
            .is_ok_and(|(flags, defined)| flags == 4 && defined[(export.raw[1] & 255) as usize])
}

fn export_tail(
    exports: &[Inst],
    colour: u32,
    definitions: impl FnOnce() -> Result<(u32, [bool; 256]), String>,
) -> Result<u32, String> {
    const MRT: u32 = 512;
    let count = exports.len();
    if colour > 15 {
        let channels = pixel::mrt_exports(exports, colour)?;
        let (flags, defined) = definitions()?;
        for (index, export) in exports.iter().enumerate() {
            let mask = channels >> (4 * index) & 15;
            for c in 0..if mask == 15 { 2 } else { 1 } {
                if !defined[((export.raw[1] >> (c * 8)) & 255) as usize] {
                    return Err("EXP reads an undefined VGPR".into());
                }
            }
        }
        return Ok(flags | MRT);
    }
    if count != 1 {
        return Err("expected one MRT0 export".into());
    }
    let ar_xy = colour == 3 && exports[0].field("EN") == Some(3);
    const AR_TO_RG: u32 = 32;
    let mask = match colour {
        1 => 1,
        2 => 3,
        3 if ar_xy => 3,
        3 => 9,
        4..=9 => 15,
        _ => return Err("SPI_SHADER_COL_FORMAT".into()),
    };
    let packed = matches!(colour, 4..=8);
    let (flags, defined) = definitions()?;
    for (index, export) in exports.iter().enumerate() {
        if export.name() != "EXP"
            || export.field("TGT") != Some(index as u32)
            || export.field("VM") != Some(u32::from(index == 0))
            || export.field("DONE") != Some(u32::from(index + 1 == count))
        {
            return Err("expected consecutive MRT exports with VM first and DONE last".into());
        }
        if export.field("COMPR") != Some(u32::from(packed)) {
            return Err(
                "EXP COMPR and SPI_SHADER_COL_FORMAT mismatch or unsupported format".into(),
            );
        }
        if export.field("EN") != Some(mask) {
            return Err("EXP channel mask".into());
        }
        for c in 0..4 {
            if mask >> c & 1 != 0 {
                let src = if packed { c / 2 } else { c };
                if !defined[((export.raw[1] >> (src * 8)) & 255) as usize] {
                    return Err("EXP reads an undefined VGPR".into());
                }
            }
        }
    }
    Ok(flags | if ar_xy { AR_TO_RG } else { 0 })
}

fn depth_export(program: &[Inst]) -> Result<(&[Inst], &Inst, &Inst), String> {
    let [moves @ .., export, end] = program else {
        return Err("missing final MRTZ export and S_ENDPGM".into());
    };
    if end.name() != "S_ENDPGM"
        || export.name() != "EXP"
        || export.field("TGT") != Some(8)
        || export.field("EN") != Some(1)
        || export.field("COMPR") != Some(0)
        || export.field("DONE") != Some(1)
        || export.field("VM") != Some(1)
    {
        return Err("expected one uncompressed final MRTZ R export with DONE and VM".into());
    }
    Ok((moves, export, end))
}

fn depth_only(moves: &[Inst], export: &Inst) -> Result<(), String> {
    let mut values = [None; 256];
    for i in moves {
        if matches!(i.name(), "S_NOP" | "S_INST_PREFETCH") {
            continue;
        }
        if i.name() != "V_MOV_B32" || i.raw[0] & 0xfe01_fe00 != 0x7e00_0200 {
            return Err(format!("{} outside depth-only moves", i.name()));
        }
        let bits = match i.raw[0] & 511 {
            128 => Some(0),
            240 => Some(0x3f00_0000),
            242 => Some(0x3f80_0000),
            248 => Some(0x3e22_f983),
            255 => Some(i.raw[1]),
            src @ 256..=511 => values[(src - 256) as usize],
            _ => None,
        };
        values[(i.raw[0] >> 17 & 255) as usize] = bits;
    }
    if !values[(export.raw[1] & 255) as usize].is_some_and(pixel::depth::bounded_bits) {
        return Err("MRTZ R source lacks a defined normal depth in [0,1] or +0".into());
    }
    Ok(())
}

fn defined_moves(
    moves: &[Inst],
    users: u32,
    colour: u32,
    wide: bool,
) -> Result<(u32, [bool; 256]), String> {
    const PROVEN_NO_LIVE_INPUT: u32 = 4;
    const FLAT_PARAM0: u32 = 64;
    const PARAM0_ZW: u32 = 128;
    let flat = moves.iter().any(|i| i.name() == "V_INTERP_MOV_F32");
    let moves = if flat {
        let [first, rest @ ..] = moves else {
            return Err("missing M0".into());
        };
        if users > 32 || first.raw[0] != (0xbefc0300 | users) {
            return Err("missing M0 from PS primitive mask".into());
        }
        rest
    } else {
        moves
    };
    let mut flags = if flat {
        FLAT_PARAM0
    } else {
        PROVEN_NO_LIVE_INPUT
    };
    let mut defined = [false; 256];
    let (mut zero, moves) = if flat {
        (0, moves)
    } else {
        capture_exec(moves, users, wide)?
    };
    for i in moves {
        if i.name() == "S_INST_PREFETCH" {
            continue;
        }
        if !flat && let Some(d) = relift_gpu_amdgpu::lower::ps5_zero_ballot(i) {
            if d > 106 || wide && !d.is_multiple_of(2) {
                return Err("PS compare destination".into());
            }
            zero |= (if wide { 3 } else { 1 }) << d;
            continue;
        }
        if flat
            && i.name() == "V_INTERP_MOV_F32"
            && i.encoding().name == "ENC_VINTRP"
            && matches!(i.field("ATTR"), Some(0 | 1))
            && i.field("VSRC") == Some(2)
        {
            if i.field("ATTR") == Some(1) {
                flags |= 0x20000;
            } else if i.field("ATTRCHAN").is_some_and(|c| c >= 2) {
                flags |= PARAM0_ZW;
            }
            defined[(i.raw[0] >> 18 & 255) as usize] = true;
            continue;
        }
        if flat
            && colour & 15 == 4
            && i.name() == "V_CVT_PKRTZ_F16_F32"
            && i.encoding().name == "ENC_VOP2"
        {
            let w = i.raw[0];
            if w & 256 == 0 || !defined[(w & 255) as usize] || !defined[(w >> 9 & 255) as usize] {
                return Err("V_CVT_PKRTZ_F16_F32 requires two defined VGPRs".into());
            }
            defined[(w >> 17 & 255) as usize] = true;
            continue;
        }
        if matches!(
            (colour, i.name(), i.raw[0] & !255),
            (4, "V_CVT_PKRTZ_F16_F32", 0xd52f_0000)
                | (5, "V_CVT_PKNORM_U16_F32", 0xd769_0000)
                | (6, "V_CVT_PKNORM_I16_F32", 0xd768_0000)
                | (7 | 0x74, "V_CVT_PK_U16_U32", 0xd76a_0000)
                | (8, "V_CVT_PK_I16_I32", 0xd76b_0000)
        ) {
            let pair = i.raw[1];
            let valid =
                |src: u32| src < users || (flat && src >= 256 && defined[(src - 256) as usize]);
            if !matches!(pair >> 18, 0 | 128) || !valid(pair & 511) || !valid((pair >> 9) & 511) {
                return Err(format!("{} needs two direct user SGPRs", i.name()));
            }
            defined[(i.raw[0] & 255) as usize] = true;
            continue;
        }
        if i.name() == "V_ASHRREV_I32" && i.encoding().name == "ENC_VOP2" {
            let w = i.raw[0];
            let shift = w & 511;
            if !defined[(w >> 9 & 255) as usize]
                || !(shift < users
                    || matches!(shift, 128..=208 | 255)
                    || shift >= 256 && defined[(shift - 256) as usize])
            {
                return Err("V_ASHRREV_I32 reads an undefined or special register".into());
            }
            defined[(w >> 17 & 255) as usize] = true;
            continue;
        }
        let plain = match i.name() {
            "V_MOV_B32" => i.raw[0] & 0xfe01_fe00 == 0x7e00_0200,
            "V_BFREV_B32" if !flat => matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL"),
            _ => false,
        };
        if !plain {
            return Err(format!("{} outside lane-independent moves", i.name()));
        }
        let src = i.raw[0] & 511;
        if !(src < users
            || src < 128 && zero & (1 << src) != 0
            || matches!(src,128..=208 | 240..=248 | 255)
            || src >= 256 && defined[(src - 256) as usize])
        {
            return Err(format!(
                "{} reads an undefined or special register",
                i.name()
            ));
        }
        defined[((i.raw[0] >> 17) & 255) as usize] = true;
    }
    Ok((flags, defined))
}

/// A false CMPX replaces EXEC, not VCC (AMD RDNA 2, V_CMPX_F_*).
/// Only the capture is uniform. Save outside the user inputs, and require
/// an intact save and a width-matched restore before any vector reads.
fn capture_exec(moves: &[Inst], users: u32, wide: bool) -> Result<(u128, &[Inst]), String> {
    let [save, cmp, copy, restore, rest @ ..] = moves else {
        return Ok((0, moves));
    };
    if !cmp.name().starts_with("V_CMPX_")
        || relift_gpu_amdgpu::lower::ps5_zero_ballot(cmp).is_none()
    {
        return Ok((0, moves));
    }
    let mov = if wide { "S_MOV_B64" } else { "S_MOV_B32" };
    let dst = |i: &Inst| {
        i.field("SDST")
            .filter(|&d| d < 106 && (!wide || d.is_multiple_of(2)))
    };
    let (Some(s), Some(d)) = (dst(save), dst(copy)) else {
        return Err("PS EXEC capture registers".into());
    };
    if [save, copy, restore]
        .iter()
        .any(|i| i.name() != mov || i.words() != 1)
        || s < users
        || s == d
        || save.field("SSRC0") != Some(126)
        || copy.field("SSRC0") != Some(126)
        || restore.field("SSRC0") != Some(s)
        || restore.field("SDST") != Some(126)
    {
        return Err("PS EXEC capture or restore".into());
    }
    Ok(((if wide { 3 } else { 1 }) << d, rest))
}

/// Only complete P1/P2 pairs using the original perspective-center I/J.
/// Under the same 32-bank LDS model as sampled interpolation, only the
/// final P1 may consume I in place. Its P2 still needs the original J.
fn perspective(program: &[Inst], users: u32, colour: u32, mode: u32) -> Result<u32, String> {
    const PERSP_PARAM0: u32 = 256;
    const PARAM0_ZW: u32 = 128;
    let mut entry = program;
    while let [hint, rest @ ..] = entry
        && matches!(hint.name(), "S_INST_PREFETCH" | "S_NOP")
    {
        entry = rest;
    }
    let [first, body @ .., export, end] = entry else {
        return Err("incomplete perspective pixel program".into());
    };
    if users > 32 || first.raw[0] != (0xbefc0300 | users) || mode != 0xc0000 {
        return Err("perspective PS primitive mask or float mode".into());
    }
    if colour == 4
        && body.iter().all(|i| {
            matches!(
                i.name(),
                "V_INTERP_P1_F32" | "V_INTERP_P2_F32" | "V_CVT_PKRTZ_F16_F32"
            )
        })
        && export.name() == "EXP"
        && end.name() == "S_ENDPGM"
    {
        return pixel::prove(entry, users, colour, false);
    }
    if colour == 4
        && body.iter().any(|i| i.name() == "S_LSHL_B32")
        && !body.iter().any(|i| i.name().starts_with("S_CBRANCH_"))
    {
        return pixel::prove(entry, users, colour, false);
    }
    let mask = match colour {
        1 => 1,
        2 => 3,
        9 => 15,
        _ => return Err("perspective MRT0 format".into()),
    };
    if end.name() != "S_ENDPGM" || export.name() != "EXP" || export.raw[0] != (0xf8001800 | mask) {
        return Err("perspective MRT0 export".into());
    }
    let mut defined = [false; 256];
    let mut flags = PERSP_PARAM0;
    let (pairs, tail) = body.as_chunks::<2>();
    if !tail.is_empty() {
        return Err("unpaired interpolation".into());
    }
    for (index, [p1, p2]) in pairs.iter().enumerate() {
        if p1.name() != "V_INTERP_P1_F32"
            || p2.name() != "V_INTERP_P2_F32"
            || p1.encoding().name != "ENC_VINTRP"
            || p2.encoding().name != "ENC_VINTRP"
            || !matches!(p1.field("ATTR"), Some(0..=30))
            || p1.field("VSRC") != Some(0)
            || p2.raw[0] != (p1.raw[0] | 0x10001)
        {
            return Err("expected paired ATTR0 P1 and P2 from center I/J".into());
        }
        let dst = (p1.raw[0] >> 18 & 255) as usize;
        if dst == 1 || dst == 0 && index + 1 != pairs.len() {
            return Err("interpolation overwrites I/J".into());
        }
        defined[dst] = true;
        match p1.field("ATTR") {
            Some(0) if p1.field("ATTRCHAN").is_some_and(|c| c >= 2) => flags |= PARAM0_ZW,
            Some(1) => flags |= 0x20000,
            Some(attr @ 2..=30) => flags = flags.max((attr << 24) | (flags & 0xffffff)),
            _ => {}
        }
    }
    for c in 0..4 {
        if mask >> c & 1 != 0 && !defined[((export.raw[1] >> (c * 8)) & 255) as usize] {
            return Err("perspective export reads undefined VGPR".into());
        }
    }
    Ok(flags)
}

/// The merged ABI starts user SGPRs at s8. The zero-user NGG proof
/// reserves v8 for the zero-based single instance, and accepts only
/// single-dword scalar destinations or EXEC. Move the sole final v8
/// assignment to draw selection; keep all other dataflow checks intact.
fn ngg_route(program: &mut Vec<Inst>, users: u32, control: u32) -> Result<u32, String> {
    let kind = match control {
        0x01240000 => 3,
        0x01280000 => 4,
        0x012c0000 => 5,
        _ => return Err("NGG POS1 route control".into()),
    };
    let pos = program
        .iter()
        .position(|i| i.raw[0] == 0xf80000d4 && i.raw[1] >> 16 & 255 == 8)
        .and_then(|n| n.checked_sub(1))
        .ok_or("NGG POS1 route export")?;
    let mov = program[pos].raw[0];
    let user = (mov & 511).wrapping_sub(8);
    if mov & !511 != 0x7e100200
        || user >= users
        || program[..pos]
            .iter()
            .any(|i| i.name().starts_with("S_") && (i.raw[0] >> 16 & 127) == user + 8)
    {
        return Err("NGG POS1 requires untouched user SGPR".into());
    }
    program.remove(pos);
    Ok(0x80000000 | (user << 19) | (kind << 16))
}

fn graphics_reachable(data: &[u8]) -> Result<(Vec<u32>, Vec<Inst>), String> {
    use relift_gpu_amdgpu::Decode;
    use relift_gpu_amdgpu::cfg::{Flow, Graph, Shape};

    let mut code: Vec<_> = data
        .as_chunks::<4>()
        .0
        .iter()
        .copied()
        .map(u32::from_le_bytes)
        .collect();
    let graph = Graph::decode_fragment(super::OrdinaryLaunch, &code)
        .map_err(|e| format!("graphics control flow: {e:?}"))?;
    for node in &graph.nodes {
        let name = node.inst.name();
        if matches!(node.flow, Flow::SetPc | Flow::SwapPc) {
            return Err(format!("unresolved {name} at word {}", node.word));
        }
        if name.starts_with("S_CBRANCH_CDBG") {
            return Err(format!("unsupported {name} at word {}", node.word));
        }
    }
    if graph.shape == Shape::Irreducible {
        return Err("graphics irreducible control flow".into());
    }
    if !graph.nodes.iter().any(|node| node.flow == Flow::End) {
        return Err("graphics control flow without exit".into());
    }
    let stop = Isa::Ps5.decode(&[0xbf81_0000]).unwrap();
    let mut program = Vec::with_capacity(graph.nodes.len());
    let mut end = 0;
    for node in graph.nodes {
        program.resize(program.len() + node.word - end, stop);
        program.push(node.inst);
        end = node.word + node.inst.words();
    }
    code.truncate(end);
    Ok((code, program))
}

/// No entry VGPR is defined in the stronger payload proof, regardless of
/// GS/ES_VGPR_COMP_CNT. THDS_PER_SUBGRP controls fast launch only, which
/// a live draw witness must exclude (Mesa d31140da, radv_shader_graphics.c:459).
fn ngg_triangle_launch(r2: u32, ctx: &BTreeMap<u32, u32>) -> Result<(), String> {
    let sub = ctx
        .get(&0x2d3)
        .ok_or("NGG LDS GE_NGG_SUBGRP_CNTL missing")?;
    if sub & 511 != 1 {
        return Err(format!(
            "NGG LDS GE_NGG_SUBGRP_CNTL.PRIM_AMP_FACTOR={}",
            sub & 511
        ));
    }
    if sub >> 18 != 0 {
        return Err("NGG LDS GE_NGG_SUBGRP_CNTL reserved bits".into());
    }
    for (reg, value, stop) in [
        (0x1c2, 1, "NGG LDS SPI_SHADER_IDX_FORMAT"),
        (0x2e4, 0, "NGG LDS VGT_GS_INSTANCE_CNT"),
    ] {
        if ctx.get(&reg) != Some(&value) {
            return Err(stop.into());
        }
    }
    for (bits, expected, stop) in [
        (r2 & 1, 0, "NGG LDS SCRATCH_EN"),
        (r2 & 0xff80, 0, "NGG LDS EXCP_EN"),
        (r2 >> 18 & 1, 0, "NGG LDS OC_LDS_EN"),
        (r2 >> 28, 0, "NGG LDS SHARED_VGPR_CNT"),
        (r2 >> 19 & 255, 1, "NGG LDS LDS_SIZE"),
    ] {
        if bits != expected {
            return Err(stop.into());
        }
    }
    Ok(())
}

fn backward(i: &Inst) -> bool {
    (i.name() == "S_BRANCH" || i.name().starts_with("S_CBRANCH_")) && i.raw[0] & 0x8000 != 0
}

fn pixel_logexp_table(spv: &[u32]) -> Result<u32, &'static str> {
    use relift_gpu_amdgpu::lower::{LOGEXP_BINDING, LOGEXP_SET, LOGEXP_WORDS, PS5_RSQ_TABLE_WORDS};

    #[derive(Default)]
    struct Descriptor {
        set: Option<u32>,
        binding: Option<u32>,
        non_writable: bool,
        storage_buffer: Option<u32>,
    }

    let mut descriptors = BTreeMap::<u32, Descriptor>::new();
    let mut types = BTreeMap::new();
    let mut words = spv.get(5..).unwrap_or_default();
    while let Some(&header) = words.first() {
        let len = (header >> 16) as usize;
        if len == 0 || len > words.len() {
            return Err("invalid pixel SPIR-V declaration length");
        }
        let (inst, rest) = words.split_at(len);
        words = rest;
        match *inst {
            [0x40047, id, 34, set] => descriptors.entry(id).or_default().set = Some(set),
            [0x40047, id, 33, slot] => descriptors.entry(id).or_default().binding = Some(slot),
            [0x30047, id, 24] => descriptors.entry(id).or_default().non_writable = true,
            [0x4003b, ptr, id, 12] => descriptors.entry(id).or_default().storage_buffer = Some(ptr),
            [0x40020, id, 12, _] | [0x3001e, id, _] | [0x4001c, id, _, _] | [0x4002b, _, id, _] => {
                types.insert(id, inst);
            }
            [0x50036, ..] => break,
            _ => {}
        }
    }
    let mut abi = 0;
    for d in descriptors.values() {
        if d.set == Some(LOGEXP_SET) && d.binding == Some(LOGEXP_BINDING) {
            if abi != 0 || !d.non_writable {
                return Err("invalid pixel LOG/EXP table descriptor");
            }
            let size = d.storage_buffer.and_then(|ptr| {
                let &[0x40020, _, 12, block] = *types.get(&ptr)? else {
                    return None;
                };
                let &[0x3001e, _, array] = *types.get(&block)? else {
                    return None;
                };
                let &[0x4001c, _, _, len] = *types.get(&array)? else {
                    return None;
                };
                let &[0x4002b, _, _, n] = *types.get(&len)? else {
                    return None;
                };
                Some(n)
            });
            abi = match size {
                Some(LOGEXP_WORDS) => 1,
                Some(n) if n == LOGEXP_WORDS + PS5_RSQ_TABLE_WORDS => 2,
                Some(relift_gpu_amdgpu::lower::GFX_TRIG_WORDS) => 3,
                _ => return Err("invalid pixel LOG/EXP table length"),
            };
        }
    }
    Ok(abi)
}

impl Catalog {
    fn record(&mut self, key: Variant, pc: u64, spv: Vec<u32>, plan: Option<snapshot::Plan>) {
        self.record_sites(key, pc, spv, plan, None);
    }

    fn record_sites(
        &mut self,
        key: Variant,
        pc: u64,
        spv: Vec<u32>,
        plan: Option<snapshot::Plan>,
        sites: Option<Vec<relift_gpu_amdgpu::lower::CheckedSite>>,
    ) {
        use std::collections::btree_map::Entry;

        match self.entries.entry(key) {
            Entry::Occupied(row) => {
                if row.get().1 != spv {
                    self.conflict = Some("conflicting AOT shader spv");
                } else if self.pixel_snapshots.get(row.key()) != plan.as_ref() {
                    self.conflict = Some("conflicting AOT shader pixel_loads");
                } else if self.checked_sites.get(row.key()) != sites.as_ref() {
                    self.conflict = Some("conflicting AOT checked pixel sites");
                }
            }
            Entry::Vacant(row) => {
                if let Some(plan) = plan {
                    self.pixel_snapshots.insert(row.key().clone(), plan);
                }
                if let Some(sites) = sites {
                    self.checked_sites.insert(row.key().clone(), sites);
                }
                row.insert((pc, spv));
            }
        }
    }

    fn add(&mut self, loads: Loads<'_>, addr: u64, pc: u64, h: &[u8]) -> Result<(), String> {
        let len = word(&h[68..]) as usize;
        if !pc.is_multiple_of(256) || len == 0 || !len.is_multiple_of(4) {
            return Err("unaligned entry or invalid code extent".into());
        }
        let data = at(loads, pc)
            .and_then(|b| b.get(..len))
            .ok_or("code outside file-backed load")?;
        self.lower(loads, addr, pc, h, data)
    }

    fn lower(
        &mut self,
        loads: Loads<'_>,
        addr: u64,
        pc: u64,
        h: &[u8],
        data: &[u8],
    ) -> Result<(), String> {
        self.lower_with_options(
            loads,
            addr,
            pc,
            h,
            data,
            cfg!(feature = "checked-pixel-rows"),
        )
    }

    fn lower_with_options(
        &mut self,
        loads: Loads<'_>,
        addr: u64,
        pc: u64,
        h: &[u8],
        data: &[u8],
        checked: bool,
    ) -> Result<(), String> {
        self.lower_existing(loads, addr, pc, h, data)
            .or_else(|reason| {
                if h[90] != 1 {
                    return Err(reason);
                }
                let sh = table(loads, addr, h, 32, usize::from(h[92])).ok_or("invalid SH table")?;
                let ctx = table(loads, addr, h, 24, 6).ok_or("invalid context prefix")?;
                let result = self.sampled_center(&sh, &ctx, pc, data, reason);
                if checked {
                    result.or_else(|old| {
                        self.checked_pixel(&sh, &ctx, pc, data)
                            .map_err(|why| format!("{old}; checked pixel: {why}"))
                    })
                } else {
                    result
                }
            })
    }

    fn lower_existing(
        &mut self,
        loads: Loads<'_>,
        addr: u64,
        pc: u64,
        h: &[u8],
        data: &[u8],
    ) -> Result<(), String> {
        let sh = table(loads, addr, h, 32, usize::from(h[92])).ok_or("invalid SH table")?;
        let ctx = table(loads, addr, h, 24, 6).ok_or("invalid context prefix")?;
        let rsrc = match h[90] {
            2 if sh.contains_key(&0x48) => 0x4a,
            2 => 0x8a,
            _ => 10,
        };
        super::ordinary_launch(
            *sh.get(&rsrc).ok_or("missing SPI_SHADER_PGM_RSRC1")?,
            *sh.get(&(rsrc + 1)).ok_or("missing SPI_SHADER_PGM_RSRC2")?,
        )?;
        if h[90] == 2 && sh.contains_key(&0x48) {
            return self.vertex(&sh, &ctx, pc, data);
        }
        let (code, mut program) = graphics_reachable(data)?;
        if h[90] == 2 {
            if program.iter().any(backward) {
                use relift_gpu_amdgpu::cfg::Graph;
                let graph = Graph::decode_fragment(super::OrdinaryLaunch, &code)
                    .map_err(|e| format!("graphics control flow: {e:?}"))?;
                let rsrc2 = *sh.get(&0x8b).ok_or("SPI_SHADER_PGM_RSRC2_GS")?;
                let users = ((rsrc2 >> 1) & 31) | ((rsrc2 >> 22) & 32);
                if ctx.get(&0x2d3) == Some(&1)
                    && program.iter().any(|i| i.name() == "V_MOVRELS_B32")
                    && !program
                        .iter()
                        .any(|i| i.name().starts_with("IMAGE_") || i.name().contains("BUFFER_"))
                {
                    return self.key_partition(&sh, &ctx, &graph, users, code, pc);
                }
                let work = loop_work::bind(&graph, users).map_err(|e| format!("NGG loop {e}"))?;
                return Err(format!(
                    "NGG loaded loops={} slots={} require structured lowering and repeated read proof",
                    work.terms.len(),
                    work.slots.len()
                ));
            }
            if sh.get(&0xc8) != Some(&0) || sh.get(&0xc9) != Some(&0) {
                return Err("NGG ES program registers".into());
            }
            const PARAM0: u32 = 2;
            const PARAM0_ZW: u32 = 8;
            let parameter = program
                .iter()
                .find(|i| i.name() == "EXP" && i.field("TGT") == Some(32));
            let output_control = *ctx.get(&0x207).ok_or("NGG PA_CL_VS_OUT_CNTL")?;
            if output_control & 0xff00 != 0 {
                return Err("NGG PA_CL_VS_OUT_CNTL.CULL_DIST_ENA".into());
            }
            let clip_mask = if output_control & 0xc000ff != 0 {
                if output_control & !0x40000f != 0 {
                    return Err("NGG PA_CL_VS_OUT_CNTL unsupported distance or misc outputs".into());
                }
                let mask = output_control as u8;
                if output_control & 0x400000 == 0 || !matches!(mask, 1 | 3 | 7 | 15) {
                    return Err("NGG PA_CL_VS_OUT_CNTL.CLIP_DIST_ENA".into());
                }
                mask
            } else {
                0
            };
            let pos0_only = parameter.is_none() && clip_mask == 0 && ctx.get(&0x1c3) == Some(&4);
            let user_route = clip_mask == 0
                && !pos0_only
                && parameter.is_none()
                && sh.get(&0x8b).is_some_and(|r| r & 0x0800003e != 0);
            let (config, mut position, mut control, mut flags) = match parameter {
                None if pos0_only => (0x80, 4, 0, 1 << 5),
                None if user_route => (0x80, 0x44, *ctx.get(&0x207).ok_or("NGG route control")?, 0),
                Some(i) if i.field("EN") == Some(15) => (0, 4, 0, PARAM0 | PARAM0_ZW),
                Some(_) => (0, 4, 0, PARAM0),
                None => (0x80, 0x44, 0x1240000, 0),
            };
            if clip_mask != 0 {
                position = 0x44;
                control = output_control;
                flags |= clip_mask.count_ones() << 13;
            }
            let extra = program
                .iter()
                .filter(|i| i.name() == "EXP" && matches!(i.field("TGT"), Some(33..=63)))
                .count() as u32;
            if extra > 31 || extra > 0 && parameter.is_none() {
                return Err("NGG parameter count".into());
            }
            for (reg, value, name) in [
                (0x1b1, config + 2 * extra, "SPI_VS_OUT_CONFIG"),
                (0x1c3, position, "SPI_SHADER_POS_FORMAT"),
                (0x207, control, "PA_CL_VS_OUT_CNTL"),
            ] {
                if ctx.get(&reg) != Some(&value) {
                    return Err(format!("NGG {name}"));
                }
            }
            let mode = sh.get(&0x8a).ok_or("SPI_SHADER_PGM_RSRC1_GS")? & 0x8ff000;
            let rsrc2 = *sh.get(&0x8b).ok_or("SPI_SHADER_PGM_RSRC2_GS")?;
            let users = ((rsrc2 >> 1) & 31) | ((rsrc2 >> 22) & 32);
            if users > 32 || mode & 0x3000 != 0 {
                return Err("NGG user SGPRs or non-nearest rounding".into());
            }
            let (route, inputs) = if user_route {
                (ngg_route(&mut program, users, control)?, 0)
            } else {
                (0, users)
            };
            const VERTEX_PASSTHROUGH: u32 = 1;
            const RAW_BUFFER: u32 = 4;
            let mut options = Options::graphics(Stage::Geometry, inputs, 0);
            options.ngg_pos0_only = pos0_only;
            options.ngg_clip_mask = clip_mask;
            if program.iter().any(|i| i.name() == "DS_WRITE_B32")
                && program.iter().any(|i| i.name() == "DS_READ_B32")
            {
                let graph = relift_gpu_amdgpu::cfg::Graph::decode(super::OrdinaryLaunch, &code)
                    .map_err(|e| format!("NGG forward graph: {e:?}"))?;
                return Err(relift_gpu_amdgpu::lower::analyze_ngg_triangle(
                    &graph,
                    ngg_triangle_launch(rsrc2, &ctx),
                ));
            }
            let mut tables = None;
            let normalized = if program.iter().any(|i| i.name() == "S_LOAD_DWORDX4")
                && program
                    .iter()
                    .any(|i| i.name().starts_with("BUFFER_LOAD_FORMAT_"))
            {
                if program
                    .iter()
                    .any(|i| i.op().flags & relift_gpu_amdgpu::table::flag::BRANCH != 0)
                {
                    let graph = relift_gpu_amdgpu::cfg::Graph::decode(super::OrdinaryLaunch, &code)
                        .map_err(|e| format!("NGG forward graph: {e:?}"))?;
                    return Err(relift_gpu_amdgpu::lower::analyze_ngg_paths(&graph, inputs));
                }
                let (table, body) = tables::normalize(&code, inputs)?;
                options.user_sgprs = if table.global.is_some() || table.indexed_matrix {
                    8
                } else if table.constants != 0 {
                    6
                } else {
                    4
                };
                tables = Some(table);
                body
            } else {
                program
            };
            use relift_gpu_amdgpu::lower::NggParameters as ParameterLayout;
            let packed = tables.map(|table| table.count);
            let constants = tables.filter(|table| table.constants != 0);
            let global = tables.is_some_and(|table| table.global.is_some());
            if clip_mask != 0 && global && constants.is_some() {
                return Err("NGG POS1 GLOBAL and matrix constants cannot be combined".into());
            }
            let rsq = normalized.iter().any(|i| i.name() == "V_RSQ_F32");
            let trig = normalized
                .iter()
                .any(|i| matches!(i.name(), "V_SIN_F32" | "V_COS_F32"));
            options.wave64 = rsq;
            let wide = packed.is_none()
                && normalized.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
                && normalized
                    .iter()
                    .any(|i| i.name() == "S_BUFFER_LOAD_DWORDX4");
            if wide && rsrc2 & 0xf004_ffc0 != 0 {
                return Err("NGG X8 shared VGPR, off-chip LDS, trap or exception".into());
            }
            let inline_mad = inputs == 0 && normalized.iter().any(|i| i.name() == "V_MAD_F32");
            if packed.is_some() || rsq || trig || wide || inline_mad {
                options.float_mode = (mode >> 12) as u8;
                if !global {
                    options.ieee = mode & (1 << 23) != 0;
                }
            }
            let lower = |layout| {
                if let (Some(count), true) = (packed, global) {
                    return relift_gpu_amdgpu::lower::lower_ngg_global_rows(
                        &normalized,
                        &options,
                        count,
                        matches!(layout, ParameterLayout::Dense),
                    );
                }
                if let Some(table) = constants {
                    if table.indexed_matrix {
                        return relift_gpu_amdgpu::lower::lower_ngg_indexed_matrix(
                            &normalized,
                            &options,
                            table.count,
                            layout,
                        );
                    }
                    return relift_gpu_amdgpu::lower::lower_ngg_constants(
                        &normalized,
                        &options,
                        table.count,
                        table.constants,
                        layout,
                    );
                }
                match layout {
                    ParameterLayout::Legacy => {
                        if let Some(count) = packed {
                            relift_gpu_amdgpu::lower::lower_ngg_packed(&normalized, &options, count)
                        } else {
                            relift_gpu_amdgpu::lower::lower_ngg_window(&normalized, &options)
                        }
                    }
                    ParameterLayout::RectangleXy => {
                        relift_gpu_amdgpu::lower::lower_ngg_rectangle_parameters(
                            &normalized,
                            &options,
                            packed,
                        )
                    }
                    ParameterLayout::Dense => relift_gpu_amdgpu::lower::lower_ngg_parameters(
                        &normalized,
                        &options,
                        packed,
                    ),
                }
            };
            let lower = |layout| {
                lower(layout).or_else(|original| {
                    if packed.is_some()
                        || !normalized
                            .iter()
                            .any(|i| matches!(i.name(), "V_MAD_F32" | "V_FMA_F32"))
                        || !normalized.iter().any(|i| i.name().starts_with("V_CVT_"))
                        || normalized.iter().any(|i| {
                            !matches!(i.name(), "EXP")
                                && !i.name().starts_with("V_")
                                && (!i.name().starts_with("S_") || i.encoding().name == "ENC_SMEM")
                        })
                    {
                        return Err(original);
                    }
                    let mut exact = options.clone();
                    exact.float_mode = (mode >> 12) as u8;
                    exact.ieee = mode & (1 << 23) != 0;
                    relift_gpu_amdgpu::lower::lower_ngg_inline(&normalized, &exact, layout).map_err(
                        |e| {
                            relift_gpu_amdgpu::lower::LowerError::Unsupported(format!(
                                "{original}; {e}"
                            ))
                        },
                    )
                })
            };
            let (spv, raw) = lower(ParameterLayout::Legacy).map_err(|e| e.to_string())?;
            let mut channels = [0; 4];
            for i in &normalized {
                if i.name() == "EXP"
                    && let Some(target @ 32..=63) = i.field("TGT")
                {
                    record_channels(&mut channels, target - 32, i.raw[0] & 15);
                }
            }
            if tables.is_some() && channels[0] & 12 != 0 {
                flags |= PARAM0_ZW;
            }
            if channels != [0; 4] {
                self.ngg_channels.entry(code.clone()).or_insert(channels);
            }
            if channels == [0x3f, 0, 0, 0] {
                self.ngg_rectangle_parameters
                    .entry((code.clone(), users, mode))
                    .or_insert_with(|| {
                        let (spv, loaded) =
                            lower(ParameterLayout::RectangleXy).map_err(|err| err.to_string())?;
                        if loaded != raw {
                            return Err(
                                "NGG rectangle parameter module changed the raw buffer binding"
                                    .into(),
                            );
                        }
                        Ok(spv)
                    });
            }
            if extra != 0 {
                self.ngg_parameters
                    .entry((code.clone(), users, mode))
                    .or_insert_with(|| {
                        let (param_spv, param_raw) =
                            lower(ParameterLayout::Dense).map_err(|err| err.to_string())?;
                        if param_raw != raw {
                            return Err(
                                "NGG parameter module changed the raw buffer binding".into()
                            );
                        }
                        Ok(param_spv)
                    });
            }
            for wave in [32, 64] {
                if rsq && wave != 64 {
                    continue;
                }
                let key = Variant {
                    stage: 2,
                    code: code.clone(),
                    users,
                    mode,
                    inputs: 0,
                    colour: 0,
                    depth_format: 0,
                    wave,
                    requirements: VERTEX_PASSTHROUGH
                        | route
                        | (extra << 8)
                        | flags
                        | if raw.is_some() { RAW_BUFFER } else { 0 },
                    raw,
                    raw_quads: raw.map_or(0, |w| w.user_quads),
                    indirect: None,
                    multiplier: None,
                    tables,
                };
                self.record(key, pc, spv.clone(), None);
            }
            return Ok(());
        }
        let back_edges = program.iter().any(backward);
        if sh.get(&8) != Some(&0) || sh.get(&9) != Some(&0) {
            return Err("PS program registers".into());
        }
        let rsrc2 = *sh.get(&11).ok_or("SPI_SHADER_PGM_RSRC2_PS")?;
        let users = ((rsrc2 >> 1) & 31) | ((rsrc2 >> 22) & 32);
        let inputs = *ctx.get(&0x1b4).ok_or("SPI_PS_INPUT_ADDR")?;
        let quad_join = program.iter().any(|i| i.name() == "IMAGE_SAMPLE")
            && program.iter().any(|i| i.encoding().name.ends_with("DPP16"))
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
            && program.iter().any(|i| i.name() == "V_INTERP_P1_F32");
        let discard = program.iter().any(|i| i.name() == "S_QUADMASK_B64")
            && program.iter().any(|i| i.name() == "IMAGE_SAMPLE");
        let discard_loop = back_edges
            && (discard
                || relift_gpu_amdgpu::lower::pixel_discard_candidate(&program)
                || program
                    .iter()
                    .any(|i| i.name() == "EXP" && i.field("TGT") == Some(9)));
        let mut loop_snapshot = None;
        if discard_loop {
            use relift_gpu_amdgpu::cfg::{Graph, WaveSize, progress};
            if !relift_gpu_amdgpu::lower::pixel_discard_candidate(&program) {
                return Err("pixel loop with discard".into());
            }
            let wave = if ctx.get(&0x1b6).ok_or("SPI_PS_IN_CONTROL")? & 0x8000 != 0 {
                WaveSize::Wave32
            } else {
                WaveSize::Wave64
            };
            let graph = Graph::decode_fragment(super::OrdinaryLaunch, &code)
                .map_err(|_| "pixel discard loop graph")?;
            progress::prove(&graph, wave).map_err(|_| "pixel discard loop progress unproved")?;
            if program.iter().any(|i| i.encoding().name == "ENC_SMEM") {
                loop_snapshot = Some(snapshot::prove_discard(
                    &program,
                    users,
                    wave == WaveSize::Wave64,
                )?);
            }
            if inputs != 0
                || ctx.get(&0x1b3) != Some(&0)
                || ctx[&0x1b6] & !0x8000 != 0
                || ctx.get(&0x1c5) != Some(&9)
                || ctx.get(&0x1b8).is_none_or(|b| b & !(1 << 24) != 0)
                || sh.get(&10).is_none_or(|m| m & 0x8ff000 != 0xc0000)
                || program
                    .iter()
                    .any(|i| i.name().starts_with("IMAGE_") || i.encoding().name == "ENC_VINTRP")
            {
                return Err("pixel discard loop input or image linkage".into());
            }
        }
        let ena = *ctx.get(&0x1b3).ok_or("SPI_PS_INPUT_ENA")?;
        let guarded = quad_join && !discard;
        if guarded && !pixel::Launch::new(ena, inputs)?.center() {
            return Err("guarded quad requires perspective center in v0:v1".into());
        }
        if quad_join || discard {
            quad_bary(*ctx.get(&0x1b8).ok_or("SPI_BARYC_CNTL")?)?;
        }
        let center = pixel::Launch::new(ena, inputs).is_ok_and(|layout| layout.center());
        if (!guarded && ena != inputs && (!center || discard)) || !ctx.contains_key(&0x1b8) {
            return Err("PS input enable or depth export".into());
        }
        let colour = *ctx.get(&0x1c5).ok_or("SPI_SHADER_COL_FORMAT")?;
        let depth_format = *ctx.get(&0x1c4).ok_or("SPI_SHADER_Z_FORMAT")?;
        let wave = if ctx.get(&0x1b6).ok_or("SPI_PS_IN_CONTROL")? & 0x8000 != 0 {
            32
        } else {
            64
        };
        let mode = sh.get(&10).ok_or("SPI_SHADER_PGM_RSRC1_PS")? & 0x8ff000;
        if depth_format != 0 {
            if depth_format != 1 {
                return Err("unsupported SPI_SHADER_Z_FORMAT (expected MRTZ 32_R)".into());
            }
            if colour != 0 {
                return Err("mixed MRTZ and color exports".into());
            }
            if !matches!(inputs, 0x302 | 0x702)
                || ena != inputs
                || ctx[&0x1b6] & !0x8001 != 0
                || ctx[&0x1b8] & !(1 << 24) != 0
                || users > 32
            {
                return Err("MRTZ 32_R depth-only launch".into());
            }
            let exact_discard = relift_gpu_amdgpu::lower::pixel_discard_candidate(&program);
            let retirement = pixel::depth::retirement(&program)?;
            let retire = retirement.is_some();
            let live = if let Some(live) = retirement {
                if wave != 64
                    || inputs != 0x702
                    || ctx[&0x1b6] != 0
                    || mode != 0xc0000
                    || sh[&10] & (1 << 21) == 0
                {
                    return Err("MRTZ retirement requires Wave64 XYZ and keyed clamp".into());
                }
                live
            } else if exact_discard {
                if mode != 0xc0000 || wave != 64 || ctx[&0x1b6] != 0 || inputs != 0x302 {
                    return Err("MRTZ 32_R exact discard launch".into());
                }
                let [live @ .., null, _] = program.as_slice() else {
                    return Err("MRTZ 32_R discard needs a NULL tail".into());
                };
                if null.raw[0] != 0xf8001890
                    || program.iter().filter(|i| i.name() == "EXP").count() != 2
                    || live.iter().any(|i| {
                        !i.encoding().name.starts_with("ENC_V")
                            && !i.encoding().name.starts_with("ENC_S")
                            && !i.encoding().name.ends_with("_INST_LITERAL")
                            && i.name() != "EXP"
                    })
                    || live.iter().any(|i| {
                        i.encoding().name == "ENC_VINTRP"
                            || i.name().starts_with("S_CBRANCH_") && i.name() != "S_CBRANCH_EXECZ"
                    })
                {
                    return Err(
                        "MRTZ 32_R discard needs a lane-local no-input body and NULL tail".into(),
                    );
                }
                live
            } else {
                &program
            };
            let (body, export, end) = depth_export(live)?;
            let body = if retire {
                &body[..body.len() - 3]
            } else {
                body
            };
            let interpolate = body.iter().any(|i| i.name() == "V_INTERP_P1_F32");
            let launch = pixel::Launch::new(ena, inputs)?;
            let plan = if !exact_discard && body.iter().any(|i| i.encoding().name == "ENC_SMEM") {
                Some(snapshot::prove(
                    if retire { body } else { &program },
                    users,
                )?)
            } else {
                None
            };
            let projected = interpolate || launch.vgpr(10).is_some() || plan.is_some();
            let (normalized, requirements, position_inputs) = if exact_discard {
                let last = body
                    .last()
                    .ok_or("MRTZ R source needs a bounded final move")?;
                depth_only(std::slice::from_ref(last), export)?;
                (program, 4 | 16384, 0)
            } else if projected {
                if mode != 0xc0000 || interpolate && (!center || ctx[&0x1b6] & !0x8000 != 1) {
                    return Err("MRTZ 32_R center launch".into());
                }
                let (mut normalized, flags, position) = pixel::depth::projected(
                    body,
                    export,
                    users,
                    sh[&10] & (1 << 21) != 0,
                    launch,
                    interpolate,
                    retire,
                )?;
                if retire {
                    normalized.push(live[body.len()]);
                }
                if flags & 2048 != 0 && (wave != 64 || inputs != 0x302) {
                    return Err("MRTZ lane-zero broadcast needs wave64 center XY".into());
                }
                normalized.extend([*export, *end]);
                (normalized, flags, position)
            } else {
                depth_only(body, export)?;
                (program, 4, 0)
            };
            let (mode, clamp) = pixel_key(sh[&10], requirements);
            let mut options =
                Options::graphics(Stage::Pixel, users, if interpolate { 2 } else { 0 });
            options.float_mode = (mode >> 12) as u8;
            options.ieee = mode & (1 << 23) != 0;
            options.dx10_clamp = clamp;
            if position_inputs != 0 {
                options.ps_input_addr = inputs;
                options.ps_live_inputs = Some(position_inputs | if interpolate { 2 } else { 0 });
            }
            let module = if exact_discard {
                options.wave64 = true;
                relift_gpu_amdgpu::lower::lower_pixel_discard(&normalized, &options)
            } else if projected {
                options.wave64 = wave == 64;
                relift_gpu_amdgpu::lower::lower_depth_center(&normalized, &options)
            } else {
                Isa::Ps5.lower(&normalized, &options)
            }
            .map_err(|e| e.to_string())?;
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format,
                wave,
                requirements,
                raw: None,
                raw_quads: 0,
                indirect: None,
                multiplier: None,
                tables: None,
            };
            self.record(key, pc, module, plan);
            return Ok(());
        }
        if colour == 6 && wave != 64 {
            return Err("SNORM16 requires wave64".into());
        }
        if program.first().is_some_and(|i| i.raw[0] == 0xf8001890)
            && program.iter().any(|i| i.name() == "IMAGE_STORE")
        {
            let divergent = program.iter().any(|i| i.name() == "S_AND_SAVEEXEC_B64");
            if divergent
                && program
                    .iter()
                    .any(|i| i.name().starts_with("IMAGE_") && i.name() != "IMAGE_STORE")
            {
                return Err("pixel store divergent EXEC: unproved helper coverage, image read/write alias and write order".into());
            }
            if divergent
                && !matches!(program.as_slice(), [.., cmp, save, branch, _, _]
                    if cmp.name() == "V_CMP_LE_U32"
                        && save.name() == "S_AND_SAVEEXEC_B64"
                        && branch.name() == "S_CBRANCH_EXECZ")
            {
                return Err(
                    "pixel store divergent EXEC requires live-mask and image alias proof".into(),
                );
            }
            if program.iter().any(|i| i.name() == "IMAGE_SAMPLE") {
                return Err("pixel NULL DONE requires IMAGE_STORE linkage".into());
            }
            if inputs != 0x302
                || ena != inputs
                || !matches!(colour, 0 | 4)
                || mode != 0xc0000
                || users > 32
                || wave != 64
                || ctx[&0x1b6] & !0x8000 != 0
                || ctx[&0x1b8] & !(1 << 24) != 0
            {
                return Err("pixel store launch".into());
            }
            let (spv, pair, offset) = relift_gpu_amdgpu::lower::lower_pixel_store(&program, users)
                .map_err(|e| e.to_string())?;
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format: 0,
                wave,
                requirements: 1,
                raw_quads: 0,
                raw: None,
                indirect: None,
                multiplier: None,
                tables: None,
            };
            self.pixel_stores.insert(key.clone(), (pair, offset));
            self.entries.entry(key).or_insert((pc, spv));
            return Ok(());
        }
        let flat = program.iter().any(|i| i.name() == "V_INTERP_MOV_F32");
        let persp = program
            .iter()
            .any(|i| matches!(i.name(), "V_INTERP_P1_F32" | "V_INTERP_P2_F32"));
        let declared = ctx[&0x1b6] & !0x8000;
        let snapshot_stop = [
            (inputs & !0x1c00 != 0x2302, "SPI_PS_INPUT_ADDR"),
            (ena != inputs, "SPI_PS_INPUT_ENA"),
            (!persp, "missing perspective pair"),
            (!(1..=31).contains(&declared), "SPI_PS_IN_CONTROL"),
            (
                !matches!(colour, 1 | 4 | 9) && colour >> 4 == 0,
                "SPI_SHADER_COL_FORMAT",
            ),
            (mode != 0xc0000, "RSRC1_MODE"),
            (ctx[&0x1b8] & !(1 << 24) != 0, "SPI_BARYC_CNTL"),
        ]
        .into_iter()
        .find_map(|(failed, reason)| failed.then_some(reason));
        let center_snapshot = snapshot_stop.is_none()
            && program.iter().any(|i| i.encoding().name == "ENC_SMEM")
            && relift_gpu_amdgpu::lower::pixel_discard_candidate(&program);
        if !center_snapshot && discard && (inputs != 0x2002 || !persp || quad_join) {
            if relift_gpu_amdgpu::lower::pixel_discard_candidate(&program)
                && relift_gpu_amdgpu::lower::lower_guarded_discard(&program, users, false).is_err()
            {
                return Err(discard_stop(
                    &program,
                    inputs,
                    colour,
                    snapshot_stop.unwrap_or("guarded launch"),
                ));
            }
            return Err("discard launch".into());
        }
        if !guarded
            && ena != inputs
            && (!persp
                || flat
                || program
                    .iter()
                    .any(|i| matches!(i.name(), "IMAGE_SAMPLE" | "S_LOAD_DWORDX2")))
        {
            return Err("PS input enable or depth export".into());
        }
        let mixed = flat
            && persp
            && !discard
            && !quad_join
            && inputs == 2
            && colour == 9
            && mode == 0xc0000
            && wave == 64
            && (3..=31).contains(&declared)
            && ctx[&0x1b8] & !(1 << 24) == 0;
        let extended = persp
            && !flat
            && !discard
            && !quad_join
            && center
            && (1..=31).contains(&declared)
            && (inputs != 2 || declared > 2);
        if !extended
            && !mixed
            && !center_snapshot
            && !discard
            && !guarded
            && (flat || persp)
            && (inputs != 2 || !matches!(declared, 1 | 2))
        {
            return Err("PS requires one center parameter".into());
        }
        let sample = program.iter().find(|i| {
            i.name() == "IMAGE_SAMPLE"
                || (!persp
                    && inputs == 0x302
                    && i.op().opcode == 165
                    && i.name() == "IMAGE_SAMPLE_B")
        });
        let level_zero = (1..=8).contains(&declared)
            && (2..=32).contains(&users)
            && sample.is_none()
            && program.iter().any(|i| i.name() == "IMAGE_SAMPLE_LZ")
            && (program.iter().any(|i| i.name() == "S_LOAD_DWORDX16")
                || inputs == 2
                    && ena == inputs
                    && colour == 4
                    && declared == 1
                    && program.iter().any(|i| i.name() == "S_LOAD_DWORDX2")
                    && program
                        .iter()
                        .any(|i| matches!(i.name(), "S_LOAD_DWORDX8" | "S_BUFFER_LOAD_DWORDX8")))
            && !program.iter().any(|i| i.name() == "S_WQM_B64");
        let buffered = declared == 1 && program.iter().any(|i| i.name() == "S_BUFFER_LOAD_DWORDX8");
        let constant_z = inputs == 0x402
            && colour == 0x14
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
            && program.iter().any(|i| i.name() == "S_BFM_B64")
            && program
                .iter()
                .all(|i| !i.encoding().name.contains("MIMG") || i.name() == "IMAGE_SAMPLE");
        let shifted = (1..=8).contains(&declared)
            && users <= 32
            && program.iter().any(|i| i.name() == "S_LSHL_B32")
            && (constant_z || program.iter().any(|i| i.name() == "S_BUFFER_LOAD_DWORDX4"))
            && !(buffered && colour == 4)
            && (!program.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
                || users > 4
                    && program
                        .first()
                        .is_some_and(|i| i.name() == "S_INST_PREFETCH")
                    && !program
                        .iter()
                        .any(|i| i.name().starts_with("S_CBRANCH") || i.name() == "S_BRANCH")
                    && !(users == 5
                        && declared > 1
                        && sh[&10] & (1 << 21) != 0
                        && ctx[&0x1b8] == 1 << 24))
            && !(users == 5
                && declared == 2
                && sh[&10] & (1 << 21) != 0
                && ctx[&0x1b8] == 1 << 24
                && program.iter().any(|i| i.name() == "S_LOAD_DWORDX16"));
        let constant_center = inputs == 2
            && ena == inputs
            && colour == 4
            && (1..=8).contains(&declared)
            && (2..=32).contains(&users)
            && !(matches!(users, 2 | 4) && declared == 1)
            && !(users == 2 && declared == 2 && ctx[&0x1b8] == 1 << 24)
            && !(users == 5 && declared > 1 && sh[&10] & (1 << 21) != 0 && ctx[&0x1b8] == 1 << 24)
            && !shifted
            && !buffered
            && program
                .first()
                .is_some_and(|i| i.name() == "S_INST_PREFETCH")
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
            && program.iter().any(|i| i.name() == "S_BFM_B32")
            && !program
                .iter()
                .any(|i| i.name().starts_with("S_CBRANCH") || i.name() == "S_BRANCH")
            && program
                .iter()
                .filter(|i| i.encoding().name.contains("MIMG"))
                .map(Inst::name)
                .eq(["IMAGE_SAMPLE"]);
        let array_fetch = inputs == 0x302
            && ena == inputs
            && (1..=8).contains(&declared)
            && (2..=32).contains(&users)
            && !program.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX16")
            && program
                .iter()
                .filter(|i| i.name().starts_with("IMAGE_"))
                .map(Inst::name)
                .eq(["IMAGE_LOAD", "IMAGE_SAMPLE"]);
        if shifted
            && program.iter().any(|i| i.name() == "V_INTERP_P1LL_F16")
            && (mode != 0xc0000 || sh[&10] & (1 << 21) == 0)
        {
            return Err("FP16 interpolation requires FLOAT_MODE=192 IEEE=0 DX10_CLAMP=1".into());
        }
        if shifted
            && constant_z
            && mode != 0xc0000
            && let Some(op) = program
                .iter()
                .find(|i| matches!(i.name(), "V_EXP_F32" | "V_LOG_F32" | "V_RSQ_F32"))
        {
            return Err(format!(
                "pixel {} requires FLOAT_MODE=192 IEEE=0",
                op.name()
            ));
        }
        let scalar_only = inputs == 2
            && ena == inputs
            && colour == 4
            && declared == 2
            && (2..=32).contains(&users)
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX2")
            && pixel::buffered::scalar_only(&program);
        let shifted_mrt = shifted
            && !level_zero
            && matches!(
                (inputs, colour),
                (0x302, 0x44444 | 0x444444) | (0x402, 0x14)
            )
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX8");
        if !back_edges
            && persp
            && !flat
            && !quad_join
            && !discard
            && (sample.is_some() || level_zero || scalar_only)
            && (colour == 4 && (inputs == 2 || array_fetch) || shifted_mrt)
            && mode == 0xc0000
            && wave == 64
            && ctx[&0x1b8] & !(1 << 24) == 0
            && (level_zero
                || scalar_only
                || constant_center
                || (array_fetch || shifted || buffered)
                    && program.iter().any(|i| i.name() == "S_WQM_B64"))
        {
            if constant_center && !program.iter().any(|i| i.name() == "S_WQM_B64") {
                return Err("center constant sampler requires WQM".into());
            }
            let constant_sampler = level_zero || constant_z || constant_center;
            let mut plan = if constant_sampler {
                snapshot::prove_constant_sampler(&program, users)?
            } else {
                snapshot::prove(&program, users)?
            };
            let mask = if shifted_mrt {
                if ena != inputs {
                    return Err("shifted sampler SPI_PS_INPUT_ENA".into());
                }
                let end = program.len() - 1;
                let first = program[..end]
                    .iter()
                    .position(|i| i.name() == "EXP")
                    .unwrap_or(end);
                Some(pixel::mrt_exports(&program[first..end], colour)?)
            } else {
                None
            };
            let packed_inputs = pixel::buffered::packed_inputs(&program)?;
            if packed_inputs != 0 && (!shifted || level_zero || array_fetch) {
                return Err("FP16 interpolation requires shifted sampler".into());
            }
            let channels = pixel::buffered::prove(
                &program,
                users,
                declared,
                inputs,
                colour,
                level_zero,
                constant_sampler.then_some(&mut plan.inline),
            )?;
            if constant_sampler && plan.inline.len() != plan.samples.len() {
                return Err("level-zero sampler count".into());
            }
            let mut requirements = 8192 | 256;
            if !scalar_only {
                requirements |= (1 << 31) | 1024 | 16 | 2;
            }
            if shifted_mrt {
                requirements |= 512;
            }
            if shifted || level_zero || array_fetch || scalar_only || constant_center {
                requirements |= (1 << 30) | (declared << 19);
                requirements |= dense_parameters(&channels, declared)
                    .ok_or("shifted sampler sparse parameters")?;
            } else if channels != [3, 0, 0, 0] {
                return Err("buffered pixel parameter channels".into());
            }
            let (mode, clamp) = pixel_key(sh[&10], requirements);
            let mut o = Options::graphics(Stage::Pixel, users, inputs);
            o.float_mode = (mode >> 12) as u8;
            o.ieee = false;
            o.dx10_clamp = clamp;
            o.color_format = colour;
            o.combined_sampler = !scalar_only;
            let body;
            let instructions = if constant_sampler {
                body = program
                    .iter()
                    .copied()
                    .filter(|i| {
                        !matches!(
                            i.name(),
                            "S_MOV_B64" | "S_MOVK_I32" | "S_BFM_B32" | "S_BFM_B64"
                        )
                    })
                    .collect::<Vec<_>>();
                &body[..]
            } else {
                &program[..]
            };
            let spv = relift_gpu_amdgpu::lower::lower_pixel_snapshot(instructions, &o)
                .map_err(|e| e.to_string())?;
            if let Some(mask) = mask {
                self.shader_masks.insert(code.clone(), mask);
            }
            if packed_inputs != 0 {
                self.packed_inputs.insert(code.clone(), packed_inputs);
            }
            self.arithmetic_channels.insert(code.clone(), channels);
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format: 0,
                wave,
                requirements,
                raw: None,
                raw_quads: 0,
                indirect: None,
                multiplier: None,
                tables: None,
            };
            self.record(key, pc, spv, Some(plan));
            return Ok(());
        }

        let mut structured = None;
        let loop_flags = if back_edges && !discard_loop {
            let flags = match pixel::loops::validate(&program, users, colour) {
                Ok(flags) => flags,
                Err(_) => {
                    if sample.is_some() || program.iter().any(|i| i.name() == "IMAGE_GET_LOD") {
                        if program.iter().any(|i| i.name() == "V_READFIRSTLANE_B32") {
                            use relift_gpu_amdgpu::cfg::{Graph, WaveSize, progress};
                            let graph = Graph::decode_fragment(super::OrdinaryLaunch, &code)
                                .map_err(|_| "pixel first lane loop graph")?;
                            let width = if wave == 32 {
                                WaveSize::Wave32
                            } else {
                                WaveSize::Wave64
                            };
                            progress::prove(&graph, width)
                                .map_err(|_| "pixel first lane loop progress unproved")?;
                            return Err("pixel first lane loop derivative control unproved".into());
                        }
                        return Err("pixel loop derivative control unproved".into());
                    }
                    let (addr, flags) = if persp && center {
                        let wide = program
                            .iter()
                            .any(|i| i.name() == "V_INTERP_P2_F32" && i.raw[0] & 0x200 != 0);
                        (2, 256 | if wide { 128 } else { 0 })
                    } else if inputs == 0x302 && ena == inputs && declared <= 31 {
                        (inputs, 1)
                    } else if inputs == 2 && ena == inputs {
                        (0, 4)
                    } else {
                        return Err("structured pixel loop input mapping".into());
                    };
                    let mut options = Options::graphics(Stage::Pixel, users, addr);
                    options.float_mode = (mode >> 12) as u8;
                    options.ieee = mode & (1 << 23) != 0;
                    options.color_format = colour;
                    options.wave64 = wave == 64;
                    structured = Some(
                        relift_gpu_amdgpu::lower::lower_pixel_loop(&code, &options)
                            .map_err(|e| e.to_string())?,
                    );
                    flags
                }
            };
            if mode != 0xc0000
                || users > 32
                || flat
                || structured.is_none() && !matches!(colour, 4 | 9)
            {
                return Err("pixel loop format or register mode".into());
            }
            if structured.is_some() && flags == 1 && ctx[&0x1b8] & !(1 << 24) == 0 {
                Some(flags)
            } else if extended && flags & 32768 == 0 && ctx[&0x1b8] == 0 {
                let last = (flags >> 24).max(u32::from(flags & 0x20000 != 0));
                if last >= declared {
                    return Err("PS interpolation count".into());
                }
                Some(flags | (declared << 19))
            } else if inputs == 2 && declared == 1 && ctx[&0x1b8] == 0 {
                Some(flags)
            } else {
                return Err("pixel loop input mapping".into());
            }
        } else {
            None
        };
        if (quad_join || discard) && !center_snapshot {
            if discard {
                if colour != 4 || mode != 0xc0000 || ctx[&0x1b6] != 1 || flat {
                    return Err("guarded quad launch".into());
                }
            } else {
                let control = ctx[&0x1b6];
                let targets = (u32::BITS - colour.leading_zeros()).div_ceil(4);
                let fp16 = targets != 0 && colour == 0x4444_4444 >> (4 * (8 - targets));
                let mut failures = Vec::new();
                for (field, value, valid) in [
                    (
                        "SPI_SHADER_PGM_RSRC2_PS.USER_SGPR",
                        users,
                        relift_gpu_amdgpu::lower::guarded_pixel_user_sgprs(users),
                    ),
                    ("SPI_SHADER_COL_FORMAT", colour, fp16),
                    (
                        "SPI_SHADER_PGM_RSRC1_PS.FLOAT_MODE",
                        (mode >> 12) & 0xff,
                        (mode >> 12) & 0xff == 0xc0,
                    ),
                    (
                        "SPI_SHADER_PGM_RSRC1_PS.IEEE_MODE",
                        mode >> 23,
                        mode >> 23 == 0,
                    ),
                    (
                        "SPI_PS_IN_CONTROL.NUM_INTERP",
                        control & 0x3f,
                        (1..=31).contains(&(control & 0x3f)),
                    ),
                    (
                        "SPI_PS_IN_CONTROL.PS_W32_EN",
                        (control >> 15) & 1,
                        (control >> 15) & 1 == 0,
                    ),
                    (
                        "SPI_PS_IN_CONTROL.OTHER_BITS",
                        control & !0x803f,
                        control & !0x803f == 0,
                    ),
                ] {
                    if !valid {
                        failures.push(format!("{field}={value:#x}"));
                    }
                }
                if !failures.is_empty() {
                    return Err(format!("guarded quad launch {}", failures.join(", ")));
                }
            }
            let mut requirements =
                256 | 2 | 16 | 1024 | 4096 | 8192 | if discard { 16384 } else { 2048 };
            if declared > 1 {
                requirements |= declared << 19;
            }
            let mask = if colour != 4 {
                requirements |= 512;
                let end = program.len() - 1;
                let start = program[..end]
                    .iter()
                    .position(|i| i.name() == "EXP")
                    .unwrap_or(end);
                Some(pixel::mrt_exports(&program[start..end], colour)?)
            } else if !discard && program.iter().filter(|i| i.name() == "EXP").count() != 1 {
                return Err("guarded quad packed export".into());
            } else {
                None
            };
            let (mode, clamp) = pixel_key(sh[&10], requirements);
            let clamp = clamp.ok_or("guarded quad clamp key")?;
            let mut plan = None;
            let (record, spv) = if discard {
                indirect::discard(&program, users, clamp)?
            } else {
                let result = indirect::quad(&program, users, clamp, &mut plan)?;
                let mut channels = [0; 4];
                let mut count = 0;
                for i in program.iter().filter(|i| i.name().starts_with("V_INTERP_")) {
                    let attr = i.raw[0] >> 10 & 63;
                    if attr >= declared {
                        return Err("guarded quad parameter count".into());
                    }
                    count = count.max(attr + 1);
                    record_channels(&mut channels, attr, 1 << (i.raw[0] >> 8 & 3));
                }
                let flags =
                    dense_parameters(&channels, count).ok_or("guarded quad sparse parameters")?;
                if flags != 0 {
                    requirements |= flags;
                    self.arithmetic_channels.insert(code.clone(), channels);
                }
                result
            };
            if let Some(mask) = mask {
                self.shader_masks.insert(code.clone(), mask);
            }
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format: 0,
                wave,
                requirements,
                raw: None,
                raw_quads: 0,
                indirect: Some(record),
                multiplier: None,
                tables: None,
            };
            self.record(key, pc, spv, plan);
            return Ok(());
        }
        let compare = program.iter().any(|i| i.name() == "IMAGE_SAMPLE_C_LZ");
        let sampled = program.iter().find(|i| {
            matches!(
                i.name(),
                "IMAGE_SAMPLE_D" | "IMAGE_SAMPLE_L" | "IMAGE_SAMPLE_B"
            )
        });
        let lod = program.iter().any(|i| i.name() == "IMAGE_GET_LOD");
        let scalar_reads = program.iter().any(|i| i.encoding().name == "ENC_SMEM");
        let snapshot_lod = lod
            && scalar_reads
            && wave == 64
            && colour == 9
            && matches!(inputs, 0 | 0x100)
            && declared == 0
            && !flat
            && !persp
            && mode == 0xc0000
            && ctx[&0x1b8] & !(1 << 24) == 0;
        if !discard
            && !quad_join
            && !center_snapshot
            && lod
            && !snapshot_lod
            && relift_gpu_amdgpu::lower::pixel_discard_candidate(&program)
        {
            if scalar_reads {
                let cause = snapshot_stop.unwrap_or("IMAGE_GET_LOD launch");
                return Err(format!("pixel discard snapshot: {cause}"));
            }
            if !matches!(inputs, 0 | 0x100)
                || declared != 0
                || flat
                || persp
                || colour != 9
                || mode != 0xc0000
                || wave != 64
                || ctx[&0x1b8] & !(1 << 24) != 0
            {
                return Err("pixel discard IMAGE_GET_LOD needs proven quad input launch".into());
            }
            let mut options = Options::graphics(Stage::Pixel, users, inputs);
            options.float_mode = 0xc0;
            options.ieee = false;
            options.color_format = colour;
            options.wave64 = true;
            options.combined_sampler = true;
            let spv = relift_gpu_amdgpu::lower::lower_pixel_discard(&program, &options)
                .map_err(|e| e.to_string())?;
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format: 0,
                wave,
                requirements: 16384 | 2 | 16,
                raw: None,
                raw_quads: 0,
                indirect: None,
                multiplier: None,
                tables: None,
            };
            self.record(key, pc, spv, None);
            return Ok(());
        }
        if center_snapshot
            || !discard
                && !quad_join
                && (inputs == 0
                    || inputs == 0x100
                        && (snapshot_lod || (sampled.is_some() || compare) && !scalar_reads))
                && declared == 0
                && !flat
                && !persp
                && (sample.is_none() || snapshot_lod)
                && (colour == 9 || colour >> 4 != 0)
                && mode == 0xc0000
                && ctx[&0x1b8] & !(1 << 24) == 0
                && relift_gpu_amdgpu::lower::pixel_discard_candidate(&program)
        {
            let mut options = Options::graphics(Stage::Pixel, users, inputs);
            options.float_mode = 0xc0;
            options.ieee = false;
            options.color_format = colour;
            options.wave64 = wave == 64;
            let fetch = program.iter().any(|i| i.name() == "IMAGE_LOAD");
            let snapshot = scalar_reads;
            if compare
                && snapshot
                && !program
                    .iter()
                    .filter(|i| i.name() == "IMAGE_SAMPLE_C_LZ")
                    .all(relift_gpu_amdgpu::lower::discard_sample_clz_form)
            {
                return Err("pixel discard needs IMAGE_SAMPLE_C_LZ operand support".into());
            }
            let mrt = colour >> 4 != 0;
            let mask = if mrt || center_snapshot && colour != 9 {
                if !snapshot
                    && let Some(i) = program.iter().find(|i| i.name().starts_with("IMAGE_"))
                {
                    return Err(format!("pixel discard MRT needs {} linkage", i.name()));
                }
                Some(
                    discard_mrt_exports(&program, colour)
                        .map_err(|e| format!("pixel discard MRT: {e}"))?,
                )
            } else {
                None
            };
            let (mode, requirements, spv, plan) = if snapshot {
                let program = quad_sampler::fold(&program, inputs, options.wave64)?;
                let mut plan = match loop_snapshot {
                    Some(plan) => plan,
                    None => snapshot::prove_discard(&program, users, options.wave64)?,
                };
                let mut channels = [0; 4];
                let packed = pixel::buffered::packed_inputs(&program)?;
                let input = if center_snapshot {
                    let mut flags = 256 | (declared << 19);
                    let mut last = 0;
                    for i in program.iter() {
                        let (attr, chan) = match i.name() {
                            "V_INTERP_P1_F32" => {
                                if i.raw[0] >> 10 & 63 >= declared {
                                    return Err("pixel discard snapshot interpolation count".into());
                                }
                                continue;
                            }
                            "V_INTERP_P2_F32" | "V_INTERP_MOV_F32" => {
                                (i.raw[0] >> 10 & 63, i.raw[0] >> 8 & 3)
                            }
                            "V_INTERP_P1LL_F16" | "V_INTERP_P2_F16" => {
                                (i.raw[1] & 63, i.raw[1] >> 6 & 3)
                            }
                            _ => continue,
                        };
                        if attr >= declared {
                            return Err("pixel discard snapshot interpolation count".into());
                        }
                        if i.name() == "V_INTERP_MOV_F32" {
                            plan.flat_params |= 1 << attr;
                        }
                        record_channels(&mut channels, attr, 1 << chan);
                        match attr {
                            0 if chan >= 2 => flags |= 128,
                            1 => flags |= 1 << 17,
                            2.. => last = last.max(attr),
                            _ => (),
                        }
                    }
                    flags | last << 24
                } else {
                    4
                };
                let requirements = input | 16384 | 8192;
                let requirements = requirements
                    | if plan.samples.is_empty() {
                        0
                    } else {
                        (1 << 31) | 1024 | 2 | 16
                    };
                let (mode, clamp) = pixel_key(sh[&10], requirements);
                options.dx10_clamp = clamp;
                options.combined_sampler = !plan.samples.is_empty();
                let spv =
                    relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&program, &options)
                        .map_err(|e| e.to_string())?;
                if packed != 0 {
                    if plan.flat_params & 3 != 0 {
                        return Err(
                            "pixel discard FP16 requires perspective PARAM0 and PARAM1".into()
                        );
                    }
                    if !(3..=8).contains(&declared)
                        || dense_parameters(&channels, declared).is_none()
                    {
                        return Err("pixel discard FP16 needs dense extra parameters".into());
                    }
                    self.packed_inputs.insert(code.clone(), packed);
                }
                if center_snapshot {
                    self.arithmetic_channels.insert(code.clone(), channels);
                }
                (mode, requirements, spv, Some(plan))
            } else if let Some(sample) = sampled {
                let array = sample.field("DIM") == Some(5);
                let requirements = 4 | 16384 | 8192 | 2 | 16 | (u32::from(array) << 29);
                let (mode, clamp) = pixel_key(sh[&10], requirements);
                options.dx10_clamp = clamp;
                options.combined_sampler = true;
                let spv = relift_gpu_amdgpu::lower::lower_pixel_discard(&program, &options)
                    .map_err(|e| e.to_string())?;
                (mode, requirements, spv, None)
            } else {
                options.combined_sampler = compare;
                let spv = relift_gpu_amdgpu::lower::lower_pixel_discard(&program, &options)
                    .map_err(|e| e.to_string())?;
                if compare {
                    self.depth_compare_samples.insert(code.clone());
                }
                (
                    mode,
                    4 | 16384 | if fetch || compare { 2 | 16 } else { 0 },
                    spv,
                    None,
                )
            };
            if let Some(mask) = mask {
                self.shader_masks.insert(code.clone(), mask);
            }
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format: 0,
                wave,
                requirements: requirements | (u32::from(mrt) << 9),
                raw: None,
                raw_quads: 0,
                indirect: None,
                multiplier: None,
                tables: None,
            };
            self.record(key, pc, spv, plan);
            return Ok(());
        }
        let multiplier =
            if persp && sample.is_none() && program.iter().any(|i| i.name() == "S_LOAD_DWORDX2") {
                for (field, value, valid) in [
                    ("USER_SGPR", users, (2..=32).contains(&users)),
                    ("SPI_SHADER_COL_FORMAT", colour, colour == 4),
                    ("RSRC1_MODE", mode, mode == 0xc0000),
                    ("SPI_PS_IN_CONTROL", ctx[&0x1b6], ctx[&0x1b6] & !0x8000 == 1),
                    ("SPI_BARYC_CNTL", ctx[&0x1b8], ctx[&0x1b8] & !(1 << 24) == 0),
                    ("flat", u32::from(flat), !flat),
                ] {
                    if !valid {
                        return Err(format!("PS multiplier {field}={value:#x}"));
                    }
                }
                Some(pixel::multiplier::prove(&program, users)?)
            } else {
                None
            };
        let center_inline = matches!(users, 2 | 4)
            && declared == 1
            && inputs == 2
            && program.iter().any(|i| i.name() == "S_BFM_B32")
            && program.iter().any(|i| i.name() == "S_WQM_B64")
            && !program
                .iter()
                .any(|i| i.name().starts_with("S_CBRANCH") || i.name() == "IMAGE_SAMPLE_LZ");
        let indexed_pair = users == 5
            && inputs == 2
            && declared == 2
            && program.iter().any(|i| i.name() == "S_LOAD_DWORDX16");
        if persp
            && !flat
            && (center_inline || users == 2 || users == 5 && sh[&10] & (1 << 21) != 0)
            && colour == 4
            && mode == 0xc0000
            && (inputs == 2 || users == 5 && inputs == 0x302)
            && (center_inline
                || declared == 2
                || users == 5 && inputs == 2 && (3..=8).contains(&declared))
            && wave == 64
            && (ctx[&0x1b8] == 1 << 24 || center_inline && ctx[&0x1b8] == 0)
            && sample.is_some()
            && (indexed_pair || program.iter().any(|i| i.name() == "S_LOAD_DWORDX8"))
        {
            let planes = program.iter().any(|i| i.name() == "IMAGE_SAMPLE_LZ");
            let layered = inputs == 0x302;
            let (record, body) = if layered {
                (indirect::Record::layered(), program.to_vec())
            } else if users == 5 {
                indirect::indexed_sampler(&program, declared, indexed_pair)?
            } else if planes {
                (indirect::plane_snapshot(&program)?, program.to_vec())
            } else {
                let (record, body) = indirect::inline_sampler(&program, users)?;
                if center_inline {
                    pixel::prove_sampler_inputs(&body, users, 1, 1)?;
                } else {
                    pixel::prove_inline_sampler(&body, users)?;
                }
                (record, body)
            };
            let mut requirements = (1 << 31) | 8192 | 1024 | 256 | 16 | 2;
            if !center_inline {
                requirements |= (1 << 17) | 128;
            }
            if declared > 2 {
                let mut channels = [0; 4];
                for i in body.iter().filter(|i| i.name() == "V_INTERP_P1_F32") {
                    let attr = (i.raw[0] >> 10) & 63;
                    if attr >= declared {
                        return Err("indexed sampler interpolation count".into());
                    }
                    record_channels(&mut channels, attr, 1 << ((i.raw[0] >> 8) & 3));
                }
                self.arithmetic_channels.insert(code.clone(), channels);
                requirements |= declared << 19;
            }
            let (mode, clamp) = pixel_key(sh[&10], requirements);
            let key = Variant {
                stage: 1,
                code,
                users,
                mode,
                inputs,
                colour,
                depth_format: 0,
                wave,
                requirements,
                raw: None,
                raw_quads: 0,
                indirect: Some(record),
                multiplier: None,
                tables: None,
            };
            let mut options = Options::graphics(Stage::Pixel, users, inputs);
            options.float_mode = (mode >> 12) as u8;
            options.ieee = false;
            options.dx10_clamp = clamp;
            options.color_format = colour;
            options.combined_sampler = true;
            {
                let spv = if layered {
                    options.wave64 = true;
                    relift_gpu_amdgpu::lower::lower_layered_sample(&body, &options)
                } else if planes {
                    relift_gpu_amdgpu::lower::lower_plane_snapshot(&body, &options)
                } else {
                    relift_gpu_amdgpu::lower::lower_inline_prefetched_texture(
                        &body,
                        &options,
                        record.indexed_pair(),
                    )
                }
                .map_err(|e| e.to_string())?;
                self.record(key, pc, spv, None);
            }
            return Ok(());
        }
        let joined =
            if persp && sample.is_some() && program.iter().any(|i| i.name() == "S_LOAD_DWORDX8") {
                for (field, value, valid) in [
                    (
                        "SPI_SHADER_PGM_RSRC2_PS.USER_SGPR",
                        users,
                        (2..=32).contains(&users),
                    ),
                    (
                        "SPI_SHADER_COL_FORMAT",
                        colour,
                        pixel::joined_format(colour),
                    ),
                    ("SPI_SHADER_PGM_RSRC1_PS.MODE", mode, mode == 0xc0000),
                    (
                        "SPI_PS_IN_CONTROL",
                        ctx[&0x1b6],
                        (1..=31).contains(&ctx[&0x1b6]),
                    ),
                    (
                        "SPI_PS_INPUT_ADDR",
                        inputs,
                        matches!(inputs, 2 | 0x302 | 0x402) && ena == inputs,
                    ),
                    ("flat_interpolation_present", u32::from(flat), !flat),
                ] {
                    if !valid {
                        return Err(format!("pixel guarded center launch {field}={value:#x}"));
                    }
                }
                if (colour != 4 || declared != 1 || inputs != 2) && ctx[&0x1b8] & !(1 << 24) != 0 {
                    return Err("pixel guarded center barycentric controls".into());
                }
                Some(indirect::joined(&program, users)?)
            } else {
                None
            };
        let arithmetic = colour == 4
            && persp
            && !flat
            && sample.is_none()
            && multiplier.is_none()
            && program
                .iter()
                .any(|i| matches!(i.name(), "V_MUL_F32" | "V_MAC_F32"));
        let mut mixed_plan = None;
        let mut flat_params = 0;
        let mut branch_plan = None;
        let mut packed_z = false;
        let mut rg_pair = false;
        let requirements = if let Some(flags) = loop_flags {
            flags | if colour > 15 { 512 } else { 0 }
        } else if mixed {
            if program.iter().any(|i| i.encoding().name == "ENC_SMEM") {
                mixed_plan = Some(snapshot::prove(&program, users)?);
            }
            let (flags, mask, channels) = pixel::mixed::prove(&program, users, declared)?;
            flat_params = mask;
            self.flat_params.insert(code.clone(), mask);
            self.arithmetic_channels.insert(code.clone(), channels);
            flags
        } else if arithmetic {
            if !center
                || mode != 0xc0000
                || !(1..=31).contains(&declared)
                || ctx[&0x1b8] & !(1 << 24) != 0
            {
                return Err("PS arithmetic launch".into());
            }
            let start = program
                .iter()
                .position(|i| !matches!(i.name(), "S_INST_PREFETCH" | "S_NOP"))
                .unwrap_or(program.len());
            let [first, body @ .., export, end] = &program[start..] else {
                return Err("incomplete arithmetic pixel program".into());
            };
            if first.raw[0] != 0xbefc0300 | users {
                return Err("arithmetic pixel primitive mask".into());
            }
            let flags = match pixel::arithmetic(body, export, end) {
                Ok(flags) => flags,
                Err(reason)
                    if inputs == 2
                        && ena == inputs
                        && declared == 1
                        && !back_edges
                        && body.iter().any(|i| i.encoding().name.contains("SDWA")) =>
                {
                    let wide = body
                        .iter()
                        .any(|i| i.name() == "V_INTERP_P2_F32" && i.raw[0] & 0x200 != 0);
                    let flags = (1 << 30) | 256 | 8192 | if wide { 128 } else { 0 };
                    let mut options = Options::graphics(Stage::Pixel, users, inputs);
                    options.float_mode = (mode >> 12) as u8;
                    options.ieee = false;
                    options.color_format = colour;
                    options.wave64 = wave == 64;
                    options.dx10_clamp = pixel_key(sh[&10], flags).1;
                    structured = Some(
                        relift_gpu_amdgpu::lower::lower_pixel_sdwa(&code, &options)
                            .map_err(|e| format!("{reason}; {e}"))?,
                    );
                    flags
                }
                Err(reason) => return Err(reason),
            };
            let mut channels = [0; 4];
            for i in body.iter().filter(|i| i.name() == "V_INTERP_P2_F32") {
                record_channels(
                    &mut channels,
                    (i.raw[0] >> 10) & 63,
                    1 << ((i.raw[0] >> 8) & 3),
                );
            }
            self.arithmetic_channels
                .entry(code.clone())
                .or_insert(channels);
            if ((flags >> 24) & 31).max(u32::from(flags & 0x20000 != 0)) >= declared {
                return Err("PS interpolation count".into());
            }
            flags | (declared << 19)
        } else if multiplier.is_some() {
            256 | 128 | 262144 | 8192
        } else if let Some((_, body)) = &joined {
            if pixel::prove_edges(body, users, colour, true, inputs, false)? != 256 {
                return Err("pixel guarded center parameter".into());
            }
            let params = if declared > 1 { declared << 19 } else { 0 };
            256 | 2 | 16 | 4096 | params | if colour > 15 { 512 } else { 0 }
        } else if extended {
            if ctx[&0x1b8] & !(1 << 24) != 0 {
                return Err("PS extended center launch".into());
            }
            let flags = perspective(&program, users, colour, mode).or_else(|reason| {
                if users <= 32
                    && matches!(colour, 4 | 9)
                    && mode == 0xc0000
                    && sample.is_none()
                    && program.iter().any(|i| i.name().starts_with("S_CBRANCH_"))
                {
                    pixel::prove(&program, users, colour, false)
                } else {
                    Err(reason)
                }
            })?;
            let last = (flags >> 24).max(u32::from(flags & 0x20000 != 0));
            if last >= declared {
                return Err("PS interpolation count".into());
            }
            flags | (declared << 19)
        } else if persp {
            perspective(&program, users, colour, mode).or_else(|reason| {
                if colour == 4
                    && inputs == 2
                    && ena == inputs
                    && declared == 1
                    && mode == 0xc0000
                    && users <= 32
                    && ctx[&0x1b8] & !(1 << 24) == 0
                    && let Some(flags) = pixel::center_rg(&program, users)
                {
                    rg_pair = true;
                    return Ok(flags);
                }
                if ctx[&0x1b6] & !0x8000 != 1 {
                    return Err(reason);
                }
                pixel::fallback(&program, users, colour, inputs, mode, reason)
            })?
        } else if let (0x302, Some(i)) = (inputs, sample) {
            const POSITION_TEXTURE_COMBINED: u32 = 1 | 2 | 16;
            const VOLUME: u32 = 8;
            match i.field("DIM") {
                Some(1) => POSITION_TEXTURE_COMBINED,
                Some(2) => POSITION_TEXTURE_COMBINED | VOLUME,
                Some(5) if i.op().opcode == 160 => POSITION_TEXTURE_COMBINED | (1 << 29),
                _ => return Err("IMAGE_SAMPLE dimension".into()),
            }
        } else {
            independent(&program, users, colour, wave == 64)
                .or_else(|reason| pixel::fallback(&program, users, colour, inputs, mode, reason))
                .or_else(|reason| {
                    if !matches!(
                        reason.as_str(),
                        "pixel branch unsupported S_LOAD_DWORDX4"
                            | "pixel branch unsupported S_LOAD_DWORDX8"
                    ) || inputs & 0x302 != 0x302
                    {
                        return Err(reason);
                    }
                    let (flags, plan) = pixel::branch_snapshot(&program, users, colour)?;
                    branch_plan = Some(plan);
                    Ok::<_, String>(flags)
                })
                .or_else(|reason| {
                    if colour == 4
                        && inputs == 0x402
                        && ena == inputs
                        && declared == 0
                        && users <= 32
                        && mode == 0xc0000
                        && ctx.get(&0x1b8).is_some_and(|b| b & !(1 << 24) == 0)
                        && pixel::packed_z(&program)
                    {
                        packed_z = true;
                        return Ok(1);
                    }
                    if colour != 4 || !independent_rg(&program, users, wave == 64) {
                        return Err(reason);
                    }
                    rg_pair = true;
                    Ok(4)
                })
                .or_else(|reason| {
                    let launch = (inputs, ena, ctx[&0x1b8]);
                    if !scalar_reads
                        || !matches!(launch, (0, 0, 0) | (2, 2, 0x1000000))
                        || colour != 4
                        || mode != 0xc0000
                        || ctx[&0x1b6] != 0
                    {
                        return Err(reason);
                    }
                    let flags = 4 | 8192;
                    let (plan, module) = frozen_scalar(&code, &program, users, sh[&10])?;
                    structured = Some(module);
                    branch_plan = Some(plan);
                    Ok(flags)
                })?
        };
        if requirements == pixel::POSITION_DISCARD_MRT {
            let mask = discard_mrt_exports(&program, colour)?;
            self.shader_masks.insert(code.clone(), mask);
        } else if requirements & 512 != 0 && colour != 0x74 {
            let count = (u32::BITS - colour.leading_zeros()).div_ceil(4) as usize;
            let exports = &program[program.len() - 1 - count..program.len() - 1];
            let mask = pixel::mrt_exports(exports, colour)?;
            if mask != u32::MAX >> (4 * (8 - count)) {
                self.shader_masks.insert(code.clone(), mask);
            }
        }
        let second = requirements & 0x20000 != 0;
        if !arithmetic
            && !mixed
            && joined.is_none()
            && !extended
            && (flat || persp)
            && (requirements >> 24 != 0
                || declared != 1 + u32::from(second)
                || second && requirements & (512 | 4096) != 0)
        {
            return Err("PS interpolation count".into());
        }
        let position_quad = requirements & (1 | 2048) == (1 | 2048);
        if position_quad {
            if ctx[&0x1b6] != 0 || ctx[&0x1b8] & !(1 << 24) != 0 {
                return Err("pixel position quad raster state".into());
            }
        } else if requirements & (2048 | 65536) != 0 && (ctx[&0x1b6] != 1 || ctx[&0x1b8] != 0) {
            return Err("pixel quad raster state".into());
        }
        let resolved = if requirements == 19 && program.iter().any(|i| i.name() == "S_LOAD_DWORDX8")
        {
            Some(indirect::resolve(&program, users)?)
        } else {
            joined
        };
        let (mode, clamp) = pixel_key(sh[&10], requirements);
        let key = Variant {
            stage: 1,
            code,
            users,
            mode,
            inputs,
            colour,
            depth_format: 0,
            wave,
            requirements: requirements | if resolved.is_some() { 1024 } else { 0 },
            raw: None,
            raw_quads: 0,
            indirect: resolved.as_ref().map(|(record, _)| *record),
            multiplier: multiplier.as_ref().map(|(path, _)| *path),
            tables: None,
        };
        {
            let mut options = Options::graphics(
                Stage::Pixel,
                users,
                if extended {
                    2
                } else if sample.is_some() || persp || position_quad {
                    inputs
                } else {
                    0
                },
            );
            options.float_mode = (mode >> 12) as u8;
            options.ieee = mode & (1 << 23) != 0;
            options.dx10_clamp = clamp;
            options.color_format = colour;
            options.combined_sampler = sample.is_some();
            options.flat_param0 = flat && !mixed;
            options.wave64 = wave == 64
                && program
                    .iter()
                    .any(|i| relift_gpu_amdgpu::lower::ps5_zero_ballot(i).is_some());
            let spv = if let Some(words) = structured {
                Ok(words)
            } else if mixed {
                use relift_gpu_amdgpu::lower::lower_mixed_center_wave;
                lower_mixed_center_wave(&program, &options, flat_params, wave)
            } else if packed_z {
                options.ps_input_addr = inputs;
                options.ps_live_inputs = Some(0x400);
                Isa::Ps5.lower(&program, &options)
            } else if !position_quad && requirements & 3 == 1 {
                if ena != inputs || ctx[&0x1b8] & !(1 << 24) != 0 {
                    return Err("pixel position branch raster inputs".into());
                }
                options.ps_input_addr = inputs;
                if requirements == pixel::POSITION_DISCARD_MRT {
                    options.wave64 = wave == 64;
                    options.ps_input_addr = 0x302;
                    relift_gpu_amdgpu::lower::lower_pixel_discard_snapshot(&program, &options)
                } else if branch_plan.is_some() {
                    relift_gpu_amdgpu::lower::lower_position_snapshot(&program, &options)
                } else {
                    relift_gpu_amdgpu::lower::lower_position_branch(&program, &options)
                }
            } else if let Some((_, body)) = multiplier {
                options.user_sgprs = 4;
                Isa::Ps5.lower(&body, &options)
            } else if let Some((_, body)) = &resolved
                && persp
            {
                if matches!(inputs, 0x302 | 0x402) {
                    options.ps_input_addr = inputs;
                    relift_gpu_amdgpu::lower::lower_guarded_center_position(body, &options)
                } else {
                    Isa::Ps5.lower(body, &options)
                }
            } else if let Some((_, body)) = resolved {
                relift_gpu_amdgpu::lower::lower_guarded_point(
                    &body,
                    &options,
                    [program[0], program[1]],
                )
            } else {
                Isa::Ps5.lower(&program, &options)
            }
            .map_err(|e| e.to_string())?;
            if rg_pair {
                self.independent_rg.insert(key.clone());
            }
            self.record(key, pc, spv, branch_plan.or(mixed_plan));
        }
        Ok(())
    }

    /// Packed records precede the header with its size and the code size.
    /// Only the uploaded copy needs GPU alignment. Confine relative table
    /// lookups to the header, and never use the file location for dispatch.
    fn packed(&mut self, base: u64, bytes: &[u8]) -> bool {
        let mut found = false;
        for (start, _) in bytes.iter().enumerate().filter(|(_, b)| **b == b'1') {
            let Some(prefix) = start.checked_sub(8) else {
                continue;
            };
            let Some(h) = bytes[start..].get(..96) else {
                break;
            };
            if &h[..8] != b"1234\x18\0\0\0" || !matches!(h[90], 1 | 2) {
                continue;
            }
            let size = word(&bytes[prefix..]) as usize;
            let len = word(&bytes[prefix + 4..]) as usize;
            if size < 96
                || !size.is_multiple_of(4)
                || len == 0
                || !len.is_multiple_of(4)
                || len != word(&h[68..]) as usize
            {
                continue;
            }
            let Some(header) = bytes[start..].get(..size) else {
                continue;
            };
            let Some(code) = bytes[start + size..].get(..len) else {
                continue;
            };
            let Some(addr) = base.checked_add(start as u64) else {
                continue;
            };
            let Some(source) = addr.checked_add(size as u64) else {
                continue;
            };
            found = true;
            if let Err(e) = self.lower(&[(addr, header)], addr, source, h, code) {
                *self.omitted.entry(format!("packed: {e}")).or_default() += 1;
            }
        }
        found
    }

    pub(super) fn whole(&mut self, loads: Loads<'_>) {
        for &(base, bytes) in loads {
            self.packed(base, bytes);
            for (i, window) in bytes.windows(19).enumerate() {
                if window[14] == 0xe8
                    && window[..3] == [0x48, 0x8d, 0x35]
                    && let Some((addr, pc)) = arguments(loads, base + i as u64 + 19)
                    && let Some(h) = at(loads, addr).and_then(|d| d.get(..96))
                    && &h[..8] == b"1234\x18\0\0\0"
                    && matches!(h[90], 1 | 2)
                    && let Err(e) = self.add(loads, addr, pc, h)
                {
                    *self.omitted.entry(e).or_default() += 1;
                }
            }
        }
    }

    pub(super) fn discover(&mut self, loads: Loads<'_>, found: &relift_orbis::Discovered) {
        for &(base, bytes) in loads {
            self.packed(base, bytes);
        }
        for f in found.layout.functions.values() {
            for &(_, ret) in &f.calls {
                if let Some((addr, pc)) = arguments(loads, ret)
                    && let Some(h) = at(loads, addr).and_then(|d| d.get(..96))
                    && &h[..8] == b"1234\x18\0\0\0"
                    && matches!(h[90], 1 | 2)
                    && [19, 12, 5].into_iter().all(|d| f.contains(ret - d))
                    && let Err(e) = self.add(loads, addr, pc, h)
                {
                    *self.omitted.entry(e).or_default() += 1;
                }
            }
        }
    }

    pub(super) fn emit_indirect(&self, c: &mut String) -> Result<String, BoxError> {
        let mut count = 0;
        for (row, key) in self.entries.keys().enumerate() {
            if key.stage == 1
                && let Some(plan) = self.pixel_snapshots.get(key)
                && (!plan.samples.is_empty() || plan.extended())
            {
                if count == 0 {
                    writeln!(c, "static const rl_orbis_indirect indirect[] = {{")?;
                }
                plan.emit_samples(c, row)?;
                count += 1;
            } else if let Some(record) = key.indirect {
                if count == 0 {
                    writeln!(c, "static const rl_orbis_indirect indirect[] = {{")?;
                }
                record.emit(c, row)?;
                count += 1;
            }
        }
        if count == 0 {
            return Ok(String::new());
        }
        writeln!(c, "}};")?;
        Ok(format!(", .indirect = indirect, .indirect_count = {count}"))
    }

    pub(super) fn warnings(&self) -> impl Iterator<Item = String> {
        self.omitted.iter().map(|(reason, count)| {
            format!("warning: PS5 graphics omitted ({count} calls): {reason}")
        })
    }

    pub(super) fn has_trig(&self) -> bool {
        self.entries
            .values()
            .any(|(_, spv)| pixel_logexp_table(spv) == Ok(3))
    }

    pub(super) fn emit(&self, c: &mut String) -> Result<(&'static str, usize), BoxError> {
        if let Some(reason) = self.conflict {
            return Err(reason.into());
        }
        for warning in self.warnings() {
            eprintln!("{warning}");
        }
        if self.entries.is_empty() {
            return Ok(("NULL", 0));
        }
        if self.has_trig() {
            c.push_str("extern const uint8_t rl_orbis_cos_table[], rl_orbis_sin_table[];\nextern size_t ZSTD_decompress(void *, size_t, const void *, size_t);\n");
            writeln!(
                c,
                "static const rl_orbis_trig_bank trig_bank = {{ rl_orbis_cos_table, rl_orbis_sin_table, {}, {}, ZSTD_decompress }};",
                crate::COS_ZSTD.len(),
                crate::SIN_ZSTD.len()
            )?;
        }
        let mut rows = String::new();
        let quad_parameters = |key: &Variant| {
            key.stage == 1
                && key.requirements & 2048 != 0
                && key.requirements & (128 | 0x20000) != 0
        };
        let arithmetic = !self.flat_params.is_empty()
            || self.entries.keys().any(quad_parameters)
            || self.entries.keys().any(|key| {
                key.stage == 1
                    && (key.requirements & (1 << 30) != 0
                        || key.requirements & 16384 != 0 && key.requirements & (31 << 19) != 0)
            });
        let rectangle = self
            .entries
            .keys()
            .any(|key| key.stage == 1 && key.requirements & (1 << 31) != 0);
        let use_ngg_parameters = self
            .entries
            .keys()
            .any(|key| key.indirect.is_some_and(|r| r.planes.is_some()))
            || rectangle
            || !self.flat_params.is_empty()
            || self.entries.keys().any(|key| {
                key.stage == 1
                    && key.requirements & ((1 << 30) | 16384 | 2048) != 0
                    && key.requirements & (0x20000 | (31 << 24)) != 0
            });
        for (i, (key, (source, spv))) in self.entries.iter().enumerate() {
            let indexed_matrix = key.tables.is_some_and(|table| table.indexed_matrix);
            let dense = ((use_ngg_parameters || indexed_matrix) && key.stage == 2)
                .then(|| {
                    self.ngg_parameters
                        .get(&(key.code.clone(), key.users, key.mode))
                })
                .flatten();
            let params = dense.filter(|_| use_ngg_parameters);
            let rect = (rectangle && key.stage == 2)
                .then(|| {
                    self.ngg_rectangle_parameters
                        .get(&(key.code.clone(), key.users, key.mode))
                })
                .flatten();
            for (name, words) in [("ps_code", &key.code), ("ps_spv", spv)]
                .into_iter()
                .chain(
                    params
                        .and_then(|res| res.as_ref().ok())
                        .map(|words| ("ngg_param_spv", words)),
                )
                .chain(
                    rect.and_then(|res| res.as_ref().ok())
                        .map(|words| ("ngg_rect_param_spv", words)),
                )
            {
                writeln!(c, "static const uint32_t {name}{i}[] = {{")?;
                for row in words.chunks(8) {
                    for w in row {
                        write!(c, "0x{w:08x},")?;
                    }
                    c.push('\n');
                }
                c.push_str("};\n");
            }
            let mut raw=key.raw.map(|r|format!(", .raw_pair = {}, .raw_base_lshift = {}, .raw_size_word = {}, .raw_size_rshift = {}, .raw_size_lshift = {}",r.pair,r.base_lshift,r.size_word,r.size_rshift,r.size_lshift)).unwrap_or_default();
            if let Some(r) = key.raw
                && r.extra[0][0] != 0
            {
                raw.push_str(", .raw_extra = {");
                for [pair, base, word, right, left] in r.extra {
                    if pair == 0 {
                        break;
                    }
                    write!(raw, " {{ {pair}, {base}, {word}, {right}, {left} }},")?;
                }
                raw.push_str(" }");
            }
            if let Some(w) = key.raw.filter(|w| w.wide[0] != 0) {
                let values = w.wide.map(|v| v.to_string()).join(", ");
                write!(raw, ", .ngg_wide = {{ {values} }}")?;
            }
            let mut multiplier = key.multiplier.map(|p| p.to_string()).unwrap_or_default();
            let abi = if key.stage == 1 || spv.first() == Some(&0x0723_0203) {
                pixel_logexp_table(spv)?
            } else {
                0
            };
            if abi == 3 {
                multiplier.push_str(", .logexp_abi = 3, .trig = &trig_bank");
            } else if key.stage == 1 && abi != 0 {
                write!(multiplier, ", .logexp_abi = {abi}")?;
            }
            if key.stage == 1
                && let Some(plan) = self.pixel_snapshots.get(key)
            {
                multiplier.push_str(&plan.emit(c, i)?);
            }
            if let Some(sites) = self.checked_sites.get(key) {
                multiplier.push_str(&checked::emit(c, i, key, sites, spv)?);
            }
            let quads = if key.raw_quads != 0 {
                let mode = if let Some(table) = key.tables {
                    writeln!(
                        c,
                        "static const rl_orbis_vertex_tables ps_tables{i} = {table};"
                    )?;
                    format!(" .formatted_fetch = 2, .tables = &ps_tables{i},")
                } else if key.raw.is_some_and(|w| w.formatted) {
                    " .formatted_fetch = 1,".into()
                } else {
                    String::new()
                };
                let mut quads = format!(", .raw_quads = {},{mode}", key.raw_quads);
                if let Some(w) = key.raw.filter(|w| w.typed_end != [0; 8]) {
                    let ends = w.typed_end.map(|v| v.to_string()).join(", ");
                    write!(quads, " .typed_end = {{ {ends} }},")?;
                }
                quads
            } else {
                String::new()
            };
            let clamp = if key.stage == 1 && key.requirements & 8192 != 0 {
                format!(", .dx10_clamp_key = {}", 1 + ((key.mode >> 21) & 1))
            } else {
                String::new()
            };
            let param_spv = match params {
                Some(Ok(_)) => format!(
                    ", .param_spv = ngg_param_spv{i}, .param_spv_bytes = sizeof ngg_param_spv{i}"
                ),
                Some(Err(err)) => format!(", .param_error = {}", relift_guest::c_string(err)),
                None if indexed_matrix && dense.is_some() => {
                    ", .param_error = \"NGG dense parameter module not requested by this catalog\""
                        .into()
                }
                None => String::new(),
            };
            let rect_spv = match rect {
                Some(Ok(_)) => format!(
                    ", .rect_param_spv = ngg_rect_param_spv{i}, .rect_param_spv_bytes = sizeof ngg_rect_param_spv{i}"
                ),
                Some(Err(err)) => format!(", .rect_param_error = {}", relift_guest::c_string(err)),
                None => String::new(),
            };
            let mask = self
                .shader_masks
                .get(&key.code)
                .filter(|_| {
                    key.stage == 1
                        && (key.requirements & 512 != 0
                            || key.requirements & 16384 != 0 && matches!(key.colour, 1 | 4))
                })
                .copied()
                .or_else(|| self.independent_rg.contains(key).then_some(3))
                .or_else(|| self.sampled_masks.get(key).copied())
                .map(|mask| format!(", .shader_mask = {mask}u"))
                .unwrap_or_default();
            if key.stage == 1
                && let Some(mask) = self.flat_params.get(&key.code)
            {
                write!(multiplier, ", .flat_params = {mask}u")?;
            }
            if key.stage == 1
                && let Some(mask) = self.packed_inputs.get(&key.code)
            {
                write!(multiplier, ", .packed_inputs = {mask}u")?;
            }
            let mask = if let Some((pair, offset)) = self.pixel_stores.get(key) {
                format!(", .pixel_store = true, .store_pair = {pair}, .store_offset = {offset}")
            } else {
                mask
            };
            let channels = match key.stage {
                1 if quad_parameters(key) || self.flat_params.contains_key(&key.code) => {
                    self.arithmetic_channels.get(&key.code)
                }
                1 if self.pixel_snapshots.contains_key(key) => {
                    self.arithmetic_channels.get(&key.code)
                }
                1 if key
                    .indirect
                    .is_some_and(|r| r.planes.is_some() || r.indexed_pair()) =>
                {
                    Some(&[0xff, 0, 0, 0])
                }
                1 if key.requirements & (1 << 31) != 0 && key.requirements & (31 << 19) != 0 => {
                    self.arithmetic_channels.get(&key.code)
                }
                1 if key.requirements & (1 << 31) != 0 && key.requirements & (1 << 17) == 0 => {
                    Some(&[3, 0, 0, 0])
                }
                1 if key.requirements & (1 << 31) != 0 => Some(&[0x3f, 0, 0, 0]),
                1 if key.requirements & (1 << 30) != 0 => self.arithmetic_channels.get(&key.code),
                2 if key.tables.is_some() => self.ngg_channels.get(&key.code).filter(|channels| {
                    arithmetic
                        || rectangle
                        || indexed_matrix
                        || !matches!(channels[0] & 15, 0 | 3 | 15)
                }),
                2 if arithmetic || rectangle => self.ngg_channels.get(&key.code),
                _ => None,
            }
            .map(|&[a, b, c, d]| format!(", .param_channels = {{ {a}u, {b}u, {c}u, {d}u }}"))
            .unwrap_or_default();
            let quads = if multiplier.is_empty()
                && param_spv.is_empty()
                && rect_spv.is_empty()
                && channels.is_empty()
            {
                &quads
            } else {
                quads.trim_end_matches(',')
            };
            let depth_format = if key.depth_format == 0 {
                String::new()
            } else {
                format!(", .depth_format = {}u", key.depth_format)
            };
            let comparison = if key.stage == 1 && self.depth_compare_samples.contains(&key.code) {
                ", .depth_compare_sample = true"
            } else {
                ""
            };
            writeln!(
                rows,
                "    {{ .code = ps_code{i}, .code_bytes = sizeof ps_code{i}, .spv = ps_spv{i}, .spv_bytes = sizeof ps_spv{i}, .stage = {}, .user_sgprs = {}, .rsrc1_mode = {:#x}, .ps_input_addr = {:#x}, .color_format = {}, .wave_size = {}, .source = {source:#x}ull, .requirements = {}{raw}{clamp}{quads}{multiplier}{param_spv}{rect_spv}{channels}{mask}{comparison}{depth_format} }},",
                key.stage, key.users, key.mode, key.inputs, key.colour, key.wave, key.requirements
            )?;
        }
        writeln!(
            c,
            "static const rl_orbis_graphics graphics[] = {{\n{rows}}};"
        )?;
        Ok(("graphics", self.entries.len()))
    }
}
