//! SASS to SPIR-V.
//!
//! Registers, predicates, uniform registers and uniform predicates are
//! function variables; control flow is rebuilt into structured SPIR-V by
//! [`cfg`]. Each opcode family lives in its own module, and every module
//! answers `None` for opcodes it does not know, so [`Ctx::inst`] asks them in
//! turn.

mod a2c;
mod bitrev;
pub mod build;
mod calls;
mod cfg;
mod debug;
mod denorm;
mod float;
mod fma;
mod fp64;
mod host;
mod int;
mod io;
mod mem;
mod mma;
mod mufu;
pub mod pseudo;
mod simt;
mod tex;
mod trace;
mod uniform;
mod vmm;

pub use calls::ASSERT_BINDING;
pub use host::{
    Atomic64Path, CLOCK_SEED_OFFSET, Clock, ClockPath, Denorm, DeviceCaps, FIX_ROUND_AFTER,
    FIX_ZERO_SIGN, GUEST_MEMORY_SET, GlobalPath, HostProfile, HostReport, LOCK_BINDING, LOCK_WORDS,
    MeshLimits, SEGMENT_COUNT_DEFAULT, SEGMENT_COUNT_SPEC, SEGMENT_SHIFT_DEFAULT,
    SEGMENT_SHIFT_SPEC, Warp, WarpPath,
};
pub use io::gscomp::{Comp as GsComp, GsOut, pass_vertex as gs_pass_vertex};
pub use io::mesh::{
    Component, MESH_FIRST_TASK_OFFSET, MeshPath, MeshPipeline, MeshTopology,
    fallback as mesh_fallback, mesh_components,
};
pub use io::poscap::{
    CAPACITY as POSCAP_CAPACITY, FIRST as POSCAP_FIRST, MAX_REMAPS as POSCAP_MAX_REMAPS,
    PER_INSTANCE as POSCAP_PER_INSTANCE, RECORD_BYTES as POSCAP_RECORD_BYTES,
    RECORDS as POSCAP_RECORDS, REMAP_BYTES as POSCAP_REMAP_BYTES,
    REMAP_TABLE as POSCAP_REMAP_TABLE, REMAPS as POSCAP_REMAPS, SINK as POSCAP_SINK,
    refusal as poscap_refusal,
};
pub use io::vtg::{GsInput, Pipeline, TESS_LEVEL_SPEC, TessDomain, TessOutput, TessSpacing};
pub use io::xfb::{
    Buffer as XfbBuffer, GlslcBuffer as XfbGlslcBuffer, Layout as XfbLayout, PUSH_XFB_SCRATCH,
    SKIP as XFB_SKIP, XfbMemory, record_layout as xfb_record_layout,
};
pub use io::{A2C_FULL, A2C_SPEC, ALPHA_FUNC_SPEC};
pub use io::{
    PUSH_FIRST_TASKS, PUSH_WORD_MASK, PUSH_WORD_WINDOW, PUSH_WRITTEN_PAGES, WRITTEN_PAGE_BITS,
};
pub use tex::affine::{AFFINE_IDS, AffineSpan, AffineStore};

/// [`Interface::unmarked_stores`]: a store or atomic through a buffer
/// device address (an address no slot or pool holds, every global write of
/// a compute program off its base routes) that marks no page.
pub const UNMARKED_ADDRESS: u32 = 1;
/// [`Interface::unmarked_stores`]: a store or atomic through a storage
/// buffer slot the stage's slot search found that marks no page.
pub const UNMARKED_SLOT: u32 = 2;
/// [`Interface::unmarked_stores`]: a store or atomic through the memory
/// pool table's descriptor that marks no page.
pub const UNMARKED_POOL: u32 = 4;
/// [`Interface::unmarked_stores`]: a store or atomic through the guest
/// memory segments (a host without buffer device addresses, which cannot
/// reach the written-page bitmap).
pub const UNMARKED_SEGMENT: u32 = 8;
pub use mem::pools::{
    POOL_ARRAY_BINDING, POOL_CHUNK_SHIFT, POOL_ENTRY_WORDS, POOL_FAN_BITS, POOL_INDEX_WORDS,
    POOL_PAGE_DIR_MISS, POOL_PAGE_SHIFT, POOL_REGION_SHIFT, POOL_SEARCH_STEPS, POOL_SET,
    POOL_TABLE_BINDING, POOL_TABLE_FIRST, POOL_TABLE_STRIDE, POOL_TOP_BITS, POOL_TOP_SHIFT,
};
pub use mem::slots::{
    COMPUTE_BASE_BINDING, COMPUTE_BASE_BYTES, COMPUTE_BASE_TABLE_BINDING, SLOT_BINDING_BASE,
    STORAGE_SLOTS, compute_base_binding, slot_binding, slot_row,
};
pub use tex::{
    BankSum, Dim, HandleSource, ImageDim, ImageKind, KIND_AT_RUN_TIME, Kind, SAMPLER_BINDING,
    SURFACE_FORMAT_SPEC, SURFACE_KIND_RGB9E5, TEXTURE_DIM_SPEC, TEXTURE_DIMS_BINDING,
    TEXTURE_FETCH_KIND_SPEC, TEXTURE_KIND_SPEC, image_binding, texture_binding,
};
pub use trace::{
    TRACE_BINDING, TRACE_HANDLE, TRACE_HEADER_WORDS, TRACE_IDS_AT, TRACE_IDS_WORDS, TRACE_MISS,
    TRACE_SLOT_WORDS, TRACE_SOURCE_CBUF, TRACE_STAGE_WORDS, TRACE_UREG, Trace,
};

use crate::program::{Program, Stage};
use crate::spirv::{Module, glsl, op};
use crate::{CBank, Fields, Inst, Operand, RegMods};
use std::collections::{BTreeMap, BTreeSet, HashSet};

pub(crate) const UNIFORM: u32 = 2;
pub(crate) const INPUT: u32 = 1;
pub(crate) const OUTPUT: u32 = 3;
pub(crate) const FUNCTION: u32 = 7;
const FUNCTION_PARAMETER: u16 = 55;
const FUNCTION_CALL: u16 = 57;
const RETURN_VALUE: u16 = 254;
pub(crate) const PHYSICAL_STORAGE_BUFFER: u32 = 5349;
/// The `DontInline` function control bit.
const DONT_INLINE: u32 = 2;
const CBUF_VEC4S: u32 = 4096;
const EXECUTION_MODE_MAXIMALLY_RECONVERGES: u32 = 6023;
const EXECUTION_MODE_PIXEL_INTERLOCK_ORDERED: u32 = 5366;
const CAPABILITY_PIXEL_INTERLOCK: u32 = 5378;
const OP_BEGIN_INTERLOCK: u16 = 5364;
const OP_END_INTERLOCK: u16 = 5365;
const MEMORY_MODEL_GLSL450: u32 = 1;
const MEMORY_MODEL_VULKAN: u32 = 3;

/// Why a program could not be translated: the first construct the
/// translator does not handle.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Unsupported(pub String);

impl std::fmt::Display for Unsupported {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.write_str(&self.0)
    }
}

impl std::error::Error for Unsupported {}

pub(crate) type Res<T> = Result<T, Unsupported>;

pub(crate) fn bad<T>(s: impl Into<String>) -> Res<T> {
    Err(Unsupported(s.into()))
}

/// Interpolation of a fragment input.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Interp {
    Perspective,
    Flat,
    Linear,
}

