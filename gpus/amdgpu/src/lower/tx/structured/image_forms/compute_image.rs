//! Opt-in PS5 compute variant. A module is not authority to bind guest memory.

use super::{Address, DECO_BINDING, DECO_DESCRIPTOR_SET, Res, Tx, op, tuple};
use crate::lower::{
    LowerError, MAX_STRUCTURED_SITES, MAX_STRUCTURED_WORDS, Options, Stage, Workgroup,
};
use crate::{Decode, Inst, Isa};
use relift_gpu_nv::spirv::inst;

/// Set zero. Binding zero is a private, initially zero, one-word fault SSBO.
pub const FAULT_BINDING: u32 = 0;
/// Immutable SSBO: sixteen launch user slots then eight raw owner words per site.
pub const INPUT_BINDING: u32 = 1;
pub const SAMPLED_BINDING: u32 = 2;
pub const STORAGE_BINDING: u32 = 3;
/// `image_witness_mismatch` invalidates the whole dispatch, including earlier writes.
pub const IMAGE_WITNESS_MISMATCH: u32 = 1;
const USERS: u32 = 16;
const R32UI: u32 = 33;

#[cfg(test)]
mod tests;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Access {
    Load,
    Store,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub struct Site {
    /// Index in the original decoded program, not a dword offset.
    pub instruction: usize,
    /// First of eight consecutive launch SGPRs.
    pub base: u32,
    pub access: Access,
}

#[derive(Debug)]
pub struct Program {
    pub module: Vec<u32>,
    pub sites: Vec<Site>,
    pub local_size: u32,
    pub wave64: bool,
}

impl Program {
    pub fn input_words(&self) -> u32 {
        USERS + 8 * self.sites.len() as u32
    }
}

fn stop(why: &str) -> LowerError {
    LowerError::Unsupported(why.into())
}

/// Compile only straight-line, independent work items. Dispatch one zero-based grid
/// with shaderInt64 and the flattened local size; never select a host subgroup size.
/// Each used access class needs one exact R32_UINT 2D, single-level, single-layer,
/// single-sample view with X mapped to X. Load uses SAMPLED_IMAGE (no sampler);
/// store uses STORAGE_IMAGE. Refuse `image_storage_format` unless the frozen T#,
/// optimal-tiling and transfer features and combined usage support that exact view.
/// Check descriptor, local and grid limits (`image_limits`), pin all inputs, exclude
/// feedback and buffer aliases and initialize the private target before dispatch.
/// Publish only after the fence, zero fault and revalidation of every generation.
pub fn lower(words: &[u32], options: &Options) -> Result<Program, LowerError> {
    Ok(compile(words, options)?.finish())
}

/// Constraint on the zero-origin dispatch. Keep this result paired with
/// the exact module and launch metadata, never infer it from local size.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u32)]
pub enum StorePosition {
    /// One workgroup. Its local X and Y identify the invocation.
    LocalXy = 1,
    /// One invocation per group. Dispatch exactly one layer of groups.
    GroupXy = 2,
}

/// Prove every store uses its own XY. A mask or bounds check can only
/// remove writers. For one group with local Z = 1, the flattened local
/// index is y * width + x. For unit groups with grid Z = 1, group XY is
/// already unique. No two invocations can therefore write the same pixel,
/// even across different store sites. Other grids must be refused at run time.
///
/// `compile` permits scalar AND only at instruction zero. `initial_mask`
/// checks its exact EXEC destination and source, so no group SGPR changes.
/// The remaining allowlist excludes EXEC writes, including scalar moves:
/// every lane reaching a store also executed every preceding vector move.
pub fn lower_for_publication(
    words: &[u32],
    options: &Options,
) -> Result<(Program, StorePosition), LowerError> {
    let kernel = compile(words, options)?;
    let group = options.workgroup.ok_or_else(|| stop("image_launch"))?;
    let position = if group.threads == [1, 1, 1] && group.group_ids & 3 == 3 {
        StorePosition::GroupXy
    } else if group.threads[2] == 1 && group.thread_components >= 1 {
        StorePosition::LocalXy
    } else {
        return Err(stop("image_store_position"));
    };
    let mut origins = [None; 256];
    if position == StorePosition::LocalXy {
        origins[0] = Some(0);
        origins[1] = Some(1);
    }
    let code = Isa::Ps5
        .decode_all(words)
        .map_err(|_| stop("image_decode"))?;
    let mut stored = false;
    for i in &code {
        match i.name() {
            "S_ENDPGM" | "S_NOP" | "S_AND_B32" | "S_AND_B64" | "S_WAITCNT" | "S_WAITCNT_VSCNT" => {}
            "V_MOV_B32" => {
                let src = i.raw[0] & 511;
                let dst = (i.raw[0] >> 17 & 255) as usize;
                origins[dst] = if src >= 256 {
                    origins[(src - 256) as usize]
                } else if position == StorePosition::GroupXy
                    && (options.user_sgprs..options.user_sgprs + 2).contains(&src)
                {
                    Some(src - options.user_sgprs)
                } else {
                    None
                };
            }
            "IMAGE_LOAD" => origins[(i.raw[1] >> 8 & 255) as usize] = None,
            "IMAGE_STORE" => {
                let xy = tuple(i, 2)?;
                if origins[xy[0] as usize] != Some(0) || origins[xy[1] as usize] != Some(1) {
                    return Err(stop("image_store_position"));
                }
                stored = true;
            }
            _ => return Err(stop("image_store_position")),
        }
    }
    if !stored {
        return Err(stop("image_store_position"));
    }
    Ok((kernel.finish(), position))
}

struct Kernel {
    tx: Tx,
    main: u32,
    splice: usize,
    count: u32,
    sites: Vec<Site>,
}

impl Kernel {
    /// Only now set the execution-mode size: register emission must use private
    /// per-invocation words, not the legacy arrays of virtual lanes.
    fn finish(mut self) -> Program {
        self.tx.m.emit_void(op::RETURN, &[]);
        self.tx.m.emit_void(op::FUNCTION_END, &[]);
        self.tx.waves = Some(self.count);
        Program {
            local_size: self.count,
            wave64: self.tx.wave64,
            sites: self.sites,
            module: self.tx.finish(self.main, self.splice, true),
        }
    }
}

fn input(t: &mut Tx, word: u32) -> u32 {
    let index = t.cu(word);
    let ptr = t.window_ptr(index);
    t.ld(ptr)
}

fn launch(t: &mut Tx, group: Workgroup, users: u32) -> u32 {
    let mut dst = users;
    for r in 0..users {
        let value = input(t, r);
        t.set_sreg(r, value);
    }
    if group.group_ids != 0 {
        let ty = t.m.t_vec(t.u32t, 3);
        let var = t.io_var(1, ty, None, Some(26));
        let id = t.m.emit(op::LOAD, ty, &[var]);
        for axis in 0..3 {
            if group.group_ids & (1 << axis) != 0 {
                let value = t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[id, axis]);
                t.set_sreg(dst, value);
                dst += 1;
            }
        }
    }
    let index = t.io_var(1, t.u32t, None, Some(29));
    let linear = t.ld(index);
    let mut n = linear;
    let zero = t.cu(0);
    for axis in 0..=group.thread_components {
        let dim = group.threads[axis as usize];
        let id = t.opk(op::U_MOD, n, dim);
        t.set_vreg(axis, zero, id);
        n = t.opk(op::U_DIV, n, dim);
    }
    linear
}

