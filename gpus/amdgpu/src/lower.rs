//! The lowering entry point: decoded programs to SPIR-V with
//! `relift-gpu-nv`'s module builder ([`relift_gpu_nv::spirv`]), as
//! `relift-gpu-r700` and `relift-gpu-pica` do.
//!
//! RDNA 2 (gfx1030) programs in wave32 lower in the known-answer form
//! ([`Options::known_answer`]): one GLCompute invocation runs the whole
//! wave. Every scalar register is a `u32` function variable, SCC is a
//! `u32` holding 0 or 1, and every vector register is a function variable
//! of 32 `u32` lanes. A vector instruction becomes a loop over the 32 lanes
//! that runs the lanes set in `EXEC_LO` and leaves the others unchanged;
//! its scalar sources are read and its scalar results (VCC, carry-out,
//! compare masks, EXEC) written outside that loop, so every lane sees the
//! state from before the instruction, and a lane mask result has zero bits
//! for the lanes `EXEC` leaves out ("V_CMP_* ⇒ VCC\[n\] = EXEC\[n\] & (test
//! passed for thread\[n\])", RDNA 2 ISA §3.9). The program becomes a loop
//! over the program counter with one switch case per basic block, the
//! dispatch form of `relift-gpu-r700`.
//!
//! The known-answer interface is one storage buffer ([`KAT_BINDING`]) of
//! [`KAT_WORDS`] words: the scalar file by operand code at [`KAT_SGPR`]
//! (SCC in the `NULL` slot, [`KAT_SCC`]), [`KAT_FAULT`], the vector file at
//! [`KAT_VGPR`] (`v * 32 + lane`) and the memory window at [`KAT_MEMORY`]
//! that global and buffer addresses index in bytes. The registers the
//! program names are read from the buffer at the start and written back
//! when it ends; the others stay as they were.
//!
//! Float arithmetic is IEEE 754 binary32 with the MODE register the
//! dispatch gives ([`Options::float_mode`], `COMPUTE_PGM_RSRC1.FLOAT_MODE`,
//! ISA §3.12.1). PS5 compute MODE 0xc0 flushes binary32 subnormals
//! on input and output; see [`Options::native_f32_flush`]. The ordinary
//! preserving mode requests `DenormPreserve`. Both request
//! `SignedZeroInfNanPreserve` and `RoundingModeRTE`. Fused operations use
//! `GLSL.std.450 Fma`, which the host must run fused. The bits of a NaN
//! produced by arithmetic are not specified by the manual and not modelled;
//! the min, max and median family follow the manual to the bit, quieting
//! signalling NaNs in IEEE mode ([`Options::ieee`]).
//!
//! The known-answer form runs any stage: vertex and pixel programs write
//! their exports to [`KAT_EXPORT`] and read their interpolation
//! parameters from [`KAT_PARAM`]. The graphics form
//! ([`Options::graphics`]) is a Vulkan vertex or fragment entry point in
//! which one invocation is one lane of the wave; [`ABI_BINDING`] and
//! [`MEMORY_BINDING`] are the interface the runtime binds, and the crate's
//! README describes it.
//!
//! Anything else answers [`LowerError::Unsupported`] naming the
//! instruction: transcendental and approximate operations, 16- and 64-bit
//! vector arithmetic, DPP, SDWA, LDS, indirect and subroutine flow, and the
//! CLAMP and OP_SEL modifiers.

mod atomic;
mod export;
pub use export::{PixelLaunch, bounded_depth_bits, inline_depth};
mod format;
mod lds;
mod mimg;
mod ngg;
pub mod ngg_vsharp;
pub use ngg::fast_aot;
pub use ngg::fast_graph;
pub use ngg::fast_ready;
pub use ngg::fast_wait;
pub use ngg::lower_ngg_partition;
pub use ngg::ngg_offen;
pub use ngg::ngg_smem;
pub use ngg::{NggClipExports, NggClipWitness, ngg_wave64_clip_exports};
pub use ngg::{NggExportRead, NggExports, ngg_wave64_exports};
pub use ngg::{
    NggLdsAccess, NggLdsBroadcast, RawWindow, analyze_ngg_paths, analyze_ngg_triangle,
    lower_ngg_inline, ngg_lds_broadcast, ngg_lds_payload,
};
pub use ngg::{NggMaskInput, NggMaskProof, ngg_wave64_masks};
mod cubic;
mod exp;
mod log;
pub mod pixel_hints;
mod point;
pub use point::prove_size;
mod projection;
pub use projection::{
    pixel_curve_lane_local, pixel_retirement, prove_pixel_derivatives, ps5_zero_ballot,
    vertex_lane_local,
};
pub use tx::compute_image;
pub use tx::fast as fast_images;
pub use tx::{
    PixelMaskStep, normalize_pixel_wait, pixel_empty_exec_alu, pixel_mask_flow, project_pixel_lanes,
};
pub use tx::{SamplerRecipe, SamplerValue};
mod quad;
pub use quad::{
    QuadTexture, lower_guarded_discard, lower_quad_snapshot, lower_quad_texture,
    prove_position_quad, prove_quad, quad_broadcast_lane, quad_permutation,
};
mod rcp;
mod salu;
pub(crate) use salu::cmp_op;
mod sampled_inputs;
pub use sampled_inputs::SampledInputs;
mod smem;
mod tx;
pub use tx::access::{Register, RegisterAccess, wave_access};
pub(crate) use tx::ci::compute_wave;
pub use tx::fast_body;
pub use tx::fast_emit::lower_ps5_fast_wave64;
pub use tx::lower_mixed_center_wave;
pub use tx::lower_ps5_wave_forms;
pub use tx::lower_ps5_wave_math;
pub use tx::{
    CheckedBuffer, CheckedDescriptor, CheckedPixel, CheckedRead, CheckedSite, CheckedSlice,
    lower_pixel_checked, lower_pixel_checked_buffers, lower_pixel_checked_descriptors,
    lower_pixel_checked_images,
};
pub use tx::{
    FrozenLoad, lower_pixel_frozen, lower_pixel_images, lower_pixel_images_with_discard,
    lower_pixel_material, lower_pixel_sdwa, lower_pixel_store,
};
pub use tx::{PixelAot, PixelImageUse, PixelLimits, PixelSite, lower_pixel_aot};
pub use tx::{
    WAVE_LAUNCH_BINDING, WAVE_LAUNCH_HEADER_WORDS, check_vertex_exports, lower_depth_center,
    lower_inline_prefetched_texture, lower_layered_sample, lower_mixed_center, lower_pixel_loop,
    lower_pixel_snapshot, lower_plane_snapshot, lower_ps5_distance, lower_ps5_live_v1,
    lower_ps5_live_v2, lower_ps5_live_v2_with_table, lower_ps5_recorded_vertex_batch,
    vertex_reader,
};
mod valu;
pub use valu::mix::ps5_pixel_mix_sources;
mod vmem;
pub use vmem::ps5_global_integer_qword;

