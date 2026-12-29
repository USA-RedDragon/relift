//! The Nintendo 3DS GPU's command processor (relift-gpu-pica's
//! [`cmd::Gpu`]) behind the C ABI in `include/rlpc.h`: the runtime hands
//! it each command list and gets draws, flushes and stop reports through a
//! sink of callbacks, plus the conversions between the GPU's tiled colour
//! and depth buffers and host images.
//!
//! Only the glue lives here: every decision is in relift-gpu-pica. Panics
//! are caught at the boundary and never unwind into C.

use core::ffi::{c_char, c_int, c_void};
use relift_gpu_pica::cmd::{Draw, Event, Gpu, Memory, VERTEX_FLOATS};
use relift_gpu_pica::framebuffer::{self, ColorFormat, DepthFormat};
use std::ffi::CString;
use std::panic::{AssertUnwindSafe, catch_unwind};

/// The version of this ABI; `rlpc.h`'s `RLPC_ABI` must equal it.
pub const ABI: u32 = 11;

const _: () = assert!(VERTEX_FLOATS == 64, "RLPC_VERTEX_FLOATS");
const _: () = assert!(relift_gpu_pica::frag::DATA_BINDING == 0, "RLPC_BIND_FRAG");
const _: () = assert!(relift_gpu_pica::frag::TEX_BINDING == 1, "RLPC_BIND_TEX");
const _: () = assert!(
    relift_gpu_pica::frag::BORDER_BINDING == 10,
    "RLPC_BIND_BORDER"
);
const _: () = assert!(relift_gpu_pica::frag::LUT_BINDING == 5, "RLPC_BIND_LUT");
const _: () = assert!(
    relift_gpu_pica::translate::UNIFORM_BINDING == 6,
    "RLPC_BIND_VERT"
);
const _: () = assert!(
    relift_gpu_pica::translate::IN_BINDING == 7,
    "RLPC_BIND_GS_IN"
);
const _: () = assert!(
    relift_gpu_pica::translate::OUT_BINDING == 8,
    "RLPC_BIND_GS_OUT"
);
const _: () = assert!(
    relift_gpu_pica::translate::GATHER_BINDING == 9,
    "RLPC_BIND_GS_GATHER"
);
const _: () = assert!(
    relift_gpu_pica::translate::RECORD_WORDS == 64,
    "RLPC_RECORD_WORDS"
);
const _: () = assert!(
    relift_gpu_pica::translate::DISPATCH_ROW == 65535,
    "RLPC_DISPATCH_ROW"
);
const _: () = assert!(
    relift_gpu_pica::translate::COUNT_PASS == 0xFFFF_FFFF,
    "RLPC_GS_COUNT_PASS"
);
const _: () = assert!(
    relift_gpu_pica::translate::PLACED_PASS == 0xFFFF_FFFE,
    "RLPC_GS_PLACED_PASS"
);

/// `rlpc_geometry`.
#[repr(C)]
pub struct RlpcGeometry {
    pub vs_key: u64,
    pub gs_key: u64,
    pub vs: *const u32,
    pub vs_words: usize,
    pub gs: *const u32,
    pub gs_words: usize,
    pub uniforms: *const u32,
    pub uniform_words: u32,
    pub gather: *const u32,
    pub gather_words: u32,
    pub invocations: u32,
    pub capacity: u32,
}

/// `rlpc_read_fn`.
pub type ReadFn = Option<unsafe extern "C" fn(*mut c_void, u32, u32) -> *const u8>;

/// `rlpc_texture`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlpcTexture {
    pub used: u32,
    pub id: u64,
    pub width: u32,
    pub height: u32,
    pub levels: u32,
    pub faces: u32,
    pub rgba: *const u8,
    pub wrap_s: u8,
    pub wrap_t: u8,
    pub mag_linear: u8,
    pub min_linear: u8,
    pub mip_linear: u8,
    pub border: [u8; 4],
    pub min_level: u8,
    pub lod_bias: i16,
}