/// What a translated shader reads and writes, for the pipeline layout.
#[derive(Clone, Debug, Default)]
pub struct Interface {
    /// The transform feedback buffers the translation captures to
    /// ([`Options::xfb`]), by buffer: (stride in bytes, stream); empty when
    /// it captures nothing. A capturing translation runs only in a pipeline
    /// whose last stage before the rasterizer it is.
    pub xfb: Vec<(u32, u32)>,
    /// The translation captures through memory instead of the host's
    /// transform feedback (see the `io::xfb` module), with this record form.
    pub xfb_memory: Option<XfbMemory>,
    /// The translation is a position capture variant ([`Options::pos_capture`]).
    pub pos_capture: bool,
    /// A geometry program running as a compute shader: the rows it stores
    /// for the rasterizer.
    pub gs_compute: Option<io::gscomp::GsOut>,
    pub inputs: BTreeMap<u32, Option<Interp>>,
    pub outputs: BTreeSet<u32>,
    /// Constant banks read, by bank number (see [`cbuf_binding`]).
    pub cbufs: BTreeSet<u32>,
    pub color_targets: BTreeSet<u32>,
    /// Byte addresses of the calls to `__assertfail`; the program uses the
    /// assert record (see [`ASSERT_BINDING`]) when there is one.
    pub asserts: Vec<u64>,
    /// Words of the trace buffer (see [`TRACE_BINDING`]) the program
    /// writes for fault reporting or tracing; 0 when it has neither.
    pub trace_words: u32,
    /// The program dereferences 64-bit global addresses (buffer device
    /// addresses).
    pub global_memory: bool,
    /// A task or mesh program of the native back end on a host with buffer
    /// device addresses: the first task of its draw is the word of driver
    /// bank c[0] at [`MESH_FIRST_TASK_OFFSET`] plus, when the 64-bit
    /// address at [`PUSH_FIRST_TASKS`] in the push constants is not 0, the
    /// u32 at that address plus 4 * `DrawIndex`. An indirect draw on the
    /// device puts each record's first task there; a direct draw pushes 0.
    pub first_task_array: bool,
    /// The program stores to, or does an atomic read-modify-write on, 64-bit
    /// global addresses.
    pub global_store: bool,
    /// Every such store or atomic also marks its pages in the written-page
    /// bitmap (see [`PUSH_WRITTEN_PAGES`]), whose address the program reads
    /// from the push constants.
    pub marks_written_pages: bool,
    /// The paths of the program's global stores and atomics that do not
    /// mark their pages (`UNMARKED_*` bits; 0 when every write marks or
    /// there is none): what a runtime that mirrors guest memory names when
    /// it has to read every mirror back for the program.
    pub unmarked_stores: u32,
    /// The write ranges of the program's stores and atomics through a
    /// built address that is the same for every thread
    /// (`tex::BankSum`): for each sum, the lowest and highest byte past
    /// the sum any such write reaches, inclusive.
    pub store_ranges: BTreeMap<tex::BankSum, (i64, i64)>,
    /// The write ranges of the program's stores and atomics through a
    /// built address that is a c\[0\] base plus a 32-bit offset affine in
    /// the workgroup and thread ids (see [`tex::affine`]): for each base and
    /// set of id strides, the least and greatest constant of the offset and
    /// the lowest and highest byte past the base plus the strided ids any
    /// such write reaches, inclusive.
    pub store_affine: BTreeMap<tex::affine::AffineStore, tex::affine::AffineSpan>,
    /// Some store or atomic through a built address has no entry in
    /// [`Self::store_ranges`] or [`Self::store_affine`], so the program may
    /// write anywhere.
    pub unranged_stores: bool,
    /// The read ranges of a compute program's loads through a built address
    /// that is the c\[0\] doubleword at a byte plus a constant: for each such
    /// byte, the lowest and highest byte past that address any such load
    /// reads, inclusive.
    pub load_ranges: BTreeMap<u32, (i64, i64)>,
    /// The read ranges of a compute program's loads through a built address
    /// that is a c\[0\] base plus a 32-bit offset affine in the ids, as
    /// [`Self::store_affine`] gives them for stores.
    pub load_affine: BTreeMap<tex::affine::AffineStore, tex::affine::AffineSpan>,
    /// Some load through a built address (of guest memory, not a storage
    /// slot or compute base descriptor) has no entry in
    /// [`Self::load_ranges`] or [`Self::load_affine`], so the program may
    /// read anywhere.
    pub unranged_loads: bool,
    /// The program stores to, or does an atomic read-modify-write on,
    /// guest memory through a storage slot or compute base descriptor
    /// (see [`mem::slots`]); such writes are not counted in
    /// [`Self::global_store`].
    pub bound_stores: bool,
    /// Every such write also marks its pages in the written-page bitmap (a
    /// host that mirrors guest memory): the runtime reads back the pages
    /// the bitmap names in the program's slots and bases, not their whole
    /// ranges.
    pub bound_stores_marked: bool,
    /// Every store and atomic through a compute base also sets the bits of
    /// the words it writes in the written-word mask (see
    /// [`io::PUSH_WORD_MASK`]); false when the program has none, or when
    /// one writes less than a word (`word_mask_partial`).
    pub word_mask: bool,
    /// A store or atomic through a compute base writes less than a whole
    /// word: its word holds bytes the program did not write, so the mask
    /// cannot name what to copy back.
    pub word_mask_partial: bool,
    /// The highest constant shared memory offset an access reaches
    /// (compute), rounded up to a word. A lower bound, never the size:
    /// register-indexed accesses go past it, so the runtime sizes the array
    /// from what the program declares (an NVN control section, a cubin's
    /// `.nv.shared`) and [`Options::shared_declared`] checks this against it.
    pub shared_bytes: u32,
    /// The shared memory bytes the program declares, as
    /// [`Options::shared_declared`] gave them.
    pub shared_declared: Option<u32>,
    /// Bytes [`Self::shared_bytes`] reaches past [`Options::shared_declared`]
    /// (0 when within it or not given): a constant access the program's own
    /// declaration does not hold, which a device runs out of bounds.
    pub shared_beyond_declared: u32,
    /// Bytes of local (per-thread) memory addressed.
    pub local_bytes: u32,
    /// Texture handle reads: (bank, byte offset) of each bound handle.
    pub textures: BTreeSet<(u32, u32)>,
    pub bound_images: BTreeSet<(u32, u32)>,
    /// A texture or surface instruction takes its handle from a register
    /// (a bindless texture or image): which images it reads or writes is
    /// known only when it runs.
    pub bindless: bool,
    /// The program samples or queries a texture through a handle in a
    /// register or uniform register whose source is not known, which can
    /// name any texture of the pool, so the runtime must keep every
    /// registered texture in its slot.
    pub register_handles: bool,
    /// The constant bank words that handles in registers are loaded from,
    /// where every load that reaches the texture instruction is known: the
    /// runtime keeps the textures those words name in their slots.
    pub handle_sources: BTreeSet<tex::HandleSource>,
    /// Handles in registers loaded from guest memory through a storage
    /// buffer slot of the program's stage at an offset made from constant
    /// bank words (see [`tex::HandleLoad`]): with [`Self::handle_untraced`]
    /// false these name every texture a register handle may read.
    pub handle_loads: BTreeSet<tex::HandleLoad>,
    /// Some handle in a register has a source neither
    /// [`Self::handle_sources`] nor [`Self::handle_loads`] names.
    pub handle_untraced: bool,
    /// Storage buffer slots of the program's stage it reaches through a
    /// storage buffer descriptor instead of a buffer device address (see
    /// [`mem::slots`]).
    pub storage_slots: BTreeSet<u32>,
    /// The c[0] byte offsets of the base addresses a compute program
    /// reaches through storage buffer descriptors (see
    /// [`compute_base_binding`]).
    pub compute_bases: BTreeSet<u32>,
    /// For a compute base of [`Self::compute_bases`] every access through
    /// whose descriptor (load, store or atomic) is at an offset the same
    /// for every thread and known: the lowest and highest byte past the
    /// base any of them reaches, inclusive. A base with no entry may be
    /// accessed anywhere past it.
    pub base_ranges: BTreeMap<u32, (i64, i64)>,
    /// The compute bases some access reaches at an offset with no known
    /// range (never in [`Self::base_ranges`]).
    pub unranged_bases: BTreeSet<u32>,
    /// The program searches the pool table (see `mem::pools`).
    pub pools: bool,
    /// Bindings of set [`TEXTURE_SET`] the program declares.
    pub texture_bindings: BTreeSet<u32>,
    /// Specialization constant id per bound handle whose texture's numeric
    /// kind the runtime picks (see [`Kind`]).
    pub texture_kinds: BTreeMap<(u32, u32), u32>,
    /// The specialization constant of the storage image format (a VkFormat,
    /// 0 when unknown) of each bound handle a formatted float SUST writes
    /// (see [`SURFACE_FORMAT_SPEC`]).
    pub surface_formats: BTreeMap<(u32, u32), u32>,
    /// Specialization id per bound 2D TEX. Set to VkFormat only for a
    /// normalized, linear, clamp-to-edge view with one mip; 0 uses the host.
    pub linear_formats: BTreeMap<(u32, u32), u32>,
    /// The specialization constant of the numeric kind of each bound
    /// handle (bank, byte offset) a fetch reads (see
    /// [`tex::TEXTURE_FETCH_KIND_SPEC`]).
    pub texture_fetch_kinds: BTreeMap<(u32, u32), u32>,
    /// Specialization constant id per bound handle whose texture's
    /// dimension the runtime gives (see [`tex::TEXTURE_DIM_SPEC`]).
    pub texture_dims: BTreeMap<(u32, u32), u32>,
    /// SPIR-V BuiltIn numbers of the built-in inputs and outputs used.
    pub builtins: BTreeSet<u32>,
    /// Length of the ClipDistance output (the highest clip distance the SPH
    /// output map names, plus one); the guest's pipeline state says which of
    /// them clip and which cull.
    pub clip_distances: u32,
    /// Compute back end of a task or mesh program: the guest workgroups
    /// one workgroup of `32 * mesh_slots` invocations runs (see
    /// [`Options::mesh_slots`]); 1 when it runs one guest workgroup of the
    /// guest's size. Guest workgroup `g` is slot `g % mesh_slots` of
    /// workgroup `g / mesh_slots`, so the runtime dispatches the task pass
    /// over `ceil(tasks / mesh_slots)` workgroups and the task scan over
    /// the mesh program's slots. With [`WarpPath::Subgroup`] or
    /// [`WarpPath::Cluster`] the slots are aligned 32 invocations of a
    /// subgroup: the runtime must ask for full subgroups of a size that
    /// divides `32 * mesh_slots`. 0 for other programs.
    pub mesh_slots: u32,
    /// The fragment shader writes depth (SPH output map).
    pub writes_depth: bool,
    /// The fragment shader writes the sample mask (SPH output map).
    pub writes_sample_mask: bool,
    /// The fragment program holds a Maxwell ordered pixel lock
    /// ([`pseudo::MXLOCK`]): its invocations of one pixel must run their
    /// locked part one at a time in primitive order. With
    /// [`HostProfile::pixel_interlock`] the translation asks for it
    /// (`PixelInterlockOrderedEXT`); otherwise the runtime must draw the
    /// program's primitives so that no two of one draw cover a pixel
    /// together, with the shader writes of each made visible to the next.
    pub interlock: bool,
    /// The fragment shader kills invocations (OpDemoteToHelperInvocation:
    /// the device needs shaderDemoteToHelperInvocation).
    pub kills: bool,
    /// The compute program takes implicit-LOD derivatives across quads of
    /// four consecutive invocations (DerivativeGroupLinearKHR: the device
    /// needs computeDerivativeGroupLinear and a workgroup size that is a
    /// multiple of four).
    pub compute_derivatives: bool,
    /// Patch locations read (tessellation evaluation) or written
    /// (tessellation control).
    pub patch_inputs: BTreeSet<u32>,
    pub patch_outputs: BTreeSet<u32>,
    /// Output vertices of a tessellation control program, or the most a
    /// geometry program emits.
    pub output_vertices: u32,
    /// The fallbacks taken for the target host.
    pub host: HostReport,
}

/// How float arithmetic and the multi-function unit are translated.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub enum Math {
    /// Bit-exact SM86 results on every host: one rounding for FFMA, the
    /// unit's own MUFU results (the `mufu` module) and SM86's denormal
    /// model.
    #[default]
    Exact,
    /// The host's own float math: GLSL `Fma` for FFMA, plain multiplies and
    /// adds, the GLSL operations for MUFU, and the host's denormal handling
    /// (DenormFlushToZero where it can be asked for). Faster on GPUs that
    /// are not NVIDIA's, and results may differ slightly from the
    /// console's. Directed rounding modes stay exact.
    Native,
}

impl Math {
    /// The mode's name as settings and table folders spell it.
    #[must_use]
    pub fn name(self) -> &'static str {
        match self {
            Math::Exact => "exact",
            Math::Native => "native",
        }
    }
}