/// Only EXEC &= small nonnegative inline constant at entry. It cannot enable
/// a missing tail item or make any inactive register observable later.
fn initial_mask(t: &mut Tx, linear: u32, word: u32) -> Res<u32> {
    let expected = if t.wave64 { 0x87fe_007e } else { 0x877e_007e };
    let src = word >> 8 & 255;
    if word & !0xff00 != expected || !(128..=192).contains(&src) {
        return Err(stop("image_wave_coupled"));
    }
    let lane = t.opk(op::U_MOD, linear, t.width());
    let mask = t.cu(src - 128);
    let zero = t.cu(0);
    let half = t.lane_word(mask, zero, lane);
    let bit = t.bit_index(lane);
    let shifted = t.op(op::SHIFT_RIGHT_LOGICAL, half, bit);
    let value = t.opk(op::BITWISE_AND, shifted, 1);
    Ok(t.nz(value))
}

fn ready(defined: &[bool; 256], reg: u32) -> Res<()> {
    if !defined[reg as usize] {
        return Err(stop("image_undefined_vgpr"));
    }
    Ok(())
}

fn move_word(t: &mut Tx, i: &Inst, defined: &mut [bool; 256], scalars: u32) -> Res<()> {
    if !matches!(i.encoding().name, "ENC_VOP1" | "VOP1_INST_LITERAL") {
        return Err(stop("image_wave_coupled"));
    }
    let dst = i.raw[0] >> 17 & 255;
    let zero = t.cu(0);
    let value = match i.raw[0] & 511 {
        r if r < scalars => t.sreg(r),
        n @ 128..=192 => t.cu(n - 128),
        255 => t.cu(i.raw[1]),
        n @ 256..=511 => {
            ready(defined, n - 256)?;
            t.vreg(n - 256, zero)
        }
        _ => return Err(stop("image_move_source")),
    };
    t.set_vreg(dst, zero, value);
    defined[dst as usize] = true;
    Ok(())
}

#[derive(Clone, Copy)]
struct View {
    base: u32,
    ty: u32,
    var: u32,
}