/// `rlpc_vk`.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RlpcVk {
    pub blend_enable: u32,
    pub src_color: u32,
    pub dst_color: u32,
    pub color_op: u32,
    pub src_alpha: u32,
    pub dst_alpha: u32,
    pub alpha_op: u32,
    pub write_mask: u32,
    pub logic_op_enable: u32,
    pub logic_op: u32,
    pub blend_constants: [f32; 4],
    pub depth_test: u32,
    pub depth_write: u32,
    pub depth_compare: u32,
    pub stencil_test: u32,
    pub stencil_fail: u32,
    pub stencil_pass: u32,
    pub stencil_depth_fail: u32,
    pub stencil_compare: u32,
    pub stencil_compare_mask: u32,
    pub stencil_write_mask: u32,
    pub stencil_reference: u32,
}

/// `rlpc_target`.
#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct RlpcTarget {
    pub color: u32,
    pub depth: u32,
    pub width: u32,
    pub height: u32,
    pub color_format: u32,
    pub depth_format: u32,
    pub block32: u32,
}

/// `rlpc_draw`.
#[repr(C)]
pub struct RlpcDraw {
    pub vs_key: u64,
    pub fs_key: u64,
    pub vs: *const u32,
    pub vs_words: usize,
    pub fs: *const u32,
    pub fs_words: usize,
    pub vertices: *const f32,
    pub vertex_count: u32,
    pub vert_uniforms: *const u32,
    pub vert_uniform_words: u32,
    pub frag_data: *const u32,
    pub frag_data_words: u32,
    pub luts: *const u32,
    pub lut_words: u32,
    pub tex: [RlpcTexture; 3],
    pub vk: RlpcVk,
    pub viewport: [f32; 4],
    pub scissor: [u32; 4],
    pub cull: u32,
    pub target: RlpcTarget,
    pub geometry: *const RlpcGeometry,
}

/// `rlpc_sink`.
#[repr(C)]
#[derive(Clone, Copy)]
pub struct RlpcSink {
    pub user: *mut c_void,
    pub draw: Option<unsafe extern "C" fn(*mut c_void, *const RlpcDraw)>,
    pub flush: Option<unsafe extern "C" fn(*mut c_void)>,
    pub stop: Option<unsafe extern "C" fn(*mut c_void, *const c_char)>,
    pub unmodeled_writes: Option<unsafe extern "C" fn(*mut c_void, *const c_char)>,
    pub irq_request: Option<unsafe extern "C" fn(*mut c_void, u16, u32, u32) -> bool>,
}

/// `rlpc`.
pub struct Rlpc {
    gpu: Gpu,
    read: ReadFn,
    read_user: *mut c_void,
    sink: RlpcSink,
}

struct Mem {
    read: ReadFn,
    user: *mut c_void,
}

impl Memory for Mem {
    fn read(&self, addr: u32, len: u32) -> Option<&[u8]> {
        let f = self.read?;
        if len == 0 {
            return Some(&[]);
        }
        let p = unsafe { f(self.user, addr, len) };
        (!p.is_null()).then(|| unsafe { core::slice::from_raw_parts(p, len as usize) })
    }
}

fn frag_split(d: &Draw) -> (&[u32], &[u32]) {
    let n = (4 * relift_gpu_pica::frag::DATA_LEN as usize).min(d.frag_data.len());
    d.frag_data.split_at(n)
}

fn texture(t: &Option<relift_gpu_pica::cmd::Texture>) -> RlpcTexture {
    match t {
        Some(t) => RlpcTexture {
            used: 1,
            id: t.id,
            width: t.width,
            height: t.height,
            levels: t.levels,
            faces: t.faces,
            rgba: t.rgba.as_ptr(),
            wrap_s: t.wrap_s,
            wrap_t: t.wrap_t,
            mag_linear: u8::from(t.mag_linear),
            min_linear: u8::from(t.min_linear),
            mip_linear: u8::from(t.mip_linear),
            border: t.border,
            min_level: t.min_level,
            lod_bias: t.lod_bias,
        },
        None => RlpcTexture {
            used: 0,
            id: 0,
            width: 0,
            height: 0,
            levels: 0,
            faces: 0,
            rgba: core::ptr::null(),
            wrap_s: 0,
            wrap_t: 0,
            mag_linear: 0,
            min_linear: 0,
            mip_linear: 0,
            border: [0; 4],
            min_level: 0,
            lod_bias: 0,
        },
    }
}

