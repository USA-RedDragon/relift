//! Specialize an NGG passthrough wave to a Vulkan vertex entry point.
//! The draw proves complete triangle groups with nonzero ES and GS counts
//! no larger than the wave, so shifting all ones right by 64-count builds
//! the low lane masks. M0 requests those counts. PRIM consumes untouched v0.
//! POS1 reads v8 only for a single instance at zero. PARAM0 programs can
//! instead use lane-local formatted inputs: GFX10 merged VS starts with
//! zero-based vertex and instance IDs in v5 and v8 when hardware offsets
//! are zero. Shader additions supply any user bases (Mesa d31140da,
//! radv_shader_args.c:226,245-249,871-881; radv_nir_lower_vs_inputs.c:65-82).

mod arithmetic;
mod cull;
mod exports128;
mod fast_admit;
pub mod fast_aot;
pub mod fast_graph;
pub(super) mod fast_lane;
pub(super) mod fast_narrow;
pub mod fast_ready;
pub mod fast_wait;
mod formatted;
mod global;
mod masks;
mod matrix;
mod partition;
pub use partition::lower_ngg_partition;
mod paths;
mod raw;
mod wide;
use super::tx::{Res, unsupported};
use super::{LowerError, Options, Stage, tx};
use crate::cfg::ngg as ops;
use crate::{Decode, Inst, Isa};
pub use cull::{
    NggLdsAccess, NggLdsBroadcast, analyze_ngg_triangle, ngg_lds_broadcast, ngg_lds_payload,
};
pub use exports128::{NggClipExports, NggClipWitness, ngg_wave64_clip_exports};
pub use exports128::{NggExportRead, NggExports, ngg_wave64_exports};
pub use masks::offen as ngg_offen;
pub use masks::smem as ngg_smem;
pub use masks::{NggMaskInput, NggMaskProof, ngg_wave64_masks};
pub use paths::analyze_ngg_paths;
pub use raw::RawWindow;

#[derive(Clone, Copy, Default, PartialEq, Eq)]
enum Value {
    #[default]
    Unknown,
    FullLow,
    Opaque,
    Merged,
    WaveIndex,
    Vertices,
    Primitives,
    PackedPrimitives,
    Allocation,
    VertexShift,
    PrimitiveShift,
}

#[derive(Default)]
struct Wave {
    scalar: Vec<Value>,
    full: bool,
    wave_index_scc: bool,
    allocated: bool,
    primitive: bool,
    vertices: bool,
    layer: bool,
    position: bool,
}

impl Wave {
    fn entry_copy(&mut self, i: &Inst, users: u32) -> Res<()> {
        let word = i.raw[0];
        let dst = (word >> 16 & 127) as usize;
        let src = (word & 255) as usize;
        let width = if i.name() == "S_MOV_B64" { 2 } else { 1 };
        if width == 2 && dst == 126 && src == 193 && !self.allocated {
            self.full = true;
            self.scalar[126] = Value::FullLow;
            self.scalar[127] = Value::Opaque;
            return Ok(());
        }
        if !self.full
            || dst + width > 106
            || !dst.is_multiple_of(width)
            || !src.is_multiple_of(width)
            || src + width > 128
        {
            return unsupported(i, "NGG entry mask or scalar copy");
        }
        for k in 0..width {
            let v = self.scalar[src + k];
            self.scalar[dst + k] = match v {
                Value::Unknown if (8..8 + users as usize).contains(&(src + k)) => Value::Opaque,
                Value::Unknown => return unsupported(i, "NGG undefined entry scalar"),
                _ => v,
            };
        }
        Ok(())
    }