#[derive(Default)]
struct Views {
    sampled: Option<View>,
    storage: Option<View>,
}

impl Views {
    fn bind(&mut self, t: &mut Tx, site: Site) -> Res<View> {
        let (slot, other, binding, sampled, format) = match site.access {
            Access::Load => (&mut self.sampled, self.storage, SAMPLED_BINDING, 1, 0),
            Access::Store => (&mut self.storage, self.sampled, STORAGE_BINDING, 2, R32UI),
        };
        if other.is_some_and(|v| v.base == site.base) {
            return Err(stop("image_feedback"));
        }
        if let Some(v) = *slot {
            if v.base != site.base {
                return Err(stop("image_limits"));
            }
            return Ok(v);
        }
        let ty = t.m.t_image([t.u32t, 1, 0, 0, 0, sampled, format]);
        let var = t.io_var(0, ty, None, None);
        t.m.deco(var, DECO_DESCRIPTOR_SET, &[0]);
        t.m.deco(var, DECO_BINDING, &[binding]);
        if site.access == Access::Store {
            t.m.deco(var, 25, &[]);
        }
        let view = View {
            base: site.base,
            ty,
            var,
        };
        *slot = Some(view);
        Ok(view)
    }
}

/// Match exact raw words before loading even the Vulkan image object. The
/// monotone live predicate also guards every later site in this invocation.
fn witness(t: &mut Tx, base: u32, ordinal: u32, live: u32) -> u32 {
    let mut equal = t.m.c_bool(true);
    for k in 0..8 {
        let actual = t.sreg(base + k);
        let expected = input(t, USERS + 8 * ordinal + k);
        let same = t.test(op::I_EQUAL, actual, expected);
        equal = t.and_b(equal, same);
    }
    let wrong = t.not_b(equal);
    let failed = t.and_b(live, wrong);
    t.guarded(failed, |t| {
        let zero = t.cu(0);
        let p = t.ptr(zero);
        let bit = t.cu(IMAGE_WITNESS_MISMATCH);
        t.atomic(op::ATOMIC_OR, p, bit);
    });
    t.and_b(live, equal)
}

fn access(t: &mut Tx, i: &Inst, view: View, regs: &[u32], kind: Access) -> Res<()> {
    let image = t.m.emit(op::LOAD, view.ty, &[view.var]);
    let zero = t.cu(0);
    let ty = t.m.t_vec(t.u32t, 2);
    let size = match kind {
        Access::Load => t.m.emit(op::IMAGE_QUERY_SIZE_LOD, ty, &[image, zero]),
        Access::Store => t.m.emit(op::IMAGE_QUERY_SIZE, ty, &[image]),
    };
    let address = Address::checked(t, regs, 2, false, zero, size, ty);
    let data = i.raw[1] >> 8 & 255;
    let component = t.u32t;
    match kind {
        Access::Load => address.fetch(t, i, zero, image, component, |t, result| {
            let x = t.m.emit(op::COMPOSITE_EXTRACT, t.u32t, &[result, 0]);
            t.set_vreg(data, zero, x);
        }),
        Access::Store => address.access(t, |t, xy| {
            let x = t.vreg(data, zero);
            let vec4 = t.m.t_vec(t.u32t, 4);
            let texel =
                t.m.emit(op::COMPOSITE_CONSTRUCT, vec4, &[x, zero, zero, zero]);
            t.m.emit_void(op::IMAGE_WRITE, &[image, xy, texel]);
        }),
    }
}

fn operation(i: &Inst, at: usize, users: u32, defined: &mut [bool; 256]) -> Res<(Site, Vec<u32>)> {
    let [w, z, ..] = i.raw;
    let (access, encoding) = match i.name() {
        "IMAGE_LOAD" => (Access::Load, 0xf000_0108),
        "IMAGE_STORE" => (Access::Store, 0xf020_0108),
        "IMAGE_LOAD_MIP" | "IMAGE_STORE_MIP" => return Err(stop("image_mip_unbound")),
        _ => return Err(stop("image_opcode")),
    };
    if w >> 3 & 7 != 1 {
        return Err(stop("image_dimension"));
    }
    if w >> 8 & 15 != 1 {
        return Err(stop(match access {
            Access::Load => "image_load_mask",
            Access::Store => "image_partial_store",
        }));
    }
    if w & !6 != encoding || z >> 21 != 0 {
        return Err(stop("image_controls"));
    }
    let base = (z >> 16 & 31) * 4;
    if base + 8 > users {
        return Err(stop("image_source_unenumerated"));
    }
    let regs = tuple(i, 2).map_err(|_| stop("image_address"))?;
    for &reg in &regs {
        ready(defined, reg)?;
    }
    let data = z >> 8 & 255;
    match access {
        Access::Load => defined[data as usize] = true,
        Access::Store => ready(defined, data)?,
    }
    Ok((
        Site {
            instruction: at,
            base,
            access,
        },
        regs,
    ))
}