/// Translation options.
#[derive(Clone, Debug, Default)]
pub struct Options {
    /// The caller always supplies a zero-length [`PUSH_WORD_WINDOW`].
    pub no_word_window: bool,
    /// The device the program is translated for.
    pub host: HostProfile,
    /// Exact SM86 float math or the host's own (see [`Math`]).
    pub math: Math,
    /// Build MUFU RCP, RSQ, SQRT, EX2 and LG2 from the integer model of the
    /// SM86 unit instead of the GLSL operations, which only the NVIDIA driver
    /// lowers to the same results (see the `mufu` module). Hosts other
    /// than NVIDIA always use the model.
    pub exact_mufu: bool,
    /// Constant bank words that hold the address of a driver function, by
    /// (bank, byte offset): a CUDA program calls `__assertfail` through
    /// one. Such a call ends the invocation and is recorded (see
    /// [`ASSERT_BINDING`]); a call to any other named function is rejected.
    pub externs: BTreeMap<(u32, u32), String>,
    /// Numeric kind of the format of each fragment render target the
    /// pipeline binds (a target not named is float); the output variable of
    /// a target has that type (see the `io` module).
    pub color_kinds: BTreeMap<u32, Kind>,
    /// Pipeline state of the tessellation, geometry, task and mesh stages.
    pub pipeline: Pipeline,
    /// Translate task and mesh programs for the compute back end even on
    /// a host with mesh shaders.
    pub mesh_compute: bool,
    /// Translate geometry programs for the compute back end even on a host
    /// with geometry shaders (a host without them always does): see
    /// [`io::xfb`].
    pub gs_compute: bool,
    /// Translate a vertex program to store the attributes it writes to
    /// the record of its vertex too, for a geometry program that runs as
    /// a compute shader after it ([`io::gscomp`]).
    pub vs_stash: bool,
    /// Translate a vertex program as its position capture variant for
    /// per-object motion (see [`io::poscap`]): the clip-space position goes
    /// to a relift-owned record per vertex, guest stores are dropped and
    /// global reads go through the runtime's remap table.
    pub pos_capture: bool,
    /// Compute back end: guest task or mesh workgroups to run in one
    /// workgroup, each in its own 32 invocations (1, 2 or 4; 0 takes the
    /// host's [`HostProfile::mesh_slots`]), so that a workgroup fills a host
    /// subgroup wider than 32. A program that cannot share a workgroup, or
    /// whose workgroup of `32 * slots` invocations the host's
    /// `max_workgroup_invocations` does not allow, takes 1;
    /// [`Interface::mesh_slots`] says what the translation took.
    pub mesh_slots: u32,
    /// Trace mode (see the `trace` module): a debugging translation that
    /// records the first register write meeting the condition per
    /// instruction. Never for a player's tables.
    pub trace: Option<Trace>,
    /// SPIR-V debug info (NonSemantic.Shader.DebugInfo.100) whose source is
    /// the guest disassembly, with guest registers as named variables (see
    /// the `debug` module). For RenderDoc's shader debugger; never for a
    /// player's tables.
    pub debug_info: bool,
    /// The program's transform feedback capture, from its GLSLC header (see
    /// the `io::xfb` module); none for a program that captures nothing.
    pub xfb: Option<XfbLayout>,
    /// The shared memory bytes the program declares, when known: the
    /// translation checks its constant accesses against it (see
    /// [`Interface::shared_beyond_declared`]).
    pub shared_declared: Option<u32>,
    /// Keep the hand-written bit reversal of a Maxwell-style compiler (a
    /// 16 bit rotate and four mask, shift and add swaps) as its operations
    /// instead of one exact `OpBitReverse` (see [`bitrev`]). Only for tests.
    pub no_bit_reverse_idiom: bool,
    pub uniform_texel_buffers: bool,
}

/// A translated program.
pub struct Shader {
    pub stage: Stage,
    pub spirv: Vec<u32>,
    pub interface: Interface,
}

/// First constant bank the application owns; banks below it are the
/// driver's.
pub const FIRST_USER_CBUF: u32 = 3;

/// Descriptor set of user constant banks (`c[3 + n]` is binding `n`).
pub const USER_CBUF_SET: u32 = 0;
/// Descriptor set of the driver's constant banks (`c[n]`, n < 3, is
/// binding `n`).
pub const DRIVER_CBUF_SET: u32 = 1;
/// Descriptor set of the texture and sampler pools.
pub const TEXTURE_SET: u32 = 2;
/// Binding of the driver set that holds the bound size of each user constant
/// bank: a uniform block of one 32-bit word per user bank (`c[3 + n]` is word
/// `n`), the bytes the guest bound, at most 64 KiB. The constant bank slot
/// `DRIVER_BINDINGS - 1` of the runtime, the one no `c[n]` takes.
pub const BANK_SIZES_BINDING: u32 = 3;
/// User banks the table of bound sizes has a word for.
pub const BANK_SIZES_BANKS: u32 = 24;

/// (descriptor set, binding) of constant bank `bank`.
pub fn cbuf_binding(bank: u32) -> (u32, u32) {
    match bank.checked_sub(FIRST_USER_CBUF) {
        Some(n) => (USER_CBUF_SET, n),
        None => (DRIVER_CBUF_SET, bank),
    }
}

/// The program after decoding.
pub(crate) struct Code {
    pub insts: Vec<Inst>,
    /// Calls to `__assertfail`, made `BPT.TRAP` (see [`Options::externs`]).
    pub asserts: HashSet<usize>,
    /// BRA.DIV and BRA.CONV folded to their fast paths.
    pub fast_paths: usize,
    /// The exact cases of the `BRX`es the front end gave them for ([`Program::brx`]).
    pub brx: std::collections::BTreeMap<usize, Vec<usize>>,
}

pub(crate) struct Ctx {
    /// A geometry program running as a compute shader ([`Options::gs_compute`]).
    pub(crate) gs_compute: bool,
    /// A vertex program that stashes its outputs ([`Options::vs_stash`]).
    pub(crate) vs_stash: bool,
    /// A vertex program's position capture variant ([`Options::pos_capture`]).
    pub(crate) pos_capture: bool,
    pub(crate) no_word_window: bool,
    pub m: Module,
    pub glsl: u32,
    pub stage: Stage,
    pub regs: BTreeMap<u8, u32>,
    pub preds: BTreeMap<u8, u32>,
    pub uregs: BTreeMap<u8, u32>,
    pub upreds: BTreeMap<u8, u32>,
    pub inputs: BTreeMap<u32, u32>,
    pub outputs: BTreeMap<u32, u32>,
    pub cbufs: BTreeMap<u32, u32>,
    pub cbuf_block: Option<u32>,
    /// The variable of the bound sizes of the user banks ([`BANK_SIZES_BINDING`]), once declared.
    pub bank_sizes: Option<u32>,
    pub builtins: BTreeMap<u32, u32>,
    /// Bound the software matrix expansion on drivers that inline every call.
    loop_hmma: bool,
    matrix_bank: Option<u32>,
    matrix_args: Option<u32>,
    sync_shared_loads: bool,
    pub colors: BTreeMap<u32, u32>,
    pub globals: Vec<u32>,
    pub caps: BTreeSet<u32>,
    pub exts: BTreeSet<&'static str>,
    pub iface: Interface,
    /// The named values of the instruction being translated.
    pub fields: Fields,
    pub pc: u64,
    pub sph_words: [u32; 32],
    pub tex: tex::Prep,
    uniform_texel_buffers: bool,
    pub io: io::State,
    /// Function-scope `u32` variables beyond the registers, zeroed at entry.
    pub locals: Vec<u32>,
    /// The main function's page cache locals (see `Ctx::pool_page_cached`).
    pub page_cache: Option<[u32; 5]>,
    /// How many shared function bodies are being emitted: 0 in `main`.
    pub fn_depth: u32,
    /// The last BAR.RED result and optional Maxwell state, private to each lane.
    pub sync_words: BTreeMap<mem::mxsync::Word, u32>,
    pub mx_restore: bool,
    /// Whether the invocation takes part in the `BAR.RED` being translated:
    /// false where it runs a converted region it skips (see the cfg module).
    pub bar_live: Option<u32>,
    pub exact_mufu: bool,
    pub math: Math,
    pub host: HostProfile,
    pub denorm: denorm::State,
    /// Helper functions, emitted after `main`.
    pub funcs: Vec<u32>,
    /// Shared functions by key (see [`Ctx::shared`]).
    pub shared_fns: BTreeMap<String, u32>,
    /// The guard of the instruction being translated when it runs
    /// unconditionally and each register write keeps the old value where
    /// the guard is false (see [`Ctx::guarded`]).
    pub store_guard: Option<u32>,
    /// The last clock value read, low and high words.
    pub clock_vars: Option<(u32, u32)>,
    /// The storage buffer slot the global access being translated goes
    /// through (see [`mem::slots`]).
    pub route: Option<mem::slots::Route>,
    /// The [`tex::BankSum`] and constant offset of the global address being
    /// translated, when it is one (see [`Interface::store_ranges`]).
    pub sum: Option<(tex::BankSum, i64)>,
    /// The access's address when it is a c\[0\] base plus an offset affine
    /// in the ids, and its constant offset past that (see [`tex::affine`]).
    pub affine: Option<(tex::affine::AffineAddr, i64)>,
    /// The access's address when it is the c\[0\] doubleword at a byte plus
    /// a constant (see [`tex::Prep::c0_pair`]), and that constant.
    pub c0_pair: Option<(u32, i64)>,
    /// The instruction (`pc`) whose built-address load ranges were noted
    /// (see `Ctx::note_load_range`): a guest memory load through a built
    /// address at any other one makes the loads unranged.
    pub load_noted: Option<u64>,
    /// A store or atomic is building its pointers (`Ctx::global_ptr_w`):
    /// the pointers it makes are not loads.
    pub in_store: bool,
    /// Per instruction, whether control flow may reach it with only part
    /// of the warp (see `mem::lanes::divergent`).
    pub divergent: Vec<bool>,
    /// The WARPSYNCs whose lanes the structure brings together (see
    /// `cfg::Graph::synced_warpsyncs`), by instruction index.
    pub synced: HashSet<usize>,
    /// The `BMOV MACTIVE, Bn` whose Bn holds the lanes saved from
    /// `MACTIVE` (see `mem::lanes::mactive_from_saved`), by instruction
    /// index.
    pub mactive_from_saved: HashSet<usize>,
    /// Which global accesses must be coherent (see `mem::order`).
    pub mem: mem::order::Plan,
    /// Which pointers into guest memory bindings serve `.CONSTANT` loads
    /// (see `mem::readonly`).
    pub read_only: mem::readonly::Tags,
    /// The warp emulation state on [`WarpPath::Simt`].
    pub simt: Option<simt::State>,
    /// How warp operations whose result does not depend on the warp's
    /// composition are translated (see [`uniform`]).
    pub warp_idioms: uniform::Plan,
    /// The hand-written bit reversals of the program (see [`bitrev`]).
    pub(crate) bitrev: bitrev::State,
    /// Trace mode state (see [`trace`]).
    pub trace: trace::State,
    /// Debug info state (see [`debug`]).
    pub debug: debug::State,
}