fn deliver(sink: &RlpcSink, d: &Draw) {
    let Some(f) = sink.draw else { return };
    let (data, luts) = frag_split(d);
    let v = &d.vk;
    let vk = RlpcVk {
        blend_enable: u32::from(v.blend_enable),
        src_color: v.src_color,
        dst_color: v.dst_color,
        color_op: v.color_op,
        src_alpha: v.src_alpha,
        dst_alpha: v.dst_alpha,
        alpha_op: v.alpha_op,
        write_mask: v.write_mask,
        logic_op_enable: u32::from(v.logic_op.is_some()),
        logic_op: v.logic_op.unwrap_or(0),
        blend_constants: v.blend_constants,
        depth_test: u32::from(v.depth_test),
        depth_write: u32::from(v.depth_write),
        depth_compare: v.depth_compare,
        stencil_test: u32::from(v.stencil_test),
        stencil_fail: v.stencil.fail_op,
        stencil_pass: v.stencil.pass_op,
        stencil_depth_fail: v.stencil.depth_fail_op,
        stencil_compare: v.stencil.compare_op,
        stencil_compare_mask: v.stencil.compare_mask,
        stencil_write_mask: v.stencil.write_mask,
        stencil_reference: v.stencil.reference,
    };
    let t = &d.target;
    let geo = d.geometry.as_ref().map(|g| RlpcGeometry {
        vs_key: g.vs_key,
        gs_key: g.gs_key,
        vs: g.vs.as_ptr(),
        vs_words: g.vs.len(),
        gs: g.gs.as_ptr(),
        gs_words: g.gs.len(),
        uniforms: g.uniforms.as_ptr(),
        uniform_words: g.uniforms.len() as u32,
        gather: g.gather.as_ptr(),
        gather_words: g.gather.len() as u32,
        invocations: g.invocations,
        capacity: g.capacity,
    });
    let draw = RlpcDraw {
        vs_key: d.vs_key,
        fs_key: d.fs_key,
        vs: d.vs.as_ptr(),
        vs_words: d.vs.len(),
        fs: d.fs.as_ptr(),
        fs_words: d.fs.len(),
        vertices: d.vertices.as_ptr(),
        vertex_count: (d.vertices.len() / VERTEX_FLOATS) as u32,
        vert_uniforms: d.uniforms.as_ptr(),
        vert_uniform_words: d.uniforms.len() as u32,
        frag_data: data.as_ptr(),
        frag_data_words: data.len() as u32,
        luts: luts.as_ptr(),
        lut_words: luts.len() as u32,
        tex: [
            texture(&d.textures[0]),
            texture(&d.textures[1]),
            texture(&d.textures[2]),
        ],
        vk,
        viewport: d.viewport,
        scissor: d.scissor,
        cull: u32::from(d.cull),
        target: RlpcTarget {
            color: t.color,
            depth: t.depth,
            width: t.width,
            height: t.height,
            color_format: t.color_format,
            depth_format: t.depth_format,
            block32: u32::from(t.block32),
        },
        geometry: geo
            .as_ref()
            .map_or(core::ptr::null(), |g| g as *const RlpcGeometry),
    };
    unsafe { f(sink.user, &draw) };
}

fn stop(sink: &RlpcSink, why: &str) {
    if let Some(f) = sink.stop {
        let s = CString::new(why.replace('\0', " ")).unwrap_or_default();
        unsafe { f(sink.user, s.as_ptr()) };
    }
}