    fn wave_allocation(&mut self, p: &[Inst], n: usize, wave64: bool) -> Res<usize> {
        let branch = &p[n];
        let Some(join) = crate::cfg::Layout::new(p)
            .and_then(|layout| layout.target(n))
            .filter(|&j| n + 1 < j && j < p.len())
        else {
            return unsupported(branch, "NGG wave index SCC allocation target");
        };
        let arm = &p[n + 1..join];
        if arm.iter().any(|i| i.encoding().name == "ENC_DS") {
            if wave64 {
                return unsupported(branch, "NGG LDS requires Wave32");
            }
            let words: Vec<_> = p
                .iter()
                .flat_map(|i| i.raw[..i.words()].iter().copied())
                .collect();
            let Ok(graph) = crate::cfg::Graph::decode(Isa::Ps5, &words) else {
                return unsupported(branch, "NGG wave index SCC guarded LDS graph");
            };
            if ngg_lds_broadcast(&graph).is_some() {
                return unsupported(branch, cull::BROADCAST);
            }
            return unsupported(branch, cull::refusal(&graph));
        }
        let before = self.scalar.clone();
        for i in arm {
            match i.name() {
                "S_NOP" => (),
                "S_LSHL_B32" | "S_OR_B32" if !self.allocated => self.scalar(i)?,
                "S_SENDMSG"
                    if !self.allocated
                        && i.raw[0] & 0xffff == 9
                        && self.scalar[124] == Value::Allocation =>
                {
                    self.allocated = true;
                }
                _ => return unsupported(i, "NGG wave index SCC allocation arm"),
            }
        }
        if !self.allocated {
            return unsupported(branch, "NGG wave index SCC missing allocation");
        }
        for (value, other) in self.scalar.iter_mut().zip(before) {
            if *value != other {
                *value = Value::Opaque;
            }
        }
        self.wave_index_scc = false;
        Ok(join)
    }

    fn scalar(&mut self, i: &Inst) -> Res<()> {
        use Value::*;
        let word = i.raw[0];
        let dst = (word >> 16 & 127) as usize;
        let a = (word & 255) as usize;
        let b = (word >> 8 & 255) as usize;
        let x = self.scalar[a];
        let y = self.scalar[b];
        let entry = self.full && !self.allocated;
        let v = match i.name() {
            "S_BFE_U32" if x == Merged && b == 255 && i.raw[1] == 0x80008 => Primitives,
            _ if entry && x == Merged && ops::wave_index(i, dst) => WaveIndex,
            "S_AND_B32" if x == Merged && b == 255 && i.raw[1] == 255 => Vertices,
            "S_LSHL_B32" if x == Primitives && b == 140 => PackedPrimitives,
            "S_OR_B32"
                if matches!(
                    (x, y),
                    (Vertices, PackedPrimitives) | (PackedPrimitives, Vertices)
                ) =>
            {
                Allocation
            }
            "S_SUB_I32" if a == 192 && y == Vertices => VertexShift,
            "S_SUB_I32" if a == 192 && y == Primitives => PrimitiveShift,
            "S_LSHR_B64" if dst == 126 && a == 193 && self.allocated => {
                self.full = false;
                self.wave_index_scc = false;
                match (self.primitive, self.vertices, y) {
                    (false, false, PrimitiveShift) => self.primitive = true,
                    (true, false, VertexShift) => self.vertices = true,
                    _ => return unsupported(i, "NGG EXEC mask"),
                }
                return Ok(());
            }
            "S_CBRANCH_SCC0" | "S_CBRANCH_SCC1" | "S_CSELECT_B32" | "S_CSELECT_B64"
                if self.wave_index_scc =>
            {
                return unsupported(i, "NGG wave index SCC");
            }
            _ => return unsupported(i, "NGG scalar data flow"),
        };
        if !matches!(dst, 0..=107 | 124) {
            return unsupported(i, "NGG special destination");
        }
        self.wave_index_scc = v == WaveIndex;
        self.scalar[dst] = v;
        Ok(())
    }
}

fn vector(i: &Inst, defined: &mut [bool; 256], raw: bool) -> Res<()> {
    let word = i.raw[0];
    let src = word & 511;
    let dst = (word >> 17 & 255) as usize;
    let valid = match i.name() {
        "V_MOV_B32" => matches!(src, 128..=208 | 240..=248),
        "V_CVT_F32_I32" => src >= 256 && defined[(src - 256) as usize],
        "V_AND_B32" | "V_LSHLREV_B32" | "V_ADD_NC_U32" => {
            matches!(src, 128..=208) && defined[(word >> 9 & 255) as usize]
        }
        _ => false,
    };
    if !valid || i.words() != 1 || (dst == 8 && !raw) {
        return unsupported(i, "NGG vector form or live input");
    }
    defined[dst] = true;
    Ok(())
}

