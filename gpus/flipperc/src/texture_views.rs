//! Optional typed texture view ABI, independent of the legacy ABI4 layouts.
use super::{MAPS, Rlfl, c_draw};
use core::ffi::{c_int, c_void};
use core::num::NonZeroU64;
use relift_gpu_flipper::gpu::{Draw, ResidentMap, TextureView, TextureViews, TypedDrawResult};

pub const MAP_CPU_RGBA: u32 = 1;
pub const MAP_RESIDENT_IMAGE: u32 = 2;
pub const DRAW_OK: c_int = 0;
pub const DRAW_NEED_CPU: c_int = 1;

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct RlflViewKeyV1 {
    pub binding_epoch: u64,
    pub generation: u64,
    pub address: u32,
    pub byte_len: u32,
    pub width: u32,
    pub height: u32,
    pub stride: u32,
    pub format: u32,
}

#[repr(C)]
#[derive(Clone, Copy, Debug)]
pub struct RlflMapV1 {
    pub kind: u32,
    pub id: u64,
    pub token: u64,
    pub width: u32,
    pub height: u32,
    pub rgba: *const u8,
    pub wrap_s: u8,
    pub wrap_t: u8,
    pub mag_linear: u8,
    pub min_linear: u8,
    pub levels: u8,
}

#[repr(C)]
pub struct RlflDrawV1 {
    pub binding_epoch: u64,
    pub key: u64,
    pub vert: *const u32,
    pub vert_words: usize,
    pub frag: *const u32,
    pub frag_words: usize,
    pub prim: c_int,
    pub vertices: *const f32,
    pub vertex_count: u32,
    pub regs: *const u32,
    pub regs_words: u32,
    pub maps: [RlflMapV1; MAPS],
    pub viewport: [f32; 6],
    pub scissor: [u32; 4],
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlflTextureViewsV1 {
    pub version: u32,
    pub size: u32,
    pub user: *mut c_void,
    pub query: Option<unsafe extern "C" fn(*mut c_void, *const RlflViewKeyV1) -> u64>,
    pub draw: Option<unsafe extern "C" fn(*mut c_void, *const RlflDrawV1) -> c_int>,
}

/// Copies a complete v1 config, or disables the extension with NULL. On bad
/// version, size or callbacks, returns -1 and leaves the prior binding intact.
///
/// # Safety
/// `g` is NULL or a live front end, outside `rlfl_write`. Nonnull `cfg` has a
/// readable two-word prefix, and a complete readable v1 if its size and version
/// match. Its callbacks and user stay callable until replaced, disabled or freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_texture_views_v1(
    g: *mut Rlfl,
    cfg: *const RlflTextureViewsV1,
) -> c_int {
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    let config = if cfg.is_null() {
        None
    } else {
        // SAFETY: a nonnull config has the fixed two-word prefix.
        let [version, size] = unsafe { cfg.cast::<[u32; 2]>().read_unaligned() };
        if version != 1 || size as usize != core::mem::size_of::<RlflTextureViewsV1>() {
            return -1;
        }
        // SAFETY: the matching version and size advertise a readable v1 config.
        let cfg = unsafe { cfg.read_unaligned() };
        if cfg.query.is_none() || cfg.draw.is_none() {
            return -1;
        }
        Some(cfg)
    };
    g.views = config;
    g.retry_landing = None;
    g.advance_epoch();
    0
}

/// Returns the covering MEM1 byte count, or zero if unknown.
pub type RlflRetryLandingV1 = unsafe extern "C" fn(*mut c_void, *mut u32) -> u32;

/// Attach optional landing metadata to the current provider, not its successors.
///
/// # Safety
/// `g` is NULL or live outside `rlfl_write`. The callback must follow the
/// lifetime, coverage and non-reentrancy contract in rlfl.h.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_retry_landing_v1(
    g: *mut Rlfl,
    callback: Option<RlflRetryLandingV1>,
) -> c_int {
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    if g.views.is_none() {
        return -1;
    }
    g.retry_landing = callback;
    0
}

pub(super) struct Provider {
    pub(super) retry_landing: Option<RlflRetryLandingV1>,
    pub(super) config: RlflTextureViewsV1,
    pub(super) epoch: u64,
    pub(super) mem1_len: usize,
}

impl TextureViews for Provider {
    fn mem1_len(&self) -> usize {
        self.mem1_len
    }

    fn retry_landing(&mut self) -> Option<core::ops::Range<u32>> {
        let callback = self.retry_landing?;
        let mut start = u32::MAX;
        let len = unsafe { callback(self.config.user, &mut start) };
        Some(start..start.checked_add(len)?)
    }

    fn query(&mut self, view: TextureView) -> Option<NonZeroU64> {
        let key = RlflViewKeyV1 {
            binding_epoch: self.epoch,
            generation: view.generation,
            address: view.address,
            byte_len: view.byte_len,
            width: view.width,
            height: view.height,
            stride: view.stride,
            format: view.format,
        };
        let query = self.config.query.expect("validated texture view query");
        // SAFETY: configuration keeps the callback/user valid and key is call-scoped.
        NonZeroU64::new(unsafe { query(self.config.user, &key) })
    }

    fn draw(&mut self, draw: &Draw, resident: &[Option<ResidentMap>; MAPS]) -> TypedDrawResult {
        // Use the same field mapping for geometry and CPU maps, but pass only
        // the distinct typed packet, never the legacy ABI4 draw.
        let d = c_draw(draw);
        let packet = RlflDrawV1 {
            binding_epoch: self.epoch,
            key: d.key,
            vert: d.vert,
            vert_words: d.vert_words,
            frag: d.frag,
            frag_words: d.frag_words,
            prim: d.prim,
            vertices: d.vertices,
            vertex_count: d.vertex_count,
            regs: d.regs,
            regs_words: d.regs_words,
            maps: core::array::from_fn(|i| {
                if let Some(ResidentMap { token, map }) = resident[i] {
                    RlflMapV1 {
                        kind: MAP_RESIDENT_IMAGE,
                        id: 0,
                        token: token.get(),
                        width: map.width,
                        height: map.height,
                        rgba: core::ptr::null(),
                        wrap_s: map.wrap_s,
                        wrap_t: map.wrap_t,
                        mag_linear: map.mag_linear.into(),
                        min_linear: map.min_linear.into(),
                        levels: 1,
                    }
                } else {
                    let m = d.maps[i];
                    RlflMapV1 {
                        kind: if m.used == 0 { 0 } else { MAP_CPU_RGBA },
                        id: m.id,
                        token: 0,
                        width: m.width,
                        height: m.height,
                        rgba: m.rgba,
                        wrap_s: m.wrap_s,
                        wrap_t: m.wrap_t,
                        mag_linear: m.mag_linear,
                        min_linear: m.min_linear,
                        levels: m.levels,
                    }
                }
            }),
            viewport: [d.vp_x, d.vp_y, d.vp_w, d.vp_h, d.vp_near, d.vp_far],
            scissor: d.scissor,
        };
        let callback = self.config.draw.expect("validated typed draw callback");
        // SAFETY: the packet and draw buffers are all call-scoped, and the
        // configuration keeps the callback and user valid.
        match unsafe { callback(self.config.user, &packet) } {
            DRAW_OK => TypedDrawResult::Accepted,
            DRAW_NEED_CPU => TypedDrawResult::NeedCpu,
            status => TypedDrawResult::Unknown(status),
        }
    }
}