/// The library's ABI version.
#[unsafe(no_mangle)]
pub extern "C" fn rlpc_abi() -> u32 {
    ABI
}

/// A new processor.
///
/// # Safety
/// `sink` is null or points at a sink whose callbacks stay valid while the
/// processor lives; `read` returns NULL or readable bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_new(
    read: ReadFn,
    read_user: *mut c_void,
    sink: *const RlpcSink,
) -> *mut Rlpc {
    let sink = unsafe { sink.as_ref() }.copied().unwrap_or(RlpcSink {
        user: core::ptr::null_mut(),
        draw: None,
        flush: None,
        stop: None,
        unmodeled_writes: None,
        irq_request: None,
    });
    Box::into_raw(Box::new(Rlpc {
        gpu: Gpu::new(),
        read,
        read_user,
        sink,
    }))
}

/// Frees a processor.
///
/// # Safety
/// `g` is null or from `rlpc_new`, not used afterwards.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_free(g: *mut Rlpc) {
    if !g.is_null() {
        drop(unsafe { Box::from_raw(g) });
    }
}

/// Runs a command list.
///
/// # Safety
/// `g` is live; `words` holds `n` words (or `n` is 0).
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_run(g: *mut Rlpc, words: *const u32, n: usize) {
    let Some(g) = (unsafe { g.as_mut() }) else {
        return;
    };
    if words.is_null() || n == 0 {
        return;
    }
    let list = unsafe { core::slice::from_raw_parts(words, n) };
    let mem = Mem {
        read: g.read,
        user: g.read_user,
    };
    let sink = g.sink;
    let r = catch_unwind(AssertUnwindSafe(|| {
        g.gpu.run(list, &mem, &mut |e| match e {
            Event::Draw(d) => deliver(&sink, d),
            Event::Flush => {
                if let Some(f) = sink.flush {
                    unsafe { f(sink.user) };
                }
            }
            Event::Stop(why) => stop(&sink, &why),
            Event::IrqRequest {
                word,
                value,
                mask,
                stop,
            } => {
                if let Some(f) = sink.irq_request {
                    *stop = unsafe { f(sink.user, word, value, mask) };
                }
            }
            Event::UnmodeledWrites(writes) => {
                if let Some(f) = sink.unmodeled_writes {
                    let summary = writes
                        .iter()
                        .map(|write| format!("0x{:04X}=0x{:08X}", write.id, write.value))
                        .collect::<Vec<_>>()
                        .join(", ");
                    if let Ok(summary) = CString::new(summary) {
                        unsafe { f(sink.user, summary.as_ptr()) };
                    }
                }
            }
        });
    }));
    if r.is_err() {
        stop(&sink, "internal error in the command processor");
    }
}

/// Draws made so far.
///
/// # Safety
/// `g` is null or live.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_draws(g: *const Rlpc) -> u64 {
    unsafe { g.as_ref() }.map_or(0, |g| g.gpu.draws)
}

fn target_sized(w: u32, h: u32, block32: u32) -> bool {
    sized(w, h) && (block32 == 0 || w.is_multiple_of(32) && h.is_multiple_of(32))
}

fn sized(w: u32, h: u32) -> bool {
    w > 0 && h > 0 && w.is_multiple_of(8) && h.is_multiple_of(8)
}

/// Bytes a pixel takes.
#[unsafe(no_mangle)]
pub extern "C" fn rlpc_format_bytes(fmt: u32, is_depth: u32) -> u32 {
    if is_depth != 0 {
        DepthFormat::from_raw(fmt).map_or(0, |f| f.bytes() as u32)
    } else {
        ColorFormat::from_raw(fmt).map_or(0, |f| f.bytes() as u32)
    }
}

