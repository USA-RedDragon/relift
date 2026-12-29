//! The command processor: walks a command list (headers, consecutive
//! writes, byte masks), keeps the register state ([`Regs`]) and the vertex
//! shader unit's memories (program words, operand descriptors, float, int
//! and bool uniforms, fixed attributes), and at each draw trigger
//! (`GPUREG_DRAWARRAYS`, `GPUREG_DRAWELEMENTS`, or the vertices of
//! immediate mode) builds a [`Draw`]: the vertex shader translated to
//! SPIR-V (cached by a hash of its program), the fragment stage as SPIR-V
//! (cached by `frag::Config::key`), the vertices fetched from guest memory
//! through the twelve attribute loaders and expanded to a triangle list,
//! the uniforms, the fragment data, the textures decoded to RGBA8, the
//! output merger's Vulkan state and the render targets.
//!
//! Register ids and fields are 3dbrew's "GPU/Internal Registers" and
//! libctru's `gpu/registers.h` (zlib, names only). Nothing is interpreted
//! on the CPU at draw time: the vertex program runs on the host GPU.

use crate::decode::{Kind, Program};
use crate::frag;
use crate::isa::{Dst, Index, Op, Src};
use crate::merger::{self, Merger, VkState};
use crate::regs::Regs;
use crate::shbin::{Output, Semantic, Stage};
use crate::texture;
use crate::translate::{self, Form, Options, UNIFORM_DEPTH, UNIFORM_LEN};
use std::collections::HashMap;

/// Register ids the processor acts on.
pub mod id {
    pub const FINALIZE: u16 = 0x010;
    pub const FACECULLING_CONFIG: u16 = 0x040;
    pub const VIEWPORT_WIDTH: u16 = 0x041;
    pub const VIEWPORT_HEIGHT: u16 = 0x043;
    pub const DEPTHMAP_TRANSFORM_ENABLE: u16 = 0x04C;
    pub const DEPTHMAP_SCALE: u16 = 0x04D;
    pub const DEPTHMAP_OFFSET: u16 = 0x04E;
    pub const SH_OUTMAP_TOTAL: u16 = 0x04F;
    pub const SH_OUTMAP_O0: u16 = 0x050;
    pub const SCISSORTEST_MODE: u16 = 0x065;
    pub const SCISSORTEST_POS: u16 = 0x066;
    pub const SCISSORTEST_DIM: u16 = 0x067;
    pub const VIEWPORT_XY: u16 = 0x068;
    pub const DEPTHMAP_ENABLE: u16 = 0x06D;
    pub const FRAMEBUFFER_FLUSH: u16 = 0x110;
    pub const ATTRIBBUFFERS_LOC: u16 = 0x200;
    pub const ATTRIBBUFFERS_FORMAT_LOW: u16 = 0x201;
    pub const ATTRIBBUFFERS_FORMAT_HIGH: u16 = 0x202;
    /// Loader n: OFFSET at `0x203 + 3 n`, CONFIG1 and CONFIG2 after it.
    pub const ATTRIBBUFFER0_OFFSET: u16 = 0x203;
    pub const INDEXBUFFER_CONFIG: u16 = 0x227;
    pub const NUMVERTICES: u16 = 0x228;
    pub const GEOSTAGE_CONFIG: u16 = 0x229;
    pub const VERTEX_OFFSET: u16 = 0x22A;
    pub const DRAWARRAYS: u16 = 0x22E;
    pub const DRAWELEMENTS: u16 = 0x22F;
    pub const FIXEDATTRIB_INDEX: u16 = 0x232;
    pub const FIXEDATTRIB_DATA0: u16 = 0x233;
    pub const PRIMITIVE_CONFIG: u16 = 0x25E;
    pub const RESTART_PRIMITIVE: u16 = 0x25F;
    pub const VSH_BOOLUNIFORM: u16 = 0x2B0;
    pub const VSH_INTUNIFORM_I0: u16 = 0x2B1;
    pub const VSH_INPUTBUFFER_CONFIG: u16 = 0x2B9;
    pub const VSH_ENTRYPOINT: u16 = 0x2BA;
    pub const VSH_ATTRIBUTES_PERMUTATION_LOW: u16 = 0x2BB;
    pub const VSH_ATTRIBUTES_PERMUTATION_HIGH: u16 = 0x2BC;
    pub const VSH_OUTMAP_MASK: u16 = 0x2BD;
    pub const VSH_FLOATUNIFORM_INDEX: u16 = 0x2C0;
    pub const VSH_FLOATUNIFORM_DATA: u16 = 0x2C1;
    pub const VSH_CODETRANSFER_INDEX: u16 = 0x2CB;
    pub const VSH_CODETRANSFER_DATA: u16 = 0x2CC;
    pub const VSH_OPDESCS_INDEX: u16 = 0x2D5;
    pub const VSH_OPDESCS_DATA: u16 = 0x2D6;
    pub const VSH_COM_MODE: u16 = 0x244;
    pub const VSH_OUTMAP_TOTAL1: u16 = 0x24A;
    pub const GSH_MISC0: u16 = 0x252;
    pub const GSH_MISC1: u16 = 0x254;
    pub const GSH_BOOLUNIFORM: u16 = 0x280;
    pub const GSH_INTUNIFORM_I0: u16 = 0x281;
    pub const GSH_INPUTBUFFER_CONFIG: u16 = 0x289;
    pub const GSH_ENTRYPOINT: u16 = 0x28A;
    pub const GSH_ATTRIBUTES_PERMUTATION_LOW: u16 = 0x28B;
    pub const GSH_ATTRIBUTES_PERMUTATION_HIGH: u16 = 0x28C;
    pub const GSH_OUTMAP_MASK: u16 = 0x28D;
    pub const GSH_FLOATUNIFORM_INDEX: u16 = 0x290;
    pub const GSH_FLOATUNIFORM_DATA: u16 = 0x291;
    pub const GSH_CODETRANSFER_INDEX: u16 = 0x29B;
    pub const GSH_CODETRANSFER_DATA: u16 = 0x29C;
    pub const GSH_OPDESCS_INDEX: u16 = 0x2A5;
    pub const GSH_OPDESCS_DATA: u16 = 0x2A6;
    /// The geometry shader unit's registers are the vertex unit's less
    /// this (libctru's `regOffset` of -0x30).
    pub const GSH_DELTA: u16 = 0x30;
}

/// Floats a set-up vertex takes: `v0..v15`, four components each.
pub const VERTEX_FLOATS: usize = 64;

/// Guest memory by physical address.
pub trait Memory {
    /// `len` bytes at physical address `addr`, or `None` when they are not
    /// all mapped.
    fn read(&self, addr: u32, len: u32) -> Option<&[u8]>;
}

/// A texture unit's image and sampler for a draw.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Texture {
    /// Equal ids, equal texels (a hash of address, format, size, levels
    /// and bytes).
    pub id: u64,
    pub width: u32,
    pub height: u32,
    /// Levels in `rgba`, level 0 first, level n `(width >> n, height >> n)`.
    pub levels: u32,
    /// 1 for a 2D texture, 6 for a cube (faces in [`texture::FACES`] order).
    pub faces: u32,
    /// RGBA8 texels, face by face, each face's levels back to back, each
    /// level row by row, row 0 what t = 0 samples
    /// ([`texture::decode_sampled`]).
    pub rgba: Vec<u8>,
    /// 0 clamp to edge, 1 clamp to border, 2 repeat, 3 mirrored repeat.
    pub wrap_s: u8,
    pub wrap_t: u8,
    pub mag_linear: bool,
    pub min_linear: bool,
    pub mip_linear: bool,
    pub min_level: u8,
    /// Signed fixed-point bias in 1/256 levels (3dbrew TEXUNITi_LOD).
    pub lod_bias: i16,
    pub border: [u8; 4],
}

/// Where a draw renders: physical addresses, size and the raw formats.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, Hash)]
pub struct Target {
    pub color: u32,
    pub depth: u32,
    pub width: u32,
    pub height: u32,
    /// `framebuffer::ColorFormat` raw value (`GPUREG_COLORBUFFER_FORMAT` bits 16-18).
    pub color_format: u32,
    /// `framebuffer::DepthFormat` raw value.
    pub depth_format: u32,
    pub block32: bool,
}

/// The geometry stage of a draw: two compute passes ahead of the draw.
///
/// The vertex pass runs `vs` once per entry of [`Draw::vertices`] and
/// writes one record ([`translate::RECORD_WORDS`] words: `o0..o15`) per
/// vertex; the geometry pass runs `gs` for `invocations` invocations over
/// those records with `gather` as its input table and `uniforms` as its
/// uniform block, and writes every triangle the program emits, each
/// three vertices of [`translate::RECORD_WORDS`] words, at the places the
/// table gives; the draw then reads that buffer as its vertex buffer
/// through [`Draw::vs`]. With a known bound the places are filled in
/// (invocation `i` from triangle `i capacity`); without one the table
/// asks for a [`translate::COUNT_PASS`] first and the runtime places
/// each invocation after the primitives of those before it.
#[derive(Clone, Debug)]
pub struct Geometry {
    pub vs_key: u64,
    pub vs: std::rc::Rc<Vec<u32>>,
    pub gs_key: u64,
    pub gs: std::rc::Rc<Vec<u32>>,
    /// The geometry unit's uniform block ([`UNIFORM_LEN`] `uvec4`).
    pub uniforms: Vec<u32>,
    /// [`translate::GATHER_BINDING`]'s table.
    pub gather: Vec<u32>,
    pub invocations: u32,
    /// The most triangles an invocation can emit ([`emit_bound`]), or 0
    /// when no walk of the program bounds it (it loops).
    pub capacity: u32,
}

