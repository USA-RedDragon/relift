//! The GameCube/Wii GPU front end (relift-gpu-flipper's [`Gpu`]) behind the
//! C ABI in `include/rlfl.h`: the runtime feeds it the gather pipe's bytes
//! and gets draws, EFB copies, tokens and finishes through a sink of callbacks.
//!
//! Only the glue lives here: every decision is in relift-gpu-flipper. Hosted builds
//! catch panics; freestanding builds abort. Neither unwinds into C.

#![cfg_attr(not(feature = "std"), no_std)]

extern crate alloc;
use alloc::{boxed::Box, ffi::CString, string::ToString};
use core::ffi::{c_char, c_int, c_void};

#[cfg_attr(feature = "std", path = "hosted.rs")]
#[cfg_attr(not(feature = "std"), path = "freestanding.rs")]
mod platform;
use platform::{guard, trace_copy, trace_draw};

use relift_gpu_flipper::gpu::{Copy, Draw, Event, Gpu};
use relift_gpu_flipper::shader::VERTEX_FLOATS;
use relift_gpu_flipper::vertex::Topology;

mod texture_views;

/// Current nonzero provider epoch, or zero when disabled or exhausted.
///
/// # Safety
/// `g` is null or live, outside `rlfl_write` and binding changes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_view_epoch_v1(g: *const Rlfl) -> u64 {
    // SAFETY: the caller supplies a live front end or null.
    unsafe { g.as_ref() }
        .and_then(|g| g.views.and(g.epoch))
        .unwrap_or(0)
}

pub use texture_views::{
    RlflDrawV1, RlflMapV1, RlflRetryLandingV1, RlflTextureViewsV1, RlflViewKeyV1,
    rlfl_set_retry_landing_v1, rlfl_set_texture_views_v1,
};

/// The version of this ABI; `rlfl.h`'s `RLFL_ABI` must equal it.
pub const ABI: u32 = 4;
/// `RLFL_MAPS`.
const MAPS: usize = 8;

const _: () = assert!(VERTEX_FLOATS == 32, "RLFL_VERTEX_FLOATS");

/// `rlfl_map`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlflMap {
    pub used: u32,
    pub id: u64,
    pub width: u32,
    pub height: u32,
    pub rgba: *const u8,
    pub wrap_s: u8,
    pub wrap_t: u8,
    pub mag_linear: u8,
    pub min_linear: u8,
    /// Mip levels held in `rgba`, level 0 first (0 reads as 1).
    pub levels: u8,
}

impl Default for RlflMap {
    fn default() -> Self {
        RlflMap {
            used: 0,
            id: 0,
            width: 0,
            height: 0,
            rgba: core::ptr::null(),
            wrap_s: 0,
            wrap_t: 0,
            mag_linear: 0,
            min_linear: 0,
            levels: 0,
        }
    }
}

/// `rlfl_draw`.
#[repr(C)]
pub struct RlflDraw {
    pub key: u64,
    pub vert: *const u32,
    pub vert_words: usize,
    pub frag: *const u32,
    pub frag_words: usize,
    /// `rlfl_prim`: 0 triangles, 1 lines, 2 points.
    pub prim: c_int,
    pub vertices: *const f32,
    pub vertex_count: u32,
    pub regs: *const u32,
    pub regs_words: u32,
    pub maps: [RlflMap; MAPS],
    pub vp_x: f32,
    pub vp_y: f32,
    pub vp_w: f32,
    pub vp_h: f32,
    pub vp_near: f32,
    pub vp_far: f32,
    pub scissor: [u32; 4],
}

/// `rlfl_copy`.
#[repr(C)]
#[derive(Debug, Default, PartialEq, Eq)]
pub struct RlflCopy {
    pub dest: u32,
    pub to_texture: u32,
    pub src: [u32; 4],
    pub clear_color: u32,
    pub clear_alpha: u32,
    pub clear_z: u32,
    pub clear_rgba: u32,
    pub clear_zvalue: u32,
    pub frame: u64,
    pub pixel_format: u32,
    pub stride: u32,
    pub format: u32,
    pub depth: u32,
    pub intensity: u32,
    pub half_scale: u32,
    pub filter: [u32; 3],
    pub clamp: u32,
    pub gamma: u32,
    pub y_scale: u32,
    pub invert: u32,
    pub field: u32,
    pub pe_control: u32,
    pub gen_mode: u32,
}