/// A tiled colour buffer to RGBA8 rows.
///
/// # Safety
/// `src` holds `w * h` pixels of `fmt`; `rgba` has room for `4 * w * h` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_color_to_rgba(
    fmt: u32,
    w: u32,
    h: u32,
    src: *const u8,
    rgba: *mut u8,
) -> c_int {
    let Some(f) = ColorFormat::from_raw(fmt) else {
        return -1;
    };
    if !sized(w, h) || src.is_null() || rgba.is_null() {
        return -1;
    }
    let n = (w * h) as usize;
    let (s, o) = unsafe {
        (
            core::slice::from_raw_parts(src, n * f.bytes()),
            core::slice::from_raw_parts_mut(rgba, 4 * n),
        )
    };
    o.copy_from_slice(&framebuffer::untile_color(f, w, h, s));
    0
}

/// RGBA8 rows to a tiled colour buffer.
///
/// # Safety
/// As [`rlpc_color_to_rgba`], the other way.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_rgba_to_color(
    fmt: u32,
    w: u32,
    h: u32,
    rgba: *const u8,
    dst: *mut u8,
) -> c_int {
    let Some(f) = ColorFormat::from_raw(fmt) else {
        return -1;
    };
    if !sized(w, h) || dst.is_null() || rgba.is_null() {
        return -1;
    }
    let n = (w * h) as usize;
    let (s, o) = unsafe {
        (
            core::slice::from_raw_parts(rgba, 4 * n),
            core::slice::from_raw_parts_mut(dst, n * f.bytes()),
        )
    };
    o.copy_from_slice(&framebuffer::tile_color(f, w, h, s));
    0
}

/// A tiled depth buffer to depth and stencil per pixel.
///
/// # Safety
/// `src` holds `w * h` pixels of `fmt`; `depth` has room for `w * h`
/// floats, `stencil` (if not null) for `w * h` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_depth_to_float(
    fmt: u32,
    w: u32,
    h: u32,
    src: *const u8,
    depth: *mut f32,
    stencil: *mut u8,
) -> c_int {
    let Some(f) = DepthFormat::from_raw(fmt) else {
        return -1;
    };
    if !sized(w, h) || src.is_null() || depth.is_null() {
        return -1;
    }
    let n = (w * h) as usize;
    let s = unsafe { core::slice::from_raw_parts(src, n * f.bytes()) };
    let d = unsafe { core::slice::from_raw_parts_mut(depth, n) };
    let px = framebuffer::untile_depth(f, w, h, s);
    let max = f.max() as f32;
    for (k, &(z, st)) in px.iter().enumerate() {
        d[k] = z as f32 / max;
        if !stencil.is_null() {
            unsafe { *stencil.add(k) = st };
        }
    }
    0
}

/// Depth and stencil per pixel to a tiled depth buffer.
///
/// # Safety
/// As [`rlpc_depth_to_float`], the other way.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_float_to_depth(
    fmt: u32,
    w: u32,
    h: u32,
    depth: *const f32,
    stencil: *const u8,
    dst: *mut u8,
) -> c_int {
    let Some(f) = DepthFormat::from_raw(fmt) else {
        return -1;
    };
    if !sized(w, h) || dst.is_null() || depth.is_null() {
        return -1;
    }
    let n = (w * h) as usize;
    let d = unsafe { core::slice::from_raw_parts(depth, n) };
    let px: Vec<(u32, u8)> = (0..n)
        .map(|k| {
            let st = if stencil.is_null() {
                0
            } else {
                unsafe { *stencil.add(k) }
            };
            (f.quantize(d[k]), st)
        })
        .collect();
    let o = unsafe { core::slice::from_raw_parts_mut(dst, n * f.bytes()) };
    o.copy_from_slice(&framebuffer::tile_depth(f, w, h, &px));
    0
}