/// After the last fetch, no scalar VCC aliases are live inputs. The
/// projection proof checks reaching predicate definitions at both widths.
fn predicate(i: &Inst, defined: &mut [bool; 256]) -> Res<()> {
    if ops::plain(i)
        && matches!(i.encoding().name, "ENC_VOP3" | "VOP3_INST_LITERAL")
        && ["SRC0", "SRC1"].into_iter().all(|f| match i.field(f) {
            Some(128..=208 | 240..=248) => true,
            Some(255) => i.field("LITERAL").is_some(),
            Some(s @ 256..=511) => defined[(s - 256) as usize],
            _ => false,
        })
    {
        if i.name().starts_with("V_CMP_")
            && i.field("VDST") == Some(106)
            && i.op().operands.iter().all(|o| !o.input || o.bits == 32)
        {
            return Ok(());
        }
        if i.name() == "V_CNDMASK_B32"
            && i.field("SRC2") == Some(106)
            && let Some(dst) = i.field("VDST").filter(|&d| d != 8)
        {
            defined[dst as usize] = true;
            return Ok(());
        }
    }
    let src = i.raw[0] & 511;
    let known = match src {
        128..=208 | 240..=248 => true,
        256..=511 => defined[(src - 256) as usize],
        _ => false,
    };
    let rhs = (i.raw[0] >> 9 & 255) as usize;
    let literal =
        src == 255 && matches!(i.encoding().name, "VOPC_INST_LITERAL" | "VOP2_INST_LITERAL");
    if (literal || (known && i.words() == 1)) && defined[rhs] {
        if matches!(i.encoding().name, "ENC_VOPC" | "VOPC_INST_LITERAL")
            && i.name().starts_with("V_CMP_")
            && i.op().operands.iter().all(|o| !o.input || o.bits <= 32)
        {
            return Ok(());
        }
        let dst = (i.raw[0] >> 17 & 255) as usize;
        if i.name() == "V_CNDMASK_B32" && dst != 8 {
            defined[dst] = true;
            return Ok(());
        }
    }
    unsupported(i, "NGG lane packing or undefined vertex input")
}

/// Export interface retained by a projected NGG vertex module.
#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Parameters {
    Legacy,
    Dense,
    RectangleXy,
}