impl Ctx {
    /// Calls the function `key` names on `args`, emitting it the first time
    /// with `body` from its parameters: a computation of 32-bit words that
    /// many instructions share, written once per module (the host's
    /// compiler inlines it as it likes). `body` sees only its parameters;
    /// the local variables it asks for become the function's own.
    pub(crate) fn shared(
        &mut self,
        key: String,
        args: &[u32],
        body: impl FnOnce(&mut Ctx, &[u32]) -> Res<u32>,
    ) -> Res<u32> {
        self.shared_fn(key, args, 0, body)
    }

    /// [`Ctx::shared`] for a body that cannot fail.
    pub(crate) fn shared_pure(
        &mut self,
        key: String,
        args: &[u32],
        body: impl FnOnce(&mut Ctx, &[u32]) -> u32,
    ) -> u32 {
        match self.shared_fn::<std::convert::Infallible>(key, args, 0, |c, p| Ok(body(c, p))) {
            Ok(v) => v,
            Err(e) => match e {},
        }
    }

    /// [`Ctx::shared_pure`] for a function the host must call rather than
    /// inline (`DontInline`). NVIDIA's driver 615 for Ampere miscompiles
    /// some vertex programs that inline the slow path of a 64-bit integer
    /// to float conversion into code feeding an output: the compiled
    /// program jumps to an invalid instruction address and the device is
    /// lost. Kept as a call, the same SPIR-V compiles correctly. Vertex
    /// programs only use it: in fragment programs the call costs up to a
    /// tenth of a draw's time where the slow path runs, and no fragment
    /// program was seen to miscompile.
    pub(crate) fn shared_pure_call(
        &mut self,
        key: String,
        args: &[u32],
        body: impl FnOnce(&mut Ctx, &[u32]) -> u32,
    ) -> u32 {
        match self
            .shared_fn::<std::convert::Infallible>(key, args, DONT_INLINE, |c, p| Ok(body(c, p)))
        {
            Ok(v) => v,
            Err(e) => match e {},
        }
    }

    fn shared_fn<E>(
        &mut self,
        key: String,
        args: &[u32],
        control: u32,
        body: impl FnOnce(&mut Ctx, &[u32]) -> Result<u32, E>,
    ) -> Result<u32, E> {
        let u = self.u32t();
        let tys = vec![u; args.len()];
        self.shared_typed_with(key, u, &tys, args, control, body)
    }

    /// [`Ctx::shared`] for parameters of the types `tys` and a result of
    /// type `ret`.
    pub(crate) fn shared_typed<E>(
        &mut self,
        key: String,
        ret: u32,
        tys: &[u32],
        args: &[u32],
        body: impl FnOnce(&mut Ctx, &[u32]) -> Result<u32, E>,
    ) -> Result<u32, E> {
        self.shared_typed_with(key, ret, tys, args, 0, body)
    }

    /// [`Ctx::shared_typed`] with the function control mask `control`.
    fn shared_typed_with<E>(
        &mut self,
        key: String,
        ret: u32,
        tys: &[u32],
        args: &[u32],
        control: u32,
        body: impl FnOnce(&mut Ctx, &[u32]) -> Result<u32, E>,
    ) -> Result<u32, E> {
        let id = match self.shared_fns.get(&key) {
            Some(&f) => f,
            None => {
                let saved = std::mem::take(&mut self.m.body);
                let saved_block = self.m.block();
                let saved_vars = self.m.suspend_vars();
                let saved_var = self.denorm.var.take();
                let first_local = self.locals.len();
                let fnt = self.m.t_fn_args(ret, tys);
                let id = self.m.id();
                self.m.emit_void(op::FUNCTION, &[ret, id, control, fnt]);
                let ps: Vec<u32> = tys
                    .iter()
                    .map(|&t| self.m.emit(FUNCTION_PARAMETER, t, &[]))
                    .collect();
                let entry = self.m.id();
                self.m.emit_void(op::LABEL, &[entry]);
                let at = self.m.body.len();
                self.fn_depth += 1;
                let r = body(self, &ps);
                self.fn_depth -= 1;
                let r = match r {
                    Ok(r) => r,
                    Err(e) => {
                        self.m.body = saved;
                        self.m.set_block(saved_block);
                        self.m.restore_vars(saved_vars);
                        self.denorm.var = saved_var;
                        return Err(e);
                    }
                };
                self.m.emit_void(RETURN_VALUE, &[r]);
                self.m.emit_void(op::FUNCTION_END, &[]);
                let u = self.u32t();
                let pu = self.m.t_ptr(FUNCTION, u);
                let mut decls = Vec::new();
                for v in self.locals.split_off(first_local) {
                    crate::spirv::inst(&mut decls, op::VARIABLE, &[pu, v, FUNCTION]);
                }
                let mut f = std::mem::replace(&mut self.m.body, saved);
                f.splice(at..at, decls);
                self.funcs.extend(f);
                self.m.set_block(saved_block);
                self.m.restore_vars(saved_vars);
                self.denorm.var = saved_var;
                self.shared_fns.insert(key, id);
                id
            }
        };
        let mut a = vec![id];
        a.extend_from_slice(args);
        Ok(self.m.emit(FUNCTION_CALL, ret, &a))
    }

    pub fn u32t(&mut self) -> u32 {
        self.m.t_u32()
    }

    pub fn f32t(&mut self) -> u32 {
        self.m.t_f32()
    }

    pub fn boolt(&mut self) -> u32 {
        self.m.t_bool()
    }

    pub fn cap(&mut self, c: u32) {
        self.caps.insert(c);
    }

    fn var_in(map: &mut BTreeMap<u8, u32>, m: &mut Module, n: u8) -> u32 {
        *map.entry(n).or_insert_with(|| m.id())
    }

    pub fn load_reg(&mut self, n: u8) -> u32 {
        if n == 255 {
            return self.m.c_u32(0);
        }
        if let Some(bank) = self.matrix_bank {
            let idx = self.m.c_u32(n.into());
            let ptr = self.matrix_ptr(bank, idx);
            let u = self.u32t();
            return self.m.emit(op::LOAD, u, &[ptr]);
        }
        let v = Ctx::var_in(&mut self.regs, &mut self.m, n);
        let t = self.u32t();
        if self.simt.is_some() {
            let v = self.lane_var(v, t);
            return self.m.emit(op::LOAD, t, &[v]);
        }
        let val = self.m.load_var(t, v);
        self.trace_source(u32::from(n), val);
        val
    }

    pub fn store_reg(&mut self, n: u8, val: u32) {
        if n == 255 || self.collecting() {
            return;
        }
        if let Some(bank) = self.matrix_bank {
            let idx = self.m.c_u32(n.into());
            let ptr = self.matrix_ptr(bank, idx);
            let t = self.u32t();
            let val = if let Some(g) = self.store_guard {
                let old = self.m.emit(op::LOAD, t, &[ptr]);
                self.select(t, g, val, old)
            } else {
                val
            };
            self.m.emit_void(op::STORE, &[ptr, val]);
            return;
        }
        let v = Ctx::var_in(&mut self.regs, &mut self.m, n);
        let t = self.u32t();
        if self.simt.is_some() {
            let v = self.lane_var(v, t);
            self.m.emit_void(op::STORE, &[v, val]);
            return;
        }
        self.trace_write(u32::from(n), val);
        let val = self.kept(t, v, val);
        self.debug_value(debug::Reg::R(n), val);
        self.m.store_var(v, val);
    }

    /// `val`, or under [`Ctx::store_guard`] the old value of `var` (of
    /// type `ty`) where the guard is false.
    fn kept(&mut self, ty: u32, var: u32, val: u32) -> u32 {
        match self.store_guard {
            Some(g) => {
                let old = self.m.load_var(ty, var);
                self.m.emit(op::SELECT, ty, &[g, val, old])
            }
            None => val,
        }
    }

    /// The variable itself, or on [`WarpPath::Simt`] the current lane's
    /// entry of it.
    fn lane_var(&mut self, var: u32, ty: u32) -> u32 {
        if self.simt.is_some() {
            self.lane_ptr(var, ty)
        } else {
            var
        }
    }

    /// The first pass of a warp operation on [`WarpPath::Simt`], which
    /// writes nothing.
    fn collecting(&self) -> bool {
        self.simt_pass() == Some(simt::Pass::Collect)
    }

    pub fn load_ureg(&mut self, n: u8) -> u32 {
        if n == 63 {
            return self.m.c_u32(0);
        }
        let v = Ctx::var_in(&mut self.uregs, &mut self.m, n);
        let t = self.u32t();
        let val = self.m.load_var(t, v);
        self.trace_source(TRACE_UREG + u32::from(n), val);
        val
    }

    pub fn store_ureg(&mut self, n: u8, val: u32) {
        if n == 63 || self.collecting() {
            return;
        }
        let v = Ctx::var_in(&mut self.uregs, &mut self.m, n);
        let t = self.u32t();
        self.trace_write(TRACE_UREG + u32::from(n), val);
        let val = self.kept(t, v, val);
        self.debug_value(debug::Reg::Ur(n), val);
        self.m.store_var(v, val);
    }