use crate::{Inst, Isa};

pub fn guarded_pixel_user_sgprs(users: u32) -> bool {
    (2..=32).contains(&users)
}

pub fn pixel_primitive_mask_move(i: &Inst, users: u32) -> bool {
    users <= 32 && i.raw[0] == 0xbefc0300 | users
}

/// The pipeline stage a program runs in.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Stage {
    Vertex,
    Pixel,
    Compute,
    /// On PS5, single-wave NGG passthrough: one AUTO triangle at base zero,
    /// one instance at layer zero, no amplification, parameters or streamout.
    Geometry,
    Hull,
    Domain,
}

/// Wave32 local dimensions, enabled TGID axes and TIDIG_COMP_CNT (ISA §3).
#[derive(Clone, Copy, Debug)]
pub struct Workgroup {
    pub threads: [u32; 3],
    pub group_ids: u32,
    pub thread_components: u32,
    /// COMPUTE_PGM_RSRC2.LDS_SIZE in 512-byte units.
    pub lds_blocks: u32,
}

/// What a lowering needs besides the instructions.
#[derive(Clone, Debug)]
pub struct Options {
    pub stage: Stage,
    /// On PS5 Vertex, [wave size,1,1] with no system fields selects a
    /// dense compute prepass. ABI word 32 is the vertex count; dispatch
    /// ceil(count / wave size) workgroups, then use [`vertex_reader`].
    pub workgroup: Option<Workgroup>,
    /// 32 or 64 lanes.
    pub wave64: bool,
    /// Emit the known-answer form: a compute entry point whose inputs and
    /// outputs are one storage buffer, for `relift-gpu-spvi`.
    pub known_answer: bool,
    /// The MODE register's round and denormal fields the wave starts with
    /// (`FP_ROUND` in bits 3:0, `FP_DENORM` in bits 7:4), as
    /// `COMPUTE_PGM_RSRC1.FLOAT_MODE` gives them.
    pub float_mode: u8,
    /// MODE.IEEE: the min and max family quiet signalling NaNs.
    pub ieee: bool,
    /// gfx103 SPI_SHADER_PGM_RSRC1_PS.DX10_CLAMP, keyed for SDWA saturation.
    pub dx10_clamp: Option<bool>,
    /// Compute dispatch DX10_CLAMP, only for the guarded full-dword SDWA form.
    pub compute_sdwa_dx10_clamp: Option<bool>,
    /// Emit DenormFlushToZero for PS5 compute MODE 0xc0 only when the
    /// target advertises shaderDenormFlushToZeroFloat32. Otherwise use
    /// integer-bit flushing without requesting either denormal mode.
    pub native_f32_flush: bool,
    /// Graphics form: the user SGPRs the wave starts with
    /// (`SPI_SHADER_PGM_RSRC2_*.USER_SGPR`), read from the ABI buffer.
    pub user_sgprs: u32,
    /// Graphics form, pixel stage: `SPI_PS_INPUT_ADDR`, which inputs the
    /// wave's first VGPRs hold, in bit order.
    pub ps_input_addr: u32,
    pub ps_live_inputs: Option<u32>,
    /// Pixel `SPI_SHADER_COL_FORMAT`. Zero disables compressed exports.
    pub color_format: u32,
    /// Bind a validated, single-level RGBA8 image and sampler at set 1,
    /// binding 3 instead of the legacy 2D point-sampled storage buffer.
    /// Linear filter weights have host GPU precision, not console bit parity.
    pub combined_sampler: bool,
    /// PS5 ATTR0 P0 from a flat input at location zero. Requires first provoking vertex.
    pub flat_param0: bool,
    pub ngg_pos0_only: bool,
    pub ngg_clip_mask: u8,
}