pub(super) fn lower(
    p: &[Inst],
    o: &Options,
    packed: Option<u32>,
    constants: u32,
    layout: Parameters,
    global: bool,
) -> Res<(Vec<u32>, Option<RawWindow>)> {
    let route = if global { Route::Global } else { Route::Normal };
    project(p, o, packed, constants, layout, route)
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Route {
    Normal,
    Global,
    Inline,
}

/// A declared user bank need not be read. Prove the projection with no
/// user sources, while keeping the actual launch count in the catalog key.
pub fn lower_ngg_inline(
    p: &[Inst],
    o: &Options,
    layout: Parameters,
) -> Res<(Vec<u32>, Option<RawWindow>)> {
    if o.stage != Stage::Geometry || o.user_sgprs > 32 || o.ngg_clip_mask != 0 {
        return Err(LowerError::Unsupported("NGG inline launch".into()));
    }
    if o.float_mode != 0xc0 || o.ieee {
        return Err(LowerError::Unsupported("NGG inline FP mode".into()));
    }
    super::validate_target(Isa::Ps5, p, o.stage)?;
    let mut projected = o.clone();
    projected.user_sgprs = 0;
    project(p, &projected, None, 0, layout, Route::Inline)
}

fn inline_alu(i: &Inst) -> Res<()> {
    let name = i.name();
    let inline = |s| matches!(s, 128..=208 | 240..=248);
    if matches!(name, "V_MAD_F32" | "V_FMA_F32") {
        let sources = ["SRC0", "SRC1", "SRC2"].map(|f| i.field(f).unwrap_or(0));
        if i.encoding().name != "ENC_VOP3" || !ops::plain(i) {
            return unsupported(i, "NGG inline ternary controls");
        }
        if !sources.into_iter().any(inline) || !sources.into_iter().any(|s| s >= 256) {
            return unsupported(i, "NGG inline ternary operands");
        }
    } else if matches!(
        name,
        "V_CVT_F32_U32"
            | "V_CVT_F32_I32"
            | "V_CVT_I32_F32"
            | "V_CVT_U32_F32"
            | "V_CVT_RPI_I32_F32"
            | "V_CVT_FLR_I32_F32"
            | "V_CVT_F32_UBYTE0"
            | "V_CVT_F32_UBYTE1"
            | "V_CVT_F32_UBYTE2"
            | "V_CVT_F32_UBYTE3"
            | "V_CVT_F32_F16"
            | "V_CVT_F16_F32"
    ) {
        if !matches!(i.encoding().name, "ENC_VOP1" | "ENC_VOP3") || !ops::plain(i) {
            return unsupported(i, "NGG inline conversion controls");
        }
    } else if !(ops::integer(name) || name == "V_MOV_B32" && i.encoding().name == "ENC_VOP1") {
        return unsupported(i, "NGG inline opcode");
    }
    Ok(())
}

fn project(
    p: &[Inst],
    o: &Options,
    packed: Option<u32>,
    constants: u32,
    layout: Parameters,
    route: Route,
) -> Res<(Vec<u32>, Option<RawWindow>)> {
    let global = route == Route::Global;
    if global && o.float_mode != 0xc0 {
        return Err(LowerError::Unsupported(
            "NGG GLOBAL requires FP32 flush mode".into(),
        ));
    }
    if o.known_answer
        || o.workgroup.is_some()
        || o.user_sgprs > 32
        || o.float_mode & 3 != 0
        || o.ps_input_addr != 0
        || o.color_format != 0
    {
        return Err(LowerError::Unsupported(
            "NGG launch or rounding mode".into(),
        ));
    }
    let trig = p
        .iter()
        .any(|i| matches!(i.name(), "V_SIN_F32" | "V_COS_F32"));
    if trig && (o.float_mode != 0xc0 || o.ieee || global || constants != 0) {
        return Err(LowerError::Unsupported(
            "NGG trig requires FLOAT_MODE 0xc0, IEEE off and no global rows or matrices".into(),
        ));
    }
    let rsq = p.iter().any(|i| i.name() == "V_RSQ_F32");
    if rsq
        && (!o.wave64
            || o.float_mode != 0xc0
            || o.ieee
            || global
            || o.ngg_clip_mask != 0 && constants != 0)
    {
        return Err(LowerError::Unsupported(
            "NGG V_RSQ_F32 requires wave64, FLOAT_MODE 0xc0, IEEE off and no global rows or clipped matrices"
                .into(),
        ));
    }
    let mut wave = Wave {
        scalar: vec![Value::Unknown; 256],
        ..Wave::default()
    };
    wave.scalar[3] = Value::Merged;
    let mut defined = [false; 256];
    defined[5] = true;
    let mut vertex = vec![Isa::Ps5.decode(&[0x7e0a_0300]).expect("v_mov_b32 v5, v0")];
    let mut projected = false;
    let mut suffix = 0;
    let mut exported = false;
    let mut parameters = 0u32;
    let mut clip = None;
    let mut reads = raw::Reads::default();
    let mut skip = 0;
    let users = packed.map_or(o.user_sgprs, |count| 6 * count);
    let mut slot = 0;
    let mut selection = formatted::IndexSelection::default();
    let mut matrix = matrix::Matrix::default();
    let mut global_rows = global::Rows::new();
    let mut packed_arithmetic = false;
    let mut float_alu = false;
    let last_global = global
        .then(|| p.iter().rposition(|i| i.name() == "GLOBAL_LOAD_DWORDX4"))
        .flatten();
    for (n, i) in p.iter().enumerate() {
        if n < skip {
            continue;
        }
        if route == Route::Inline && wave.vertices && i.name().starts_with("V_") {
            if wave.position
                && !p[n + 1..]
                    .iter()
                    .any(|j| j.name() == "EXP" && matches!(j.field("TGT"), Some(32..=63)))
            {
                return unsupported(i, "NGG inline after last export");
            }
            inline_alu(i)?;
            reads.alu(i, &mut defined)?;
            packed_arithmetic = true;
            vertex.push(*i);
            if !wave.position {
                suffix = vertex.len();
            }
            continue;
        }
        if packed.is_some() && wave.vertices && i.name() == "S_WAITCNT" {
            matrix.wait(i);
            reads.wait_packed(i)?;
            if reads.window.is_some() && (global || !wave.position) {
                vertex.push(*i);
                if !global && !wave.position {
                    suffix = vertex.len();
                }
                continue;
            }
        }
        if wave.vertices && packed == Some(slot) {
            if rsq
                && constants != 0
                && wave.position
                && !wave.layer
                && p[n + 1..]
                    .iter()
                    .any(|j| j.name() == "EXP" && matches!(j.field("TGT"), Some(32..=63)))
                && crate::cfg::vertex_tables::matrix_alu(i).is_some()
                && matrix.consume(i, constants, 8 + users, &reads, &mut defined)?
            {
                vertex.push(*i);
                continue;
            }
            if matches!(i.name(), "V_RSQ_F32" | "V_SIN_F32" | "V_COS_F32") && !wave.position {
                reads.alu(i, &mut defined)?;
                packed_arithmetic = true;
                vertex.push(*i);
                continue;
            }
            let words = if global {
                last_global.filter(|&last| last < n).map(|_| 0)
            } else if exported
                && matches!(i.name(), "V_MAD_F32" | "V_MAC_F32")
                && crate::cfg::vertex_tables::matrix_alu(i).is_some()
            {
                matrix.ready_constant_words(constants)
            } else {
                None
            };
            if let Some(words) = words
                && let Some(dst) = arithmetic::arithmetic_destination(i, &reads, &defined, words)
            {
                defined[dst] = true;
                packed_arithmetic |= !global;
                vertex.push(*i);
                continue;
            }
        }
        let late_row = global
            && wave.position
            && !wave.layer
            && reads.window.is_some()
            && (last_global.is_some_and(|last| n <= last)
                || packed.is_some_and(|count| slot < count))
            && i.name() != "EXP";
        if o.user_sgprs != 0 && wave.vertices && (!wave.position || late_row) && !projected {
            if reads.window.is_none() {
                if (8..8 + o.user_sgprs).any(|s| wave.scalar[s as usize] != Value::Unknown) {
                    return unsupported(i, "NGG clobbered user data");
                }
                let (window, len) = if p[n..]
                    .iter()
                    .find(|j| j.encoding().name == "ENC_SMEM")
                    .is_some_and(|j| j.name() == "S_LOAD_DWORDX8")
                    && packed.is_none()
                    && p[n..].iter().any(|j| j.name() == "S_BUFFER_LOAD_DWORDX4")
                {
                    if o.ngg_clip_mask != 0 || o.float_mode != 0xc0 || o.ieee || vertex.len() != 1 {
                        return unsupported(
                            i,
                            "NGG X8 requires ordinary position and FP32 flush mode",
                        );
                    }
                    vertex.push(Isa::Ps5.decode(&[0x7e10_0303]).expect("v_mov_b32 v8, v3"));
                    wide::prove(&p[n..], users, &mut reads, &mut defined)?
                } else {
                    match raw::direct(&p[n..], users, &mut reads.constructed)? {
                        Some(w) => (w, 0),
                        None if packed.is_some() => return unsupported(i, "NGG missing packed V#"),
                        None => raw::descriptor(&p[n..], o.user_sgprs, &mut reads, &mut defined)?,
                    }
                };
                reads.window = Some(window);
                if window.formatted {
                    defined[8] = true;
                    reads.formatted_users = o.user_sgprs;
                    vertex.push(Isa::Ps5.decode(&[0x7e10_0303]).expect("v_mov_b32 v8, v3"));
                }
                if constants != 0 {
                    for word in [0xbee8_031c, 0xbee9_031d] {
                        vertex.push(
                            Isa::Ps5
                                .decode(&[word])
                                .expect("NGG constant appendix address"),
                        );
                    }
                }
                for k in (0..users).rev() {
                    vertex.push(
                        Isa::Ps5
                            .decode(&[0xbe800300 | ((8 + k) << 16) | k])
                            .expect("s_mov_b32 merged user"),
                    );
                }
                if len != 0 {
                    skip = n + len;
                    vertex.extend_from_slice(&p[n..skip]);
                    suffix = vertex.len();
                    continue;
                }
            }
            if reads.window.is_some_and(|w| w.wide[0] != 0) && i.name() != "EXP" {
                return unsupported(i, "NGG X8 export sequence");
            }
            if constants != 0 && matrix.consume(i, constants, 8 + users, &reads, &mut defined)? {
                if let Some((dst, _)) = crate::cfg::vertex_tables::matrix_alu(i) {
                    selection.write(i, dst..dst + 1)?;
                }
                vertex.push(*i);
                continue;
            }
            if let Some(count) = packed {
                let selector = 8 + 4 * count;
                let src = i.raw[0] & 255;
                if i.raw[0] & !255 == 0xbeea0300
                    && (selector + slot..selector + count).contains(&src)
                {
                    let j = p.get(n + 1).ok_or_else(|| {
                        LowerError::Unsupported("NGG packed early index missing select".into())
                    })?;
                    selection.select(j, src - selector, &reads, &mut defined)?;
                    vertex.extend([*i, *j]);
                    skip = n + 2;
                    continue;
                }
                if global
                    && global_rows.consume(
                        i,
                        &mut reads,
                        &mut selection,
                        &mut defined,
                        &mut vertex,
                    )?
                {
                    continue;
                }
                match i.name() {
                    "BUFFER_LOAD_FORMAT_X"
                    | "BUFFER_LOAD_FORMAT_XY"
                    | "BUFFER_LOAD_FORMAT_XYZ"
                    | "BUFFER_LOAD_FORMAT_XYZW" => {
                        formatted::packed(
                            i,
                            slot,
                            count,
                            &mut selection,
                            &mut reads,
                            &mut defined,
                            &mut vertex,
                        )?;
                        slot += 1;
                        suffix = vertex.len();
                        continue;
                    }
                    "V_MOV_B32" if i.words() == 1 && i.raw[0] >> 17 & 255 != 0 => {
                        let dst = (i.raw[0] >> 17 & 255) as usize;
                        selection.write(i, dst..dst + 1)?;
                    }
                    "S_WAITCNT" | "S_NOP" | "EXP" => (),
                    _ => return unsupported(i, "NGG packed table residual"),
                }
            }
            if i.name() == "S_CMP_LG_U32" {
                skip = n + reads.guarded(&p[n..], &defined)?;
                vertex.extend_from_slice(&p[n..skip]);
                suffix = vertex.len();
                continue;
            }
            if packed.is_none() && (ops::float(i.name()) || ops::scalar(i.name()).is_some()) {
                reads.alu(i, &mut defined)?;
                float_alu |= ops::float(i.name()) && i.name() != "V_CVT_F32_I32";
                vertex.push(*i);
                suffix = vertex.len();
                continue;
            }
            if !(packed.is_some() && i.raw[0] == 0xf80008cf) && reads.consume(i, &mut defined)? {
                vertex.push(*i);
                suffix = vertex.len();
                continue;
            }
        }
        match i.name() {
            "S_INST_PREFETCH" | "S_NOP" | "S_WAITCNT" => (),
            "S_CBRANCH_SCC1" if wave.wave_index_scc && !wave.allocated => {
                skip = wave.wave_allocation(p, n, o.wave64)?;
            }
            "S_SENDMSG"
                if !wave.allocated
                    && i.raw[0] & 0xffff == 9
                    && wave.scalar[124] == Value::Allocation =>
            {
                wave.allocated = true
            }
            "EXP"
                if i.raw[0] == 0xf8000941
                    && i.raw[1] & 255 == 0
                    && wave.primitive
                    && !wave.vertices
                    && !exported =>
            {
                exported = true
            }
            "EXP"
                if i.raw[0] == 0xf80000d4
                    && o.ngg_clip_mask == 0
                    && i.raw[1] >> 16 & 255 == 8
                    && wave.vertices
                    && o.user_sgprs == 0
                    && !o.ngg_pos0_only
                    && !wave.layer
                    && !wave.position =>
            {
                wave.layer = true
            }
            "EXP"
                if o.ngg_clip_mask != 0
                    && wave.vertices
                    && !wave.position
                    && matches!(i.field("TGT"), Some(12 | 13)) =>
            {
                let Some(j) = p.get(n + 1).filter(|j| j.name() == "EXP") else {
                    return unsupported(
                        i,
                        "NGG POS1 requires adjacent position exports under vertex EXEC",
                    );
                };
                let pos_first = i.field("TGT") == Some(12);
                let (pos, dist) = if pos_first { (i, j) } else { (j, i) };
                let mask = u32::from(o.ngg_clip_mask);
                if !matches!(mask, 1 | 3 | 7 | 15)
                    || pos.raw[0] != 0xf80000cf | (u32::from(!pos_first) << 11)
                    || dist.raw[0] != 0xf80000d0 | mask | (u32::from(pos_first) << 11)
                {
                    return unsupported(i, "NGG POS1 export mask or format disagrees with launch");
                }
                let regs = dist.raw[1].to_le_bytes();
                let count = mask.count_ones() as usize;
                if pos.raw[1]
                    .to_le_bytes()
                    .iter()
                    .chain(&regs[..count])
                    .any(|&r| !defined[r as usize])
                {
                    return unsupported(i, "NGG POS0 or POS1 reads an undefined VGPR");
                }
                reads.check_export(pos)?;
                reads.check_export(dist)?;
                clip = Some(tx::Distance {
                    regs,
                    count: count as u32,
                    cull: false,
                });
                vertex.push(
                    Isa::Ps5
                        .decode(&[0xf80008cf, pos.raw[1]])
                        .expect("full POS0 DONE"),
                );
                wave.position = true;
                skip = n + 2;
            }
            "EXP"
                if i.raw[0] == 0xf80008cf
                    && o.ngg_clip_mask == 0
                    && wave.vertices
                    && !wave.position
                    && i.raw[1].to_le_bytes().iter().all(|&s| defined[s as usize]) =>
            {
                reads.check_export(i)?;
                wave.position = true;
                vertex.push(*i);
            }
            "V_MAD_F32"
                if wave.position
                    && !wave.layer
                    && parameters == 0
                    && packed == Some(3)
                    && constants == 1
                    && o.user_sgprs == 8
                    && o.float_mode == 0xc0
                    && !o.ieee
                    && matrix.parameter_mad(i)
                    && matrix.consume(i, constants, 8 + users, &reads, &mut defined)? =>
            {
                vertex.push(*i);
            }
            "EXP" if wave.position && !wave.layer && i.raw[0] & !0x1ff == 0xf8000200 => {
                reads.check_export(i)?;
                let index = i.raw[0] >> 4 & 31;
                let mask = i.raw[0] & 15;
                if mask == 0
                    || parameters & (1 << index) != 0
                    || index == 0 && packed.is_none() && !matches!(mask, 3 | 15)
                {
                    return unsupported(i, "NGG duplicate or unsupported parameter mask");
                }
                for (k, src) in i.raw[1].to_le_bytes().into_iter().enumerate() {
                    if mask & (1 << k) != 0 && !defined[src as usize] {
                        return unsupported(i, "NGG parameter reads an undefined VGPR");
                    }
                }
                parameters |= 1 << index;
                if layout == Parameters::RectangleXy && !matches!((index, mask), (0, 15) | (1, 3)) {
                    return unsupported(i, "NGG rectangle requires PARAM0 XYZW and PARAM1 XY");
                }
                if index == 0 || layout != Parameters::Legacy {
                    vertex.push(*i);
                }
            }
            "S_ENDPGM"
                if n + 1 == p.len()
                    && exported
                    && wave.position
                    && (clip.is_some()
                        || o.ngg_pos0_only && !wave.layer && parameters == 0
                        || !o.ngg_pos0_only && wave.layer != (parameters != 0)) =>
            {
                if parameters.trailing_ones() != parameters.count_ones() {
                    return unsupported(i, "NGG sparse parameter targets");
                }
                if layout == Parameters::RectangleXy && parameters != 3 {
                    return unsupported(i, "NGG rectangle requires PARAM0 XYZW and PARAM1 XY");
                }
                vertex.push(*i);
                if o.user_sgprs != 0
                    && (!reads.ready() || parameters == 0 && !o.ngg_pos0_only && clip.is_none())
                {
                    return unsupported(i, "NGG incomplete raw read or parameter");
                }
                let body = &vertex[suffix..];
                if ![false, true]
                    .iter()
                    .all(|&wide| super::vertex_lane_local(body, wide))
                {
                    return unsupported(i, "NGG lane packing or primitive grouping observable");
                }
                if packed.is_some_and(|count| slot != count) {
                    return unsupported(i, "NGG packed table fetch count");
                }
                let mut vertex_options = Options::graphics(Stage::Vertex, users, 0);
                if global || packed_arithmetic || float_alu || trig {
                    vertex_options.float_mode = o.float_mode;
                }
                if packed_arithmetic || float_alu || trig {
                    vertex_options.ieee = o.ieee;
                }
                if constants != 0 {
                    if matrix.count != constants {
                        return unsupported(i, "NGG missing packed constants");
                    }
                    vertex_options.user_sgprs = 30;
                    vertex_options.float_mode = o.float_mode;
                    vertex_options.ieee = o.ieee;
                }
                let xy = layout == Parameters::RectangleXy;
                if global && xy {
                    return unsupported(i, "NGG GLOBAL rectangle parameters");
                }
                let spv = if reads.window.is_some_and(|w| w.wide[0] != 0) {
                    vertex_options.float_mode = o.float_mode;
                    vertex_options.ieee = o.ieee;
                    tx::lower_wide(&vertex, &vertex_options, xy)
                } else if let Some(distance) = clip {
                    if packed_arithmetic {
                        if global
                            || packed.is_some()
                            || constants != 0
                            || o.user_sgprs != 0
                            || o.float_mode != 0xc0
                            || o.ieee
                            || xy
                            || reads.window.is_some()
                        {
                            return unsupported(i, "NGG POS1 with packed arithmetic");
                        }
                        tx::lower_inline_clip(&vertex, &vertex_options, distance)
                    } else {
                        tx::lower_ngg_clip(
                            &vertex,
                            &vertex_options,
                            distance,
                            global,
                            constants != 0,
                            xy,
                        )
                    }
                } else {
                    match (constants != 0, xy) {
                        (false, false) if global => tx::lower_global_rows(&vertex, &vertex_options),
                        (false, _)
                            if packed_arithmetic
                                || rsq
                                || trig
                                || reads.window.is_some_and(|w| w.typed_end != [0; 8]) =>
                        {
                            tx::lower_packed_arithmetic(&vertex, &vertex_options, xy)
                        }
                        (false, false) => tx::lower(&vertex, &vertex_options),
                        (false, true) => tx::lower_param1_xy(&vertex, &vertex_options),
                        (true, _) => tx::lower_matrix(&vertex, &vertex_options, xy),
                    }
                }?;
                return Ok((spv, reads.window));
            }
            "V_MAD_F32"
                if wave.vertices
                    && !wave.position
                    && !projected
                    && o.user_sgprs == 0
                    && o.float_mode == 0xc0
                    && !o.ieee
                    && i.encoding().name == "ENC_VOP3"
                    && matches!(i.field("SRC0"), Some(128..=208 | 240..=248))
                    && matches!(i.field("SRC1"), Some(256..=511))
                    && matches!(i.field("SRC2"), Some(128..=208 | 240..=248)) =>
            {
                reads.alu(i, &mut defined)?;
                packed_arithmetic = true;
                vertex.push(*i);
                suffix = vertex.len();
            }
            name if wave.vertices
                && !wave.position
                && reads.window.is_none()
                && (ops::integer(name)
                    || ops::float(name)
                    || ops::scalar(name).is_some()
                    || (name == "V_MOV_B32"
                        && i.field("SRC0").is_some_and(|s| !(106..128).contains(&s)))) =>
            {
                reads.alu(i, &mut defined)?;
                float_alu |= ops::float(name) && name != "V_CVT_F32_I32";
                vertex.push(*i);
                if !projected {
                    suffix = vertex.len();
                }
            }
            name if name.starts_with("V_") && wave.vertices && !wave.position => {
                if vector(i, &mut defined, false).is_err() {
                    if reads.window.is_some() && !reads.ready() {
                        return unsupported(i, "NGG predicate before completed fetch");
                    }
                    projected = true;
                    predicate(i, &mut defined)?;
                }
                vertex.push(*i);
            }
            "S_MOV_B64" | "S_MOV_B32" if !wave.primitive => wave.entry_copy(i, users)?,
            "V_MOV_B32" if wave.full && i.words() == 1 && o.user_sgprs == 0 => {
                let word = i.raw[0];
                let dst = (word >> 17 & 255) as usize;
                let src = (word & 511) as usize;
                if matches!(dst, 0 | 5 | 8) {
                    return unsupported(i, "NGG full EXEC writes launch input");
                }
                let projected_move = if wave.scalar.get(src) == Some(&Value::FullLow) {
                    Isa::Ps5
                        .decode(&[(word & !511) | 193])
                        .expect("inline negative one")
                } else {
                    *i
                };
                vector(&projected_move, &mut defined, false)?;
                vertex.push(projected_move);
            }
            name if name.starts_with("S_") && !wave.vertices && i.raw[0] >> 30 == 2 => {
                wave.scalar(i)?
            }
            _ => return unsupported(i, "NGG passthrough, allocation or export"),
        }
    }
    Err(LowerError::Unsupported(
        "NGG missing terminal exports".into(),
    ))
}