    pub fn load_pred(&mut self, n: u8, not: bool) -> u32 {
        let v = if n == 7 {
            self.m.c_bool(true)
        } else {
            let var = Ctx::var_in(&mut self.preds, &mut self.m, n);
            let t = self.m.t_bool();
            if self.simt.is_some() {
                let var = self.lane_var(var, t);
                self.m.emit(op::LOAD, t, &[var])
            } else {
                self.m.load_var(t, var)
            }
        };
        self.not_if(v, not)
    }

    pub fn store_pred(&mut self, n: u8, val: u32) {
        if n == 7 || self.collecting() {
            return;
        }
        let v = Ctx::var_in(&mut self.preds, &mut self.m, n);
        let t = self.m.t_bool();
        if self.simt.is_some() {
            let v = self.lane_var(v, t);
            self.m.emit_void(op::STORE, &[v, val]);
            return;
        }
        let val = self.kept(t, v, val);
        self.debug_value(debug::Reg::P(n), val);
        self.m.store_var(v, val);
    }

    pub fn load_upred(&mut self, n: u8, not: bool) -> u32 {
        let v = if n == 7 {
            self.m.c_bool(true)
        } else {
            let var = Ctx::var_in(&mut self.upreds, &mut self.m, n);
            let t = self.m.t_bool();
            self.m.load_var(t, var)
        };
        self.not_if(v, not)
    }

    pub fn store_upred(&mut self, n: u8, val: u32) {
        if n == 7 || self.collecting() {
            return;
        }
        let v = Ctx::var_in(&mut self.upreds, &mut self.m, n);
        let t = self.m.t_bool();
        let val = self.kept(t, v, val);
        self.debug_value(debug::Reg::Up(n), val);
        self.m.store_var(v, val);
    }

    pub fn not_if(&mut self, v: u32, not: bool) -> u32 {
        if not {
            let t = self.m.t_bool();
            self.m.emit(op::LOGICAL_NOT, t, &[v])
        } else {
            v
        }
    }

    /// A predicate operand (`P`, `UP`, with its negation).
    pub fn pred_operand(&mut self, o: &Operand) -> Res<u32> {
        match o {
            Operand::Pred(n, not) => Ok(self.load_pred(*n, *not)),
            Operand::UPred(n, not) => Ok(self.load_upred(*n, *not)),
            o => bad(format!("predicate operand {o}")),
        }
    }

    pub fn as_float(&mut self, u: u32) -> u32 {
        let t = self.f32t();
        self.m.emit(op::BITCAST, t, &[u])
    }

    pub fn as_bits(&mut self, f: u32) -> u32 {
        let t = self.u32t();
        self.m.emit(op::BITCAST, t, &[f])
    }

    pub fn ext(&mut self, ty: u32, f: u32, args: &[u32]) -> u32 {
        let mut a = vec![self.glsl, f];
        a.extend_from_slice(args);
        self.m.emit(op::EXT_INST, ty, &a)
    }

    pub fn select(&mut self, ty: u32, c: u32, a: u32, b: u32) -> u32 {
        self.m.emit(op::SELECT, ty, &[c, a, b])
    }

    pub fn bool_to_u32(&mut self, b: u32, t: u32) -> u32 {
        let u = self.u32t();
        let one = self.m.c_u32(t);
        let zero = self.m.c_u32(0);
        self.select(u, b, one, zero)
    }

    pub fn cbuf_var(&mut self, bank: u32) -> Res<u32> {
        if let Some(&v) = self.cbufs.get(&bank) {
            return Ok(v);
        }
        if bank > 31 {
            return bad(format!("constant bank c[{bank:#x}]"));
        }
        let st = match self.cbuf_block {
            Some(st) => st,
            None => {
                let u = self.u32t();
                let v4 = self.m.t_vec(u, 4);
                let arr = self.m.t_array(v4, CBUF_VEC4S);
                self.m.deco(arr, 6, &[16]);
                let st = self.m.t_struct_unique(&[arr]);
                self.m.deco(st, 2, &[]);
                self.m.member_deco(st, 0, 35, &[0]);
                self.cbuf_block = Some(st);
                st
            }
        };
        let p = self.m.t_ptr(UNIFORM, st);
        let var = self.m.global(p, UNIFORM);
        let (set, binding) = cbuf_binding(bank);
        self.m.deco(var, 34, &[set]);
        self.m.deco(var, 33, &[binding]);
        self.cbufs.insert(bank, var);
        self.globals.push(var);
        self.iface.cbufs.insert(bank);
        Ok(var)
    }