impl Options {
    /// The known-answer form of a wave32 compute program with every
    /// denormal kept, round to nearest even and IEEE mode on.
    pub fn known_answer_compute() -> Options {
        Options {
            stage: Stage::Compute,
            workgroup: None,
            wave64: false,
            known_answer: true,
            float_mode: 0xf0,
            ieee: true,
            dx10_clamp: None,
            compute_sdwa_dx10_clamp: None,
            native_f32_flush: false,
            user_sgprs: 0,
            ps_input_addr: 0,
            ps_live_inputs: None,
            color_format: 0,
            combined_sampler: false,
            flat_param0: false,
            ngg_pos0_only: false,
            ngg_clip_mask: 0,
        }
    }

    /// A single 1x1x1 group with one active lane, no system SGPRs and
    /// only the X local ID. Uses the runtime ABI and memory bindings.
    /// The submitter must check those constraints against dispatch state.
    pub fn compute_one(user_sgprs: u32) -> Options {
        Self::graphics(Stage::Compute, user_sgprs, 0)
    }

    /// One invocation per RDNA wave, with register files private to that invocation.
    pub fn compute_wave(
        user_sgprs: u32,
        threads: [u32; 3],
        group_ids: u32,
        thread_components: u32,
    ) -> Options {
        Options {
            workgroup: Some(Workgroup {
                threads,
                group_ids,
                thread_components,
                lds_blocks: 0,
            }),
            ..Self::compute_one(user_sgprs)
        }
    }

    /// The graphics form of a wave32 vertex or pixel program with the
    /// float mode of [`Options::known_answer_compute`].
    pub fn graphics(stage: Stage, user_sgprs: u32, ps_input_addr: u32) -> Options {
        Options {
            stage,
            known_answer: false,
            user_sgprs,
            ps_input_addr,
            ..Options::known_answer_compute()
        }
    }
}

/// Why a program could not be lowered.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum LowerError {
    /// The generation, the form or an instruction has no lowering yet.
    Unsupported(String),
}

impl std::fmt::Display for LowerError {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        match self {
            LowerError::Unsupported(what) => write!(f, "no lowering yet: {what}"),
        }
    }
}

impl std::error::Error for LowerError {}

/// The guarded compute form whose CLAMP result uses the dispatch DX10 mode.
pub fn ps5_compute_sdwa_clamp(i: &Inst) -> bool {
    i.isa == Isa::Ps5
        && i.encoding().name == "VOP2_VOP_SDWA"
        && (matches!(i.name(), "V_ADD_F32" | "V_MUL_F32") && i.raw[1] & 0x7f7f_ff00 == 0x0606_2600
            || i.name() == "V_MUL_F32" && i.raw[1] & 0xffff_ff00 == 0x2686_2600)
}

/// Unmodified DWORD SDWAB sources and a VCC result, RDNA 2 table 89.
pub fn ps5_pixel_sdwa_vcc(cmp: &Inst) -> bool {
    cmp.isa == Isa::Ps5
        && cmp.encoding().name == "VOPC_VOP_SDWA_SDST_ENC"
        && projection::compare_destination(cmp) == Some(tx::VCC_LO)
        && cmp.field("SRC0_SEL") == Some(6)
        && cmp.field("SRC1_SEL") == Some(6)
        && [
            "SRC0_SEXT",
            "SRC1_SEXT",
            "SRC0_ABS",
            "SRC1_ABS",
            "SRC0_NEG",
            "SRC1_NEG",
        ]
        .iter()
        .all(|f| cmp.field(f) == Some(0))
        && cmp.field("CLAMP").unwrap_or(0) == 0
        && cmp.raw[1] & 0x4040_0000 == 0
}

/// Pixel DWORD SDWA arithmetic with checked source modifiers and output clamp.
pub fn ps5_pixel_sdwa_clamp(i: &Inst) -> bool {
    i.isa == Isa::Ps5
        && i.encoding().name == "VOP2_VOP_SDWA"
        && matches!(
            (i.name(), i.raw[1] & 0x7f7f_ff00),
            ("V_MUL_F32", 0x1606_2600) | ("V_MUL_F32" | "V_ADD_F32" | "V_MAX_F32", 0x0606_2600)
        )
}