/// The Vulkan formats a host may keep format `fmt` (a depth format with
/// `is_depth`) in, best first (`ColorFormat::host_formats`,
/// `DepthFormat::host_formats`): up to `max` are written to `out`; returns
/// how many there are (0 for an unknown format).
///
/// # Safety
/// `out` is null or has room for `max` words.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_host_formats(
    fmt: u32,
    is_depth: u32,
    out: *mut u32,
    max: u32,
) -> u32 {
    let list: &[u32] = if is_depth != 0 {
        DepthFormat::from_raw(fmt).map_or(&[], DepthFormat::host_formats)
    } else {
        ColorFormat::from_raw(fmt).map_or(&[], ColorFormat::host_formats)
    };
    if !out.is_null() {
        for (k, &f) in list.iter().take(max as usize).enumerate() {
            unsafe { *out.add(k) = f };
        }
    }
    list.len() as u32
}

/// Bytes a pixel of Vulkan format `vk_format` takes in a buffer copy (the
/// depth aspect of a depth format); 0 for a format this does not know.
#[unsafe(no_mangle)]
pub extern "C" fn rlpc_host_bytes(vk_format: u32) -> u32 {
    framebuffer::host_bytes(vk_format) as u32
}

/// A tiled colour buffer of format `fmt` to window rows (row 0, the
/// bottom, first) of Vulkan format `vk_format`.
///
/// # Safety
/// `src` holds `w * h` pixels of `fmt`; `dst` has room for `w * h` pixels of
/// `vk_format`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_color_to_host(
    fmt: u32,
    vk_format: u32,
    w: u32,
    h: u32,
    block32: u32,
    src: *const u8,
    dst: *mut u8,
) -> c_int {
    let Some(f) = ColorFormat::from_raw(fmt) else {
        return -1;
    };
    let hb = framebuffer::host_bytes(vk_format);
    if !target_sized(w, h, block32) || src.is_null() || dst.is_null() || hb == 0 {
        return -1;
    }
    let n = (w * h) as usize;
    let s = unsafe { core::slice::from_raw_parts(src, n * f.bytes()) };
    let Some(v) = framebuffer::untile_host(f, vk_format, w, h, block32 != 0, s) else {
        return -1;
    };
    unsafe { core::slice::from_raw_parts_mut(dst, n * hb) }.copy_from_slice(&v);
    0
}

/// The reverse of [`rlpc_color_to_host`].
///
/// # Safety
/// As [`rlpc_color_to_host`], the other way.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_host_to_color(
    fmt: u32,
    vk_format: u32,
    w: u32,
    h: u32,
    block32: u32,
    src: *const u8,
    dst: *mut u8,
) -> c_int {
    let Some(f) = ColorFormat::from_raw(fmt) else {
        return -1;
    };
    let hb = framebuffer::host_bytes(vk_format);
    if !target_sized(w, h, block32) || src.is_null() || dst.is_null() || hb == 0 {
        return -1;
    }
    let n = (w * h) as usize;
    let s = unsafe { core::slice::from_raw_parts(src, n * hb) };
    let Some(v) = framebuffer::tile_host(f, vk_format, w, h, block32 != 0, s) else {
        return -1;
    };
    unsafe { core::slice::from_raw_parts_mut(dst, n * f.bytes()) }.copy_from_slice(&v);
    0
}

/// A tiled depth buffer of format `fmt` to the depth aspect of Vulkan
/// format `vk_format` (window rows, row 0 first) and a stencil byte a pixel.
///
/// # Safety
/// `src` holds `w * h` pixels of `fmt`; `depth` has room for `w * h` pixels
/// of the depth aspect, `stencil` (if not null) for `w * h` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_depth_to_host(
    fmt: u32,
    vk_format: u32,
    w: u32,
    h: u32,
    block32: u32,
    src: *const u8,
    depth: *mut u8,
    stencil: *mut u8,
) -> c_int {
    let Some(f) = DepthFormat::from_raw(fmt) else {
        return -1;
    };
    let hb = framebuffer::host_bytes(vk_format);
    if !target_sized(w, h, block32) || src.is_null() || depth.is_null() || hb == 0 {
        return -1;
    }
    let n = (w * h) as usize;
    let s = unsafe { core::slice::from_raw_parts(src, n * f.bytes()) };
    let Some((z, st)) = framebuffer::untile_depth_host(f, vk_format, w, h, block32 != 0, s) else {
        return -1;
    };
    unsafe { core::slice::from_raw_parts_mut(depth, n * hb) }.copy_from_slice(&z);
    if !stencil.is_null() {
        unsafe { core::slice::from_raw_parts_mut(stencil, n) }.copy_from_slice(&st);
    }
    0
}