    /// One 32-bit word of constant bank `bank` at constant byte offset `off`,
    /// taken modulo 64 KiB (the decoder prints the 16-bit field signed).
    pub fn load_cbuf(&mut self, bank: u32, off: i64) -> Res<u32> {
        let off = off & 0xffff;
        if off % 4 != 0 {
            return bad(format!("cbuf offset {off:#x}"));
        }
        let var = self.cbuf_var(bank)?;
        let key = vec![var, off as u32];
        let id = TRACE_SOURCE_CBUF | bank << 16 | off as u32;
        if let Some(v) = self.m.recall(&key) {
            self.trace_source(id, v);
            return Ok(v);
        }
        let zero = self.m.c_u32(0);
        let vi = self.m.c_u32((off / 16) as u32);
        let ci = self.m.c_u32(((off / 4) % 4) as u32);
        let u = self.u32t();
        let p = self.m.t_ptr(UNIFORM, u);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, zero, vi, ci]);
        let v = self.m.emit(op::LOAD, u, &[ptr]);
        self.m.remember(key, v);
        self.trace_source(id, v);
        Ok(v)
    }

    /// The bytes the guest bound to user constant bank `bank`, at most 64 KiB
    /// (word `bank - 3` of the runtime's table, [`BANK_SIZES_BINDING`]), or
    /// `None` for a driver bank, whose bytes the runtime makes itself.
    fn bank_size(&mut self, bank: u32) -> Option<u32> {
        let n = bank
            .checked_sub(FIRST_USER_CBUF)
            .filter(|&n| n < BANK_SIZES_BANKS)?;
        let u = self.u32t();
        let var = match self.bank_sizes {
            Some(v) => v,
            None => {
                let v4 = self.m.t_vec(u, 4);
                let arr = self.m.t_array(v4, BANK_SIZES_BANKS / 4);
                self.m.deco(arr, 6, &[16]);
                let st = self.m.t_struct_unique(&[arr]);
                self.m.deco(st, 2, &[]);
                self.m.member_deco(st, 0, 35, &[0]);
                let p = self.m.t_ptr(UNIFORM, st);
                let var = self.m.global(p, UNIFORM);
                self.m.deco(var, 34, &[DRIVER_CBUF_SET]);
                self.m.deco(var, 33, &[BANK_SIZES_BINDING]);
                self.globals.push(var);
                self.bank_sizes = Some(var);
                var
            }
        };
        let zero = self.m.c_u32(0);
        let vi = self.m.c_u32(n / 4);
        let ci = self.m.c_u32(n % 4);
        let p = self.m.t_ptr(UNIFORM, u);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, zero, vi, ci]);
        Some(self.m.emit(op::LOAD, u, &[ptr]))
    }

    /// One 32-bit word of constant bank `bank` at a byte address computed at
    /// run time; reads outside the bank give 0 as on the hardware: past
    /// 64 KiB, and in a user bank at or past the size the guest bound (the
    /// host binds exactly that, and a read beyond it is undefined there).
    pub fn load_cbuf_dyn(&mut self, bank: u32, addr: u32) -> Res<u32> {
        let var = self.cbuf_var(bank)?;
        let u = self.u32t();
        let b = self.boolt();
        let limit = self.m.c_u32(CBUF_VEC4S * 16);
        let mut inb = self.m.emit(op::U_LESS_THAN, b, &[addr, limit]);
        if let Some(size) = self.bank_size(bank) {
            // The word's last byte is inside the bound size.
            let three = self.m.c_u32(3);
            let last = self.m.emit(op::BITWISE_OR, u, &[addr, three]);
            let within = self.m.emit(op::U_LESS_THAN, b, &[last, size]);
            inb = self.m.emit(op::LOGICAL_AND, b, &[inb, within]);
        }
        let mask = self.m.c_u32(CBUF_VEC4S * 16 - 1);
        let a = self.m.emit(op::BITWISE_AND, u, &[addr, mask]);
        let four = self.m.c_u32(4);
        let two = self.m.c_u32(2);
        let three = self.m.c_u32(3);
        let vi = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[a, four]);
        let wi = self.m.emit(op::SHIFT_RIGHT_LOGICAL, u, &[a, two]);
        let ci = self.m.emit(op::BITWISE_AND, u, &[wi, three]);
        let zero = self.m.c_u32(0);
        let p = self.m.t_ptr(UNIFORM, u);
        let ptr = self.m.emit(op::ACCESS_CHAIN, p, &[var, zero, vi, ci]);
        let v = self.m.emit(op::LOAD, u, &[ptr]);
        Ok(self.select(u, inb, v, zero))
    }

    /// A constant-bank operand: its bank may be a uniform register and its
    /// offset may add a register.
    pub fn cbuf_operand(&mut self, bank: &CBank, index: Option<&Operand>, offset: i64) -> Res<u32> {
        let b = match bank {
            CBank::Imm(b) => *b,
            CBank::UReg(_) => return bad("constant bank in a uniform register"),
        };
        match index {
            None => self.load_cbuf(b, offset),
            Some(r) => {
                let base = match r {
                    Operand::Reg(n, _) => self.load_reg(*n),
                    Operand::UReg(n, _) => self.load_ureg(*n),
                    o => return bad(format!("cbuf index {o}")),
                };
                let u = self.u32t();
                let k = self.m.c_u32(offset as u32);
                let a = self.m.emit(op::I_ADD, u, &[base, k]);
                self.load_cbuf_dyn(b, a)
            }
        }
    }

    pub fn raw(&mut self, o: &Operand) -> Res<(u32, RegMods)> {
        Ok(match o {
            Operand::Reg(n, m) => (self.load_reg(*n), *m),
            Operand::UReg(n, m) => (self.load_ureg(*n), *m),
            Operand::F32(bits, neg) => {
                let c = self.m.c_u32(*bits);
                (
                    c,
                    RegMods {
                        neg: *neg,
                        ..RegMods::default()
                    },
                )
            }
            Operand::Int(v) => (self.m.c_u32(*v as u32), RegMods::default()),
            Operand::Hex(v) => (self.m.c_u32(*v as u32), RegMods::default()),
            Operand::CBuf {
                bank,
                index,
                offset,
                mods,
                ..
            } => (self.cbuf_operand(bank, index.as_deref(), *offset)?, *mods),
            o => return bad(format!("operand {o}")),
        })
    }

    /// The bits of a float operand with its sign modifiers applied as
    /// integer operations, so that a denormal reaches the instruction
    /// unchanged on a host that flushes float values.
    pub fn fsrc_bits(&mut self, o: &Operand) -> Res<u32> {
        let (u, m) = self.raw(o)?;
        if m.not || m.swz != crate::Swz::None {
            return bad(format!("float operand mods {o}"));
        }
        let ut = self.u32t();
        let mut u = u;
        if m.abs {
            let k = self.m.c_u32(0x7fff_ffff);
            u = self.m.emit(op::BITWISE_AND, ut, &[u, k]);
        }
        if m.neg {
            let k = self.m.c_u32(0x8000_0000);
            u = self.m.emit(op::BITWISE_XOR, ut, &[u, k]);
        }
        Ok(u)
    }

    /// [`Ctx::fsrc_bits`] for an operand of an instruction the host's own float math runs ([`Math::Native`]): `.abs`
    /// and `.neg` are `OpFAbs` and `OpFNegate` on the value as a float, which a driver folds into the instruction's
    /// source modifiers, where integer operations on its bits stay as separate instructions. `native` false is
    /// `fsrc_bits` as it is.
    pub fn fsrc_arith(&mut self, o: &Operand, native: bool) -> Res<u32> {
        if !native {
            return self.fsrc_bits(o);
        }
        let (u, m) = self.raw(o)?;
        if m.not || m.swz != crate::Swz::None {
            return bad(format!("float operand mods {o}"));
        }
        if !m.abs && !m.neg {
            return Ok(u);
        }
        let f = self.f32t();
        let mut x = self.as_float(u);
        if m.abs {
            x = self.ext(f, glsl::F_ABS, &[x]);
        }
        if m.neg {
            x = self.m.emit(op::F_NEGATE, f, &[x]);
        }
        Ok(self.as_bits(x))
    }

    pub fn usrc(&mut self, o: &Operand) -> Res<u32> {
        let (u, m) = self.raw(o)?;
        if m.neg || m.abs || m.not || m.swz != crate::Swz::None {
            return bad(format!("int operand mods {o}"));
        }
        Ok(u)
    }

    pub fn dst_reg(o: &Operand) -> Res<u8> {
        match o {
            Operand::Reg(n, _) => Ok(*n),
            o => bad(format!("dst {o}")),
        }
    }

    /// Writes `val` to a register or uniform register destination.
    pub fn store_dst(&mut self, o: &Operand, val: u32) -> Res<()> {
        match o {
            Operand::Reg(n, _) => self.store_reg(*n, val),
            Operand::UReg(n, _) => self.store_ureg(*n, val),
            o => return bad(format!("dst {o}")),
        }
        Ok(())
    }

    /// Writes a predicate or uniform predicate destination.
    pub fn store_pdst(&mut self, o: &Operand, val: u32) -> Res<()> {
        match o {
            Operand::Pred(n, false) => self.store_pred(*n, val),
            Operand::UPred(n, false) => self.store_upred(*n, val),
            o => return bad(format!("predicate dst {o}")),
        }
        Ok(())
    }

    pub fn mods_ok(i: &Inst, allowed: &[&str]) -> Res<()> {
        for m in &i.mods {
            if !allowed.contains(m) {
                return bad(format!("{} modifier {m}", i.mnemonic));
            }
        }
        Ok(())
    }

    /// A built-in variable of `class` with `ty` pointee, made once.
    pub fn builtin(&mut self, b: u32, class: u32, ty: u32) -> u32 {
        if let Some(&v) = self.builtins.get(&b) {
            return v;
        }
        let p = self.m.t_ptr(class, ty);
        let var = self.m.global(p, class);
        self.m.deco(var, 11, &[b]);
        if class == INPUT && self.stage == Stage::Fragment && ty != self.m.t_f32() {
            let fv4 = self.m.t_f32();
            let v4 = self.m.t_vec(fv4, 4);
            if ty != v4 {
                self.m.deco(var, 14, &[]);
            }
        }
        self.builtins.insert(b, var);
        self.globals.push(var);
        var
    }

    fn inst(&mut self, i: &Inst) -> Res<()> {
        if let Some(r) = self.bit_reverse(i) {
            return r;
        }
        match i.mnemonic {
            "BPT" if i.has(pseudo::MXFAULT) => {
                let [Operand::Hex(at), Operand::Hex(word)] = i.ops.as_slice() else {
                    return bad("BPT.TRAP.MXFAULT form");
                };
                self.report_fault(*at as u32, *word);
                return Ok(());
            }
            pseudo::MXLOCK => {
                if self.host.pixel_interlock {
                    let opcode = if i.has(pseudo::MXLOCK_BEGIN) {
                        OP_BEGIN_INTERLOCK
                    } else {
                        OP_END_INTERLOCK
                    };
                    self.m.emit_void(opcode, &[]);
                }
                return Ok(());
            }
            "BSSY" if i.has(pseudo::BSSY_SELECT) => {
                // BSSY.SEL B, R, value, target: as BSSY, and the selector register R gets `value`, which a
                // later jump through R (a BRX) uses to find where the reconvergence it names is.
                let [_, r, Operand::Hex(v), _] = i.ops.as_slice() else {
                    return bad("BSSY.SEL form");
                };
                let k = self.kc(*v as u32);
                return self.store_dst(r, k);
            }
            "NOP" | "BSSY" | "BSYNC" | "BREAK" | "DEPBAR" | "YIELD" => {
                return Ok(());
            }
            "LEPC" => {
                let n = Self::dst_reg(&i.ops[0])?;
                if n != 255 {
                    let lo = self.m.c_u32(self.pc as u32);
                    let hi = self.m.c_u32((self.pc >> 32) as u32);
                    self.store_reg(n, lo);
                    self.store_reg(n + 1, hi);
                }
                return Ok(());
            }
            _ => {}
        }
        for f in [
            pseudo::inst,
            mem::inst,
            fp64::inst,
            float::inst,
            int::inst,
            io::inst,
            tex::inst,
            mma::inst,
        ] {
            if let Some(r) = f(self, i) {
                return r;
            }
        }
        bad(format!("opcode {}", i.mnemonic))
    }

    /// One instruction under its guard predicate.
    pub(crate) fn guarded(&mut self, i: &Inst, pc: u64) -> Res<()> {
        if self.sync_shared_loads && matches!(i.mnemonic, "LDS" | "LDSM") {
            self.barrier();
        }
        let before = self.m.work;
        let blocks = self.m.blocks;
        let r = self.guarded_inner(i, pc);
        if std::env::var_os("RELIFT_OP_ATTR").is_some() {
            eprintln!(
                "OPATTR {} {}{} {} {}",
                i.mnemonic,
                i.mods.join("."),
                if i.guard.is_some() { " @" } else { "" },
                self.m.work - before,
                self.m.blocks - blocks
            );
        }
        r
    }

    fn guarded_inner(&mut self, i: &Inst, pc: u64) -> Res<()> {
        self.fields = i.fields;
        self.pc = pc;
        self.route = None;
        self.sum = None;
        self.affine = None;
        self.trace_begin(i.mnemonic, pc);
        self.debug_line(pc);
        match self.simt_pass() {
            Some(simt::Pass::Collect) => {
                let g = match &i.guard {
                    Some(g) => Some(self.pred_operand(g)?),
                    None => None,
                };
                self.simt_collect_guard(g);
                return self.inst(i);
            }
            Some(simt::Pass::Replay) => return self.inst(i),
            _ => {}
        }
        let Some(g) = &i.guard else {
            return self.inst(i);
        };
        let c = self.pred_operand(g)?;
        if self.m.keeps_vars() && cfg::arithmetic(i.mnemonic) {
            self.store_guard = Some(c);
            let r = self.inst(i);
            self.store_guard = None;
            return r;
        }
        let then = self.m.id();
        let merge = self.m.id();
        self.m.emit_void(op::SELECTION_MERGE, &[merge, 0]);
        self.m.emit_void(op::BRANCH_CONDITIONAL, &[c, then, merge]);
        self.m.emit_void(op::LABEL, &[then]);
        self.inst(i)?;
        self.m.emit_void(op::BRANCH, &[merge]);
        self.m.emit_void(op::LABEL, &[merge]);
        Ok(())
    }

    /// What runs at every EXIT before the return.
    pub(crate) fn epilogue(&mut self) {
        if self.stage == Stage::Fragment {
            let targets = self.sph_words[18];
            self.fragment_outputs(targets);
            self.alpha_to_coverage(targets);
            self.alpha_test(targets);
        }
        self.fixed_point_size();
    }
}

/// BRA.DIV and BRA.CONV pick between a fast path that needs the warp
/// converged and a slow path that makes it so before calling a helper.
/// Subgroup operations are already defined for any set of active lanes,
/// so the fast path is taken: BRA.DIV never branches and BRA.CONV always
/// does. That keeps the guest's lanes together only where the host
/// reconverges as the guest does, so a program with a fast path asks for
/// maximal reconvergence (see `warp_plan`).
fn converged(mut i: Inst) -> Inst {
    if i.mnemonic != "BRA" {
        return i;
    }
    if i.has("DIV") {
        return Inst::new("NOP");
    }
    if i.has("CONV") {
        i.mods.retain(|m| *m != "CONV");
        i.ops.retain(|o| matches!(o, Operand::Target(_)));
    }
    i
}