/// `rlfl_sink`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlflSink {
    pub user: *mut c_void,
    pub draw: Option<unsafe extern "C" fn(*mut c_void, *const RlflDraw)>,
    pub copy: Option<unsafe extern "C" fn(*mut c_void, *const RlflCopy)>,
    pub finish: Option<unsafe extern "C" fn(*mut c_void)>,
    pub token: Option<unsafe extern "C" fn(*mut c_void, u16, u32)>,
    pub feedback: Option<unsafe extern "C" fn(*mut c_void, u32, u32)>,
}

/// `rlfl`: the front end, main memory and the sink.
pub struct Rlfl {
    gpu: Gpu,
    mem: *const u8,
    mem_len: usize,
    mem2: *const u8,
    mem2_len: usize,
    sink: RlflSink,
    empty: Option<RlflEmptyFn>,
    views: Option<RlflTextureViewsV1>,
    retry_landing: Option<RlflRetryLandingV1>,
    epoch: Option<u64>,
    error: CString,
}

impl Rlfl {
    fn advance_epoch(&mut self) {
        // Exhaustion disables the optional path rather than reusing an identity.
        self.epoch = self.epoch.and_then(|epoch| epoch.checked_add(1));
    }
}

fn c_draw(d: &Draw) -> RlflDraw {
    let mut maps = [RlflMap::default(); MAPS];
    for (out, m) in maps.iter_mut().zip(&d.maps) {
        if let Some(m) = m {
            *out = RlflMap {
                used: 1,
                id: m.id,
                width: m.map.width,
                height: m.map.height,
                rgba: m.rgba.as_ptr(),
                wrap_s: m.map.wrap_s,
                wrap_t: m.map.wrap_t,
                mag_linear: m.map.mag_linear.into(),
                min_linear: m.map.min_linear.into(),
                levels: m.levels,
            };
        }
    }
    let [vp_x, vp_y, vp_w, vp_h, vp_near, vp_far] = d.viewport;
    RlflDraw {
        key: d.programs.key,
        vert: d.programs.vert.as_ptr(),
        vert_words: d.programs.vert.len(),
        frag: d.programs.frag.as_ptr(),
        frag_words: d.programs.frag.len(),
        prim: match d.topology {
            Topology::Triangles => 0,
            Topology::Lines => 1,
            Topology::Points => 2,
        },
        vertices: d.vertices.as_ptr(),
        vertex_count: (d.vertices.len() / VERTEX_FLOATS) as u32,
        regs: d.regs.as_ptr(),
        regs_words: d.regs.len() as u32,
        maps,
        vp_x,
        vp_y,
        vp_w,
        vp_h,
        vp_near,
        vp_far,
        scissor: d.scissor,
    }
}

fn c_copy(c: &Copy) -> RlflCopy {
    RlflCopy {
        dest: c.dest,
        to_texture: c.to_texture.into(),
        src: c.src,
        clear_color: c.clear_color.into(),
        clear_alpha: c.clear_alpha.into(),
        clear_z: c.clear_z.into(),
        clear_rgba: c.clear_rgba,
        clear_zvalue: c.clear_z_value,
        frame: c.frame,
        pixel_format: c.pixel_format,
        stride: c.stride,
        format: c.format,
        depth: c.depth,
        intensity: c.intensity,
        half_scale: c.half_scale,
        filter: c.filter,
        clamp: c.clamp,
        gamma: c.gamma,
        y_scale: c.y_scale,
        invert: c.invert,
        field: c.field,
        pe_control: c.pe_control,
        gen_mode: c.gen_mode,
    }
}

/// The library's ABI version.
#[unsafe(no_mangle)]
pub extern "C" fn rlfl_abi() -> u32 {
    ABI
}

/// A new front end over `mem1` (`mem1_len` bytes the caller keeps alive),
/// calling `sink` (copied); NULL when `mem1` is NULL with a length.
///
/// # Safety
///
/// `mem1` points at `mem1_len` readable bytes for the front end's life;
/// `sink` is NULL or points at a valid `rlfl_sink` whose functions stay
/// callable with its `user`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_new(
    mem1: *const u8,
    mem1_len: usize,
    sink: *const RlflSink,
) -> *mut Rlfl {
    if mem1.is_null() && mem1_len != 0 {
        return core::ptr::null_mut();
    }
    let sink = if sink.is_null() {
        RlflSink {
            user: core::ptr::null_mut(),
            draw: None,
            copy: None,
            finish: None,
            token: None,
            feedback: None,
        }
    } else {
        // SAFETY: the caller passes a valid sink.
        unsafe { *sink }
    };
    Box::into_raw(Box::new(Rlfl {
        gpu: Gpu::default(),
        mem: mem1,
        mem_len: mem1_len,
        mem2: core::ptr::null(),
        mem2_len: 0,
        sink,
        empty: None,
        views: None,
        retry_landing: None,
        epoch: Some(0),
        error: CString::default(),
    }))
}