/// This first form drains after each issue rather than approximating a CFG
/// scoreboard. VM and VS are independent counters on RDNA.
fn drained(i: &Inst, pending: Option<Access>) -> Res<bool> {
    let w = i.raw[0];
    let vm = i.name() == "S_WAITCNT" && w & 0xc08f == 0;
    let vs = w == 0xbbfd_0000;
    match pending {
        Some(Access::Load) if !vm => Err(stop("image_vm_wait")),
        Some(Access::Store) if !vs => Err(stop("image_vs_wait")),
        _ => Ok(vm || vs),
    }
}

fn compile(words: &[u32], o: &Options) -> Res<Kernel> {
    let group = o.workgroup.ok_or_else(|| stop("image_launch"))?;
    if o.stage != Stage::Compute
        || o.known_answer
        || group.group_ids > 7
        || group.thread_components > 2
    {
        return Err(stop("image_launch"));
    }
    if group.lds_blocks != 0 {
        return Err(stop("image_lds"));
    }
    let count = group
        .threads
        .into_iter()
        .try_fold(1u32, u32::checked_mul)
        .filter(|n| (1..=1024).contains(n))
        .ok_or_else(|| stop("image_limits"))?;
    if o.user_sgprs > USERS || words.len() > MAX_STRUCTURED_WORDS as usize {
        return Err(stop("image_limits"));
    }
    let code = Isa::Ps5
        .decode_all(words)
        .map_err(|_| stop("image_decode"))?;
    if code.last().is_none_or(|i| i.raw[0] != 0xbf81_0000) {
        return Err(stop("image_end"));
    }
    let mut t = Tx::buffers(o, INPUT_BINDING, true);
    t.m.deco(t.mem, 24, &[]);
    inst(&mut t.m.caps, op::CAPABILITY, &[50]);
    let void = t.m.t_void();
    let ty = t.m.t_fn(void);
    let main = t.m.id();
    let entry = t.m.id();
    t.m.emit_void(op::FUNCTION, &[void, main, 0, ty]);
    t.m.emit_void(op::LABEL, &[entry]);
    let splice = t.m.body.len();
    let linear = launch(&mut t, group, o.user_sgprs);
    let mut live = t.m.c_bool(true);
    let mut defined = [false; 256];
    defined[..=group.thread_components as usize].fill(true);
    let mut views = Views::default();
    let mut sites = Vec::new();
    let mut pending = None;
    for (at, i) in code.iter().enumerate() {
        if drained(i, pending.take())? {
            continue;
        }
        match i.name() {
            "S_ENDPGM" if at + 1 == code.len() => break,
            "S_ENDPGM" => return Err(stop("image_end")),
            "S_NOP" => (),
            "S_AND_B32" | "S_AND_B64" if at == 0 => live = initial_mask(&mut t, linear, i.raw[0])?,
            "V_MOV_B32" => move_word(
                &mut t,
                i,
                &mut defined,
                o.user_sgprs + group.group_ids.count_ones(),
            )?,
            name if name.starts_with("IMAGE_") => {
                if sites.len() >= MAX_STRUCTURED_SITES {
                    return Err(stop("image_limits"));
                }
                let (site, regs) = operation(i, at, o.user_sgprs, &mut defined)?;
                if site.access == Access::Store && views.storage.is_some() {
                    let workgroup = t.cu(2);
                    let image_acquire_release = t.cu(0x808);
                    t.m.emit_void(op::MEMORY_BARRIER, &[workgroup, image_acquire_release]);
                }
                let view = views.bind(&mut t, site)?;
                live = witness(&mut t, site.base, sites.len() as u32, live);
                t.when(live, |t| access(t, i, view, &regs, site.access))?;
                pending = Some(site.access);
                sites.push(site);
            }
            "S_BARRIER" => return Err(stop("image_barrier")),
            name if name.starts_with("DS_") => return Err(stop("image_lds")),
            name if name.starts_with("S_LOAD_") || name.starts_with("S_BUFFER_LOAD_") => {
                return Err(stop("image_source_unenumerated"));
            }
            "S_OR_B32" => return Err(stop("image_edit_unbound")),
            "V_READFIRSTLANE_B32"
            | "V_READLANE_B32"
            | "V_WRITELANE_B32"
            | "S_MOV_B32"
            | "S_MOV_B64" => return Err(stop("image_wave_coupled")),
            name => return Err(stop(&format!("image_unsupported {name}"))),
        }
    }
    if sites.is_empty() {
        return Err(stop("image_missing"));
    }
    Ok(Kernel {
        tx: t,
        main,
        splice,
        count,
        sites,
    })
}