/// A generation's lowering.
pub trait Lower {
    /// SPIR-V words for `program`.
    fn lower(&self, program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError>;
}

/// Prove an unmodified PRIM export and lane-independent position from
/// VertexIndex. The caller must additionally prove one nonempty wave,
/// non-indexed triangles at first vertex zero, sole instance zero and no
/// restart. No other geometry lowering grants this draw contract.
pub fn lower_ngg_passthrough(program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError> {
    if options.user_sgprs != 0 {
        return Err(LowerError::Unsupported(
            "NGG raw input requires a window proof".into(),
        ));
    }
    lower_ngg_window(program, options).map(|(spv, _)| spv)
}

/// As `lower_ngg_passthrough`, returning the live raw buffer binding proof as well.
pub fn lower_ngg_window(
    program: &[Inst],
    options: &Options,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    if options.stage != Stage::Geometry {
        return Err(LowerError::Unsupported(
            "NGG requires geometry stage".into(),
        ));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    ngg::lower(program, options, None, 0, ngg::Parameters::Legacy, false)
}

/// Lower a normalized NGG stream, never an unproved guest stream.
/// The caller proves N fetches and packs N descriptors, N instance selectors and
/// N byte offsets in ABI words 0..6N. Fetch i uses index placeholder v0, merged
/// quad 2+i and offset register s(8+5N+i).
pub fn lower_ngg_packed(
    program: &[Inst],
    options: &Options,
    count: u32,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    if options.stage != Stage::Geometry || options.user_sgprs != 4 {
        return Err(LowerError::Unsupported("NGG packed table launch".into()));
    }
    if !(1..=4).contains(&count) {
        return Err(LowerError::Unsupported(
            "NGG packed table requires one to four fetches".into(),
        ));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    ngg::lower(
        program,
        options,
        Some(count),
        0,
        ngg::Parameters::Legacy,
        false,
    )
}

/// The same proven NGG stream, retaining every densely exported parameter.
/// Packed input must already be normalized as for [`lower_ngg_packed`].
pub fn lower_ngg_parameters(
    program: &[Inst],
    options: &Options,
    packed: Option<u32>,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    if options.stage != Stage::Geometry
        || packed.is_some_and(|count| options.user_sgprs != 4 || !(1..=4).contains(&count))
    {
        return Err(LowerError::Unsupported("NGG parameter launch".into()));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    ngg::lower(program, options, packed, 0, ngg::Parameters::Dense, false)
}

/// Lower the exact rectangle output layout, PARAM0 vec4 and PARAM1 vec2.
pub fn lower_ngg_rectangle_parameters(
    program: &[Inst],
    options: &Options,
    packed: Option<u32>,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    if options.stage != Stage::Geometry
        || packed.is_some_and(|count| options.user_sgprs != 4 || !(1..=4).contains(&count))
    {
        return Err(LowerError::Unsupported(
            "NGG rectangle parameter launch".into(),
        ));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    ngg::lower(
        program,
        options,
        packed,
        0,
        ngg::Parameters::RectangleXy,
        false,
    )
}

pub use ngg::Parameters as NggParameters;

/// Lower an NGG table with one to four proven constant reads in 64-byte slots.
/// Read i uses the checked raw appendix address in ABI words 28 and 29,
/// normalized via s[104:105] with a displacement of 64*i.
pub fn lower_ngg_constants(
    program: &[Inst],
    options: &Options,
    count: u32,
    constants: u32,
    layout: NggParameters,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    if options.stage != Stage::Geometry
        || options.user_sgprs != 6
        || !(1..=4).contains(&count)
        || !(1..=4).contains(&constants)
    {
        return Err(LowerError::Unsupported("NGG constant table launch".into()));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    ngg::lower(program, options, Some(count), constants, layout, false)
}

/// Lower a proven indexed table with bounded scalar blocks.
pub fn lower_ngg_indexed_matrix(
    program: &[Inst],
    options: &Options,
    count: u32,
    layout: NggParameters,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    let constants = program
        .iter()
        .filter(|i| {
            matches!(
                i.name(),
                "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" | "S_LOAD_DWORDX16"
            )
        })
        .count();
    if options.stage != Stage::Geometry
        || options.user_sgprs != 8
        || !(1..=4).contains(&count)
        || layout == NggParameters::RectangleXy
        || !(1..=4).contains(&constants)
        || program.iter().any(|i| {
            i.name().starts_with("GLOBAL_") || constants == 1 && i.name() == "S_LOAD_DWORDX4"
        })
    {
        return Err(LowerError::Unsupported("NGG indexed matrix launch".into()));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    ngg::lower(
        program,
        options,
        Some(count),
        constants as u32,
        layout,
        false,
    )
}

pub fn lower_ngg_global_rows(
    program: &[Inst],
    options: &Options,
    count: u32,
    all_params: bool,
) -> Result<(Vec<u32>, Option<RawWindow>), LowerError> {
    if options.stage != Stage::Geometry || options.user_sgprs != 8 || !(1..=4).contains(&count) {
        return Err(LowerError::Unsupported("NGG GLOBAL packed launch".into()));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    let layout = if all_params {
        ngg::Parameters::Dense
    } else {
        ngg::Parameters::Legacy
    };
    ngg::lower(program, options, Some(count), 0, layout, true)
}

fn validate_target(isa: Isa, program: &[Inst], stage: Stage) -> Result<(), LowerError> {
    if program.iter().any(|i| i.isa != isa) {
        return Err(LowerError::Unsupported(
            "mixed AMD instruction targets".into(),
        ));
    }
    if isa == Isa::Ps5 {
        for i in program {
            let opcode = i.op().opcode;
            if matches!(
                (opcode, i.name()),
                (160, "IMAGE_SAMPLE") | (165, "IMAGE_SAMPLE_B")
            ) && stage != Stage::Pixel
            {
                let error = crate::decode::unknown_mimg(i.encoding(), u32::from(opcode), &i.raw);
                return Err(LowerError::Unsupported(format!(
                    "{error} requires pixel stage"
                )));
            }
            if crate::ps5::unverified(i.name()) {
                return Err(LowerError::Unsupported(format!(
                    "{}: not established for PS5",
                    i.name()
                )));
            }
        }
    }
    Ok(())
}

/// Return the pointer-pair index and displacement for one disjoint dword store
/// per X workgroup. This straight-line form never observes inactive lanes.
pub fn ps5_group_store(program: &[Inst], users: u32) -> Option<(u32, i32)> {
    let [index, scale, value, store, end] = program else {
        return None;
    };
    if !(2..=16).contains(&users)
        || program.iter().any(|i| i.isa != Isa::Ps5)
        || [index, value].into_iter().any(|i| {
            i.name() != "V_MOV_B32"
                || i.encoding().name != "ENC_VOP1"
                || i.field("SRC0") != Some(users)
        })
        || scale.name() != "V_LSHLREV_B32"
        || scale.encoding().name != "ENC_VOP2"
        || scale.field("SRC0") != Some(130)
        || scale.field("VSRC1") != index.field("VDST")
        || store.name() != "GLOBAL_STORE_DWORD"
        || store.field("ADDR") != scale.field("VDST")
        || store.field("DATA") != value.field("VDST")
        || value.field("VDST") == scale.field("VDST")
        || store.field("LDS") != Some(0)
        || end.name() != "S_ENDPGM"
    {
        return None;
    }
    let pair = store.field("SADDR")?;
    let off = ((store.field("OFFSET")? << 20) as i32) >> 20;
    (pair.is_multiple_of(2) && pair + 1 < users && off % 4 == 0).then_some((pair, off))
}

/// A singleton wave64 workgroup copies one dword within one raw descriptor.
pub fn ps5_single_lane_raw_copy(program: &[Inst], users: u32) -> bool {
    let [load, wait, store, end] = program else {
        return false;
    };
    (4..=16).contains(&users)
        && program.iter().all(|i| i.isa == Isa::Ps5)
        && load.name() == "BUFFER_LOAD_DWORD"
        && store.name() == "BUFFER_STORE_DWORD"
        && wait.name() == "S_WAITCNT"
        && wait.field("SIMM16") == Some(0)
        && end.name() == "S_ENDPGM"
        && load.field("VDATA") == store.field("VDATA")
        && load.field("SRSRC") == store.field("SRSRC")
        && load.field("SRSRC").is_some_and(|q| 4 * q + 3 < users)
        && [load, store].into_iter().all(|i| {
            i.field("OFFSET").is_some_and(|off| off % 4 == 0)
                && i.field("SOFFSET") == Some(128)
                && ["IDXEN", "OFFEN", "TFE", "LDS", "GLC", "SLC", "DLC"]
                    .into_iter()
                    .all(|f| i.field(f) == Some(0))
        })
}

/// Bounded raw-copy window and optional distance between X workgroups.
pub struct Ps5RawCopyWindow {
    pub quad: u32,
    pub first: i32,
    pub bytes: i32,
    pub group_stride: u32,
}

fn ps5_raw_group_stride(prefix: &[Inst], users: u32, offset: Option<u32>) -> Result<u32, String> {
    let [mov, scale, add] = prefix else {
        return Err("native raw X grid instruction count".into());
    };
    let group = mov.field("VDST");
    if mov.name() != "V_MOV_B32"
        || mov.encoding().name != "ENC_VOP1"
        || mov.field("SRC0") != Some(users)
        || group.is_none()
        || group == offset
        || scale.name() != "V_LSHLREV_B32"
        || scale.encoding().name != "ENC_VOP2"
        || scale.field("VDST") != group
        || scale.field("VSRC1") != group
        || add.name() != "V_ADD_NC_U32"
        || add.encoding().name != "ENC_VOP2"
        || add.field("VDST") != offset
        || add.field("VSRC1") != offset
        || add.field("SRC0") != group.map(|g| 256 + g)
    {
        return Err("unproven native raw X group address".into());
    }
    let shift = scale
        .field("SRC0")
        .filter(|s| (130..=144).contains(s))
        .ok_or("native raw X grid requires a bounded group stride")?
        - 128;
    Ok(1 << shift)
}

/// Prove a single descriptor and disjoint dword ranges for local-X raw copies.
pub fn ps5_raw_lane_copy_window(
    program: &[Inst],
    users: u32,
    x: u32,
) -> Result<Ps5RawCopyWindow, String> {
    let (shift, group, load, wait, store, end) = match program {
        [shift, load, wait, store, end] => (shift, &[][..], load, wait, store, end),
        [shift, group @ .., load, wait, store, end] if group.len() == 3 => {
            (shift, group, load, wait, store, end)
        }
        _ => return Err("native raw copy instruction count".into()),
    };
    let reg = shift.field("VDST");
    if program.iter().any(|i| i.isa != Isa::Ps5)
        || shift.name() != "V_LSHLREV_B32"
        || shift.encoding().name != "ENC_VOP2"
        || shift.field("SRC0") != Some(130)
        || shift.field("VSRC1") != Some(0)
        || load.name() != "BUFFER_LOAD_DWORD"
        || store.name() != "BUFFER_STORE_DWORD"
        || load.field("VDATA") != store.field("VDATA")
        || load.field("VDATA") == reg
        || wait.name() != "S_WAITCNT"
        || wait.field("SIMM16") != Some(0)
        || end.name() != "S_ENDPGM"
        || [load, store].into_iter().any(|i| {
            i.field("OFFEN") != Some(1)
                || i.field("VADDR") != reg
                || i.field("SOFFSET") != Some(128)
                || ["IDXEN", "GLC", "SLC", "DLC", "TFE", "LDS"]
                    .into_iter()
                    .any(|f| i.field(f) != Some(0))
        })
    {
        return Err("unproven native raw copy".into());
    }
    let quad = load.field("SRSRC").ok_or("missing raw descriptor")? * 4;
    if !matches!(x, 2..=64) || quad + 3 >= users || load.field("SRSRC") != store.field("SRSRC") {
        return Err("unsupported native raw lane count or descriptor".into());
    }
    let a = load.field("OFFSET").ok_or("missing load offset")?;
    let b = store.field("OFFSET").ok_or("missing store offset")?;
    if a % 4 != 0 || b % 4 != 0 {
        return Err("unaligned native raw copy offset".into());
    }
    let span = 4 * x;
    if a.abs_diff(b) < span {
        return Err("native raw copy has overlapping spans".into());
    }
    let bytes = a.abs_diff(b) + span;
    let group_stride = if group.is_empty() {
        0
    } else {
        ps5_raw_group_stride(group, users, reg)?
    };
    if group_stride != 0 && group_stride < bytes {
        return Err("native raw X groups have overlapping windows".into());
    }
    Ok(Ps5RawCopyWindow {
        quad,
        first: a.min(b) as i32,
        bytes: i32::try_from(bytes).map_err(|_| "native raw span too large")?,
        group_stride,
    })
}

/// PS5 SOPP branches proved by the stage with only FragCoord.xy live in v2:v3.
pub fn lower_position_branch(program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError> {
    position_branch(program, options, false)
}

/// Lower a position branch with stage-proved ordered scalar snapshot slots.
pub fn lower_position_snapshot(
    program: &[Inst],
    options: &Options,
) -> Result<Vec<u32>, LowerError> {
    position_branch(program, options, true)
}

fn position_branch(
    program: &[Inst],
    options: &Options,
    snapshot: bool,
) -> Result<Vec<u32>, LowerError> {
    if options.stage != Stage::Pixel
        || options.known_answer
        || options.ps_input_addr & !0xc00 != 0x302
        || options.combined_sampler
        || options.float_mode != 0xc0
        || options.ieee
        || program.iter().any(|i| {
            if snapshot
                && matches!(
                    i.name(),
                    "S_LOAD_DWORDX4" | "S_LOAD_DWORDX8" | "S_BUFFER_LOAD_DWORDX4" | "S_WAITCNT"
                )
            {
                return false;
            }
            if snapshot && i.name() == "S_ANDN2_B64" {
                let w = i.raw[0];
                let pair = |s: u32| s < 106 && s.is_multiple_of(2);
                return !pair(w >> 16 & 127) || !pair(w & 255) || !pair(w >> 8 & 255);
            }
            !matches!(
                i.name(),
                "S_CMP_EQ_U32"
                    | "S_CMP_LG_U32"
                    | "S_CMP_LE_U32"
                    | "S_CBRANCH_SCC0"
                    | "S_CBRANCH_SCC1"
                    | "S_BRANCH"
                    | "S_MOV_B32"
                    | "S_MOV_B64"
                    | "S_BFE_U32"
                    | "S_LSHR_B32"
                    | "S_LSHL_B32"
                    | "S_AND_B32"
                    | "S_CSELECT_B64"
                    | "S_NOP"
                    | "S_INST_PREFETCH"
                    | "V_CVT_U32_F32"
                    | "V_CVT_I32_F32"
                    | "V_CVT_F32_I32"
                    | "V_CVT_PKRTZ_F16_F32"
                    | "V_MOV_B32"
                    | "EXP"
                    | "S_ENDPGM"
            )
        })
    {
        return Err(LowerError::Unsupported(
            "pixel position branch launch".into(),
        ));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    if snapshot {
        tx::lower_position_snapshot(program, options)
    } else {
        tx::lower_point(program, options)
    }
}

/// Resolved center sample with the original position VGPRs on both guard edges.
pub fn lower_guarded_center_position(
    program: &[Inst],
    options: &Options,
) -> Result<Vec<u32>, LowerError> {
    if options.stage != Stage::Pixel
        || options.known_answer
        || !matches!(options.ps_input_addr, 0x302 | 0x402)
        || !options.combined_sampler
        || !program.iter().any(|i| i.name() == "V_INTERP_P1_F32")
        || !program.iter().any(|i| i.name() == "S_CBRANCH_SCC0")
    {
        return Err(LowerError::Unsupported("guarded center position".into()));
    }
    validate_target(Isa::Ps5, program, options.stage)?;
    tx::lower(program, options)
}

/// RDNA 2 SOPC/SOPP guard around a resolved, single-level 2D sample.
pub fn lower_guarded_point(
    program: &[Inst],
    options: &Options,
    guard: [Inst; 2],
) -> Result<Vec<u32>, LowerError> {
    let [cmp, branch] = guard;
    if options.stage != Stage::Pixel
        || options.known_answer
        || options.ps_input_addr != 0x302
        || !options.combined_sampler
        || cmp.name() != "S_CMP_LG_U32"
        || branch.name() != "S_CBRANCH_SCC0"
        || (cmp.raw[0] >> 8 & 255) >= options.user_sgprs
        || !matches!(cmp.raw[0] & 255, 128..=208 | 255)
    {
        return Err(LowerError::Unsupported("indirect pixel guard".into()));
    }
    validate_target(Isa::Ps5, &guard, options.stage)?;
    validate_target(Isa::Ps5, program, options.stage)?;
    point::lower(program, options, Some(guard))
}

/// Check the explicitly lowered PS5 level-zero sample format, not operand provenance.
pub fn ps5_discard_sample_lz_format(i: &Inst) -> bool {
    tx::discard::sample_lz_format(i)
}

pub fn ps5_discard_level_or_bias_format(i: &Inst) -> bool {
    tx::discard::level_or_bias_regs(i).is_some()
}

pub fn ps5_discard_sample_d_format(i: &Inst) -> bool {
    tx::discard::gradient_regs(i).is_some()
}

pub fn pixel_discard_candidate(p: &[Inst]) -> bool {
    tx::pixel_discard_candidate(p)
}

pub fn discard_lod_2d_form(i: &Inst) -> bool {
    tx::discard::lod_2d_form(i)
}

pub fn discard_sample_clz_form(i: &Inst) -> bool {
    tx::discard::sample_clz_format(i)
}

pub fn discard_load_2d_form(i: &Inst) -> bool {
    tx::discard_load_2d_form(i)
}

pub fn lower_pixel_discard(p: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError> {
    if options.stage != Stage::Pixel || options.known_answer || options.workgroup.is_some() {
        return Err(LowerError::Unsupported(
            "pixel discard launch options".into(),
        ));
    }
    validate_target(Isa::Ps5, p, Stage::Pixel)?;
    tx::lower_pixel_discard(p, options)
}

pub const MAX_STRUCTURED_SITES: usize = 256;
pub const MAX_STRUCTURED_WORDS: u32 = 1536;

pub use tx::discard::{
    BallotCompare, BallotInput, DiscardSnapshotGuard, MAX_SNAPSHOT_IMAGES, MAX_SNAPSHOT_WORDS,
    material_exports, mrt_exports, pixel_discard_snapshot_guard, sampled_exports,
};

pub fn lower_pixel_discard_snapshot(p: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError> {
    if options.stage != Stage::Pixel
        || options.known_answer
        || options.workgroup.is_some()
        || options.native_f32_flush
        || options.float_mode != 0xc0
        || options.ieee
        || options.ps_input_addr != 0
            && options.ps_input_addr != 0x302
            && options.ps_input_addr & !0x1c00 != 0x2302
            && !(options.ps_input_addr == 0x100 && p.iter().any(|i| i.name() == "IMAGE_GET_LOD"))
        || options.flat_param0
        || options.user_sgprs > 32
    {
        return Err(LowerError::Unsupported(
            "pixel discard snapshot launch".into(),
        ));
    }
    validate_target(Isa::Ps5, p, Stage::Pixel)?;
    tx::discard::lower_snapshot(p, options)
}

impl Lower for Isa {
    fn lower(&self, program: &[Inst], options: &Options) -> Result<Vec<u32>, LowerError> {
        if *self == Isa::Ps5 && options.stage == Stage::Geometry {
            if options.workgroup.is_some() {
                validate_target(*self, program, options.stage)?;
                return tx::ngg_compute::lower(program, options);
            }
            return lower_ngg_passthrough(program, options);
        }
        validate_target(*self, program, options.stage)?;
        if *self == Isa::Ps5
            && options.stage == Stage::Pixel
            && !options.known_answer
            && options.ps_input_addr == 0x302
            && !(options.user_sgprs == 4
                && program.iter().any(|i| i.encoding().name.ends_with("DPP16")))
        {
            return point::lower(program, options, None);
        }
        tx::lower(program, options).map_err(|LowerError::Unsupported(why)| {
            if let Some(reason) = why.strip_prefix("gfx10_3:") {
                LowerError::Unsupported(format!("{}:{reason}", self.name()))
            } else {
                LowerError::Unsupported(why)
            }
        })
    }
}

/// The descriptor set 0 binding of the known-answer buffer.
pub const KAT_BINDING: u32 = 0;
/// Word of scalar operand code 0 (`s0`); code `c` is at `KAT_SGPR + c`.
pub const KAT_SGPR: u32 = 0;
/// SCC, 0 or 1, in the slot of the `NULL` operand code (125).
pub const KAT_SCC: u32 = KAT_SGPR + 125;
/// Bits the run sets for what the known-answer form cannot do exactly
/// ([`fault`]).
pub const KAT_FAULT: u32 = 128;
/// Word of `v0` lane 0; `v[n]` lane `l` is at `KAT_VGPR + 32 * n + l`.
pub const KAT_VGPR: u32 = 256;
/// Word of memory byte address 0.
pub const KAT_MEMORY: u32 = KAT_VGPR + 256 * 32;
/// Bytes of the memory window.
pub const KAT_MEMORY_BYTES: u32 = 16384;
/// The lanes of the last export with VM set (the pixel valid mask).
pub const KAT_VALID: u32 = 129;
/// Bit 0: an MRT, Z or NULL export with DONE ran; bit 1: a position
/// export with DONE ran.
pub const KAT_DONE: u32 = 130;
/// Word of export target `t` component `c` lane `l`:
/// `KAT_EXPORT + (4 * t + c) * 32 + l`.
pub const KAT_EXPORT: u32 = KAT_MEMORY + KAT_MEMORY_BYTES / 4;
/// Word `t`: the lanes that exported to target `t`.
pub const KAT_EXPORTED: u32 = KAT_EXPORT + 64 * 4 * 32;
/// Primitives of a wave's interpolation parameters.
pub const KAT_PRIMS: u32 = 8;
/// Attributes per primitive (`ATTR` 0 to 32).
pub const KAT_ATTRS: u32 = 33;
/// The interpolation parameters, as the LDS holds them for V_INTERP_*
/// (ISA §10.4.2): `P0`, `P10` and `P20` of primitive `p`, attribute `a`,
/// channel `c` at `KAT_PARAM + ((p * KAT_ATTRS + a) * 4 + c) * 3` and the
/// two words after it.
pub const KAT_PARAM: u32 = KAT_EXPORTED + 64;
/// Length of the known-answer buffer in words.
pub const KAT_WORDS: u32 = KAT_PARAM + KAT_PRIMS * KAT_ATTRS * 4 * 3;

/// The graphics ABI buffer binding in set 0 (vertex) or set 1 (pixel), a
/// storage buffer of [`ABI_WORDS`] words.
pub const ABI_BINDING: u32 = 0;
/// Graphics form: the binding of the memory window, a storage buffer of
/// words (a runtime array) holding guest memory from [`ABI_MEMORY_BASE`].
pub const MEMORY_BINDING: u32 = 1;
pub const LOGEXP_SET: u32 = 1;
pub const LOGEXP_BINDING: u32 = 2;
pub const LOGEXP_WORDS: u32 = (log::TABLE.len() + exp::TABLE.len()) as u32;
/// Word of user SGPR `k` (`k` below 32).
pub const ABI_USER_SGPR: u32 = 0;
/// The instance the draw starts at, which `InstanceIndex` counts from.
pub const ABI_BASE_INSTANCE: u32 = 32;
/// The [`fault`] bits, ORed in atomically by every invocation.
pub const ABI_FAULT: u32 = 33;
/// The guest address of the memory window's first byte, low and high
/// words (a multiple of 4).
pub const ABI_MEMORY_BASE: u32 = 34;
pub const ABI_WORDS: u32 = 36;
/// Compute live view v1 appends the guest base pair, miss claim, missing
/// address pair and missing byte count. The host clears all outputs first.
pub const ABI_LIVE_WORDS: u32 = 42;

/// Optional immutable table of the measured PS5 compute RSQ lowering.
pub const PS5_RSQ_TABLE_BINDING: u32 = 2;
pub const PS5_RSQ_TABLE_WORDS: u32 = 31_464;
pub const PS5_RSQ_TABLE_ABI: u32 = 1;
pub const PS5_COS_TABLE_ABI: u32 = 2;
pub const PS5_COS_TABLE_WORDS: u32 = 2_269_436;
pub const GFX_TRIG_WORDS: u32 =
    LOGEXP_WORDS + PS5_RSQ_TABLE_WORDS + PS5_COS_TABLE_WORDS + 6_037_361;
const PS5_COS_TABLE_BASE: u32 = PS5_RSQ_TABLE_WORDS;

/// True when a successfully lowered guarded compute program uses the RSQ table.
pub fn ps5_compute_uses_rsq(program: &[Inst]) -> bool {
    program.iter().any(|i| i.name() == "V_RSQ_F32")
}

/// [`KAT_FAULT`] bits.
pub mod fault {
    /// A memory access was not aligned to its size.
    pub const MISALIGNED: u32 = 1;
    /// A memory access fell outside the window.
    pub const OUTSIDE: u32 = 2;
    /// A buffer resource used swizzling, ADD_TID or an OOB_SELECT other
    /// than 3 (other than 1 or 3 for a format load), or a scalar buffer
    /// load's resource a stride other than 0; the access was dropped.
    pub const RESOURCE: u32 = 4;
    /// The program ran past its last instruction or into S_CODE_END.
    pub const RAN_OFF: u32 = 8;
    /// An image or sampler resource, or a buffer resource's format, lies
    /// outside the subset that lowers; the access read zero or was
    /// dropped.
    pub const IMAGE: u32 = 16;
    /// A relative move exceeded the architectural VGPR bank.
    pub const VGPR: u32 = 32;
    /// One wave reached S_TRAP. Bits 8..15 give its ID, including zero.
    pub const TRAP: u32 = 64;
    pub const LDS_PADDING: u32 = 128;
    pub const WRAP: u32 = 1 << 16;
    pub const SWIZZLE: u32 = 1 << 17;
    pub const ADD_TID: u32 = 1 << 18;
    pub const RESERVED: u32 = 1 << 19;
    pub const LDS_UNINITIALIZED: u32 = 1 << 20;
    pub const LDS_CONFLICT: u32 = 1 << 21;
    pub const LDS_BOUNDS: u32 = 1 << 22;
    pub const VERTEX_EXPORT: u32 = 1 << 23;
    pub const INPUT_STORE: u32 = 1 << 24;
    pub const IMAGE_TARGET_ACCESS: u32 = 1 << 25;
    /// An untyped dword access specified the unbound buffer FORMAT.
    pub const BUFFER_FORMAT: u32 = 1 << 26;
    /// An untyped dword access specified a descriptor TYPE other than buffer.
    pub const BUFFER_TYPE: u32 = 1 << 28;
    pub const SGPR_INDEX: u32 = 1 << 29;
    pub const QUAD_LAYOUT: u32 = 0x4000_0000;
}