/// Gives a Wii front end its MEM2 (physical 0x1000_0000 up), where Wii
/// games keep display lists, arrays, palettes and textures, and switches on
/// Hollywood's wider palette fetch; 0, or -1 for a NULL front end or a NULL
/// `mem2` with a length.
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new`, outside `rlfl_write`. `mem2` holds
/// `mem2_len` readable bytes until the next successful rebind or `rlfl_free`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_mem2(g: *mut Rlfl, mem2: *const u8, mem2_len: usize) -> c_int {
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    if mem2.is_null() && mem2_len != 0 {
        return -1;
    }
    g.mem2 = mem2;
    g.mem2_len = mem2_len;
    g.gpu.set_hollywood(true);
    g.gpu.invalidate_ram_textures();
    g.advance_epoch();
    0
}

/// Callback for a draw without output vertices (user, GEN_MODE, PE_CONTROL).
pub type RlflEmptyFn = unsafe extern "C" fn(*mut c_void, u32, u32);

/// Opt in to compact empty events instead of full draw callbacks.
///
/// # Safety
///
/// `g` is NULL or a live front end. `empty` must accept the sink user
/// pointer until replaced or the front end is freed.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_empty_sink(g: *mut Rlfl, empty: Option<RlflEmptyFn>) -> c_int {
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    g.empty = empty;
    0
}

/// Chooses how the fragment programs made from now on reach the EFB
/// (`rlfl_pe`: 1 framebuffer fetch, 2 interlock, 3 ordered storage images);
/// 0, or -1 for an unknown mode or a NULL front end.
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_pe(g: *mut Rlfl, mode: u32) -> c_int {
    use relift_gpu_flipper::shader::Pe;
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    let pe = match mode {
        1 => Pe::Fetch,
        2 => Pe::Interlock,
        3 => Pe::Ordered,
        4 => Pe::CoveredInterlock,
        5 => Pe::CoveredOrdered,
        _ => return -1,
    };
    g.gpu.set_pe(pe);
    0
}

/// A host function giving the write stamp of physical main memory
/// [addr, addr + len): a value that changes whenever a byte of it is
/// written (the runtime's `rl_wstamp_arm`, which also starts watching it).
pub type RlflStampFn = unsafe extern "C" fn(user: *mut c_void, addr: u32, len: u32) -> u64;

/// Gives the front end the host's write stamps of main memory (`stamp` NULL:
/// none), so a texture drawn again unwritten is not read again; 0, or -1 for
/// a NULL front end.
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new`; `stamp` stays callable with `user`
/// for the front end's life.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_set_stamps(
    g: *mut Rlfl,
    stamp: Option<RlflStampFn>,
    user: *mut c_void,
) -> c_int {
    // SAFETY: the caller passes a live front end or NULL.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    struct User(*mut c_void);
    // SAFETY: the host's function is called only from the front end's calls, on the caller's thread.
    unsafe impl Send for User {}
    let u = User(user);
    g.gpu.set_stamps(stamp.map(|f| {
        Box::new(move |addr: u32, len: usize| {
            let u = &u;
            // SAFETY: the caller keeps `stamp` callable with `user`.
            unsafe { f(u.0, addr, u32::try_from(len).unwrap_or(u32::MAX)) }
        }) as relift_gpu_flipper::Stamps
    }));
    g.advance_epoch();
    0
}

/// Frees a front end (NULL is a no-op).
///
/// # Safety
///
/// `g` is NULL or came from `rlfl_new` and is not used again.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_free(g: *mut Rlfl) {
    if !g.is_null() {
        // SAFETY: `g` came from Box::into_raw in rlfl_new.
        drop(unsafe { Box::from_raw(g) });
    }
}