/// The reverse of [`rlpc_depth_to_host`] (stencil null writes zero).
///
/// # Safety
/// As [`rlpc_depth_to_host`], the other way.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rlpc_host_to_depth(
    fmt: u32,
    vk_format: u32,
    w: u32,
    h: u32,
    block32: u32,
    depth: *const u8,
    stencil: *const u8,
    dst: *mut u8,
) -> c_int {
    let Some(f) = DepthFormat::from_raw(fmt) else {
        return -1;
    };
    let hb = framebuffer::host_bytes(vk_format);
    if !target_sized(w, h, block32) || depth.is_null() || dst.is_null() || hb == 0 {
        return -1;
    }
    let n = (w * h) as usize;
    let z = unsafe { core::slice::from_raw_parts(depth, n * hb) };
    let st = if stencil.is_null() {
        vec![0u8; n]
    } else {
        unsafe { core::slice::from_raw_parts(stencil, n) }.to_vec()
    };
    let Some(v) = framebuffer::tile_depth_host(f, vk_format, w, h, block32 != 0, z, &st) else {
        return -1;
    };
    unsafe { core::slice::from_raw_parts_mut(dst, n * f.bytes()) }.copy_from_slice(&v);
    0
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn colour_and_depth_round_trip_through_the_tiling() {
        let (w, h) = (16u32, 8u32);
        let rgba: Vec<u8> = (0..w * h * 4).map(|i| (i * 7) as u8).collect();
        let mut tiled = vec![0u8; (w * h * 4) as usize];
        let mut back = vec![0u8; rgba.len()];
        unsafe {
            assert_eq!(
                rlpc_rgba_to_color(0, w, h, rgba.as_ptr(), tiled.as_mut_ptr()),
                0
            );
            assert_eq!(
                rlpc_color_to_rgba(0, w, h, tiled.as_ptr(), back.as_mut_ptr()),
                0
            );
        }
        assert_eq!(back, rgba);
        let z: Vec<f32> = (0..w * h).map(|i| i as f32 / 200.0).collect();
        let st: Vec<u8> = (0..w * h).map(|i| i as u8).collect();
        let mut d = vec![0u8; (w * h * 4) as usize];
        let (mut z2, mut st2) = (vec![0f32; z.len()], vec![0u8; st.len()]);
        unsafe {
            assert_eq!(
                rlpc_float_to_depth(3, w, h, z.as_ptr(), st.as_ptr(), d.as_mut_ptr()),
                0
            );
            assert_eq!(
                rlpc_depth_to_float(3, w, h, d.as_ptr(), z2.as_mut_ptr(), st2.as_mut_ptr()),
                0
            );
        }
        assert_eq!(st2, st);
        assert!(z.iter().zip(&z2).all(|(a, b)| (a - b).abs() < 1e-6));
        assert_eq!(rlpc_format_bytes(1, 0), 3);
        assert_eq!(rlpc_format_bytes(5, 0), 0);
        assert_eq!(
            unsafe { rlpc_color_to_rgba(9, w, h, d.as_ptr(), back.as_mut_ptr()) },
            -1
        );
    }

    #[test]
    fn host_formats_and_pixels_cross_the_abi() {
        let mut list = [0u32; 8];
        let n = unsafe { rlpc_host_formats(4, 0, list.as_mut_ptr(), 8) };
        assert_eq!(&list[..n as usize], &[2, 3, 37]);
        assert_eq!(
            unsafe { rlpc_host_formats(0, 1, core::ptr::null_mut(), 0) },
            3
        );
        assert_eq!(unsafe { rlpc_host_formats(7, 0, list.as_mut_ptr(), 8) }, 0);
        assert_eq!(rlpc_host_bytes(4), 2);
        assert_eq!(rlpc_host_bytes(124), 2);
        let (w, h) = (8u32, 8u32);
        let tiled: Vec<u8> = (0..w * h * 2).map(|i| (i * 13) as u8).collect();
        let mut host = vec![0u8; tiled.len()];
        let mut back = vec![0u8; tiled.len()];
        unsafe {
            assert_eq!(
                rlpc_color_to_host(3, 4, w, h, 0, tiled.as_ptr(), host.as_mut_ptr()),
                0
            );
            assert_eq!(
                rlpc_host_to_color(3, 4, w, h, 0, host.as_ptr(), back.as_mut_ptr()),
                0
            );
        }
        assert_eq!(back, tiled);
        let mut z = vec![0u8; tiled.len()];
        let mut st = vec![0u8; 64];
        unsafe {
            assert_eq!(
                rlpc_depth_to_host(
                    0,
                    124,
                    w,
                    h,
                    0,
                    tiled.as_ptr(),
                    z.as_mut_ptr(),
                    st.as_mut_ptr()
                ),
                0
            );
            assert_eq!(
                rlpc_host_to_depth(0, 124, w, h, 0, z.as_ptr(), st.as_ptr(), back.as_mut_ptr()),
                0
            );
            assert_eq!(
                rlpc_color_to_host(3, 999, w, h, 0, tiled.as_ptr(), host.as_mut_ptr()),
                -1
            );
        }
        assert_eq!(back, tiled);
    }

    unsafe extern "C" fn count_stop(user: *mut c_void, _why: *const c_char) {
        unsafe { *user.cast::<u32>() += 1 };
    }

    unsafe extern "C" fn count_draw(user: *mut c_void, d: *const RlpcDraw) {
        let d = unsafe { &*d };
        assert!(!d.geometry.is_null(), "a geometry draw carries its passes");
        let g = unsafe { &*d.geometry };
        assert!(g.invocations > 0 && g.capacity > 0 && g.gs_words > 0 && g.vs_words > 0);
        assert_eq!((d.vertex_count, g.invocations, g.capacity), (2, 2, 1));
        unsafe { *user.cast::<u32>() += 1 };
    }

    unsafe extern "C" fn read_zero(_: *mut c_void, _: u32, len: u32) -> *const u8 {
        static ZERO: [u8; 4096] = [0; 4096];
        if len as usize <= ZERO.len() {
            ZERO.as_ptr()
        } else {
            core::ptr::null()
        }
    }

    #[test]
    fn a_geometry_shader_draw_hands_over_its_passes() {
        let mut n = 0u32;
        let sink = RlpcSink {
            user: (&raw mut n).cast(),
            draw: Some(count_draw),
            flush: None,
            stop: Some(count_stop),
            unmodeled_writes: None,
            irq_request: None,
        };
        let g = unsafe { rlpc_new(Some(read_zero), core::ptr::null_mut(), &sink) };
        let mov = 0x13u32 << 26;
        let list = [
            2u32,
            0x000F_0229,
            1,
            0x000F_0244,
            0,
            0x000F_029B,
            mov,
            0x003F_029C,
            0x2b << 26 | 2 << 24 | 1 << 23,
            0x2a << 26,
            0x22 << 26,
            0,
            0,
            0x000F_02A5,
            0x36f,
            0x000F_02A6,
            1,
            0x000F_028D,
            1,
            0x000F_02BD,
            0x0800_0000,
            0x000F_0289,
            1,
            0x000F_004F,
            0x0302_0100,
            0x000F_0050,
            3 << 8,
            0x000F_025E,
            2,
            0x000F_0228,
            1,
            0x000F_022E,
        ];
        unsafe {
            rlpc_run(g, list.as_ptr(), list.len());
            assert_eq!(rlpc_draws(g), 1);
            rlpc_free(g);
        }
        assert_eq!(n, 1);
    }
}