fn decode_all(p: &Program, o: &Options) -> Res<Code> {
    let mut insts = Vec::new();
    let mut fast_paths = 0;
    for (n, d) in p.code.iter().enumerate() {
        let i = d
            .clone()
            .map_err(|e| Unsupported(format!("decode at {:#x}: {e}", 16 * n)))?;
        if i.mnemonic == "BRA" && (i.has("DIV") || i.has("CONV")) {
            fast_paths += 1;
        }
        insts.push(converged(i));
    }
    let mut code = Code {
        insts,
        asserts: HashSet::new(),
        fast_paths,
        brx: p.brx.clone(),
    };
    for (k, name) in calls::extern_calls(&code, &o.externs) {
        if name != "__assertfail" {
            return bad(format!("CALL to the driver's {name}"));
        }
        let mut trap = Inst::new("BPT");
        trap.mods.push("TRAP");
        code.insts[k] = trap;
        code.asserts.insert(k);
    }
    Ok(code)
}

/// Translates one program to a SPIR-V module with one entry point `main`,
/// for the default host.
pub fn translate(p: &Program) -> Res<Shader> {
    translate_with(p, &Options::default())
}

/// Whether the program holds a Maxwell ordered pixel lock: one
/// `MXLOCK.BEGIN` before one `MXLOCK.END` in a fragment program.
fn interlock_plan(stage: Stage, insts: &[Inst]) -> Res<bool> {
    let at = |m: &str| -> Vec<usize> {
        insts
            .iter()
            .enumerate()
            .filter(|(_, i)| i.mnemonic == pseudo::MXLOCK && i.has(m))
            .map(|(k, _)| k)
            .collect()
    };
    let (begin, end) = (at(pseudo::MXLOCK_BEGIN), at(pseudo::MXLOCK_END));
    let all = insts
        .iter()
        .filter(|i| i.mnemonic == pseudo::MXLOCK)
        .count();
    match (begin.as_slice(), end.as_slice()) {
        ([], []) if all == 0 => Ok(false),
        ([b], [e]) if all == 2 && b < e && stage == Stage::Fragment => Ok(true),
        _ if stage != Stage::Fragment => {
            bad("a Maxwell pixel interlock outside a fragment program")
        }
        _ => bad("a Maxwell pixel interlock needs one MXLOCK.BEGIN before one MXLOCK.END"),
    }
}

/// Translates one program for the device `o.host`.
pub fn translate_with(p: &Program, o: &Options) -> Res<Shader> {
    match translate_once(p, o, false) {
        Err(Unsupported(e)) if e == cfg::TOO_MUCH_DUPLICATION => translate_once(p, o, true),
        r => r,
    }
}

/// One translation; `split` dispatches at shared joins instead of
/// copying them (see [`cfg`]).
fn translate_once(p: &Program, o: &Options, split: bool) -> Res<Shader> {
    let stage = p.stage();
    let code = decode_all(p, o)?;
    let mut c = Ctx::new(stage, o, tex::Prep::new(&code));
    // Correction uses an empirical rounding bound, never an Exact path.
    // Keep the accompanying texture specializations local to HMMA kernels.
    if stage == Stage::Compute
        && o.math == Math::Native
        && c.host.rdna3_wave32_matrix
        && code.insts.iter().any(|i| i.mnemonic == "HMMA")
    {
        c.host.rdna_wmma = true;
        c.host.rdna_exact = true;
    }
    c.sph_words = p.sph.as_ref().map_or([0; 32], |s| s.words);
    if let Some(t) = &o.trace {
        trace::check(t, code.insts.len())?;
        c.trace.spec = Some(t.clone());
        c.trace.slots = code.insts.len() as u32;
    }
    if o.debug_info {
        let lines: Vec<String> = p
            .code
            .iter()
            .enumerate()
            .map(|(k, d)| match d {
                Ok(i) => format!("/*{:04x}*/ {i} ;", 16 * k),
                Err(e) => format!("/*{:04x}*/ ?? {e}", 16 * k),
            })
            .collect();
        c.debug_begin("guest.sass", &lines);
    }
    c.iface.host.host = o.host.name.clone();
    c.io.color_kinds = o.color_kinds.clone();
    c.io.vtg.pipe = o.pipeline.clone();
    c.io.xfb.layout = o.xfb.clone();
    c.io.mesh.pipe = o.pipeline.mesh.clone();
    io::mesh::prescan(&mut c, o.mesh_compute)?;
    io::vtg::prescan(&mut c, &code.insts)?;
    io::poscap::prescan(&mut c, &code.insts)?;
    c.denorm_plan(&code.insts);
    c.loop_hmma = code
        .insts
        .iter()
        .filter(|i| i.mnemonic == "HMMA")
        .nth(15)
        .is_some();
    c.iface.interlock = interlock_plan(stage, &code.insts)?;
    if c.iface.interlock && c.host.pixel_interlock {
        c.cap(CAPABILITY_PIXEL_INTERLOCK);
        c.exts.insert("SPV_EXT_fragment_shader_interlock");
    }
    let dispatch = code.insts.iter().any(|i| i.has(pseudo::MX_DISPATCH));
    if dispatch && c.iface.interlock {
        return bad("a Maxwell pixel interlock in a program dispatched at run time");
    }
    if !dispatch {
        c.warp_plan(&code);
    }
    if c.loop_hmma
        && matches!(c.iface.host.warp, WarpPath::Simt | WarpPath::Shared)
        && c.stage == Stage::Compute
        && !c.debug.on
        && c.trace.spec.is_none()
    {
        c.matrix_bank = Some(c.m.id());
    }
    if !dispatch && !o.no_bit_reverse_idiom {
        c.bitrev = bitrev::plan(&code);
    }
    io::mesh::pack_plan(&mut c, &code.insts, o.mesh_slots)?;
    c.mem_plan(&code.insts);
    let void = c.m.t_void();
    let fnt = c.m.t_fn(void);
    let main = c.m.id();
    c.m.emit_void(op::FUNCTION, &[void, main, 0, fnt]);
    let entry = c.m.id();
    c.m.emit_void(op::LABEL, &[entry]);
    let var_at = c.m.body.len();
    c.tcs_prologue()?;
    c.gs_prologue();
    c.position_defaults();
    c.poscap_defaults();
    if let Some(bank) = c.matrix_bank {
        c.clear_matrix_bank(bank);
    }
    let body = c.m.id();
    c.m.emit_void(op::BRANCH, &[body]);
    if dispatch {
        cfg::dispatch::emit(&mut c, &code, body)?;
    } else if c.iface.host.warp == WarpPath::Simt {
        simt::emit(&mut c, &code, body, split)?;
    } else {
        cfg::emit(&mut c, &code, body, split)?;
    }
    c.m.emit_void(op::FUNCTION_END, &[]);
    let funcs = std::mem::take(&mut c.funcs);
    c.m.body.extend(funcs);
    let ep = if stage.is_mesh_pipeline() {
        io::mesh::entry(&mut c, main)?
    } else {
        main
    };
    let _ = entry;
    c.iface.shared_declared = o.shared_declared;
    if let Some(d) = o.shared_declared {
        c.iface.shared_beyond_declared = c.iface.shared_bytes.saturating_sub(d.next_multiple_of(4));
    }
    let limit = o.host.max_shared_bytes;
    if limit > 0 {
        let need = o.shared_declared.unwrap_or(c.iface.shared_bytes);
        c.iface.host.shared_overflow_bytes = need.saturating_sub(limit);
    }
    finish(c, main, ep, var_at)
}

impl Ctx {
    fn new(stage: Stage, o: &Options, tex: tex::Prep) -> Ctx {
        let mut m = Module::new();
        let glsl_id = m.id();
        Ctx {
            m,
            glsl: glsl_id,
            stage,
            regs: BTreeMap::new(),
            preds: BTreeMap::new(),
            uregs: BTreeMap::new(),
            upreds: BTreeMap::new(),
            inputs: BTreeMap::new(),
            outputs: BTreeMap::new(),
            cbufs: BTreeMap::new(),
            cbuf_block: None,
            bank_sizes: None,
            builtins: BTreeMap::new(),
            loop_hmma: false,
            matrix_bank: None,
            matrix_args: None,
            sync_shared_loads: false,
            colors: BTreeMap::new(),
            globals: Vec::new(),
            caps: BTreeSet::from([1]),
            exts: BTreeSet::new(),
            iface: Interface::default(),
            fields: Fields::default(),
            pc: 0,
            sph_words: [0; 32],
            tex,
            uniform_texel_buffers: o.uniform_texel_buffers,
            io: io::State::default(),
            locals: Vec::new(),
            page_cache: None,
            fn_depth: 0,
            sync_words: BTreeMap::new(),
            mx_restore: false,
            bar_live: None,
            exact_mufu: o.math == Math::Exact && (o.exact_mufu || !o.host.native_mufu),
            math: o.math,
            host: o.host.clone(),
            gs_compute: stage == Stage::Geometry && (o.gs_compute || !o.host.geometry_shader),
            vs_stash: stage == Stage::Vertex && o.vs_stash,
            pos_capture: stage == Stage::Vertex && o.pos_capture,
            no_word_window: o.no_word_window,
            denorm: denorm::State::default(),
            funcs: Vec::new(),
            clock_vars: None,
            route: None,
            sum: None,
            affine: None,
            c0_pair: None,
            load_noted: None,
            in_store: false,
            divergent: Vec::new(),
            mem: mem::order::Plan::default(),
            read_only: mem::readonly::Tags::default(),
            simt: None,
            warp_idioms: uniform::Plan::default(),
            bitrev: bitrev::State::default(),
            synced: HashSet::new(),
            mactive_from_saved: HashSet::new(),
            shared_fns: BTreeMap::new(),
            store_guard: None,
            trace: trace::State::default(),
            debug: debug::State::default(),
        }
    }

    /// A context for a module the translator builds without a guest
    /// program (the helper passes of a back end).
    pub(crate) fn bare(stage: Stage) -> Ctx {
        Ctx::bare_for(stage, &HostProfile::default())
    }

    /// As [`Ctx::bare`], for a host.
    pub(crate) fn bare_for(stage: Stage, host: &HostProfile) -> Ctx {
        Ctx::new(
            stage,
            &Options {
                host: host.clone(),
                ..Options::default()
            },
            tex::Prep::new(&Code {
                insts: Vec::new(),
                asserts: HashSet::new(),
                fast_paths: 0,
                brx: Default::default(),
            }),
        )
    }