/// Feeds `n` stream bytes; 0, or -1 with the message in `rlfl_error`.
///
/// # Safety
///
/// `g` came from `rlfl_new`; `bytes` points at `n` readable bytes (or is
/// NULL with `n` 0). Only sink callbacks may change MEM1 during this call;
/// they must not change the input bytes or call back into the front end.
/// A typed exact-view query must not modify RAM.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_write(g: *mut Rlfl, bytes: *const u8, n: usize) -> c_int {
    // SAFETY: the caller passes a live front end.
    let Some(g) = (unsafe { g.as_mut() }) else {
        return -1;
    };
    let bytes = if n == 0 {
        &[][..]
    } else {
        // SAFETY: `bytes` holds `n` readable bytes.
        unsafe { core::slice::from_raw_parts(bytes, n) }
    };
    // Store raw pointers, not borrowed slices: a sink may write either RAM
    // bank. Only checked_tail() creates a borrow, and write_scoped_views drops each
    // memory read before invoking any sink callback.
    struct HostRam {
        banks: [(*const u8, usize); 2],
    }
    impl relift_gpu_flipper::gpu::Memory for HostRam {
        fn checked_tail(&self, address: u32) -> Option<&[u8]> {
            let physical = address & 0x3fff_ffff;
            let (bank, offset) = match physical.checked_sub(relift_gpu_flipper::gpu::MEM2) {
                Some(offset) => (1, offset as usize),
                None => (0, physical as usize),
            };
            let (pointer, length) = self.banks[bank];
            if offset > length || (bank == 1 && length == 0) {
                return None;
            }
            if offset == length {
                return Some(&[]);
            }
            // SAFETY: the caller keeps both banks alive and permits mutation
            // only from callbacks, outside the scoped memory reads.
            Some(unsafe { core::slice::from_raw_parts(pointer.add(offset), length - offset) })
        }
    }
    let ram = HostRam {
        banks: [(g.mem, g.mem_len), (g.mem2, g.mem2_len)],
    };
    let mem = || &ram;
    let sink = g.sink;
    let mut provider = g
        .views
        .zip(g.epoch)
        .map(|(config, epoch)| texture_views::Provider {
            config,
            epoch,
            mem1_len: g.mem_len,
            retry_landing: g.retry_landing,
        });
    let views = provider
        .as_mut()
        .map(|p| p as &mut dyn relift_gpu_flipper::gpu::TextureViews);
    let gpu = &mut g.gpu;
    let r = guard(|| {
        let mut callback = g.empty.map(|f| {
            move |mode, pe| {
                // SAFETY: the callback accepts its sink user and two scalars.
                unsafe { f(sink.user, mode, pe) };
            }
        });
        let empty = callback.as_mut().map(|f| f as &mut dyn FnMut(u32, u32));
        gpu.write_scoped_views(bytes, mem, empty, views, &mut |e| match e {
            Event::Draw(d) => {
                trace_draw(d);
                if let Some(f) = sink.draw {
                    let cd = c_draw(d);
                    // SAFETY: the sink's function takes its user and a draw valid during the call.
                    unsafe { f(sink.user, &cd) };
                }
            }
            Event::Copy(c) => {
                trace_copy(&c);
                if let Some(f) = sink.copy {
                    let cc = c_copy(&c);
                    // SAFETY: as above, for a copy.
                    unsafe { f(sink.user, &cc) };
                }
            }
            Event::Token { value, interrupt } => {
                if let Some(f) = sink.token {
                    // SAFETY: the sink's function takes its user and the token by value.
                    unsafe { f(sink.user, value, u32::from(interrupt)) };
                }
            }
            Event::Feedback(reg, value) => {
                if let Some(f) = sink.feedback {
                    // SAFETY: the sink accepts its user pointer and the two scalar register arguments.
                    unsafe { f(sink.user, u32::from(reg), value) };
                }
            }
            Event::Finish => {
                if let Some(f) = sink.finish {
                    // SAFETY: as above.
                    unsafe { f(sink.user) };
                }
            }
        })
    });
    let msg = match r {
        Ok(Ok(())) => return 0,
        Ok(Err(f)) => f.to_string(),
        Err(p) => {
            // A panic left the decoder mid-command: start the stream afresh.
            g.gpu = Gpu::default();
            g.advance_epoch();
            p
        }
    };
    g.error = CString::new(msg.replace('\0', " ")).unwrap_or_default();
    -1
}

/// BP PE_CONTROL as of the last complete command, even when no draw followed it.
///
/// # Safety
///
/// `g` is null or a live front end outside any call to `rlfl_write`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_zcontrol(g: *const Rlfl) -> u32 {
    // SAFETY: the caller guarantees shared access to the front end.
    unsafe { g.as_ref() }.map_or(0, |g| g.gpu.state().bp[0x43])
}

/// The last error, or "".
///
/// # Safety
///
/// `g` came from `rlfl_new`; the string lives until the next `rlfl_write`
/// or `rlfl_free`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlfl_error(g: *const Rlfl) -> *const c_char {
    // SAFETY: the caller passes a live front end.
    match unsafe { g.as_ref() } {
        Some(g) => g.error.as_ptr(),
        None => c"".as_ptr(),
    }
}

#[cfg(test)]
mod tests;