/// The vertex stage of a draw ready to run: the vertex program's key and
/// SPIR-V, the geometry stage when one runs, and the vertices in record
/// order.
struct Staged {
    vs_key: u64,
    vs: std::rc::Rc<Vec<u32>>,
    geometry: Option<Geometry>,
    vertices: Vec<f32>,
}

/// One draw, ready for a Vulkan host.
#[derive(Clone, Debug)]
pub struct Draw {
    /// Key of the vertex program (hash of its words, descriptors, entry
    /// point and output map); equal keys, equal SPIR-V.
    pub vs_key: u64,
    pub vs: std::rc::Rc<Vec<u32>>,
    pub fs_key: u64,
    pub fs: std::rc::Rc<Vec<u32>>,
    /// Triangle list, [`VERTEX_FLOATS`] floats a vertex (`v0..v15`); with
    /// a geometry shader, the vertices its vertex pass shades, in record
    /// order.
    pub vertices: Vec<f32>,
    /// With a geometry shader: its passes; `vs` then draws their output.
    pub geometry: Option<Geometry>,
    /// The vertex form's uniform block ([`UNIFORM_LEN`] `uvec4`).
    pub uniforms: Vec<u32>,
    /// `frag::data`: [`frag::DATA_LEN`] `uvec4` for the uniform block, the
    /// tables after it for the storage block.
    pub frag_data: Vec<u32>,
    pub textures: [Option<Texture>; 3],
    pub vk: VkState,
    /// x, y, width, height of the viewport in render-target pixels.
    pub viewport: [f32; 4],
    /// Inclusive-exclusive x0, y0, x1, y1, or the whole target.
    pub scissor: [u32; 4],
    /// 0 none, 1 cull counter-clockwise, 2 cull clockwise (in the
    /// PICA200's window space, y up).
    pub cull: u8,
    pub target: Target,
}