    /// Starts `main` of a helper module with `vars` function variables.
    pub(crate) fn helper_begin(&mut self, vars: usize) -> (u32, Vec<u32>) {
        let void = self.m.t_void();
        let fnt = self.m.t_fn(void);
        let main = self.m.id();
        self.m.emit_void(op::FUNCTION, &[void, main, 0, fnt]);
        let label = self.m.id();
        self.m.emit_void(op::LABEL, &[label]);
        let u = self.m.t_u32();
        let pu = self.m.t_ptr(FUNCTION, u);
        let v = (0..vars)
            .map(|_| self.m.emit(op::VARIABLE, pu, &[FUNCTION]))
            .collect();
        (main, v)
    }

    /// The module of a helper whose `main` is complete: execution model
    /// `model`, with a local size for compute.
    pub(crate) fn helper_finish(mut self, main: u32, model: u32, local: &[u32]) -> Vec<u32> {
        if self.iface.global_memory {
            self.cap(5347);
            self.exts.insert("SPV_KHR_physical_storage_buffer");
        }
        for &cap in &self.caps {
            crate::spirv::inst(&mut self.m.caps, op::CAPABILITY, &[cap]);
        }
        for e in &self.exts {
            crate::spirv::inst(&mut self.m.caps, op::EXTENSION, &crate::spirv::str_words(e));
        }
        let mut e = vec![self.glsl];
        e.extend(crate::spirv::str_words("GLSL.std.450"));
        crate::spirv::inst(&mut self.m.ext, op::EXT_INST_IMPORT, &e);
        let addressing = if self.iface.global_memory { 5348 } else { 0 };
        crate::spirv::inst(&mut self.m.head, op::MEMORY_MODEL, &[addressing, 1]);
        let mut ep = vec![model, main];
        ep.extend(crate::spirv::str_words("main"));
        ep.extend(self.outputs.values());
        ep.extend(self.globals.iter().copied());
        crate::spirv::inst(&mut self.m.head, op::ENTRY_POINT, &ep);
        if !local.is_empty() {
            let mut a = vec![main, 17];
            a.extend_from_slice(local);
            crate::spirv::inst(&mut self.m.modes, op::EXECUTION_MODE, &a);
        }
        self.m.finish()
    }
}

fn finish(mut c: Ctx, main: u32, entry: u32, var_at: usize) -> Res<Shader> {
    let stage = c.stage;
    let u = c.m.t_u32();
    let pu = c.m.t_ptr(FUNCTION, u);
    let b = c.m.t_bool();
    let pb = c.m.t_ptr(FUNCTION, b);
    let mut decls = Vec::new();
    let ints: Vec<u32> = c
        .regs
        .values()
        .chain(c.uregs.values())
        .chain(c.locals.iter())
        .copied()
        .collect();
    let bools: Vec<u32> = c.preds.values().chain(c.upreds.values()).copied().collect();
    let zero = c.m.c_u32(0);
    let fals = c.m.c_bool(false);
    let mut vars: Vec<(u32, u32, u32)> = Vec::new();
    if let Some(st) = &c.simt {
        let lane_words: Vec<u32> = c.regs.values().chain(st.words.iter()).copied().collect();
        let lane_bools: Vec<u32> = c.preds.values().copied().collect();
        let au = c.m.t_array(u, 32);
        let ab = c.m.t_array(b, 32);
        let (pau, pab) = (c.m.t_ptr(FUNCTION, au), c.m.t_ptr(FUNCTION, ab));
        let (nu, nb) = (c.m.c_null(au), c.m.c_null(ab));
        vars.extend(lane_words.iter().map(|&v| (pau, v, nu)));
        vars.extend(lane_bools.iter().map(|&v| (pab, v, nb)));
        vars.extend(
            c.uregs
                .values()
                .chain(c.locals.iter())
                .map(|&v| (pu, v, zero)),
        );
        vars.extend(c.upreds.values().map(|&v| (pb, v, fals)));
    } else {
        vars.extend(ints.iter().map(|&v| (pu, v, zero)));
        vars.extend(bools.iter().map(|&v| (pb, v, fals)));
    }
    if let Some(bank) = c.matrix_bank {
        let elem = if c.simt.is_some() {
            c.m.t_array(u, 32)
        } else {
            u
        };
        let ty = c.m.t_array(elem, 259);
        let p = c.m.t_ptr(FUNCTION, ty);
        crate::spirv::inst(&mut decls, op::VARIABLE, &[p, bank, FUNCTION]);
    }
    for &(t, v, _) in &vars {
        crate::spirv::inst(&mut decls, op::VARIABLE, &[t, v, FUNCTION]);
    }
    for &(_, v, z) in &vars {
        crate::spirv::inst(&mut decls, op::STORE, &[v, z]);
    }
    if stage == Stage::Vertex {
        let f = c.f32t();
        let v4 = c.m.t_vec(f, 4);
        let (z, o) = (c.m.c_f32(0), c.m.c_f32(0x3f80_0000));
        let k = c.m.c_composite(v4, &[z, z, z, o]);
        for &v in c.outputs.values() {
            crate::spirv::inst(&mut decls, op::STORE, &[v, k]);
        }
        for (v, value) in io::xfb::vertex_defaults(&mut c) {
            crate::spirv::inst(&mut decls, op::STORE, &[v, value]);
        }
    }
    let n = decls.len();
    c.m.body.splice(var_at..var_at, decls);
    let kinds = c.kind_prologue();
    let k = kinds.len();
    c.m.body.splice(var_at + n..var_at + n, kinds);
    c.debug_finish(main, var_at + n + k);
    io::finish(&mut c, entry);
    io::xfb::finish(&mut c, entry);
    io::vtg::modes(&mut c, entry)?;
    if c.gs_compute {
        c.iface.gs_compute = Some(io::gscomp::out_layout(&c.sph_words)?);
        io::gscomp::lower(&mut c);
    }
    if c.host.rdna_wmma {
        mma::rdna::lower(&mut c);
    }
    let mut iface: Vec<u32> = Vec::new();
    iface.extend(c.inputs.values());
    iface.extend(c.outputs.values());
    iface.extend(c.colors.values());
    iface.extend(c.globals.iter().copied());
    if c.iface.global_memory || c.io.mesh.reads_first_tasks() || !c.io.pull_specs.is_empty() {
        c.cap(5347);
        c.exts.insert("SPV_KHR_physical_storage_buffer");
    }
    c.read_only_bindings();
    let vmm = vmm::needed(&c);
    if vmm {
        vmm::lower(&mut c);
    }
    for &cap in &c.caps {
        crate::spirv::inst(&mut c.m.caps, op::CAPABILITY, &[cap]);
    }
    for e in &c.exts {
        crate::spirv::inst(&mut c.m.caps, op::EXTENSION, &crate::spirv::str_words(e));
    }
    let mut e = vec![c.glsl];
    e.extend(crate::spirv::str_words("GLSL.std.450"));
    crate::spirv::inst(&mut c.m.ext, op::EXT_INST_IMPORT, &e);
    let addressing =
        if c.iface.global_memory || c.io.mesh.reads_first_tasks() || !c.io.pull_specs.is_empty() {
            5348
        } else {
            0
        };
    let model = if vmm {
        MEMORY_MODEL_VULKAN
    } else {
        MEMORY_MODEL_GLSL450
    };
    crate::spirv::inst(&mut c.m.head, op::MEMORY_MODEL, &[addressing, model]);
    let model = match stage {
        Stage::Vertex => 0,
        Stage::TessControl => 1,
        Stage::TessEval => 2,
        Stage::Geometry if c.gs_compute => 5,
        Stage::Geometry => 3,
        Stage::Fragment => 4,
        Stage::Compute => 5,
        Stage::Task | Stage::Mesh => io::mesh::model(&mut c),
    };
    let mut ep = vec![model, entry];
    ep.extend(crate::spirv::str_words("main"));
    ep.extend(iface);
    crate::spirv::inst(&mut c.m.head, op::ENTRY_POINT, &ep);
    match stage {
        Stage::Fragment => {
            crate::spirv::inst(&mut c.m.modes, op::EXECUTION_MODE, &[entry, 7]);
            if c.iface.interlock && c.host.pixel_interlock {
                crate::spirv::inst(
                    &mut c.m.modes,
                    op::EXECUTION_MODE,
                    &[entry, EXECUTION_MODE_PIXEL_INTERLOCK_ORDERED],
                );
            }
        }
        Stage::Task | Stage::Mesh => io::mesh::modes(&mut c, entry),
        Stage::Geometry if c.gs_compute => crate::spirv::inst(
            &mut c.m.modes,
            op::EXECUTION_MODE,
            &[entry, 17, io::gscomp::LOCAL_SIZE, 1, 1],
        ),
        Stage::Compute => {
            crate::spirv::inst(&mut c.m.modes, op::EXECUTION_MODE, &[main, 17, 1, 1, 1]);
            if c.iface.compute_derivatives {
                crate::spirv::inst(&mut c.m.modes, op::EXECUTION_MODE, &[main, 5290]);
            }
            let ws = if c.simt.is_some() {
                c.simt_workgroup_size()
            } else {
                c.workgroup_size()
            };
            c.m.deco(ws, 11, &[25]);
        }
        _ => {}
    }
    c.denorm_mode(entry);
    if c.iface.host.max_reconvergence {
        crate::spirv::inst(
            &mut c.m.caps,
            op::EXTENSION,
            &crate::spirv::str_words("SPV_KHR_maximal_reconvergence"),
        );
        crate::spirv::inst(
            &mut c.m.modes,
            op::EXECUTION_MODE,
            &[entry, EXECUTION_MODE_MAXIMALLY_RECONVERGES],
        );
    }
    let iface = c.iface;
    let mut spirv = c.m.finish();
    if !c.debug.on {
        crate::spirv::ssa::promote(&mut spirv);
    }
    let spirv = if c.host.int64 {
        spirv
    } else {
        crate::lower64::lower(&spirv).map_err(|e| {
            Unsupported(format!(
                "64-bit integers as 32-bit pairs for a host without shaderInt64: {e}"
            ))
        })?
    };
    Ok(Shader {
        stage,
        spirv,
        interface: iface,
    })
}