/// What the processor hands its sink.
#[derive(Debug)]
pub enum Event<'a> {
    Draw(&'a Draw),
    /// `GPUREG_FRAMEBUFFER_FLUSH`: the render targets must reach memory.
    Flush,
    /// A draw that was dropped, and why.
    Stop(String),
    UnmodeledWrites(Vec<UnmodeledWrite>),
    IrqRequest {
        word: u16,
        value: u32,
        mask: u32,
        stop: &'a mut bool,
    },
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct UnmodeledWrite {
    pub id: u16,
    pub value: u32,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Topology {
    Triangles,
    Strip,
    Fan,
}

type Vertex = [[u32; 4]; 16];

#[derive(Default)]
struct PrimitiveTail {
    vertices: Vec<Vertex>,
    odd: bool,
    vs_key: u64,
    uniforms: Vec<u32>,
    clip_changed: bool,
}

impl PrimitiveTail {
    fn append(&mut self, topology: Topology, vertex: Vertex, output: &mut Vec<f32>) {
        if self.vertices.len() < 2 {
            self.vertices.push(vertex);
            return;
        }
        let reverse = topology == Topology::Strip && self.odd;
        for v in [
            &self.vertices[usize::from(reverse)],
            &self.vertices[usize::from(!reverse)],
            &vertex,
        ] {
            output.extend(v.iter().flatten().copied().map(f32::from_bits));
        }
        if topology == Topology::Strip {
            self.vertices[0] = self.vertices[1];
            self.odd = !self.odd;
        }
        self.vertices[1] = vertex;
    }
}

/// A texture's address, format, width, height and levels.
type TexKey = ([u32; 6], u32, u32, u32, u32);

/// The GPU's command processor and the vertex shader unit's memories.
pub struct Gpu {
    pub regs: Regs,
    reported_unmodeled: [u64; 12],
    fresh_early_clear: Option<u32>,
    /// The vertex shader unit (0) and the geometry shader unit (1).
    units: [Unit; 2],
    /// Fixed attributes 0..11 as f32 bits.
    fixed: [[u32; 4]; 12],
    fixed_words: Vec<u32>,
    immediate: Vec<[[u32; 4]; 16]>,
    immediate_attrs: Vec<[u32; 4]>,
    primitive: PrimitiveTail,
    vs_cache: HashMap<u64, Result<std::rc::Rc<Vec<u32>>, String>>,
    gs_cache: HashMap<u64, Result<std::rc::Rc<Vec<u32>>, String>>,
    fs_cache: HashMap<u64, Result<std::rc::Rc<Vec<u32>>, String>>,
    tex_cache: HashMap<TexKey, (u64, Texture)>,
    /// Draws built so far.
    pub draws: u64,
}

impl Default for Gpu {
    fn default() -> Gpu {
        Gpu {
            regs: Regs::default(),
            reported_unmodeled: [0; 12],
            fresh_early_clear: None,
            units: [Unit::new(512), Unit::new(512)],
            fixed: [[0; 4]; 12],
            fixed_words: Vec::new(),
            immediate: Vec::new(),
            immediate_attrs: Vec::new(),
            primitive: PrimitiveTail::default(),
            vs_cache: HashMap::new(),
            gs_cache: HashMap::new(),
            fs_cache: HashMap::new(),
            tex_cache: HashMap::new(),
            draws: 0,
        }
    }
}

/// A shader unit's memories.
struct Unit {
    code: Vec<u32>,
    descs: Vec<u32>,
    code_hash: Option<u64>,
    /// c0..c95 as f32 bits of f24 values, x y z w.
    floats: [[u32; 4]; 96],
    float_words: Vec<u32>,
}

impl Unit {
    fn new(words: usize) -> Unit {
        Unit {
            code: vec![0; words],
            descs: vec![0; 128],
            code_hash: None,
            floats: [[0; 4]; 96],
            float_words: Vec::new(),
        }
    }

    fn hash(&mut self) -> u64 {
        let (code, descs) = (&self.code, &self.descs);
        *self
            .code_hash
            .get_or_insert_with(|| fnv(code.iter().chain(descs).copied(), FNV_START))
    }

    fn program(&self) -> Program {
        Program::new(self.code.clone(), self.descs.clone())
    }
}

/// 64-bit FNV-1a.
pub fn fnv(words: impl IntoIterator<Item = u32>, mut h: u64) -> u64 {
    for w in words {
        for b in w.to_le_bytes() {
            h ^= u64::from(b);
            h = h.wrapping_mul(0x0000_0100_0000_01b3);
        }
    }
    h
}

const FNV_START: u64 = 0xcbf2_9ce4_8422_2325;

fn fnv_bytes(bytes: &[u8], mut h: u64) -> u64 {
    for &b in bytes {
        h ^= u64::from(b);
        h = h.wrapping_mul(0x0000_0100_0000_01b3);
    }
    h
}

/// Four f24 values packed in three words (w highest, x lowest), as the
/// float uniform and fixed attribute registers take them, as f32 bits
/// x, y, z, w.
pub fn unpack_f24x4(w: [u32; 3]) -> [u32; 4] {
    let x = w[2] & 0xff_ffff;
    let y = (w[2] >> 24) | (w[1] & 0xffff) << 8;
    let z = (w[1] >> 16) | (w[0] & 0xff) << 16;
    let ww = w[0] >> 8;
    [x, y, z, ww].map(crate::f24::to_f32)
}

/// An f32 rounded to the nearest f24, as f32 bits.
fn f32_to_f24(bits: u32) -> u32 {
    crate::f24::round(f64::from(f32::from_bits(bits)))
}

fn f24_value(r: u32) -> f32 {
    f32::from_bits(crate::f24::to_f32(r & 0xff_ffff))
}

#[derive(Clone, Copy)]
struct CommandJump {
    addr: u32,
    size: u32,
    after: usize,
}

impl Gpu {
    pub fn new() -> Gpu {
        Gpu::default()
    }

    /// coverage: 3ds/gpu pica:0x0010 pica:0x0040 pica:0x0041 pica:0x0043 pica:0x004C
    /// coverage: 3ds/gpu pica:0x004D pica:0x004E pica:0x004F pica:0x0050
    /// coverage: 3ds/gpu pica:0x0051 pica:0x0052 pica:0x0053 pica:0x0054 pica:0x0055 pica:0x0056 pica:0x0065 pica:0x0066
    /// coverage: 3ds/gpu pica:0x0067 pica:0x0068 pica:0x006D pica:0x0110 pica:0x0126 pica:0x0200 pica:0x0201 pica:0x0202 pica:0x0203
    /// coverage: 3ds/gpu pica:0x0204 pica:0x0205 pica:0x0206 pica:0x0207 pica:0x0208 pica:0x0209 pica:0x020A pica:0x020B
    /// coverage: 3ds/gpu pica:0x020C pica:0x020D pica:0x020E pica:0x020F pica:0x0210 pica:0x0211 pica:0x0212 pica:0x0213
    /// coverage: 3ds/gpu pica:0x0214 pica:0x0215 pica:0x0216 pica:0x0217 pica:0x0218 pica:0x0219 pica:0x021A pica:0x021B
    /// coverage: 3ds/gpu pica:0x021C pica:0x021D pica:0x021E pica:0x021F pica:0x0220 pica:0x0221 pica:0x0222 pica:0x0223
    /// coverage: 3ds/gpu pica:0x0224 pica:0x0225 pica:0x0226 pica:0x0227 pica:0x0228 pica:0x0229 pica:0x022A pica:0x022E
    /// coverage: 3ds/gpu pica:0x022F pica:0x0232 pica:0x0233 pica:0x0234 pica:0x0235 pica:0x025E pica:0x02B0 pica:0x02B1
    /// coverage: 3ds/gpu pica:0x02B2 pica:0x02B3 pica:0x02B4 pica:0x02BA pica:0x02BB pica:0x02BC pica:0x02BD pica:0x02C0
    /// coverage: 3ds/gpu pica:0x02C1 pica:0x02C2 pica:0x02C3 pica:0x02C4 pica:0x02C5 pica:0x02C6 pica:0x02C7 pica:0x02C8
    /// coverage: 3ds/gpu pica:0x02CB pica:0x02CC pica:0x02CD pica:0x02CE pica:0x02CF pica:0x02D0 pica:0x02D1 pica:0x02D2
    /// coverage: 3ds/gpu pica:0x02D3 pica:0x02D5 pica:0x02D6 pica:0x02D7 pica:0x02D8 pica:0x02D9 pica:0x02DA pica:0x02DB
    /// coverage: 3ds/gpu pica:0x02DC pica:0x02DD
    /// coverage: 3ds/gpu pica:0x0244 pica:0x024A pica:0x0252 pica:0x0254 pica:0x0280 pica:0x0281 pica:0x0282 pica:0x0283
    /// coverage: 3ds/gpu pica:0x0284 pica:0x0289 pica:0x028A pica:0x028B pica:0x028C pica:0x028D pica:0x0290 pica:0x0291
    /// coverage: 3ds/gpu pica:0x0292 pica:0x0293 pica:0x0294 pica:0x0295 pica:0x0296 pica:0x0297 pica:0x0298 pica:0x029B
    /// coverage: 3ds/gpu pica:0x029C pica:0x029D pica:0x029E pica:0x029F pica:0x02A0 pica:0x02A1 pica:0x02A2 pica:0x02A3
    /// coverage: 3ds/gpu pica:0x02A5 pica:0x02A6 pica:0x02A7 pica:0x02A8 pica:0x02A9 pica:0x02AA pica:0x02AB pica:0x02AC
    /// coverage: 3ds/gpu pica:0x02AD
    /// coverage: 3ds/gpu pica:0x0238 pica:0x0239 pica:0x023A pica:0x023B pica:0x023C pica:0x023D
    /// Runs a command list (3dbrew "Command Header": parameter, header
    /// with id in bits 0-15, mask 16-19, extra parameters 20-27 and
    /// consecutive writing in bit 31; each command padded to 8 bytes).
    pub fn run(&mut self, words: &[u32], mem: &dyn Memory, sink: &mut dyn FnMut(Event<'_>)) {
        let mut unmodeled = Vec::new();
        self.run_commands(words, mem, sink, &mut unmodeled);
        if !unmodeled.is_empty() {
            sink(Event::UnmodeledWrites(unmodeled));
        }
    }

    /// coverage: 3ds/gpu pica:0x0011 pica:0x0012 pica:0x0013 pica:0x0014 pica:0x0015 pica:0x0016 pica:0x0017 pica:0x0018
    /// coverage: 3ds/gpu pica:0x0019 pica:0x001A pica:0x001B pica:0x001C pica:0x001D pica:0x001E pica:0x001F
    fn run_commands(
        &mut self,
        words: &[u32],
        mem: &dyn Memory,
        sink: &mut dyn FnMut(Event<'_>),
        unmodeled: &mut Vec<UnmodeledWrite>,
    ) {
        let mut words = std::borrow::Cow::Borrowed(words);
        let mut remaining_jumps: u32 = 4096;
        let mut remaining_bytes: u32 = 64 * 1024 * 1024;
        let mut i = 0;
        let mut pending: Option<CommandJump> = None;
        while i + 1 < words.len() {
            let h = words[i + 1];
            let r = (h & 0xffff) as u16;
            let mask = h >> 16 & 15;
            let extra = (h >> 20 & 255) as usize;
            let seq = h >> 31 != 0;
            for n in 0..=extra {
                let at = if n == 0 { i } else { i + 1 + n };
                if pending.is_some_and(|jump| at >= jump.after) {
                    break;
                }
                let Some(&value) = words.get(at) else {
                    break;
                };
                let reg = if seq { r.wrapping_add(n as u16) } else { r };
                self.write(reg, value, mask, mem, sink, unmodeled);
                if (id::FINALIZE..id::FINALIZE + 16).contains(&reg) && mask != 0 {
                    let mut stop = false;
                    sink(Event::IrqRequest {
                        word: reg - id::FINALIZE,
                        value,
                        mask,
                        stop: &mut stop,
                    });
                    if stop {
                        return;
                    }
                }
                if let Some(jump) = self.command_jump(reg, mask, at) {
                    pending = Some(jump);
                }
            }
            i += 2 + extra + (extra & 1);
            if let Some(jump) = pending.filter(|jump| i >= jump.after || i + 1 >= words.len()) {
                let result = remaining_jumps
                    .checked_sub(1)
                    .zip(remaining_bytes.checked_sub(jump.size));
                let Some((jumps, bytes)) = result else {
                    self.flush_immediate(mem, sink);
                    sink(Event::Stop(
                        "command list jump: execution limit reached".into(),
                    ));
                    return;
                };
                if jump.size == 0 {
                    self.flush_immediate(mem, sink);
                    sink(Event::Stop("command list jump: empty target".into()));
                    return;
                }
                let Some(target) = mem.read(jump.addr, jump.size) else {
                    self.flush_immediate(mem, sink);
                    sink(Event::Stop("command list jump: unreadable target".into()));
                    return;
                };
                words = std::borrow::Cow::Owned(
                    target
                        .as_chunks::<4>()
                        .0
                        .iter()
                        .copied()
                        .map(u32::from_le_bytes)
                        .collect(),
                );
                remaining_jumps = jumps;
                remaining_bytes = bytes;
                i = 0;
                pending = None;
            }
        }
        self.flush_immediate(mem, sink);
    }

    /// A nonzero trigger selects a channel at the end of the current 16-byte fetch.
    fn command_jump(&self, reg: u16, mask: u32, at: usize) -> Option<CommandJump> {
        let channel = reg.checked_sub(0x023C).filter(|&n| n < 2)?;
        if mask == 0 || self.regs.get(reg) == 0 {
            return None;
        }
        Some(CommandJump {
            addr: (self.regs.get(0x023A + channel) & 0x1FFF_FFFF) << 3,
            size: (self.regs.get(0x0238 + channel) & 0x001F_FFFE) << 3,
            after: (at & !3) + 4,
        })
    }

    /// One register write with its byte mask, and what it starts.
    fn write(
        &mut self,
        r: u16,
        value: u32,
        mask: u32,
        mem: &dyn Memory,
        sink: &mut dyn FnMut(Event<'_>),
        unmodeled: &mut Vec<UnmodeledWrite>,
    ) {
        if usize::from(r) >= self.regs.words.len() {
            return;
        }
        let in_immediate = (id::FIXEDATTRIB_DATA0..id::FIXEDATTRIB_DATA0 + 3).contains(&r);
        if !in_immediate && !self.immediate.is_empty() {
            self.flush_immediate(mem, sink);
        }
        let before = self.regs.get(r);
        let track_clip = (0x047..=0x04b).contains(&r) && !self.primitive.vertices.is_empty();
        let clip_before = if track_clip {
            self.user_clip_plane()
        } else {
            None
        };
        self.regs.write(r, value, mask);
        if track_clip && clip_before != self.user_clip_plane() {
            self.primitive.clip_changed = true;
        }
        let v = self.regs.get(r);
        if mask & 15 != 0 && crate::regs::unidentified(r) {
            let seen = &mut self.reported_unmodeled[usize::from(r / 64)];
            let bit = 1 << (r % 64);
            if *seen & bit == 0 {
                *seen |= bit;
                unmodeled.push(UnmodeledWrite { id: r, value: v });
            }
        }
        match r {
            crate::regs::id::EARLYDEPTH_CLEAR if mask & 1 != 0 => {
                self.fresh_early_clear = (v & 1 != 0
                    && self.regs.get(crate::regs::id::EARLYDEPTH_TEST1) & 1 != 0)
                    .then(|| self.regs.get(crate::regs::id::EARLYDEPTH_DATA) & 0xff_ffff);
            }
            crate::regs::id::EARLYDEPTH_TEST1 if v & 1 == 0 => self.fresh_early_clear = None,
            crate::regs::id::EARLYDEPTH_DATA if mask & 7 != 0 => self.fresh_early_clear = None,
            id::DRAWARRAYS => self.draw(false, mem, sink),
            id::DRAWELEMENTS => self.draw(true, mem, sink),
            id::RESTART_PRIMITIVE if mask & 15 != 0 => self.restart_primitive(),
            id::PRIMITIVE_CONFIG if (before ^ v) & 0x300 != 0 => {
                self.primitive = PrimitiveTail::default()
            }
            id::FRAMEBUFFER_FLUSH => sink(Event::Flush),
            id::FIXEDATTRIB_INDEX => {
                self.fixed_words.clear();
                self.immediate_attrs.clear();
            }
            _ if in_immediate => self.fixed_word(v, mem, sink),
            _ if (0x280..0x2e0).contains(&r) => self.unit_write(r, v),
            _ => {}
        }
    }

    /// coverage: 3ds/gpu pica:0x025F
    fn restart_primitive(&mut self) {
        self.primitive = PrimitiveTail::default();
    }

    /// A write to a shader unit's register `r` (0x280..0x2DF): unit 1
    /// for the geometry unit's copies, which also take the vertex unit's
    /// program, descriptors and float uniforms while
    /// `GPUREG_VSH_COM_MODE` bit 0 is clear (3dbrew).
    fn unit_write(&mut self, r: u16, v: u32) {
        let (u, vr) = if r < id::VSH_BOOLUNIFORM {
            (1, r + id::GSH_DELTA)
        } else {
            (0, r)
        };
        let units: &[usize] = if u == 0 && self.regs.get(id::VSH_COM_MODE) & 1 == 0 {
            &[0, 1]
        } else if u == 0 {
            &[0]
        } else {
            &[1]
        };
        for &n in units {
            let at = |x: u16| if n == 1 { x - id::GSH_DELTA } else { x };
            match vr {
                id::VSH_FLOATUNIFORM_INDEX => {
                    if n != u {
                        let w = self.regs.get(r);
                        self.regs.words[usize::from(at(vr))] = w;
                    }
                    self.units[n].float_words.clear()
                }
                _ if (id::VSH_FLOATUNIFORM_DATA..id::VSH_FLOATUNIFORM_DATA + 8).contains(&vr) => {
                    self.float_word(n, v)
                }
                _ if (id::VSH_CODETRANSFER_DATA..id::VSH_CODETRANSFER_DATA + 8).contains(&vr) => {
                    let ir = at(id::VSH_CODETRANSFER_INDEX);
                    let i = self.regs.get(ir);
                    if let Some(slot) = self.units[n].code.get_mut((i & 0xfff) as usize) {
                        *slot = v;
                    }
                    self.regs.words[usize::from(ir)] = i.wrapping_add(1);
                    self.units[n].code_hash = None;
                }
                _ if (id::VSH_OPDESCS_DATA..id::VSH_OPDESCS_DATA + 8).contains(&vr) => {
                    let ir = at(id::VSH_OPDESCS_INDEX);
                    let i = self.regs.get(ir);
                    if let Some(slot) = self.units[n].descs.get_mut((i & 0xfff) as usize) {
                        *slot = v;
                    }
                    self.regs.words[usize::from(ir)] = i.wrapping_add(1);
                    self.units[n].code_hash = None;
                }
                id::VSH_CODETRANSFER_INDEX | id::VSH_OPDESCS_INDEX if n != u => {
                    let w = self.regs.get(r);
                    self.regs.words[usize::from(at(vr))] = w;
                }
                _ => {}
            }
        }
    }

    fn float_word(&mut self, u: usize, v: u32) {
        let ir = if u == 1 {
            id::GSH_FLOATUNIFORM_INDEX
        } else {
            id::VSH_FLOATUNIFORM_INDEX
        };
        let unit = &mut self.units[u];
        unit.float_words.push(v);
        let ix = self.regs.get(ir);
        let f32_mode = ix >> 31 != 0;
        let need = if f32_mode { 4 } else { 3 };
        if unit.float_words.len() < need {
            return;
        }
        let w = std::mem::take(&mut unit.float_words);
        let value = if f32_mode {
            [w[3], w[2], w[1], w[0]].map(f32_to_f24)
        } else {
            unpack_f24x4([w[0], w[1], w[2]])
        };
        let n = (ix & 0xff) as usize;
        if let Some(slot) = unit.floats.get_mut(n) {
            *slot = value;
        }
        self.regs.words[usize::from(ir)] = ix & !0xff | (ix + 1) & 0xff;
    }

    fn attribute_count(&self) -> usize {
        (self.regs.get(id::ATTRIBBUFFERS_FORMAT_HIGH) >> 28) as usize + 1
    }

    fn fixed_word(&mut self, v: u32, _mem: &dyn Memory, _sink: &mut dyn FnMut(Event<'_>)) {
        self.fixed_words.push(v);
        if self.fixed_words.len() < 3 {
            return;
        }
        let w = std::mem::take(&mut self.fixed_words);
        let value = unpack_f24x4([w[0], w[1], w[2]]);
        let ix = self.regs.get(id::FIXEDATTRIB_INDEX) & 0xf;
        if ix < 12 {
            self.fixed[ix as usize] = value;
            return;
        }
        self.immediate_attrs.push(value);
        if self.immediate_attrs.len() >= self.attribute_count() {
            let mut vtx = [[0, 0, 0, crate::f24::ONE]; 16];
            let perm = self.permutation();
            for (k, a) in std::mem::take(&mut self.immediate_attrs)
                .into_iter()
                .enumerate()
            {
                vtx[perm[k] as usize] = a;
            }
            self.immediate.push(vtx);
        }
    }

    fn permutation(&self) -> [u8; 16] {
        let lo = self.regs.get(id::VSH_ATTRIBUTES_PERMUTATION_LOW);
        let hi = self.regs.get(id::VSH_ATTRIBUTES_PERMUTATION_HIGH);
        let w = u64::from(lo) | u64::from(hi) << 32;
        std::array::from_fn(|k| (w >> (4 * k) & 15) as u8)
    }

    fn flush_immediate(&mut self, mem: &dyn Memory, sink: &mut dyn FnMut(Event<'_>)) {
        if self.immediate.is_empty() {
            return;
        }
        let vtx = std::mem::take(&mut self.immediate);
        let verts: Vec<[[u32; 4]; 16]> = vtx;
        let order: Vec<u32> = (0..verts.len() as u32).collect();
        self.build(&order, &|i| verts[i as usize], mem, sink);
    }

    /// `GPUREG_PRIMITIVE_CONFIG` bits 8-9. Mode 3 (the geometry shader's
    /// primitive) without a geometry shader assembles a triangle list:
    /// citro3d's `C3D_DrawElements` draws indexed triangle lists in it
    /// (assumed from that use; 3dbrew names the mode only).
    fn topology(&self) -> Topology {
        match self.regs.get(id::PRIMITIVE_CONFIG) >> 8 & 3 {
            0 => Topology::Triangles,
            1 => Topology::Strip,
            2 => Topology::Fan,
            _ => Topology::Triangles,
        }
    }

    fn draw(&mut self, indexed: bool, mem: &dyn Memory, sink: &mut dyn FnMut(Event<'_>)) {
        if indexed && self.topology() == Topology::Triangles && self.flat_color() {
            sink(Event::Stop(
                "flat color is not supported for indexed triangle lists".into(),
            ));
            return;
        }
        let count = self.regs.get(id::NUMVERTICES);
        let base = self.regs.get(id::ATTRIBBUFFERS_LOC) << 3;
        let order: Vec<u32> = if indexed {
            let cfg = self.regs.get(id::INDEXBUFFER_CONFIG);
            let wide = cfg >> 31 != 0;
            let at = base.wrapping_add(cfg & 0x0fff_ffff);
            let len = count * if wide { 2 } else { 1 };
            let Some(b) = mem.read(at, len) else {
                sink(Event::Stop(format!(
                    "the index buffer at 0x{at:08x} ({len} bytes) is not mapped"
                )));
                return;
            };
            if wide {
                b.as_chunks::<2>()
                    .0
                    .iter()
                    .map(|&c| u32::from(u16::from_le_bytes(c)))
                    .collect()
            } else {
                b.iter().map(|&x| u32::from(x)).collect()
            }
        } else {
            let first = self.regs.get(id::VERTEX_OFFSET);
            (0..count).map(|k| first.wrapping_add(k)).collect()
        };
        let loaders = match self.loaders(base, mem) {
            Ok(l) => l,
            Err(e) => {
                sink(Event::Stop(e));
                return;
            }
        };
        let fetch = |i: u32| loaders.vertex(i);
        self.build(&order, &fetch, mem, sink);
    }

    fn loaders<'m>(&self, base: u32, mem: &'m dyn Memory) -> Result<Loaders<'m>, String> {
        let lo = self.regs.get(id::ATTRIBBUFFERS_FORMAT_LOW);
        let hi = self.regs.get(id::ATTRIBBUFFERS_FORMAT_HIGH);
        let fmt = u64::from(lo) | u64::from(hi & 0xffff) << 32;
        let fixed_mask = hi >> 16 & 0xfff;
        let n = self.attribute_count().min(12);
        let mut attrs = [AttrSrc::Fixed([0, 0, 0, crate::f24::ONE]); 12];
        for (k, a) in attrs.iter_mut().enumerate().take(n) {
            if fixed_mask >> k & 1 != 0 {
                *a = AttrSrc::Fixed(self.fixed[k]);
            }
        }
        let mut buffers = Vec::new();
        for j in 0..12u16 {
            let r = id::ATTRIBBUFFER0_OFFSET + 3 * j;
            let off = self.regs.get(r) & 0x0fff_ffff;
            let c1 = self.regs.get(r + 1);
            let c2 = self.regs.get(r + 2);
            let comps = (c2 >> 28) as usize;
            if comps == 0 {
                continue;
            }
            let stride = c2 >> 16 & 0xff;
            let list = u64::from(c1) | u64::from(c2 & 0xffff) << 32;
            let mut at = 0u32;
            for e in 0..comps.min(12) {
                let a = (list >> (4 * e) & 15) as usize;
                if a >= 12 {
                    at += 4 * (a as u32 - 11);
                    continue;
                }
                let f = (fmt >> (4 * a) & 15) as u32;
                let size = [1, 1, 2, 4][(f & 3) as usize];
                at = at.next_multiple_of(size);
                let count = (f >> 2) + 1;
                if a < n && fixed_mask >> a & 1 == 0 {
                    attrs[a] = AttrSrc::Buffer {
                        buffer: buffers.len(),
                        offset: at,
                        kind: f & 3,
                        count,
                    };
                }
                at += size * count;
            }
            buffers.push((base.wrapping_add(off), stride));
        }
        Ok(Loaders {
            mem,
            attrs,
            n,
            buffers,
            perm: self.permutation(),
        })
    }

    fn program_key(
        &mut self,
        u: usize,
        form: Form,
        entry: u32,
        outputs: &[Output],
        clip: Option<[u32; 4]>,
    ) -> u64 {
        let mut words = vec![entry, form as u32];
        for o in outputs {
            words.extend([
                u32::from(o.semantic.raw()),
                u32::from(o.reg),
                u32::from(o.mask),
            ]);
        }
        if let Some(plane) = clip {
            words.extend(plane);
        }
        fnv(words, self.units[u].hash())
    }

    /// A program of unit `u` in `form`, translated once per key.
    fn program(
        &mut self,
        u: usize,
        form: Form,
        entry: u32,
        outputs: Vec<Output>,
    ) -> (u64, Result<std::rc::Rc<Vec<u32>>, String>) {
        let clip = if form == Form::Vertex {
            self.user_clip_plane()
        } else {
            None
        };
        let key = self.program_key(u, form, entry, &outputs, clip);
        let p = &self.units[u];
        let cache = if u == 1 {
            &mut self.gs_cache
        } else {
            &mut self.vs_cache
        };
        let r = cache
            .entry(key)
            .or_insert_with(|| {
                let o = Options {
                    form,
                    stage: if u == 1 {
                        Stage::Geometry
                    } else {
                        Stage::Vertex
                    },
                    main: entry,
                    outputs,
                    input_mask: 0,
                    max_steps: if u == 1 {
                        translate::SHADER_STEPS
                    } else {
                        1 << 16
                    },
                };
                let what = if u == 1 { "geometry" } else { "vertex" };
                translate::translate_with_clip(&p.program(), &o, clip)
                    .map(std::rc::Rc::new)
                    .map_err(|e| format!("{what} shader: {e}"))
            })
            .clone();
        if cache.len() > 1024 {
            cache.clear();
        }
        (key, r)
    }

    fn vs(&mut self) -> (u64, Result<std::rc::Rc<Vec<u32>>, String>) {
        let entry = self.regs.get(id::VSH_ENTRYPOINT) & 0xffff;
        let outputs = self.outputs(id::VSH_OUTMAP_MASK);
        self.program(0, Form::Vertex, entry, outputs)
    }

    /// coverage: 3ds/gpu pica:0x0047 pica:0x0048 pica:0x0049 pica:0x004A pica:0x004B
    fn user_clip_plane(&self) -> Option<[u32; 4]> {
        (self.regs.get(0x047) & 1 != 0)
            .then(|| std::array::from_fn(|i| f24_value(self.regs.get(0x048 + i as u16)).to_bits()))
    }

    fn position_source(&self, lane: usize) -> Option<(Src, usize)> {
        let outputs = self.outputs(id::VSH_OUTMAP_MASK);
        let output = outputs
            .iter()
            .filter(|out| out.semantic == Semantic::Position)
            .nth(lane)?;
        let component = output.mask.trailing_zeros() as usize;
        let program = self.units[0].program();
        let mut source = None;
        let entry = (self.regs.get(id::VSH_ENTRYPOINT) & 0xffff) as usize;
        for pc in entry..program.code.len() {
            let inst = program.inst(pc)?;
            match inst.kind {
                Kind::Arith { dst, src, .. } => {
                    let desc = program.desc(&inst);
                    if dst == Dst::Output(output.reg as u8) && desc.writes(component) {
                        source = src[0]
                            .filter(|s| {
                                inst.op() == Op::Mov && s.index == Index::None && !desc.neg(s.slot)
                            })
                            .map(|s| (s.reg, desc.swizzle(s.slot, component)));
                    }
                }
                Kind::Plain if inst.op() == Op::End => return source,
                Kind::Plain if inst.op() == Op::Nop => (),
                Kind::Mova { .. } | Kind::Cmp { .. } => (),
                _ => return None,
            }
        }
        None
    }

    fn clip_has_unit_w(&self, vertices: &[f32]) -> bool {
        match self.position_source(3) {
            Some((Src::Input(reg), c)) => vertices
                .as_chunks::<VERTEX_FLOATS>()
                .0
                .iter()
                .all(|v| v[4 * usize::from(reg) + c].to_bits() == 1.0f32.to_bits()),
            Some((Src::Const(reg), c)) => {
                self.units[0].floats[usize::from(reg)][c] == 1.0f32.to_bits()
            }
            _ => false,
        }
    }

    /// The draw of a geometry shader's output: a vertex shader that moves
    /// each output register from the input of the same number, through
    /// `outputs`.
    fn pass_through(
        &mut self,
        outputs: Vec<Output>,
    ) -> (u64, Result<std::rc::Rc<Vec<u32>>, String>) {
        let regs = translate::out_regs(&outputs);
        let mut code: Vec<u32> = regs
            .iter()
            .map(|&r| 0x13 << 26 | u32::from(r) << 21 | u32::from(r) << 12)
            .collect();
        code.push(0x22 << 26);
        let descs = vec![0x36f];
        let mut words = vec![0x7061_7373];
        for o in &outputs {
            words.extend([
                u32::from(o.semantic.raw()),
                u32::from(o.reg),
                u32::from(o.mask),
            ]);
        }
        let key = fnv(words, fnv(code.iter().copied(), FNV_START));
        let r = self
            .vs_cache
            .entry(key)
            .or_insert_with(|| {
                let o = Options {
                    form: Form::Vertex,
                    stage: Stage::Vertex,
                    main: 0,
                    outputs,
                    input_mask: 0,
                    max_steps: 64,
                };
                translate::translate(&Program::new(code, descs), &o)
                    .map(std::rc::Rc::new)
                    .map_err(|e| format!("geometry output: {e}"))
            })
            .clone();
        (key, r)
    }

    /// The output map registers as the translator's output table: one
    /// entry per component, ordered by semantic and component, with an
    /// empty entry for each fragment input no register feeds. `mask_reg`
    /// is the unit's `GPUREG_*SH_OUTMAP_MASK` (the geometry unit's when a
    /// geometry shader runs: the map then describes its outputs).
    fn outputs(&self, mask_reg: u16) -> Vec<Output> {
        let mask = self.regs.get(mask_reg) & 0xffff;
        let total = (self.regs.get(id::SH_OUTMAP_TOTAL) & 7) as usize;
        let mut regs = (0..16u16).filter(|r| mask >> r & 1 != 0);
        let mut comps: Vec<(u16, u8, u16, u8)> = Vec::new();
        for n in 0..total.min(7) {
            let Some(reg) = regs.next() else { break };
            let w = self.regs.get(id::SH_OUTMAP_O0 + n as u16);
            for c in 0..4u8 {
                let s = (w >> (8 * c) & 0x1f) as u16;
                let (sem, k) = match s {
                    0..=3 => (0, s),
                    4..=7 => (1, s - 4),
                    8..=11 => (2, s - 8),
                    12 | 13 => (3, s - 12),
                    14 | 15 => (5, s - 14),
                    16 => (4, 0),
                    18..=20 => (8, s - 18),
                    22 | 23 => (6, s - 22),
                    _ => continue,
                };
                comps.push((sem, c, reg, k as u8));
            }
        }
        comps.sort_by_key(|&(sem, _, _, k)| (sem, k));
        let mut out: Vec<Output> = comps
            .iter()
            .map(|&(sem, c, reg, _)| Output {
                semantic: Semantic::from_raw(sem),
                reg,
                mask: 1 << c,
            })
            .collect();
        for sem in [1u16, 2, 3, 4, 5, 6, 8] {
            if !comps.iter().any(|c| c.0 == sem) {
                out.push(Output {
                    semantic: Semantic::from_raw(sem),
                    reg: 0,
                    mask: 0,
                });
            }
        }
        out
    }

    /// Unit `n`'s uniform block.
    fn uniforms(&self, n: usize) -> Vec<u32> {
        let d = if n == 1 { id::GSH_DELTA } else { 0 };
        let mut u = vec![0u32; 4 * UNIFORM_LEN as usize];
        for (n, c) in self.units[n].floats.iter().enumerate() {
            u[4 * n..4 * n + 4].copy_from_slice(c);
        }
        for k in 0..4 {
            let v = self.regs.get(id::VSH_INTUNIFORM_I0 + k as u16 - d);
            for c in 0..4 {
                u[4 * (96 + k) + c] = v >> (8 * c) & 0xff;
            }
        }
        u[4 * 100] = self.regs.get(id::VSH_BOOLUNIFORM - d) & 0xffff;
        let d = 4 * UNIFORM_DEPTH as usize;
        if self.regs.get(id::DEPTHMAP_TRANSFORM_ENABLE) & 1 != 0 {
            u[d] = f24_value(self.regs.get(id::DEPTHMAP_SCALE)).to_bits();
            u[d + 1] = f24_value(self.regs.get(id::DEPTHMAP_OFFSET)).to_bits();
        } else {
            u[d] = (-1.0f32).to_bits();
        }
        u[d + 2] = u32::from(self.regs.get(id::DEPTHMAP_ENABLE) & 1 == 0);
        u
    }

    fn fs(&mut self, cfg: &frag::Config) -> (u64, Result<std::rc::Rc<Vec<u32>>, String>) {
        let key = cfg.key();
        let r = self
            .fs_cache
            .entry(key)
            .or_insert_with(|| {
                frag::shader(cfg)
                    .map(std::rc::Rc::new)
                    .map_err(|e| format!("fragment stage: {}", e.0))
            })
            .clone();
        (key, r)
    }

    fn texture(
        &mut self,
        unit: &crate::regs::TexUnit,
        mem: &dyn Memory,
    ) -> Result<Texture, String> {
        let faces: u32 = match unit.kind {
            0 | 3 => 1,
            2 | 4
                if unit.format == 0
                    && unit.mag_linear == unit.min_linear
                    && (!unit.mag_linear || unit.kind == 2)
                    && !unit.mip_linear
                    && unit.max_level == 0
                    && unit.min_level == 0
                    && unit.lod_bias == 0
                    && unit.wrap_s == 0
                    && unit.wrap_t == 0 =>
            {
                if unit.kind == 4 {
                    6
                } else {
                    1
                }
            }
            2 | 4 => {
                return Err(format!(
                    "texture unit 0 type {} requires RGBA8 level zero with edge clamp and supported filters",
                    unit.kind
                ));
            }
            1 => 6,
            k => {
                return Err(format!(
                    "texture unit 0 type {k} (only 2D, cube and projection are drawn)"
                ));
            }
        };
        if (unit.wrap_s > 3 || unit.wrap_t > 3)
            && (unit.kind != 0
                || unit.format != 0
                || unit.mag_linear
                || unit.min_linear
                || unit.mip_linear
                || unit.max_level != 0
                || unit.min_level != 0
                || unit.lod_bias != 0)
        {
            return Err(format!("texture wrap S={} T={}", unit.wrap_s, unit.wrap_t));
        }
        let fmt = texture::Format::from_raw(u32::from(unit.format))
            .ok_or_else(|| format!("texture format {}", unit.format))?;
        let (w, h) = (u32::from(unit.width), u32::from(unit.height));
        if w < 8 || h < 8 || w % 8 != 0 || h % 8 != 0 {
            return Err(format!("texture size {w}x{h}"));
        }
        if faces == 6 && w != h {
            return Err(format!("cube texture size {w}x{h} is not square"));
        }
        let mut addrs = [0u32; 6];
        for (k, a) in addrs.iter_mut().enumerate().take(faces as usize) {
            *a = if k == 0 {
                unit.addr[0] << 3
            } else {
                (unit.addr[0] & 0x0fc0_0000 | unit.addr[k] & 0x003f_ffff) << 3
            };
        }
        let mut levels = 1 + u32::from(unit.max_level);
        while levels > 1 && ((w >> (levels - 1)) < 8 || (h >> (levels - 1)) < 8) {
            levels -= 1;
        }
        let total: usize = (0..levels).map(|l| fmt.size(w >> l, h >> l)).sum();
        let mut all = Vec::with_capacity(faces as usize);
        let mut hash = FNV_START;
        for &addr in &addrs[..faces as usize] {
            let bytes = mem
                .read(addr, total as u32)
                .ok_or_else(|| format!("texture at 0x{addr:08x} ({total} bytes) is not mapped"))?;
            hash = fnv_bytes(bytes, hash);
            all.push(bytes);
        }
        let key = (addrs, fmt.raw(), w, h, levels);
        let mut t = match self.tex_cache.get(&key) {
            Some((hsh, t)) if *hsh == hash => t.clone(),
            _ => {
                let mut rgba = Vec::new();
                for bytes in &all {
                    let mut at = 0;
                    for l in 0..levels {
                        let (lw, lh) = (w >> l, h >> l);
                        let n = fmt.size(lw, lh);
                        let img = texture::decode_sampled(fmt, lw, lh, &bytes[at..at + n])
                            .map_err(|e| format!("texture: {e}"))?;
                        rgba.extend(img);
                        at += n;
                    }
                }
                let id = fnv(addrs.into_iter().chain([fmt.raw(), w, h, levels]), hash);
                let t = Texture {
                    id,
                    width: w,
                    height: h,
                    levels,
                    faces,
                    rgba,
                    wrap_s: 0,
                    wrap_t: 0,
                    mag_linear: false,
                    min_linear: false,
                    mip_linear: false,
                    min_level: 0,
                    lod_bias: 0,
                    border: [0; 4],
                };
                if self.tex_cache.len() > 256 {
                    self.tex_cache.clear();
                }
                self.tex_cache.insert(key, (hash, t.clone()));
                t
            }
        };
        t.wrap_s = crate::regs::sampler_wrap(unit.wrap_s);
        t.wrap_t = crate::regs::sampler_wrap(unit.wrap_t);
        t.mag_linear = unit.mag_linear;
        t.min_linear = unit.min_linear;
        t.mip_linear = unit.mip_linear;
        t.min_level = unit.min_level.min((levels - 1) as u8);
        t.lod_bias = frag::lod_bias(unit.lod_bias);
        t.border = unit.border;
        Ok(t)
    }

    fn target(&self) -> Target {
        let r = &self.regs;
        let dim = r.get(crate::regs::id::FRAMEBUFFER_DIM);
        Target {
            color: (r.get(crate::regs::id::COLORBUFFER_LOC) & 0x0fff_ffff) << 3,
            depth: (r.get(crate::regs::id::DEPTHBUFFER_LOC) & 0x0fff_ffff) << 3,
            width: dim & 0x7ff,
            height: (dim >> 12 & 0x3ff) + 1,
            color_format: r.get(crate::regs::id::COLORBUFFER_FORMAT) >> 16 & 7,
            depth_format: r.get(crate::regs::id::DEPTHBUFFER_FORMAT) & 3,
            block32: r.get(crate::regs::id::FRAMEBUFFER_BLOCK32) & 1 != 0,
        }
    }

    /// The geometry stage of a draw of `order` (3dbrew
    /// `GPUREG_GEOSTAGE_CONFIG`, `GPUREG_GSH_MISC0/1`,
    /// `GPUREG_GSH_INPUTBUFFER_CONFIG`; libctru `shaderProgramConfigure`
    /// for how they are set): the vertex pass, the geometry pass and its
    /// input table, the vertices in record order and the program that
    /// draws the result. `None`: nothing to draw.
    fn geometry(
        &mut self,
        order: &[u32],
        fetch: &dyn Fn(u32) -> [[u32; 4]; 16],
    ) -> Result<Option<Staged>, String> {
        let vmask = self.regs.get(id::VSH_OUTMAP_MASK) & 0xffff;
        let total = (self.regs.get(id::VSH_OUTMAP_TOTAL1) & 0xf) as usize + 1;
        let vregs: Vec<u32> = (0..16)
            .filter(|r| vmask >> r & 1 != 0)
            .take(total)
            .collect();
        let stride = (self.regs.get(id::GSH_INPUTBUFFER_CONFIG) & 0xf) as usize + 1;
        let perm = {
            let lo = self.regs.get(id::GSH_ATTRIBUTES_PERMUTATION_LOW);
            let hi = self.regs.get(id::GSH_ATTRIBUTES_PERMUTATION_HIGH);
            let w = u64::from(lo) | u64::from(hi) << 32;
            std::array::from_fn::<u32, 16, _>(|k| (w >> (4 * k) & 15) as u32)
        };
        let misc0 = self.regs.get(id::GSH_MISC0);
        let variable = misc0 & 0xff == 1 || self.regs.get(id::GEOSTAGE_CONFIG) >> 31 != 0;
        let mode = if variable { 1 } else { misc0 & 0xff };
        let prims = gs_inputs(
            mode,
            order,
            &vregs,
            stride,
            &perm,
            misc0,
            self.regs.get(id::GSH_MISC1),
        )?;
        if prims.is_empty() {
            return Ok(None);
        }
        let mut records: HashMap<u32, u32> = HashMap::new();
        let mut vertices = Vec::new();
        let mut gather = vec![prims.len() as u32, translate::COUNT_PASS];
        gather.extend(std::iter::repeat_n(0, 2 * prims.len() + 1));
        for (i, p) in prims.iter().enumerate() {
            gather[2 + i] = gather.len() as u32;
            gather.push(p.len() as u32);
            for &(t, src) in p {
                let s = match src {
                    GsSrc::Const(n) => 1 << 31 | n,
                    GsSrc::Vertex(v, reg) => {
                        let next = records.len() as u32;
                        let rec = *records.entry(v).or_insert_with(|| {
                            for c in fetch(v).iter().flatten() {
                                vertices.push(f32::from_bits(*c));
                            }
                            next
                        });
                        rec * 16 + reg
                    }
                };
                gather.extend([t, s]);
            }
        }
        let gs_outputs = self.outputs(id::GSH_OUTMAP_MASK);
        let gentry = self.regs.get(id::GSH_ENTRYPOINT) & 0xffff;
        let (gs_key, gs) = self.program(1, Form::Geometry, gentry, gs_outputs.clone());
        let gs = gs?;
        let ventry = self.regs.get(id::VSH_ENTRYPOINT) & 0xffff;
        let (cvs_key, cvs) = self.program(0, Form::VertexCompute, ventry, Vec::new());
        let cvs = cvs?;
        let (vs_key, vs) = self.pass_through(gs_outputs);
        let vs = vs?;
        let invocations = prims.len() as u32;
        let bound = {
            let p = self.units[1].program();
            emit_bound(&p, gentry)
        };
        let placed = bound.and_then(|n| n.checked_mul(invocations).map(|all| (n, all)));
        let capacity = match placed {
            Some((0, _)) => return Ok(None),
            Some((n, all)) => {
                gather[1] = translate::PLACED_PASS;
                let n_inv = invocations as usize;
                for i in 0..n_inv {
                    gather[2 + n_inv + i] = i as u32 * n;
                }
                gather[2 + 2 * n_inv] = all;
                n
            }
            None => 0,
        };
        Ok(Some(Staged {
            vs_key,
            vs,
            geometry: Some(Geometry {
                vs_key: cvs_key,
                vs: cvs,
                gs_key,
                gs,
                uniforms: self.uniforms(1),
                gather,
                invocations,
                capacity,
            }),
            vertices,
        }))
    }

    fn flat_early_pass(&self, m: &Merger, clear: u32, vertices: &[f32]) -> Option<bool> {
        if !m.depth_test
            || m.depth_func != 1
            || !m.writes_depth()
            || m.depth_format != Some(crate::framebuffer::DepthFormat::D24S8)
            || m.block32
            || m.stencil.enabled
            || self.regs.get(id::DEPTHMAP_ENABLE) & 1 == 0
            || self.regs.get(id::DEPTHMAP_TRANSFORM_ENABLE) & 1 == 0
        {
            return None;
        }
        let scale = f24_value(self.regs.get(id::DEPTHMAP_SCALE));
        let offset = f24_value(self.regs.get(id::DEPTHMAP_OFFSET));
        let z = if scale == 0.0 {
            offset
        } else {
            if scale != -1.0 || offset != 0.0 || !self.clip_has_unit_w(vertices) {
                return None;
            }
            let (Src::Input(reg), lane) = self.position_source(2)? else {
                return None;
            };
            let i = 4 * usize::from(reg) + lane;
            let value = vertices[i];
            if !vertices
                .as_chunks::<VERTEX_FLOATS>()
                .0
                .iter()
                .all(|v| v[i] == value)
            {
                return None;
            }
            -value
        };
        if !(0.0..1.0).contains(&z) {
            return None;
        }
        let depth = (z * 16_777_216.0) as u32;
        if depth.abs_diff(clear) < 0x2000 {
            return None;
        }
        Some((depth < clear) == (m.early_func >= 2))
    }

    /// coverage: 3ds/gpu pica:0x0058
    fn flat_color(&self) -> bool {
        self.regs.get(0x058) & 1 != 0
    }

    fn build(
        &mut self,
        order: &[u32],
        fetch: &dyn Fn(u32) -> [[u32; 4]; 16],
        mem: &dyn Memory,
        sink: &mut dyn FnMut(Event<'_>),
    ) {
        let fresh_clear = self.fresh_early_clear.take();
        let gs_on = self.regs.get(id::GEOSTAGE_CONFIG) & 3 == 2;
        let clip = self.user_clip_plane();
        let flat_color = self.flat_color();
        let clip_stop = "the user clipping plane requires vertex position W to be known to be 1";
        let Staged {
            vs_key,
            vs,
            geometry,
            vertices,
        } = if gs_on {
            self.primitive = PrimitiveTail::default();
            if clip.is_some() {
                sink(Event::Stop(clip_stop.into()));
                return;
            }
            if flat_color {
                sink(Event::Stop(
                    "flat color is not supported with the geometry shader".into(),
                ));
                return;
            }
            match self.geometry(order, fetch) {
                Ok(Some(g)) => g,
                Ok(None) => return,
                Err(e) => {
                    sink(Event::Stop(e));
                    return;
                }
            }
        } else {
            let topology = self.topology();
            if order.is_empty() || (topology == Topology::Triangles && order.len() < 3) {
                return;
            }
            let mut cache = HashMap::<u32, Vertex>::new();
            let mut load = |i| *cache.entry(i).or_insert_with(|| fetch(i));
            let mut vertices = Vec::new();
            if topology == Topology::Triangles {
                let complete = order.len() / 3 * 3;
                vertices.reserve(complete * VERTEX_FLOATS);
                for &i in &order[..complete] {
                    vertices.extend(load(i).iter().flatten().copied().map(f32::from_bits));
                }
            } else {
                let entry = self.regs.get(id::VSH_ENTRYPOINT) & 0xffff;
                let outputs = self.outputs(id::VSH_OUTMAP_MASK);
                let key = self.program_key(0, Form::Vertex, entry, &outputs, clip);
                let uniforms = self.uniforms(0);
                let tail = &mut self.primitive;
                if tail.clip_changed {
                    *tail = PrimitiveTail::default();
                    sink(Event::Stop("the user clipping plane changed while a strip or fan was still in progress".into()));
                    return;
                }
                if tail.vs_key != key || tail.uniforms != uniforms {
                    *tail = PrimitiveTail {
                        vs_key: key,
                        uniforms,
                        ..PrimitiveTail::default()
                    };
                }
                for &i in order {
                    tail.append(topology, load(i), &mut vertices);
                }
                if vertices.is_empty() {
                    return;
                }
            }
            if clip.is_some() && !self.clip_has_unit_w(&vertices) {
                sink(Event::Stop(clip_stop.into()));
                return;
            }
            if flat_color {
                for triangle in vertices.as_chunks_mut::<{ 3 * VERTEX_FLOATS }>().0 {
                    triangle.rotate_right(VERTEX_FLOATS);
                }
            }
            let (vs_key, vs) = match self.vs() {
                (k, Ok(v)) => (k, v),
                (_, Err(e)) => {
                    sink(Event::Stop(e));
                    return;
                }
            };
            Staged {
                vs_key,
                vs,
                geometry: None,
                vertices,
            }
        };
        let mut fstate = self.regs.frag();
        if self.regs.get(crate::regs::id::TEXUNIT_LOD_ENABLE) & 1 == 0 {
            for unit in &mut fstate.tex {
                if matches!(unit.kind, 0 | 1 | 3) {
                    unit.max_level = unit.min_level.min(unit.max_level);
                    unit.lod_bias = 0;
                    unit.min_linear = unit.mag_linear;
                    unit.mip_linear = false;
                }
            }
        }
        let mut cfg = frag::Config::of(&fstate);
        cfg.flat_color = flat_color;
        let mut merger = Merger::of(&self.regs);
        let mut rejected = false;
        if merger.early_depth
            && geometry.is_none()
            && vertices.len() == 3 * VERTEX_FLOATS
            && let Some(clear) = fresh_clear
            && let Some(pass) = self.flat_early_pass(&merger, clear, &vertices)
        {
            merger.early_depth = false;
            rejected = !pass;
        }
        cfg.logic_source = merger.lower_unary_logic();
        let needs_logic_op = !merger.blend && !matches!(merger.logic_op, 0 | 3 | 6);
        let state = if merger.mode == 1 {
            let delta = self.regs.get(crate::regs::id::GAS_DELTAZ_DEPTH);
            if geometry.is_some()
                || cfg.tex_enabled[2]
                || !matches!(delta, 0x100 | 0x0100_0100 | 0x0100_8000)
            {
                sink(Event::Stop(
                    "gas accumulation with geometry, texture 2 or unsupported depth weighting"
                        .into(),
                ));
                return;
            }
            cfg.gas_accumulate = Some(delta >> 24 == 1);
            merger::feedback_state(&merger, "gas")
        } else if merger.mode == 3 {
            if geometry.is_some() || cfg.tex_enabled[2] {
                sink(Event::Stop(
                    "shadow fragment operation with geometry or texture 2".into(),
                ));
                return;
            }
            cfg.shadow_map = true;
            merger::shadow_state(&merger, self.regs.get(crate::regs::id::FRAGOP_SHADOW))
        } else {
            merger::vulkan(&merger, needs_logic_op)
        };
        let vk = match state {
            Ok(v) => v,
            Err(e) => {
                sink(Event::Stop(format!("output merger: {}", e.0)));
                return;
            }
        };
        if !vk.blend_enable
            && let Some(f) = vk.color_format
        {
            cfg.out_bits = f.bits().map(|b| b as u8);
        }
        let (fs_key, fs) = match self.fs(&cfg) {
            (k, Ok(v)) => (k, v),
            (_, Err(e)) => {
                sink(Event::Stop(e));
                return;
            }
        };
        let mut textures: [Option<Texture>; 3] = [None, None, None];
        for (n, slot) in textures.iter_mut().enumerate() {
            if !cfg.tex_enabled[n] {
                continue;
            }
            match self.texture(&fstate.tex[n], mem) {
                Ok(t) => *slot = Some(t),
                Err(e) => {
                    sink(Event::Stop(format!("texture unit {n}: {e}")));
                    return;
                }
            }
        }
        let target = self.target();
        let vx = self.regs.get(id::VIEWPORT_XY);
        let viewport = [
            f32::from((vx & 0x3ff) as i16 - if vx & 0x200 != 0 { 0x400 } else { 0 }),
            f32::from((vx >> 16 & 0x3ff) as i16 - if vx & 0x200_0000 != 0 { 0x400 } else { 0 }),
            2.0 * f24_value(self.regs.get(id::VIEWPORT_WIDTH)),
            2.0 * f24_value(self.regs.get(id::VIEWPORT_HEIGHT)),
        ];
        let scissor = match self.regs.get(id::SCISSORTEST_MODE) & 3 {
            3 => {
                let p = self.regs.get(id::SCISSORTEST_POS);
                let d = self.regs.get(id::SCISSORTEST_DIM);
                [
                    p & 0x3ff,
                    p >> 16 & 0x3ff,
                    (d & 0x3ff) + 1,
                    (d >> 16 & 0x3ff) + 1,
                ]
            }
            _ => [0, 0, target.width, target.height],
        };
        let mut draw = Draw {
            vs_key,
            vs,
            fs_key,
            fs,
            vertices,
            geometry,
            uniforms: self.uniforms(0),
            frag_data: frag::data(&fstate),
            textures,
            vk,
            viewport,
            scissor: if rejected { [0; 4] } else { scissor },
            cull: (self.regs.get(id::FACECULLING_CONFIG) & 3) as u8,
            target,
        };
        if cfg.shadow_map || cfg.gas_accumulate.is_some() {
            let vertices = std::mem::take(&mut draw.vertices);
            for triangle in vertices.as_chunks::<{ 3 * VERTEX_FLOATS }>().0 {
                sink(Event::Flush);
                let Some(image) = target_image(target, mem) else {
                    sink(Event::Stop("fragment feedback unmapped target".into()));
                    return;
                };
                if cfg.gas_accumulate.is_some()
                    && image
                        .rgba
                        .as_chunks::<2>()
                        .0
                        .iter()
                        .any(|&pair| u16::from_le_bytes(pair) >= 0x7c00)
                {
                    sink(Event::Stop("negative or nonfinite gas density".into()));
                    return;
                }
                draw.textures[2] = Some(image);
                draw.vertices.clear();
                draw.vertices.extend_from_slice(triangle);
                self.draws += 1;
                sink(Event::Draw(&draw));
            }
        } else {
            self.draws += 1;
            sink(Event::Draw(&draw));
        }
    }
}

fn target_image(target: Target, mem: &dyn Memory) -> Option<Texture> {
    use crate::framebuffer::{ColorFormat, untile_color};
    let Target {
        color,
        width,
        height,
        ..
    } = target;
    if width == 0 || height == 0 || width % 8 != 0 || height % 8 != 0 {
        return None;
    }
    let bytes = mem.read(color, width * height * 4)?;
    let rgba = untile_color(ColorFormat::Rgba8, width, height, bytes);
    Some(Texture {
        id: fnv(
            [color, width, height, 0x5348_4457],
            fnv_bytes(&rgba, FNV_START),
        ),
        width,
        height,
        levels: 1,
        faces: 1,
        rgba,
        wrap_s: 0,
        wrap_t: 0,
        mag_linear: false,
        min_linear: false,
        mip_linear: false,
        min_level: 0,
        lod_bias: 0,
        border: [0; 4],
    })
}

#[derive(Clone, Copy, Debug)]
enum AttrSrc {
    Fixed([u32; 4]),
    Buffer {
        buffer: usize,
        offset: u32,
        kind: u32,
        count: u32,
    },
}

struct Loaders<'m> {
    mem: &'m dyn Memory,
    attrs: [AttrSrc; 12],
    n: usize,
    buffers: Vec<(u32, u32)>,
    perm: [u8; 16],
}

impl Loaders<'_> {
    /// Vertex `i` as `v0..v15` (f32 bits); missing components read
    /// (0, 0, 0, 1), unmapped memory reads zero.
    fn vertex(&self, i: u32) -> [[u32; 4]; 16] {
        let mut out = [[0, 0, 0, crate::f24::ONE]; 16];
        for (a, src) in self.attrs.iter().enumerate().take(self.n) {
            let v = match *src {
                AttrSrc::Fixed(v) => v,
                AttrSrc::Buffer {
                    buffer,
                    offset,
                    kind,
                    count,
                } => {
                    let (base, stride) = self.buffers[buffer];
                    let size = [1u32, 1, 2, 4][kind as usize];
                    let at = base
                        .wrapping_add(i.wrapping_mul(stride))
                        .wrapping_add(offset);
                    let mut v = [0, 0, 0, 1.0f32.to_bits()];
                    if let Some(b) = self.mem.read(at, size * count) {
                        for (c, slot) in v.iter_mut().enumerate().take(count as usize) {
                            let e = &b[c * size as usize..];
                            let f = match kind {
                                0 => f32::from(e[0] as i8),
                                1 => f32::from(e[0]),
                                2 => f32::from(i16::from_le_bytes([e[0], e[1]])),
                                _ => f32::from_le_bytes([e[0], e[1], e[2], e[3]]),
                            };
                            *slot = f.to_bits();
                        }
                    } else {
                        v = [0; 4];
                    }
                    v
                }
            };
            out[usize::from(self.perm[a])] = v;
        }
        out
    }
}

/// Where a geometry shader input comes from.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum GsSrc {
    /// Vertex index, output register.
    Vertex(u32, u32),
    /// A value in all components.
    Const(u32),
}

/// Each invocation's inputs as (target, source): target `t < 16` is
/// `v t`, `16 + n` is `c n`.
///
/// - Point mode (0): the vertex outputs in draw order are one stream of
///   registers; each invocation takes the next `stride` and input `k`
///   goes to `v perm[k]` (3dbrew; the stream reading is assumed).
/// - Variable mode (1, subdivision): the index list holds primitives each
///   prefixed by its vertex count `n`; `c0` = `n`, the first `MISC1 + 1`
///   vertices' `stride` registers from `c1` on, then the first register
///   (the position) of each remaining one (picasso manual; libctru writes
///   `MISC1`).
/// - Fixed mode (2, particle): every `MISC0[8..11] + 1` vertices are a
///   primitive whose registers go from `c MISC0[16..23]` on, `stride` a
///   vertex (libctru's field layout).
fn gs_inputs(
    mode: u32,
    order: &[u32],
    vregs: &[u32],
    stride: usize,
    perm: &[u32; 16],
    misc0: u32,
    misc1: u32,
) -> Result<Vec<Vec<(u32, GsSrc)>>, String> {
    let reg = |v: u32, j: usize| vregs.get(j).map(|&r| GsSrc::Vertex(v, r));
    let mut out = Vec::new();
    match mode {
        0 => {
            let stream: Vec<GsSrc> = order
                .iter()
                .flat_map(|&v| (0..vregs.len()).filter_map(move |j| reg(v, j)))
                .collect();
            for chunk in stream.as_chunks_dyn(stride) {
                out.push(
                    chunk
                        .iter()
                        .enumerate()
                        .map(|(k, &s)| (perm[k & 15], s))
                        .collect(),
                );
            }
        }
        1 => {
            let full = (misc1 & 0x1f) as usize + 1;
            let mut at = 0;
            while at < order.len() {
                let n = order[at] as usize;
                at += 1;
                if n == 0 || at + n > order.len() {
                    break;
                }
                let mut p = vec![(16, GsSrc::Const(n as u32))];
                let mut c = 17u32;
                for (k, &v) in order[at..at + n].iter().enumerate() {
                    if k < full {
                        for j in 0..stride {
                            if let Some(s) = reg(v, j) {
                                p.push((c, s));
                            }
                            c += 1;
                        }
                    } else {
                        if let Some(s) = reg(v, 0) {
                            p.push((c, s));
                        }
                        c += 1;
                    }
                }
                if c > 16 + 96 {
                    return Err(format!(
                        "a subdivision primitive of {n} vertices needs c{} (past c95)",
                        c - 17
                    ));
                }
                out.push(p);
                at += n;
            }
        }
        2 => {
            let n = (misc0 >> 8 & 0xf) as usize + 1;
            let start = misc0 >> 16 & 0xff;
            for prim in order.as_chunks_dyn(n) {
                let mut p = Vec::new();
                let mut c = 16 + start;
                for &v in prim {
                    for j in 0..stride {
                        if let Some(s) = reg(v, j) {
                            p.push((c, s));
                        }
                        c += 1;
                    }
                }
                if c > 16 + 96 {
                    return Err(format!("a particle primitive needs c{} (past c95)", c - 17));
                }
                out.push(p);
            }
        }
        m => return Err(format!("geometry shader mode {m}")),
    }
    Ok(out)
}

/// Whole chunks of a slice.
trait ChunksDyn<T> {
    fn as_chunks_dyn(&self, n: usize) -> std::slice::ChunksExact<'_, T>;
}

impl<T> ChunksDyn<T> for [T] {
    fn as_chunks_dyn(&self, n: usize) -> std::slice::ChunksExact<'_, T> {
        self.chunks_exact(n.max(1))
    }
}

/// The most primitives one invocation of `p` entered at `main` can emit,
/// over every path through its flow (each condition either way), or
/// `None` when a path loops or the walk is too long.
pub fn emit_bound(p: &Program, main: u32) -> Option<u32> {
    use crate::decode::Kind;
    use crate::isa::Op;
    let insts = p.decode_all().ok()?;
    type State = (u32, Vec<(u32, u32)>);
    fn walk(
        insts: &[crate::decode::Inst],
        s: State,
        prim: bool,
        memo: &mut HashMap<(State, bool), Option<u32>>,
        open: &mut std::collections::HashSet<(State, bool)>,
        budget: &mut u32,
    ) -> Option<u32> {
        let key = (s.clone(), prim);
        if let Some(&r) = memo.get(&key) {
            return r;
        }
        if !open.insert(key.clone()) || *budget == 0 || s.1.len() > 16 {
            return None;
        }
        *budget -= 1;
        let (pc, stack) = s;
        let r = (|| {
            let i = insts.get(pc as usize)?;
            let next = |to: u32, mut st: Vec<(u32, u32)>, push: Option<(u32, u32)>| {
                let mut to = to;
                if let Some(e) = push {
                    st.push(e);
                }
                while let Some(&(end, ret)) = st.last() {
                    if end != to {
                        break;
                    }
                    st.pop();
                    to = ret;
                }
                (to, st)
            };
            let seq = pc + 1;
            let mut succ: Vec<(State, bool, u32)> = Vec::new();
            match (i.op(), i.kind) {
                (Op::End, _) => return Some(0),
                (Op::Loop, _) | (Op::Break, _) | (Op::Breakc, _) => return None,
                (Op::Emit, _) => succ.push((next(seq, stack.clone(), None), prim, u32::from(prim))),
                (Op::Setemit, Kind::Setemit { prim: pf, .. }) => {
                    succ.push((next(seq, stack.clone(), None), pf, 0))
                }
                (
                    Op::Call | Op::Callc | Op::Callu,
                    Kind::Flow { dst, num, .. } | Kind::Bool { dst, num, .. },
                ) => {
                    let mut st = stack.clone();
                    st.push((dst + num, seq));
                    succ.push(((dst, st), prim, 0));
                    if i.op() != Op::Call {
                        succ.push((next(seq, stack.clone(), None), prim, 0));
                    }
                }
                (Op::Ifc | Op::Ifu, Kind::Flow { dst, num, .. } | Kind::Bool { dst, num, .. }) => {
                    succ.push((next(seq, stack.clone(), Some((dst, dst + num))), prim, 0));
                    succ.push((next(dst, stack.clone(), None), prim, 0));
                }
                (Op::Jmpc | Op::Jmpu, Kind::Flow { dst, .. } | Kind::Bool { dst, .. }) => {
                    succ.push((next(dst, stack.clone(), None), prim, 0));
                    succ.push((next(seq, stack.clone(), None), prim, 0));
                }
                _ => succ.push((next(seq, stack.clone(), None), prim, 0)),
            }
            let mut best = 0;
            for (st, pf, add) in succ {
                best = best.max(add + walk(insts, st, pf, memo, open, budget)?);
            }
            Some(best)
        })();
        open.remove(&key);
        memo.insert(key, r);
        r
    }
    let mut memo = HashMap::new();
    let mut open = std::collections::HashSet::new();
    let mut budget = 1 << 16;
    walk(
        &insts,
        (main, Vec::new()),
        false,
        &mut memo,
        &mut open,
        &mut budget,
    )
}
